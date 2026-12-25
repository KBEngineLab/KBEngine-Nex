# Performance

Performance 用指定的 KBEngine Nex 资产启动本地集群和 Bots，检查就绪条件，预热，采样，关闭本轮进程并生成可重放的报告。也可接入已启动的测试集群。端点发现、就绪、构建核验、质量判定和离线分析均不读取文本日志。

## 离线使用

只需 Python 3.10+ 标准库和 `performance/` 目录，不需要 `kbe/`、引擎、数据库、资产或测试目录。在 `performance/` 的父目录执行：

```powershell
python -B -m performance validate --json
python -B -m performance history --output-root D:\bench\runs --json
python -B -m performance report <run_id> --output-root D:\bench\runs --json
```

`list`、`validate`、`status`、`history`、`report`、`metrics`、`diagnose`、`baseline`、`compare` 只访问本地文件。重建报告需保留整轮结构化产物。`stop` 和 `clean` 只管理原位置的本轮目录。工具不迁移历史报告。

## 在 kbe/tools 下运行

完整引擎包或源码仓库中的 Performance 命令都从 `kbe/tools/` 目录执行。此时工具以 `performance` 模块启动，并能调用同目录的 `server/runtime`：

```powershell
cd KBEngine-Nex/kbe/tools
python -B -m performance list --json
python -B -m performance validate --json
python -B -m performance run smoke --assets-root D:\bench\server_assets --bots 8 --warmup 2 --duration 30 --bots-no-tcp-fallback --json
```

`performance/` 是 Python 包，因此 `-m performance` 的工作目录应是它的父目录 `kbe/tools/`。不要在 `performance/` 内直接运行 `python __main__.py`；这种方式没有包上下文，无法解析相对导入。

## 运行条件

- 在线命令在 `kbe/tools/` 目录执行。运行包包含 `kbe/bin/server` 及动态库、`kbe/res`、`kbe/tools/server/{runtime,pycommon}` 和 `kbe/tools/performance`。不依赖 `kbe/src`、CMake、测试工程或 `isolated_cluster.py`。
- `doctor` 和 `run` 检查可执行文件、Windows Python 动态库、资源、资产结构和实际导入的工具模块。`doctor --external` 只要求负载侧组件。静态检查不保证服务能启动。所有参与测量的组件必须提供新版 `root/runtime` Watcher，旧二进制需重新构建。实际 PID、组件类型、CID 和构建在运行时核验。
- `doctor` 和 `run` **必须传 `--assets-root`**。资产根目录包含 `res/server/kbengine.xml` 或 `kbengine.xml`。脚本可在 `scripts/` 或资产根目录，包含 `entities.xml`、`entity_defs/types.xml` 和 `base`、`cell`、`bots`、`db`、`interface`、`login`、`logger` 各自的 `kbemain.py`。
- 数据库及连接池沿用资产配置。压测会注册账号、写入角色和其他业务数据。先确认资产指向专用测试库，`doctor` 只检查运行文件和资产结构，不连接数据库。工具不会切库、建库或清库。
- 业务资产决定 Bots 登录后的行为。内置场景要求能正常进服并建立 Witness。单独测基础网络时，将 `assets/network_baseline/` 复制到仓库外，在副本中配置独立测试库，然后显式传入副本目录。该资产只提供登录、空场景和分散站位，仍包含引擎与数据库开销。业务压测不会加载或回退到它。

## 快速开始

```powershell
$assets = 'D:\bench\server_assets'
python -B -m performance list --json
python -B -m performance validate --json
python -B -m performance doctor --assets-root $assets --json
python -B -m performance run smoke --assets-root $assets --bots 8 --warmup 2 --duration 30 --bots-no-tcp-fallback --json
```

从返回对象读取 `run_id`。`status` 不带 ID 列出活动任务，`history` 列出运行历史。另一个终端可执行 `stop <run_id>` 请求停止。控制器按持有的子进程句柄终止本轮 Bots 和本地服务，各组最多等待 5 秒，再强制终止未退出的成员并等待回收。Windows 的 `terminate` 本身就是强制终止。不要直接杀控制器，否则无法保证收尾执行。等待任务到达 `CANCELLED`、`COMPLETED` 或 `FAILED` 后再清理。`clean <run_id>` 预览，追加 `--confirm` 才删除对应目录。

## 场景

| 场景 ID | 默认 Bots | 测量时长 | 用途 |
| --- | ---: | ---: | --- |
| `smoke` | 50 | 5 分钟 | 在线数、协议、Witness 和进程状态 |
| `baseline` | 500 | 30 分钟 | Tick、脚本、AOI、网络、迁移和进程资源 |
| `stress` | 2000 | 30 分钟 | 高负载持续采样 |
| `capacity` | 100 至 2000 | 各 120 秒 | 分档独立运行，首个非通过档停止 |
| `soak` | 500 | 8 小时 | 关闭性能探针，降低采样频率 |
| `login_storm` | 200 | 60 秒 | TCP 集中登录，单独测量就绪前的登录阶段 |

`run --scenario <文件>` 支持自定义 JSON，`validate <文件>` 可独立校验。场景必须声明有效的 `watcher_targets`；路径首尾斜杠会规范化，内部重复斜杠、空白、`.` 和 `..` 会被拒绝。就绪指标必须由直接父目录目标提供。`extends` 只引用同目录文件，字典按键合并，数组替换，`watcher_targets_add` 追加并按规范化目标去重。`thresholds` 相对场景文件解析，只接受实际支持的质量阈值。场景只描述规模、节奏、观测和判定条件，业务移动、AOI 聚集、RPC、重连与迁移由实际游戏行为决定。禁止把资产路径、数据库参数或密钥写进场景。

人数、探针和 KCP 参数可以直接组合，不需要新增场景。例如：

```powershell
python -B -m performance run stress --assets-root $assets --bots 1000 --duration 300 --performance-probes off --kcp-interval 20 --kcp-min-rto 50 --json
```

优先级为单项 CLI 参数、显式选用的 `--profile high-load`、场景配置。不指定 KCP 参数且场景未设置时，沿用资产及引擎默认值。`--external` 只配置本轮启动的负载，不会改变已运行的服务端，需另行核对服务端参数。

## 常用选项

| 参数 | 约束与作用 |
| --- | --- |
| `--bots`、`--bots-processes`、`--max-bots` | 总数须能均分给 Bots 进程，默认总量上限 10000 |
| `--bots-batch-size`、`--bots-batch-interval` | 全部进程每批合计数量和间隔秒数 |
| `--steps 8,16,32` | 仅容量场景，严格递增，各档均须能均分 |
| `--reuse-existing-accounts` | 已预建相同命名规则的账号时跳过注册 |
| `--baseapp-count`、`--cellapp-count` | 本地服务进程数量，各 1 至 128 |
| `--bots-transport kcp`、`--bots-no-tcp-fallback` | 指定 BaseApp 游戏链路并禁止回退。LoginApp 登录始终使用 TCP |
| `--performance-probes on` 或 `off` | 覆盖场景的探针开关。`login_storm` 需要探针，不能关闭 |
| `--kcp-interval`、`--kcp-min-rto` | KCP 调度间隔 10 至 1000 毫秒、最小重传超时 1 至 60000 毫秒。TCP 模式不接受这两个参数 |
| `--external-timeout` | 外部连接超时，正数秒。改变 KCP 间隔不会自动改变超时 |
| `--witness-min-fraction` | 显式将 Witness 就绪条件改为按 Bots 总数向上取整的最小比例，范围 `(0, 1]`。默认保留场景条件 |
| `--profile high-load` | 选用[大规模实验配置](profiles/high-load.json)，不改变人数、进程数、时长或探针开关。具体设置和复测命令见[使用文档](性能压测使用文档.md#大规模实验) |
| `--warmup`、`--duration`、`--sample-interval` | 单位为秒，采样周期至少 0.1 秒。各 Watcher 可有独立间隔 |
| `--watcher-timeout`、`--watcher-concurrency` | 查询超时秒数和并发数。并发范围 1 至 128 |
| `--server-ready-timeout`、`--workload-ready-timeout` | 服务就绪和负载就绪的独立超时 |
| `--external` | 只管理本轮负载。另传 `--server-binary-dir` 或直接启动 Bots 的 `--command`，外部服务使用 `--external-machine-pid` 或显式 Watcher 地址 |
| `--thresholds`、`--build-config` | 覆盖质量阈值文件，声明构建类型。必须与 Watcher 实测构建一致 |
| `--output-root`、`--json` | 所有子命令支持。输出根优先级为命令行、`KBE_PERF_OUTPUT`、本模块 `runs/` |

外部模式仍需本机 Machine 注册本轮 Bots。自动发现服务端时，用 `--external-machine-pid <PID>` 限定本机 Machine。也可用 `--watcher-target CELLAPP_TYPE=127.0.0.1:端口:root/witness` 替换同类型同路径的自动目标；多实例按 `watcher_component_ids` 顺序为每个实例各传一次。不同路径应指向一致的实例，不能显式替换本轮启动的组件。自定义命令中的 `--cid={cid}` 和 `--gus={gus}` 可省略，由工具补齐。

完整参数见 `python -B -m performance run --help`。本轮工作目录为 `runtime/server` 和 `runtime/bots`。运行时 XML 副本在正常、失败或协作停止收尾时清除。强制终止控制器或机器异常可能留下配置，请限制输出目录访问权限。引擎仍可自行写日志；自定义场景可设置 `"runtime_log_level": "off"` 关闭本轮组件的文件日志。

## 报告与复测

每轮有独立的 `runs/<场景名>-<run_id>/`。`--json` 向标准输出写入单个 JSON 对象。先看 `result.json` 的 `status` 和 `quality.status`，再按需读取 `summary.json` 或 `report.md`。`scenario.json` 与 `environment.json` 记录实际参数和复测条件。`raw.jsonl` 保存原始事件。

```powershell
$id = (python -B -m performance history --json | ConvertFrom-Json).runs[0].run_id
python -B -m performance status $id --json
python -B -m performance diagnose $id --json
python -B -m performance metrics $id --group tick --component cellapp --start 0 --end 60 --json
python -B -m performance report $id --full-report --json
```

`summary.json` 按 48 KiB 预算保留关键统计，`omitted_*` 标记裁剪数量。质量判定使用完整统计，并按每个必需指标、实例和采样轮次核对原始 Watcher 事件；成功响应但缺少字段也会阻断通过。完成态报告要求场景、环境、阈值、运行组件和原始事件快照齐全。离线重放后，`result.json`、`status` 和 `history` 使用同一质量结论。`--full-report` 额外生成 `summary.full.json`。`metrics` 按原始流首个事件的相对秒数筛选，左闭右开，可用 `--metric` 子串和 `--instance` 精确过滤。分组有 `cpu`、`memory`、`tick`、`network`、`aoi`、`python`、`watcher`、`runtime`、`login`、`migration`。

`runtime` 汇总各组件从启动到负载就绪的计数（`startup`）和就绪至测量结束的增量（`after_readiness`，含预热）。已运行的外部服务只计增量。`unknownMessages` 按协议错误阈值判定，`sendFailures` 和交给 `sys.excepthook` 的 `pythonExceptions` 非零会阻断通过。`sendBackpressure` 记录暂时背压，不单独阻断。缺失运行时证据不能视为零错误。

`baseline save <run_id> --name <名称>` 只接受已完成、通过且构建已知的运行。`baseline list` 查看基线，`compare <名称或ID> <名称或ID>` 核对配置与环境再计算差值。`INCOMPARABLE` 会列出差异项。命名基线独立保存在输出根下的 `baselines/`，不会随单轮清理删除。

| 退出码 | 含义 |
| ---: | --- |
| 0 | 成功，运行质量为 `PASS` 或命令正常完成 |
| 1 | `BLOCKER`，含负载未就绪 |
| 2 | 参数或配置错误 |
| 3 | `SLOW`，检查慢项及其来源 |
| 4 | `UNKNOWN` 或 `INCOMPARABLE` |
| 5 | 环境或执行失败 |
| 130 | 已取消 |

正式测量开始时立即采集就绪指标，预热前的快照不计入稳态。多 CellApp 的 `root/witness/active` 按同轮合计，缺少完整轮次会阻断通过。场景可用 `{"min_fraction": 0.95}` 按实际 Bots 数量向上取整计算下限。

关闭探针的场景会省略探针专用的 Tick 延迟分位数、脚本阶段、CProfile、Space 和迁移指标。它们不会以零值参与对照。`thresholds.json` 中的 `watcher_latency_p99_max_ms` 只判定控制查询，`request_latency_p99_max_ms` 判定业务请求。两者默认均为 200 毫秒。

数据结构见 `schemas/`。AI 执行流程见 [AGENTS.md](AGENTS.md)，实测与指标口径见[性能压测使用文档](性能压测使用文档.md)。

## 开发自测

Performance 与引擎集成测试共用 `kbe/tools/server/runtime/` 下的集群管理和采样模块。`tests/` 仅用于离线验证 Performance，不启动服务器或连接数据库，执行压测时不依赖该目录。

```powershell
python -B -m unittest discover -s kbe/tools/performance/tests
```
