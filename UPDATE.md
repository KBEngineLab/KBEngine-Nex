
# 更新日志

## 3.1.0.test

### Space 分区与负载

- 支持固定布局、手动调整分区，并可根据负载自动扩容。（`0de4695`、`b8933d8`、`212e133`、`49e15d1`、`661106c`、`d0a5d5c`）
- 新增配置开关：`cellappmgr/spacePartitioning/enabled` 启用分区，`cellappmgr/spacePartitioning/autoHandoff` 启用自动交接，`cellappmgr/spacePartitioning/dynamic/enabled` 启用负载扩容；默认均关闭，负载扩容需要同时开启前两项。可用 `cellappmgr/spacePartitioning/handoffMargin` 和 `cellappmgr/spacePartitioning/dynamic/loadThreshold` 调整触发参数。（`0de4695`、`ac2e54f`、`d0a5d5c`）
- 支持跨 Cell 实体交接和无 Base 实体迁移，优化边界 Ghost、AOI 同步。（`ac2e54f`、`4bf0331`、`4179b97`、`f865992`、`523583c`）
- 完善分区故障接管、备份恢复和迁移流程。（`c9cee38`、`6db12c9`、`4760906`、`f098fa3`、`022f7b1`、`70d8c50`、`07549e2`、`dfcddaf`、`2ccbc22`、`c0401e8`、`fab4222`、`2c9f5de`、`7429382`）
- 新增 `machine/cellRecoveryKey`，填写后可通过 Machine 检查远端 CellApp 进程；配置 `machine/cellRecoveryTerminate` 控制是否允许 Machine 结束仍在运行的远端进程，默认关闭。（`4760906`、`f098fa3`）

### AOI 过滤

- 支持按实体类型过滤 AOI，可在实体定义中配置，也可通过 `setViewFilter()` / `getViewFilter()` 在运行时调整和查询。（`4c1d473`）

### 导航

- 导航支持 TileCache 动态障碍、Entity 避让和 ZIP 格式资源包，原有 BIN 资源仍可使用。（`891bc07`）
- 没有可选导航 BIN 时，Space Geometry Mapping 仍可正常完成。（`e64d1a2`）

### 网络与配置

- Linux 上 io_uring 不可用时自动回退到 epoll。（`ee2d2f4`）
- 支持通过 `--config=<配置项>=<值>` 覆盖 XML 中的配置，可用于调整端口、监听地址等。（`4f6edb4`）
- 新增 `credentialEncryption/publicKeyPath` 和 `credentialEncryption/privateKeyPath`，用于指定数据库和 SMTP 密码加密使用的 RSA 密钥路径。（`18ba695`）

### 部署与构建

- 新增 Dockerfile 和 Docker Compose 集群示例。（`ac6b8cc`）
- Linux 安装脚本支持主流包管理器，发布包提供 DEB、RPM 和 `.tar.gz`。（`a0bebd6`）
- 完善 GitHub Actions 构建、发布和 Linux 安装包测试，并支持同步 Release notes 到 GitCode。（`1c7fd16`、`2a8bb50`、`d022832`、`d114da7`）

### 插件优化

- vscode、pycharm插件新增Entity浏览器
- vscode、pycharm插件新增实体关系图
- vscode、pycharm插件新增Entity 架构图
- tips优化，更完善的自动补全、提示、跳转
- spaceViewer支持扩缩容操作
- 优化进程管理方式，加快app启动速度
- pycharm下线远程及docker连接入口
- 插件国际化支持，跟随IDE语言
- 新增代码错误分析功能

### Skill

- 新增 [KBEngine Nex Skill](https://github.com/KBEngineLab/KBEngine-Nex-Skill)，支持 Codex、Claude Code、DeepSeek Harness、OpenCode 等 AI 编程工具。
- 提供 13 个专项 Skill，覆盖引擎架构、业务开发、实体定义、插件开发、配置管理、代码审查、问题诊断和性能压测等场景。
- 支持分析现有项目的实体、组件、属性、RPC 和插件，结合项目实际结构辅助开发。
- 集成 KBCMD 静态检查工具，辅助检查脚本及实体定义问题。
- 支持通过 Bots 进行功能测试、回归测试，并结合日志和源码定位问题。

### 项目压测

- 新增项目压测工具（`kbe/tools/performance`），支持直接使用项目的 assets 和 Bots 脚本进行业务压测。
- 内置冒烟测试、集中登录、基准测试、高负载测试、容量测试、长时间稳定性测试 6 种场景，支持自定义压测场景。
- 支持多进程 Bots、分批登录、阶梯加压，自定义在线人数、预热时间、压测时长及采样间隔。
- 支持 TCP、KCP 网络性能对比及 KCP 参数调优。
- 支持采集各进程 CPU、内存、Tick 耗时、Python 脚本耗时、AOI、网络流量、实体迁移及登录耗时等指标。
- 支持自定义性能阈值，自动判定压测结果并分析异常指标。
- 自动生成 Markdown 和 JSON 压测报告，支持历史记录查询、离线分析、性能基线保存及前后版本性能对比。
- 支持通过 `kbe-perf` Skill 辅助设计压测方案、执行压测及分析性能瓶颈。

### 其他

- [feat] python 升级到3.15
- [feat] 新增assets压测模块
- [feat] KBCMD 新增assets静态检查分析功能，给SKILL用 （kbcmd --check-scripts --assets="./game_assets"）
- [perf] 优化底层对Python获取参数的方式，支持python关键字调用（rpc不支持），提高性能
- [perf] API文档全量优化，对齐底层行为
- [fix] 修复按 DBID 创建实体时的跨进程路由问题，并在创建失败时正确回滚在线记录。（`53307e3`、`ba81557`）
- [fix] 修复实体延迟销毁时的参数丢失和实体残留问题，并完善 DBMgr 连接校验。（`31112e6`、`4df64cc`）
- [fix] 修复 Cell 创建和恢复时的 Python 属性序列化异常处理，以及非分区模式下恢复失败后的状态残留问题。（`9c5c1b7`、`b9779d4`）
- [fix] 修复导航随机点数量、空间 ID 和 Interfaces 错误码的参数溢出问题。（`6c08003`、`825af02`、`7550564`）
- [fix] 修复 Cell 创建失败时的资源释放和状态回滚问题，并完善实体销毁参数校验。（`c2ac116`、`4202d48`）
- [fix] 修复实体创建时的序列化异常丢失，以及实体创建、销毁和数据库命令静默失败问题。（`771db39`、`eb28366`）
- [fix] 修复按 DBID 跨 BaseApp 创建实体的回调路由问题，统一创建失败时的回调返回值。（`fdbe449`）
- [fix] 修复 DBMgr 崩溃和 SDK 组件属性解包问题。（`25a429f`、`0745dc3`）
- [fix] 改进控制台退出处理，并修复 Windows 测试依赖问题。（`f1c6a7f`、`a8a9c5f`）
- [fix] Base 实体或组件的同步 `onPreArchive()` 显式返回 `False` 时取消本次写库，未实现或返回 `None` 时继续。销毁时的最终归档也会独立执行检查，否决不会阻止清理在线记录。已有脚本若曾用 `False` 表示正常完成，需要调整返回值。
- [fix] BaseApp 和 CellApp 上的组件call支持像实体一样换端，例如 `self.component1.cell.base.say(1)`。
- [fix] 修复宿主实体与组件的编号宽度不同时，客户端组件属性更新、视距变化补发和 RPC 可能读错数据的问题。
- [fix] DBMgr 将未提交的表同步任务计为成功  #228 (`8e8990e1e`)
- [fix] MySQL 读取 ARRAY 时，插入位置计算错误导致元素错序  #229 (`fa5410e19`)
- [fix] BaseApp 处理远程创建结果时遗漏回调来源  #230 (`0b74464ac`)
- [fix] BaseAppMgr 和 CellAppMgr 清理非空转发队列时死循环  #231 (`cb1693dc5`)
- [fix] Linux 线程池关停时持有线程列表锁，阻塞工作线程退出  #232 (`3fc180cef`)
- [fix] PostgreSQL 在线实体登记发生主键冲突后，同一事务内回查失败  #233 (`aa03f2f52`)
- [fix] BaseApp 断开后，BaseAppMgr 未清理该进程的待分配登录请求  #234 (`07580e515`)
- [fix] Vector4 序列化时重复写入参数元组的下标 1  #235 (`743e1eda0`)
- [fix] Machine 在判断 `fork()` 结果前将 `pid_t` 截断为 `uint16`  #236 (`13ba0653c`)
- [fix] DBMgr 关停时读取任务表未与写入线程同步  #237 (`1c5c58016`)
- [fix] CellApp 多次上报初始化进度导致 `cellappIndex` 选错进程  #238 (`cbaecf3c7`)
- [fix] CellApp 重连成功后发送的第二条注册消息使用了 BaseApp 类型  #239 (`bc9b2bb5c`)
- [fix] BaseApp、CellApp 初始化重试耗尽时，日志格式化异常中断退出流程  #240 (`5b2bab599`)
- [fix] Witness 对所有实体复用首次检查视野回调的结果  #241 (`b4a8af4fe`)
- [fix] `entitiesInView(false)` 未按 `EntityRef` 过滤待进入视野的实体  #242 (`973be970b`)
- [fix] 首次邮箱注册忽略账号写入结果  #243 (`9ed82ffd6`)
- [fix] LoginApp 使用注册开关判断是否受理密码重置  #244 (`4d1046ccd`)
- [fix] 资源池将打开失败的文件对象判为有效  #245 (`63a19b647`)
- [fix] 运行期间清空日志积压后，重新注册 Logger 无法恢复同步  #246 (`37145e23c`)
- [fix] 向量分量转换失败后，`isSameType()` 仍返回真并保留 Python 异常  #247 (`428cccb37`)
- [fix] FIXED_DICT 写入未定义字段时，Python 调用方无法捕获异常  #248 (`50bfcced2`)
- [fix] `MemoryStream::read(pos)` 按当前读游标校验指定位置的读取长度  #249 (`babbe6a6c`)
- [fix] 矩形瓦片地图的射线和寻路结果按瓦片宽度还原 Z 坐标  #250 (`640b93899`)
- [fix] 导航网格随机取点的距离校验使用了错误的坐标轴和半径  #251 (`d3f71ce4c`)
- [fix] C++ SDK 为命名数组生成的 `operator==` 递归调用自身  #252 (`1f5a22c7c`)
- [fix] C++ SDK 将 FIXED_DICT 的 VECTOR4 成员声明为 `KBVector3f`  #253 (`d3c7717e5`)
- [fix] TypeScript SDK 为 BLOB 属性生成了数值型默认值  #254 (`da79eccca`)
- [fix] TypeScript SDK 为字典字段生成了 `DataTypeWriter` 未定义的 `WriteVector4()`  #255 (`2f86ba23e`)
- [fix] `kbcmd` 生成 ZIP 或 TAR 失败时仍返回退出码 0  #256 (`59b911bb5`)
- [fix] `EventProfileHandler` 移除非末项时未更新尾项的下标  #257 (`7dd7db2cf`)
- [fix] 客户端在注册回包前断开，LoginApp 未释放等待对象  #258 (`81500f628`)
- [fix] 实体 ID 补充阈值只修改了局部配置副本  #259 (`c263216d9`)
- [fix] Bots 首次创建套接字失败后停留在 `PLAY` 状态  #260 (`ab84c6a99`)
- [fix] 客户端事件在未排序的列表上二分查找，导致监听器重复注册  #261 (`0ab17fd73`)
- [fix] 服务端和客户端的 Python Watcher 接口将浮点值转换为整数  #262 (`9a5e252d1`)
- [fix] 网络监控项 `recvCount` 绑定到了接收字节数  #263 (`2314cb71e`)
- [fix] 日志订阅连接断开后，Logger 仍保留订阅记录  #264 (`3128d69a7`)
- [fix] `onLogWrote()` 返回的替换文本只用于写文件，历史队列仍保存原文  #265 (`41e772c7a`)
- [fix] Windows 下 `CreateProcess()` 失败时 Machine 未释放命令行缓冲区  #266 (`8630e547a`)
- [fix] tiledmap 随机取点时，方向和距离相互关联，导致取点分布不均匀。  #267 (`372600636`)
- [fix] Python Vector3 不支持标量左乘  #268 (`b49b126d4`)
- [fix] `FixedArray.remove()` 忽略多余参数并执行删除  #269 (`7ff86d1f8`)
- [fix] 数据库接口创建失败时，`DBThread::onEnd()` 跳过线程清理  #270 (`db25457b8`)
- [fix] `teleport` 将两个 ID 的余数传给了错误格式化函数  #271 (`a6b70a5c9`)
- [fix] TypeScript SDK 将 BLOB 类型的 RPC 参数声明为 `KBETypes.Uint8Array`  #272 (`3290b27ff`)
- [fix] TypeScript SDK 将不支持的 Python 类型用于客户端 RPC 和类型注册  #273 (`4aef4ff78`)
- [fix] BaseApp 存档失败后，相同内容不会再次自动写入  #274 (`0db31f3d3`)
- [fix] DBMgr 重试实体写入时，从上一次读到的位置继续取数据  #275 (`04e7670b8`)
- [fix] BaseApp 拒绝第二次存档时，已经改了第一次存档要用的数据库  #276 (`49f52e280`)
- [fix] 自动加载查询的事务失败后，第一个 BaseApp 会一直等回包  #277 (`1d893f36b`)
- [fix] MySQL 和 PostgreSQL 断线后，工作线程可能一直停在重连循环里  #278 (`2902cc727`)
- [fix] 文件打开失败后，析构函数仍调用 `fclose(nullptr)`  #279 (`d8325920a`)
- [fix] MySQL 和 MongoDB 找不到属性时，已有实体仍被判为写入成功  #280 (`3ab42898f`)
- [fix] DBMgr 原始数据库命令执行异常后仍可能提交事务  #281 (`c629b132e`)
- [fix] CellApp 恢复 `moveToEntity` 时丢失跟随目标和偏移量  #282 (`6ad36ccb3`)
- [fix] CellApp 剩余转角恰好等于单步转角时，实体不再转动  #283 (`9d06eed49`)
- [fix] 无 Base 的实体跨 Cell 交接后，恢复出的转向控制器不再更新  #284 (`4d3cec92a`)
- [fix] tiledmap 反向射线包含起点，遗漏终点  #285 (`f1df941cf`)
- [fix] FIXED_DICT 字段引用未知类型时，加载定义的进程异常退出  #286 (`8469d04b8`)
- [fix] FixedArray 的索引转换失败后，`pop` 和 `insert` 仍然修改数组  #287 (`4f95e6015`)
- [fix] Python `MemoryStream.append()` 报错后，写入位置仍发生变化  #288 (`b72eceb40`)
- [fix] 两个客户端同时下载同一文件时，文件位置会互相影响  #289 (`2c3acd385`)
- [fix] 流式下载失败后，下载编号一直留在 Proxy 中  #290 (`58033d853`)
- [fix] TypeScript SDK 把大于 `2147483647` 的 UINT32 读成负数  #291 (`710bbb033`)
- [fix] TypeScript SDK 读取负数 INT64 后再次写出，符号会变正  #292 (`1f194066c`)
- [fix] TypeScript SDK 接受原生 `bigint` 参数，写入的值却是 0  #293 (`0a52cff1d`)
- [fix] 客户端方法包含 ENTITYCALL 参数时，生成的 TypeScript SDK 无法编译  #294 (`60d676523`)
- [fix] GDScript SDK 按 BLOB 读取 ENTITYCALL，导致后续参数错位  #295 (`65005c458`)
- [fix] TypeScript 动态 RPC 拒绝生成的命名 ARRAY 和 FIXED_DICT  #296 (`b0aa60074`)
- [fix] TypeScript `CellCall` 处理参数错误时再次抛错，会留下未发送的包  #297 (`c19e00d37`)
- [fix] 即时派发事件时监听器注销自身，后续监听器漏调或触发断言  #298 (`0ec4c7656`)
- [fix] LoggerWatcher 重复返回已经处理过的日志  #299 (`d1d34631c`)
- [fix] WebConsole TCP 消息头解析异常  #300 (`87d05df8e`)
- [fix] Windows 和 Linux 按 MAC 选择网卡时，可能匹配到另一块网卡  #301 (`8836a942d`)
- [fix] 原始 SQL 查询把文本 `KBE_QUERY_DB_NULL` 当作空值  #302 (`265eebc11`)
- [fix] 资源池超时设为 0 时，正常打开的文件也被下载任务判为无效  #303 (`f62f95a02`)
- [fix] 资源池没有执行配置中的单文件大小限制  #304 (`cb88bd169`)
- [fix] Windows 网卡枚举扩容后，分配和释放方式不匹配  #305 (`73c819fde`)
- [fix] Machine 地址解析失败后，组件仍尝试向该地址发送消息  #306 (`1708930da`)
- [fix] LoggerWatcher 发送日志时重复换行，空字符串会抛异常  #307 (`8857e10ab`)
- [fix] py2excel 写入字典单元格时调用 Python 3 已移除的 `iteritems()`  #308 (`77734f088`)

## 3.0.8

- CXX SDK支持UE5.8

## 3.0.7

- 修复Witness绑定的时序导致view范围被默认xml配置覆盖的bug
- 修复组件发现启动阶段瞬时超时问题，每轮最多进行 5 次探测，每次重新申请临时端口并广播，仅在单轮探测全部失败后进入外层重试

## 3.0.6

- C# SDK 网络层重构，支持开发者自定义网络层Provider（TS、C++未支持，后续会逐步支持，并开放更多的Provider）
- 客户端移动优化moveSpeed Tick 配额，同 Tick 累计、跨 Tick 有限放宽、空闲过久不能无限积攒
- 修复一处 IOCP 把 ERROR_PORT_UNREACHABLE 当成可忽略的 UDP ICMP 错误

## 3.0.5

- [fix] 修复SDK属性同步时序问题

## 3.0.4

- [fix] 修复newassets时的一处bug

## 3.0.3

- [feat] 移除SDK远程下载能力，防止客户端通过特殊手段下载SDK

## 3.0.2

- [fix] 补充压测宿主容量饱和诊断
  - 在同一次操作系统快照内聚合控制器、服务端组件和负载进程的 CPU、工作集与进程数，新增 `process.owned-total.*` 指标，避免错误叠加各进程分位数。
  - 新增 `owned_cpu_p95_max_percent` 容量阈值；自有进程 CPU P95 超限时将报告标记为 `SLOW`，明确区分引擎长尾与单机压测宿主饱和。
  - 补充指标契约测试和中英文压测文档，固定聚合口径、默认阈值与报告诊断行为。

- [fix] 补齐性能压测脚本错误统计
  - 错误日志采集兼容 Logger 的 `S_ERR`、组件标准输出的 `[S_ERROR]` 以及带组件名前缀的严重级别格式，避免脚本异常漏过质量门禁。
  - 错误匹配继续限定在日志行首，避免将业务字段中的 `error=...` 或正文中的错误关键字误计为异常。
  - 增加分块增量读取、格式兼容和误报防护测试，确保跨采样周期不会重复统计。

- [performance] 对齐 Linux io_uring 与 Windows IOCP 完成模型
  - 统一 TCP accept、收发、取消、重投递和完成队列生命周期；空闲连接首包立即提交，发送按批次推进，并通过高低水位背压限制长业务回调期间的用户态积压。
  - TCP 接收在进入 PacketReader/Entity 回调前预挂下一次读请求；完成项按数量和时间预算公平调度，避免网络突发饿死 Timer、Tick 和其他连接。
  - io_uring UDP 使用单等待请求配合有界批量 drain，IOCP 保留多 outstanding buffer；两端统一逻辑 completion 计数、优先级调度、关闭竞态清理和可观测指标。
  - Channel 索引纳入 TCP/UDP 传输类型，修复相同地址端口下 TCP 与 KCP 路由互相遮蔽；同步完善 KCP 调度、内部连接活性判断及完成模型背压诊断。
  - 扩充 completion 公平性、TCP 发送队列、UDP 接收深度、跨 Cell 迁移与路由契约等回归测试，并优化万人压测进程拓扑和跨平台运行配置。

## 3.0.1

**注意：3.x 正式从KBEngine baseline 2.x迁移到1.x，用于解决协议不合规问题**

- [security] 完成服务端跨组件入口与会话路由安全收口
  - 加固 BaseApp、CellApp、BaseAppMgr、CellAppMgr、DBMgr、Interfaces 等组件之间的实体、回调、注册和销毁入口校验。
  - 增加固定头、长度、实体类型、索引/标志和目标会话校验，阻止截断数据、非法实体类型、失效端点及过期回调继续进入业务处理。
  - 修复回调超时未主动回收、管理器互注册连接竞态、加密握手竞态等生命周期问题。
  - 加固客户端 SDK 的 Blowfish 帧长度与解密输入校验，避免异常数据导致帧状态错乱或越界处理。
  - 覆盖客户端请求、组件注册、数据库操作、跨 Cell 迁移、计费和 Interfaces 生命周期等高风险入口，统一拒绝异常来源和失效会话。

- [performance] 优化 KCP、UDP、IOCP 调度与高并发网络背压
  - 重构 KCP ACK、数据发送、单通道 Flush 和更新队列的调度预算，提升多连接下的公平性，降低无效扫描、接收空窗和调度长尾。
  - 限制外部 KCP 字节积压和单客户端缓冲增长，合并可合并的发送段，抑制背压反馈放大，改善万级 Bots 下的连接稳定性。
  - 增加 IOCP completion 批量处理和自适应预算，避免单轮处理过量放大 Tick 长尾；同时保留 TCP 小包合并与发送队列优化。
  - 增加 KCP 重传、ACK、窗口阻塞、UDP 背压、IOCP completion 和调度延迟等指标，为网络参数调优和正式压测提供依据。

- [performance] 优化 AOI、Witness、Cell Tick 和 Space 分配
  - 对 AOI dirty 广播、观察关系、位姿同步和坐标递归扫描进行去重，减少同一关系重复入队及高密度 AOI 的更新放大。
  - 将 Witness 待处理数据按压力分层调度，优先处理有积压的 Witness，排除空视野对象，降低脏队列和位置同步长尾。
  - 优化 CoordinateSystem、Updatable、RangeTrigger 等移动热路径的数据结构和重复距离/平方根计算，减少递归扫描和非连续内存访问。
  - CellAppMgr 创建 Space 时综合已确认 Space、待确认 Space、Witness 压力和实时负载进行分配，降低新 Space 集中到单个 CellApp 的风险。
  - 增加 Cell Tick、Cell 迁移、AOI、触发器、Python 回调和消息分段的分段耗时指标，用于定位 P95/P99/P99.9 长尾。

- [performance] 建立可复现的多组件、多 Bots 标准压测体系
  - 压测工程支持通过参数传入 assets、服务端组件数量、Bots 数量、启动批次和运行时长，并以服务端 Watcher/业务就绪状态作为启动门槛。
  - 支持多个 Bots 进程聚合运行，支持 TCP/KCP 协议切换，补充 BaseApp、CellApp、Python 到底层调用和整体服务器的 P50/P95/P99/P99.9 指标。
  - 增加进程 CPU、私有内存、峰值内存、网络收发、Tick、KCP、IOCP、Watcher 和消息处理等标准采样字段，支持短时对照压测和正式报告输出。
  - 增加严格失败诊断、启动清理、日志生命周期隔离、Watcher 控制面复用及低扰动采样机制，降低压测工具本身对结果的影响。

- [fix] 改善 Bots 移动、登录和压测运行稳定性
  - 修复 KCP 背压、客户端 Tick 排队和过期移动输入导致的 Bots 长时间停顿，提升高并发场景下的移动推进公平性。
  - 修复 Bots 移动回调生命周期和 AOI 语义消息清理问题，减少异常断线、重复回调和连接清理不完整。
  - Bots 支持开发模式日志转发；非开发模式默认写入自身日志文件，避免大量日志经 Logger 放大压测开销。
  - 压测服务端就绪判定、日志级别覆盖、Watcher 重连和部分启动进程清理流程得到统一，降低“未启动完成就开始压测”的误判。

- [fix] 改动服务器def不应该导致客户端def md5改变

- [fix] controlledBy 有值时，玩家断线重连后，不会同步给客户端

- [feat] 扩展工具、协议和跨平台构建能力
  - 接入 Space Viewer V2 与地图边界信息，补充全新的 GUIConsole 协议入口。
  - Windows 构建入口统一切换到 CMake Preset/Ninja，和 Linux/WSL2、macOS 共用同一套现代 CMake 构建结构，减少旧 VS 工程与脚本分叉。
  - vcpkg baseline 统一迁移到 `kbengine1x` 工程使用的固定版本，主工程依赖清单和构建工具链改为可复现配置。
  - 将嵌入式 Python runtime 迁入独立的 vcpkg manifest 和 triplet，统一 Python 头文件、库文件及扩展依赖的恢复路径。
  - 迁移 utf8-cpp 到 vcpkg，适配 OpenSSL 3，修复 Windows/Linux/macOS 编译差异，并清理不再需要的 SDK 测试入口。
  - 公共 C++ 测试聚合目标补齐 Blowfish 兼容性测试，统一 `kbe_runtime`、`kbe_tests` 和 CTest 回归入口。

- [feat] DetailLevel完整实现

- [security] 收口数据库与组件生命周期数据流
  - DBMgr 增加实体操作固定头、索引、标志和实体类型校验，拒绝截断、错位和非法类型数据进入数据库任务队列。
  - 收口 DBTask 异步回调目标会话、回调超时回收、实体销毁和 Interfaces 生命周期，避免过期任务回调到已失效对象。
  - 组件注册和端点发现增加无效端点、重复连接和连接状态校验，降低异常注册导致 BaseApp/CellApp 断言或错误退出的风险。
  - 对跨 Cell 迁移、Ghost 更新、客户端入口和计费相关消息增加来源、目标和状态约束，避免迁移过程中的重入和越权调用。

- [security] 加固客户端 SDK 与加密协议边界
  - 统一 C++、C#、GDScript SDK 对 Blowfish 帧长度、解密输入、消息边界和异常状态的处理规则。
  - 修复加密握手与 BaseApp 连接建立期间的竞态，避免过滤器安装前后收到异常帧时造成状态错乱。
  - 保留账户、邮箱、登录名和重连名等调试追踪信息，同时对网络输入和服务端实体状态进行底层校验。

- [performance] 完善 Watcher 与全链路低扰动性能观测
  - 增加 BaseApp、CellApp、Bots 和整体服务器的 CPU、私有内存、峰值内存、网络收发、Tick、消息处理和队列指标。
  - 增加 Python 到底层调用延迟、BaseApp/CellApp 真实业务调用分位数，以及 P50、P95、P99、P99.9 统计口径。
  - Watcher 控制面采用复用连接、分目标低频采样和错峰调度，减少采样请求自身造成的 IOCP、网络和 Tick 抖动。
  - 性能探针默认关闭，只有显式开启时才采集详细诊断数据，避免生产环境产生额外 CPU、内存和日志开销。

- [performance] 优化 Cell 迁移、消息分段和 Tick 长尾
  - 拆分 Python、Cell 迁移构造、迁移回调、AOI 和消息分段耗时，能够区分业务脚本耗时与底层调度耗时。
  - 治理过期移动输入、慢 Tick 日志放大和迁移失败状态，避免异常请求长期占用调度队列。
  - 增加 Cell Tick 分段延迟、慢轮询和待处理队列诊断，为 P99/P99.9 长尾定位提供调用链证据。

- [performance] 优化 BaseApp 客户端分配与跨进程公平性
  - 按客户端压力和迁移状态均衡 BaseApp 客户端，降低新连接集中到单个 BaseApp 导致的单核长尾。
  - 增加 BaseAppMgr、CellAppMgr 的待创建、已确认和实时负载统计，创建请求发出后立即计入预留压力。
  - 限制 Witness 待处理负载和 Space 集中分配，兼顾 Space 数量、Witness 压力和实时 CPU 负载。

- [feat] 完善服务发现、端口和运行目录约定
  - 优化 Machine 端点发现超时和发现过程指标，减少服务启动阶段的无效等待。
  - 统一服务端 TCP/UDP 外部端口配置，避免 TCP 与 KCP 配置分散造成启动脚本和客户端连接不一致。

- [tool] 完善压测工程的可操作性与失败诊断
  - 支持 assets 路径、BaseApp/CellApp 数量、Bots 总数、批次、协议和运行时长参数化。
  - 通过底层就绪事件和 Watcher 聚合判断服务端启动完成，避免组件尚未全部注册时提前启动 Bots。
  - 支持本机多 Bots 进程聚合，具备连接建立、登录、角色选择/创建、移动、重连和异常清理等完整业务流程。
  - 增加压测失败原因、进程残留、服务端日志、连接流失、握手超时和未知消息 ID 的统一诊断输出。

- [tool] 优化 Bots 日志与业务运行模式
  - 增加 `dev` 启动模式：开发模式可将日志转发给 Logger 供 IDE 插件显示，非开发模式默认写入 Bots 自身日志文件。
  - 将压测日志按启动、连接、稳态、采样和清理阶段隔离，避免日志放大影响网络和 CPU 指标。
  - 支持 TCP/KCP 协议切换压测，为同一业务流程提供协议对照基线。

- [test] 建立跨平台构建与回归测试闭环
  - Windows、Linux/WSL2、macOS 统一使用 CMake Preset、vcpkg manifest 和 CTest 入口，减少平台专用工程差异。
  - 主工程和 Python runtime 使用独立 triplet 与固定 baseline，依赖恢复路径可审计、可复现。
  - 完善网络、KCP、IOCP、AOI、Witness、CellAppMgr 分配、Blowfish 和安全契约测试，并纳入 `kbe_tests` 聚合目标。


## 2.8.2
- [feat] 官网重构，更简洁，更直观

- [feat] SDK 异常处理，避免被上层错误导致stream错乱 [Issue #189](https://github.com/KBEngineLab/KBEngine-Nex/issues/189)

- [feat] KBEX增加插件管理功能
  - 插件管理面板：支持 GitHub / Gitee 双仓库源切换
  - 插件商城浏览：左侧插件列表（名称、作者、tags，状态靠右），右侧详情（描述、版本选择、README）
  - 插件安装：下载 zip 并解压到 assets/plugins/{id}/，自动注册到 plugins.xml
  - 插件卸载：删除插件目录并从 plugins.xml 移除
  - 插件启用/禁用：通过 plugins.xml 控制加载
  - 安装时支持版本选择

- [feat] 背包插件 [KBEngineNex-Plugin-Bag](https://github.com/KBEngineLab/KBEngineNex-Plugin-Bag)
  - 将背包从"独立实体"改为"组件 + 独立数据表"模式，挂载在 Avatar 上的 BagComponent 组件。
  - 背包数据落在独立数据库表 `kbe_plugin_bag_items`，不走 KBE 自动持久化，容量/堆叠/绑定/过期/锁定等业务点均保留结构。
  - 写操作串行队列：同一玩家的 addItem / removeItem / splitItem / swapItem / moveItem / mergeItem / sortItems / clear / transferItems 按 ownerDBID 维度串行执行，避免 SQL 异步回调乱序导致数据错乱。
  - BagManager ：周期性扫描卡住的队列，防止某条回调丢失后队列永久阻塞。
  - 客户端只读：客户端可调用 requestBagList / requestBagPage 查询背包，以及 splitItem / swapItem / moveItem / mergeItem / sortItems 等整理操作（服务端校验归属与规则），addItem / removeItem / clear 等高危写入口不暴露给客户端。
  - 离线/后台操作：提供 `getBagForEntityID(databaseID)` API，支持离线发奖、商城补单、GM 工具等不持有 Avatar 实例的场景。
  - 操作日志：三级可配日志（L1=增删清交易, L2=+拆分合并, L3=全量），支持数据库和文件双输出，文件日志支持日期+大小滚动分割。

- [feat] 数据库压测插件 [KBEngineNex-Plugin-DbStress](https://github.com/KBEngineLab/KBEngineNex-Plugin-DbStress)
  - 基于 executeRawDatabaseCommand 实现，覆盖增删改查全场景，支持 MySQL / PostgreSQL / MongoDB 三种数据库。
  - 五阶段流程：SETUP（建表预填）→ WARMUP（预热不计指标）→ STRESS（正式施压）→ REPORT（输出报告到 `scripts/logs/dbstress_*.log`）→ CLEANUP（清理压测表）。
  - 可配参数：duration（压测时长）、concurrency（并发数=threadID 数）、preloadRows（预填行数）、opWeights（INSERT/POINT_SELECT/RANGE_SELECT/UPDATE/DELETE 权重，默认 80:20 OLTP 读写比）。
  - concurrency 与 numConnections 关系：concurrency 超过 dbmgr 线程池大小时请求在内部排队，报告中提供 TPS / P50 / P95 / P99 延迟分布和按操作类型分组的统计。
  - 支持通过 dbInterface 参数指定 kbengine.xml 中配置的数据库接口名称，同一时间只允许一个压测实例运行。

- [feat] KBEX 客户端实体创建快捷入口 [Issue #181](https://github.com/KBEngineLab/KBEngine-Nex/issues/181)
  - KBEX 新增一键创建 Client Entity 的快捷入口：选择客户端实体路径后，根据 hasClient 标记和挂载的组件自动生成客户端实体模板。

- [feat] KBEX 快速热更入口：工具栏刷新按钮 + 自动热更（可配置检测目录与间隔） [Issue #183](https://github.com/KBEngineLab/KBEngine-Nex/issues/183)
  - 工具栏新增刷新按钮，一键触发热更。
  - 支持配置自动检测目录和检测间隔，文件变更时自动执行热更，无需手动操作。

- [feat] 为 cellapp teleport 接入 onTeleport 回调，支持脚本层拒绝传送 [Issue #178](https://github.com/KBEngineLab/KBEngine-Nex/issues/178)
  - cellapp Entity::onTeleport() 从预留的死方法改为实际生效，在 Entity::teleport() 所有前置检查通过后、分支执行前调用，只触发一次。
  - onTeleport() 返回 bool，脚本层返回 True/None 允许传送（默认兼容旧工程），返回 False 则拒绝并触发 onTeleportFailure。entity 和所有 cell 组件都会被询问，任一返回 False 即中断传送。

- [feat] createCellEntity 支持 CELL_VIA_BASE 类型（baseCall.cell） [Issue #182](https://github.com/KBEngineLab/KBEngine-Nex/issues/182)
  - 允许 createCellEntity 接收 baseEntityCall.cell 作为参数，不再强制要求直接 CellEntityCall。
  - 使用方式：`avatar.createCellEntity(spaceBaseCall.cell)`

- [feat] PostgreSQL 支持 [Issue #21](https://github.com/KBEngineLab/KBEngine-Nex/issues/21)
  - 新增完整 `db_postgresql` 后端库，实现 DBInterface、EntityTable、KBETable 全部接口，语义贴近 MySQL 实现。
  - 黑名单支持：PostgreSQL 专属危险命令黑名单（drop, truncate, alter, rename, grant, revoke, copy, vacuum 等）。

- [feat] executeRawDatabaseCommand 命令黑名单 [Issue #179](https://github.com/KBEngineLab/KBEngine-Nex/issues/179)
  - 配置驱动：`kbengine_defaults.xml` 新增 `<rawDatabaseCommandBlacklist>` 配置段，支持全局 `<enable>` 开关和按数据库类型（mysql / mongodb / postgresql）分别配置危险命令列表。
  - 匹配规则：多个词用英文逗号分隔，检查时不区分大小写，各数据库只读取自己类型的配置。
  - 拦截点：在 DBInterface 层统一拦截，命中黑名单时打 WARNING 日志并拒绝执行。
  - MySQL 默认拦截：delete, drop, truncate, alter, rename, replace, grant, revoke, flush, lock, unlock, shutdown 等。
  - MongoDB 默认拦截：drop, dropDatabase, deleteMany, remove, findAndModify, renameCollection, eval, mapReduce 等。
  - PostgreSQL 默认拦截：delete, drop, truncate, alter, rename, grant, revoke, copy, vacuum, reindex 等。

- [feat] 新增添加额外配置参数 [@Smile010110](https://github.com/Smile010110) [Pull request #176](https://github.com/KBEngineLab/KBEngine-Nex/pull/176)
  - 在 `kbengine.xml` 根节点下新增 `<customCfg>` 段，支持业务自定义键值配置（int / bool / float / string / dict / list 类型）。
  - Python 层通过 `KBEngine.getCustomCfg("key"[, default])` 读取；配置存在时只按 XML 的 `type` 转换，不通过 `default` 推断类型。
  - 配置不存在且未提供 `default` 时返回 `None`；同名参数按默认配置、业务配置的加载顺序覆盖。
  - 示例：
    ```xml
    <customCfg>
      <param name="battle.maxPlayers" type="int" desc="max players per battle">1000</param>
      <param name="battle.enableRank" type="bool" desc="enable battle rank">true</param>
      <param name="battle.speedScale" type="float" desc="battle speed scale">1.0</param>
      <param name="battle.welcome" type="string" desc="welcome text">hello</param>
      <param name="battle.dropRates" type="dict" desc="drop rate config">{"gold": 1.2, "item": 0.05}</param>
      <param name="battle.spawnPoints" type="list" desc="spawn point ids">[1, 2, 3]</param>
    </customCfg>
    ```

- [feat] GitHub Actions 自动化构建发布 [Issue #109](https://github.com/KBEngineLab/KBEngine-Nex/issues/109)

- [feat] 重构 Python async 调度 [Issue #166](https://github.com/KBEngineLab/KBEngine-Nex/issues/166)
  - 移除 py 层独立线程：旧方案使用单独 Python 线程跑 asyncio loop，在新方案中完全移除，消除线程间 GIL 争抢。
  - C++ 底层 dispatcher timer 驱动：EntityApp / PythonApp 类在主线程安装 `AsyncioHelper::installTimer()`，创建 `AsyncioTimerHandler` 周期性推进 asyncio 事件循环。
  - 不受 gameUpdateHertz 量化：asyncio timer 基于 `asyncioRepeatOffset` 配置独立调度（秒级精度转微秒级 dispatcher timer），不再与 game tick 频率耦合。
  - 协程任务管理：`submitCoroutine()` 将 awaitable 包装为 asyncio Task，每次 timer 触发最多连续推进 64 轮，避免 ready 队列过长时占满主循环。

- [feat] 提供当前 cellapp 下所有 space 的 py 层接口：KBEngine.spaces() [Issue #170](https://github.com/KBEngineLab/KBEngine-Nex/issues/170)
  - 返回当前 cellapp 上所有 Space 的 dict：`{spaceID: spaceEntity}`。

- [feat] 增加方法获取指定 space 的所有实体：KBEngine.entitiesForSpace(spaceid) [Issue #76](https://github.com/KBEngineLab/KBEngine-Nex/issues/76)
  - 传入 `spaceID`，返回该 Space 内所有实体的 dict。

- [feat] 按需启动服务配置，方便分布式/k8s 启动配置管理 [Issue #171](https://github.com/KBEngineLab/KBEngine-Nex/issues/171)
  - 支持多套配置文件：`kbengine.xml` / `kbengine_dev.xml` / `kbengine_prod.xml`。
  - 启动时通过 `--prop=prod/dev` 选择配置，或 `--location=/path/to/kbengine.xml` 直接指定配置文件路径。
  - 方便在 k8s 等容器编排环境中按环境注入不同配置。

- [feat] io_uring 与 kqueue completion adapter，底层完全 completion 化 [Issue #173](https://github.com/KBEngineLab/KBEngine-Nex/issues/173)
  - io_uring（Linux）：新增 `PollerIoUring` 实现，通过 `syscall(__NR_io_uring_setup)` 和 `io_uring_enter` 系统调用驱动异步 IO。
  - kqueue（macOS / DragonFly BSD）：新增 `PollerKqueue` 实现，基于 `kqueue()` + EVFILT_READ/EVFILT_WRITE 事件。
  - 统一 completion 模型：与已有 IOCP（Windows）一起，三大平台全部从 readiness 模型切换为 completion 模型。

- [feat] 【KBEX】app 启动失败后自动读取原始日志并输出 [Issue #158](https://github.com/KBEngineLab/KBEngine-Nex/issues/158)
  - 当 app 启动失败导致 logger 无法转发日志时，KBEX 自动回退到直接读取 app 的原始日志文件并输出到控制台，方便快速定位启动失败原因。

- [feat] registerReadFileDescriptor 等接口废弃，新增 registerAcceptFileDescriptor 等 completion API [Issue #172](https://github.com/KBEngineLab/KBEngine-Nex/issues/172)
  - 废弃接口：`registerReadFileDescriptor / deregisterReadFileDescriptor` 调用时直接抛出 `RuntimeError`，提示迁移到新 API。
  - 新增 listener accept API：`registerAcceptFileDescriptor(fd, onAccept)` — 注册 listener fd 的 accept completion。
  - 新增 data read API：`registerReadDataFileDescriptor(fd, onRead)` — 注册已连接 TCP fd 的读完成回调。
  - 新增 write API：`writeFileDescriptor(fd, data, onWriteComplete)` — 写操作完成后回调。
  - 安全校验：注册时检查当前 poller 是否支持 completion 模型，不支持则拒绝并报错；同一 fd 的读侧禁止重复注册（防止 listener 被当成 TCP data fd 消费）。

- [feat] 增强 topSpeed 超速检测并通知脚本层 [Issue #168](https://github.com/KBEngineLab/KBEngine-Nex/issues/168)
  - 单包检测（原有）：逐包比较移动距离与 topSpeed 阈值
  - 同帧累积（新增）：同一 game tick 内多次位置更新的移动量累加后检测，防止客户端将超速拆成多个小包绕过单包检查
  - 滑动窗口（新增）：统计 gameUpdateHertz 帧窗口内的总移动距离，若超出 topSpeed × 窗口帧数则触发回调，防御跨帧渐进式加速
  - 新增 Python 回调 onMoveOverTopSpeed(clientX, clientY, clientZ, xzDist, yDist)：
    - 单包/同帧超速时，在重置客户端位置之前回调
    - 滑动窗口超速时，在窗口满时回调

- [fix] 修复 urlopen 传入 None 时可能崩溃的问题 [Issue #167](https://github.com/KBEngineLab/KBEngine-Nex/issues/167)

- [fix] log4cxx 初始化前自动创建日志目录
  - 新增 `ensureLog4cxxAppenderDirectories()` 函数，在 log4cxx 初始化前遍历 `log4j.appender.*.File` 配置项，自动创建目标目录。
  - 解决 Linux 下首次启动时日志目录尚不存在导致 log4cxx 初始化失败的问题。

- [perf] openssl 彻底 vcpkg 引入
  - 统一通过 vcpkg 管理 OpenSSL 依赖，不再依赖系统自带的 OpenSSL 或 VS 内置 OpenSSL。

- [perf] Debug 下编译 Release Python [Issue #175](https://github.com/KBEngineLab/KBEngine-Nex/issues/175)
  - 解决 KBE 以 Debug 模式编译时链接 Python Debug ABI 导致第三方包无法使用的问题。

- [perf] db_mongodb 功能优化 [Issue #177](https://github.com/KBEngineLab/KBEngine-Nex/issues/177)
  - Entity 表
    - 补了 `EntityTableMongodb::removeEntity()`：按 `id` 删除实体文档。
    - 补了 `entityShouldAutoLoad()`：更新 `sm_autoLoad`。
    - 补了 `queryAutoLoadEntities()`：查询自动加载实体 DBID。
    - 修了 `writeTable()`：插入时 `sm_autoLoad` 默认写 `0`，再统一走 `entityShouldAutoLoad()`；`insert/update` 失败时返回 `0`，避免调用方误判成功。
  - KBE 表
    - `KBEEntityLogTableMongodb`：补 entity log 写入、查询、按 entityType 删除、按 baseapp 删除。修了 `eraseEntityLog()` 成功返回值反了的问题。同步时不再粗暴清空全部日志，改为参考 MySQL 的过期/无效 serverGroup 清理逻辑。
    - `KBEServerLogTableMongodb`：补 serverlog collection 创建、唯一索引。补 server 心跳 upsert。补查询当前 server、所有 server、超时 server、清理 server。补 `isShareDB()` 和所有 server 的共享 DB 状态检查。
    - `KBEAccountTableMongodb`：补账号表索引（accountName、email、entityDBID）。查询账号支持 accountName 或 email。补完整账号信息查询。修 `setFlagsDeadline()` 没有 `$set` 的问题。修 `updatePassword()` 错用 entityDBID 匹配账号名的问题。补 `updateCount()`（更新 lasttime 并递增 numlogin）。bindata 改为 BSON binary 存储和读取。
    - `KBEEmailVerificationTableMongodb`：补验证码 collection 创建、`code` 唯一索引。补过期验证码清理。补 `queryAccount()`、`logAccount()`、`delAccount()`。补邮箱激活账号、绑定邮箱、重置密码流程。
  - 辅助修正：增加 BSON 读取 helper（int32/int64/bool/utf8/binary、find_one()、账号名/邮箱 $or 查询等），避免重复写不稳定的 iterator 逻辑。修了几处 BSON iterator 复用可能导致字段漏读的问题。保持 MongoDB 实现尽量贴近 MySQL 语义。


## 2.8.1
- [fix] 修复使用navigateToDetour时，结束移动后navigateToDetour不被同步导致entity乱跳跃的的bug
- [fix] 修复C++ SDK ObjectPool的一处BUG
- [fix] 修复C++ SDK tcp下时序错乱的BUG
- [fix] 修复 MySQL 写入和删除实体时，收集子表 DBID 使用父表名查找的问题，避免多子表场景下子表记录同步异常。
- [fix] 修复 KBEngine.MemoryStream 销毁时没有减少 PyGC tracing 计数导致泄露的BUG。 [Issue #131](https://github.com/KBEngineLab/KBEngine-Nex/issues/131)
- [feat] raycast完善，优化导航射线检测，支持斜、垂直射线（未来考虑拆分成可走区域探测和空间射线两个方法） [Issue #79](https://github.com/KBEngineLab/KBEngine-Nex/issues/79)
- [feat] 新增 completionBudget 配置，限制每 tick 处理的完成事件数量和耗时，避免网络完成事件过多占满主循环。（目前仅win iocp）
- [feat] rider支持，目前仅支持windows [Issue #135](https://github.com/KBEngineLab/KBEngine-Nex/issues/135)
- [feat] cmake 编译器切换到ninja ，加速编译 [Issue #142](https://github.com/KBEngineLab/KBEngine-Nex/issues/142)
- [feat] Apple Silicon支持 [Issue #37](https://github.com/KBEngineLab/KBEngine-Nex/issues/37)
- [feat] macos io多路复用 kqueue [Issue #139](https://github.com/KBEngineLab/KBEngine-Nex/issues/139)
- [feat] kbex macos支持 [Issue #141](https://github.com/KBEngineLab/KBEngine-Nex/issues/141)
- [feat] windows select替换为IOCP [Issue #136](https://github.com/KBEngineLab/KBEngine-Nex/issues/136)
- [feat] win server 异常退出时生成dump信息 [Issue #155](https://github.com/KBEngineLab/KBEngine-Nex/issues/155)
- [feat] kbex 进程管理优化 https://www.kbelab.com/kbenginex/home.html [Issue #122](https://github.com/KBEngineLab/KBEngine-Nex/issues/122)
- [feat] kbex 可视化功能添加 https://www.kbelab.com/kbenginex/home.html [Issue #123](https://github.com/KBEngineLab/KBEngine-Nex/issues/123)
- [feat] 兔子世界案例迁移到Nex https://github.com/KBEngineLab/demo_kbengine_unity_rabbit
- [perf] 升级TS SDK Event 区分out/in事件注册与触发 [Issue #126](https://github.com/KBEngineLab/KBEngine-Nex/issues/126)
- [perf] 升级c++ SDK Event 区分out/in事件注册与触发 [Issue #126](https://github.com/KBEngineLab/KBEngine-Nex/issues/126)
- [perf] 给 c++层的 Python Map 增加 clear， pop 成员函数 [Issue #129](https://github.com/KBEngineLab/KBEngine-Nex/issues/129)
- [perf] c++升级到兼容17/20 [Issue #132](https://github.com/KBEngineLab/KBEngine-Nex/issues/132)
- [perf] 优化掉所有的Warning [Issue #133](https://github.com/KBEngineLab/KBEngine-Nex/issues/133)
- [perf] c++ sdk 移除libhv依赖
- [perf] python async调度迁移到c++底层 [Issue #137](https://github.com/KBEngineLab/KBEngine-Nex/issues/137)
- [perf] 优化kcp 客户端断开连接后的重试ERROR日志，变更为WARNING并更友好的提示
- [perf] 优化kcp断连后的ERROR，ikcp_send外部客户端发送窗口满不再每次 ERROR_MSG（内部通道保留）
- [perf] KBEngine.urlopen 超时配置 ，支持timeout、connectTimeout、lowSpeedTime/lowSpeedLimit [Issue #128](https://github.com/KBEngineLab/KBEngine-Nex/issues/128)
- [perf] Docker镜像下线，由于KBE已经全平台支持，所以不再提供Docker镜像，请小伙伴们自行使用dockerfile [Issue #164](https://github.com/KBEngineLab/KBEngine-Nex/issues/164)

## 2.7.4
- [feat] NavMesh Generator 添加了一个坐标配置管理器
    1.支持选点添加或更新到配置
    2.支持导入导出json、python
    3.支持下载集合或单个地图配置
    4.支持浏览器本地存储（30s自动存储
- [fix] 修复navigation补帧触发导致脱离生命周期出现的bug
- [fix] c# sdk event中补全一些参数和注释 [Issue #125](https://github.com/KBEngineLab/KBEngine-Nex/issues/125)
- [perf] KBEDebug.py升级，打印文件、行号，支持跳转 [Issue #124](https://github.com/KBEngineLab/KBEngine-Nex/issues/124)

## 2.7.3

- [fix] entity添加isOnNavigate，使用navigateToDetour时，设置isOnGround为true的同时也能下发y轴
- [fix] 修复navigate不绕过障碍物的bug
- [fix] 修复navigate持续触发时卡顿的bug
- [fix] 修复bots不触发心跳导致被卸载的bug
- [fix] 【KBEX】 启动多个pycharm时，进程管理有问题  [Issue #111](https://github.com/KBEngineLab/KBEngine-Nex/issues/111)
- [feat] bots接入logger进程，用于单元测试 [#119](https://github.com/KBEngineLab/KBEngine-Nex/issues/119)
- [perf] vcpkg 依赖固定版本及安装脚本优化 [#115](https://github.com/KBEngineLab/KBEngine-Nex/issues/115)
- [perf] 【KBEX】优化调用链不清晰时的补全逻辑
- [feat] 【KBEX】添加Bots快捷启动入口

## 2.7.2

- [fix] 修复EntityComponent里的方法回调，需要owner实现该方法后，EntityComponent的回调才会被调用的BUG [Issue #107](https://github.com/KBEngineLab/KBEngine-Nex/issues/107)
- [fix] mysql9中md5内置方法被移除 [Issue #108](https://github.com/KBEngineLab/KBEngine-Nex/issues/108)
- [update] mongodbc 升级到2.2.2 [Issue #113](https://github.com/KBEngineLab/KBEngine-Nex/issues/113)

## 2.7.1

- [update] kbex 调试下，entity.xxx 不支持输出的问题 [Issue #102](https://github.com/KBEngineLab/KBEngine-Nex/issues/102)
- [fix] 同时启动多个不同类型数据库，watcher冲突的bug [Issue #103](https://github.com/KBEngineLab/KBEngine-Nex/issues/103)
- [update] mongodb authSource应该验证对应的数据库，而不是admin [Issue #105](https://github.com/KBEngineLab/KBEngine-Nex/issues/105)
- [update] kbex 增加entity快捷操作功能 [Issue #86](https://github.com/KBEngineLab/KBEngine-Nex/issues/86)

## 2.7.0

由于本次更新中，navmesh属于底层破坏性更新，所以直接调整为一个大版本更新

- [feat] 新增navigateToDetour方法，用于使用Detour导航，原navigate方法不变（points导航） [Issue #96](https://github.com/KBEngineLab/KBEngine-Nex/issues/96)
  - Detour导航可以在服务端贴合navmesh高度，在多层建筑中非常有用
- [feat] recastnavigation升级，并改为由vcpkg导入 [Issue #74](https://github.com/KBEngineLab/KBEngine-Nex/issues/74)
  - 重要：navmesh升级后，为了保持多客户端兼容和未来插件升级兼容，由之前的左手坐标系转换为官方支持的-z右手坐标系（Recast Navigation / Three.js），KBE层是+Z的右手坐标
  - 客户端侧所有的坐标同步都要做对应手系的翻转
- [feat] navmesh 周边工具，一个web端的navmesh生成工具（https://navmesh.kbelab.com/） [Issue #58](https://github.com/KBEngineLab/KBEngine-Nex/issues/58)
- [feat] mongodb接入 [Issue #59](https://github.com/KBEngineLab/KBEngine-Nex/issues/59)
- [feat] 原生c++ sdk [Issue #60](https://github.com/KBEngineLab/KBEngine-Nex/issues/60)
- [feat] 原生cxx ue5 demo+原生cxx demo [Issue #67](https://github.com/KBEngineLab/KBEngine-Nex/issues/67)
- [feat] 文档完善 docker使用教程，云服务器部署教程，kbex docker教程 [Issue #64](https://github.com/KBEngineLab/KBEngine-Nex/issues/64)
- [feat] WebConsole 全新重构 [Issue #44](https://github.com/KBEngineLab/KBEngine-Nex/issues/44)
- [feat] csharp sdk ，websocket 端口和域名映射支持 [Issue #50](https://github.com/KBEngineLab/KBEngine-Nex/issues/50)
- [feat] ts sdk ，websocket 端口和域名映射支持 [Issue #51](https://github.com/KBEngineLab/KBEngine-Nex/issues/51)
- [feat] webconsole 新增用户时配置权限 [Issue #62](https://github.com/KBEngineLab/KBEngine-Nex/issues/62)
- [feat] kbex 添加日志直连功能，用于外部启动引擎时连接日志 [Issue #61](https://github.com/KBEngineLab/KBEngine-Nex/issues/61)
- [feat] kbex 插件更优的docker支持 [Issue #55](https://github.com/KBEngineLab/KBEngine-Nex/issues/55)
- [feat] dockerfile 以及基础镜像 [Issue #56](https://github.com/KBEngineLab/KBEngine-Nex/issues/56)
- [fix] webconsole 创建用户时，设置用户扩展数据报错 [Issue #53](https://github.com/KBEngineLab/KBEngine-Nex/issues/53)
- [fix] webconsole py控制台无法多行输入的bug [Issue #52](https://github.com/KBEngineLab/KBEngine-Nex/issues/52)
- [fix] kbex 调试模式异常输出的bug [Issue #63](https://github.com/KBEngineLab/KBEngine-Nex/issues/63)
- [fix] 修复ts sdk里event Fire没有立即触发导致的延迟
- [delete] 删除底层redis持久化实现 [Issue #71](https://github.com/KBEngineLab/KBEngine-Nex/issues/71)
- [update] 基础demo 全面升级，适配服务端navmesh （unity、cocos、godot、ue5）
- [update] assets移除一些历史spaces配置，所有基础demo统一在一个space配置（kbengine_all_demo）下实现，加速服务端启动

## v2.6.3

- [feat] 系统回调支持asyncio [Issue #1](https://github.com/KBEngineLab/KBEngine-Nex/issues/1)
- [feat] 新增 ts sdk  [Issue #6](https://github.com/KBEngineLab/KBEngine-Nex/issues/6)
- [feat] 添加原生C# SDK，支持unity和GODOT [Issue #15](https://github.com/KBEngineLab/KBEngine-Nex/issues/15) [Issue #6](https://github.com/KBEngineLab/KBEngine-Nex/issues/6)
- [feat] 原生C# SDK支持unity websocket [Issue #29](https://github.com/KBEngineLab/KBEngine-Nex/issues/29)
- [feat] vcpkg 支持，为未来支持arm处理器编译做准备 [Issue #34](https://github.com/KBEngineLab/KBEngine-Nex/issues/34)
- [feat] makefile迁移到cmake [Issue #13](https://github.com/KBEngineLab/KBEngine-Nex/issues/13)
- [feat] 升级三方依赖（ "fmt",log4cxx","zlib","hiredis","expat","apr","apr-util", "curl"） [Issue #32](https://github.com/KBEngineLab/KBEngine-Nex/issues/32)
- [feat] ubuntu-24.x /25.x支持 [Issue #33](https://github.com/KBEngineLab/KBEngine-Nex/issues/33)
- [feat] Linux/windows 一键编译脚本支持 [Issue #25](https://github.com/KBEngineLab/KBEngine-Nex/issues/25)
- [feat] 数据库创建table时，给字段添加上注释 [Issue #23](https://github.com/KBEngineLab/KBEngine-Nex/issues/23)
- [feat] linux arm支持 [Issue #38](https://github.com/KBEngineLab/KBEngine-Nex/issues/38)
- [feat] linux下cmake编译，Hybrid默认启用ASan，Release、Evaluation默认启用FORTIFY_SOURCE，可根据实际情况开关
- [feat] base、cell、interfaces asyncioRepeatOffset配置支持
- [fix] 添加mysqlclient缺失的2个dll
- [fix] 修复sync_item_to_db时， utf8mb4 中每次启动都重复同步一次UNICODE字段的BUG


## v2.6.2

- [feat] 添加dockerfile
- [feat] python 3.7.x升级 -> 3.13.5 [Issue #2](https://github.com/KBEngineLab/KBEngine-Nex/issues/2)
- [feat] 引擎支持python venv虚拟环境
- [feat] ssl / rsa / caching_sha2_password 支持 [Issue #4](https://github.com/KBEngineLab/KBEngine-Nex/issues/4)
- [feat] linux 并行构建支持 [Issue #8](https://github.com/KBEngineLab/KBEngine-Nex/issues/8)
- [feat] UE5 SDK支持 [Issue #6](https://github.com/KBEngineLab/KBEngine-Nex/issues/6)
- [feat] 升级mysqlclient到8.x
- [fix] 调整server_assets文件结构
