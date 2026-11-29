# Space 自动扩容

普通 Space 创建时仍由一个 CellApp 承载。开启自动扩容后，不需要业务脚本调用
`KBEngine.setSpaceLayout()`。符合扩容条件时，引擎先为同一个 Space 建立单 Cell 布局，
再准备并发布新增分区，最后沿用同 Space 交接流程迁移实体。Space ID 不变。

在项目的 `res/server/kbengine.xml` 中配置，重启 CellAppMgr 和所有 CellApp，并保持各节点使用同一引擎构建：

```xml
<cellappmgr>
    <spacePartitioning>
        <enabled>true</enabled>
        <autoHandoff>true</autoHandoff>
        <dynamic>
            <enabled>true</enabled>
            <loadThreshold>0.65</loadThreshold>
        </dynamic>
    </spacePartitioning>
</cellappmgr>
```

`dynamic/enabled` 默认关闭。`loadThreshold` 是 CellApp 平滑后忙碌时间占比，范围 `(0, 1]`，
默认 `0.65`，不是 CPU 核心占用率。开启自动扩容必须同时开启分割与自动交接。

- 源 CellApp 必须只承载这个 Space、没有在途 Space 分配，且负载持续达到阈值至少 6 秒。
  目标必须在线、就绪、没有 Space 或在途分配，负载至少比源低 0.10。
- 每 3 秒最多向一个源询问切分方案。源按本地 Real 坐标抽样，最多检查 512 个实体槽位。
  若切分线两侧不能各保留至少四分之一的样本在交接缓冲带外，则不切分。
- 首次自动纳管若在激活前失败并回滚，源仍符合负载和切分条件时会用更高版本自动重试。
  已激活后挂起的布局仍按 CellApp 恢复流程处理，不会被自动重新纳管。
- 已切 Space 仍可扩容；每张地图最多自动扩至 4 个 Cell，两次扩容至少间隔 30 秒。
  迁移未完成或存在其他布局事务时不再触发自动切分。手动创建的布局不会被自动改动。

在 GUIConsole 刷新 Space 列表，按同一个 Space ID 核对承载它的 CellApp；
分割不会创建新的 Space ID。用 `cluster_controller.py space show` 可以确认具体区块、
`splitState` 和 `migrationState`。CellAppMgr 的 Watcher 提供
`spacePartitioning/dynamicEnabled` 和 `spacePartitioning/automaticSplitRequests`；
后者是已提交的切分次数，不代表迁移已经完成。

本功能只覆盖自动新增 Cell，不自动移动已有边界或退役 Cell。新 Cell 仍会装载场景资源，
边界也会产生额外 Ghost 和跨区通信。若地图多个热点紧密相邻，切分不一定能降低 Tick 压力；
上线前应对照检查 Tick P95/P99、Real/Ghost 数、进程内存、Witness 队列和内部网络流量。

## CellApp 故障缩容

已启用分割的多 Cell Space，在管理器确认单个 CellApp 进程退出后，由存活 Cell 接管失效区。
Space ID 和存活 Cell 的编号不变，也不会重建存活 Real。普通实体按有效备份中的坐标恢复；
如果掉的是布局属主，Space 业务实体会恢复到新属主。只有 Ghost、没有有效备份的实体不会重建。

断链不等于退出。CellAppMgr 的 `cellRecovery/waitingForExit` 表示仍在等待退出确认，
此时布局保持暂停。当前退出确认依赖管理器监视本机进程；异机运行、PID 命名空间隔离或
管理器无法打开进程监视时，不能指望自动缩容。恢复首版不预加载多 Cell 热备，也不自动处理
同一 Space 的连续故障。部署时应让 CellAppMgr、CellApp、BaseApp 使用同一构建。
