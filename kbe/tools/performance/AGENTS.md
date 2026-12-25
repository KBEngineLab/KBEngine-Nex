# 使用 Performance

在 `kbe/tools/` 目录调用 `python -B -m performance`，追加子命令与 `--json`。先阅读同目录 `README.md`。优先使用 CLI 和 `schemas/`，无需导入实现模块。

独立拷出的 `performance/` 目录只用于离线分析。在它的父目录运行 `python -B -m performance`。只使用结构化事件、快照和报告。不要通过扫描日志、猜测 PID 或读取历史组件清单来确定当前端点、构建与健康状态。

## 运行

1. 确认用户指定的资产、测试库、负载上限、构建类型与可用时间。资产不明时先查项目配置，不能默认使用业务库或网络模板。不要在输出中展示数据库口令或管理令牌。
2. `list` 查看场景，`validate` 校验，`doctor --assets-root <目录>` 检查运行包。`status` 查看活动任务，避免并发占用同一组本机端口。
3. 先运行小规模 `run smoke --assets-root <目录> --bots 8 --duration 30 --warmup 2 --bots-no-tcp-fallback`。记录 `run_id`、输出根、进程退出码和质量结论。只在已授权的规模和时长内升压，容量场景显式设置 `--steps` 和 `--max-bots`。
4. `run` 为前台命令。另一个终端可用 `status <run_id>` 查询，`stop <run_id>` 请求停止。等到终态再启动下轮。只处理本轮拥有的进程和目录，不按进程名杀服务。自定义输出根需在所有命令中保持一致。

## 分析

- 探针与 KCP 对照使用同一场景的 `--performance-probes on|off`、`--kcp-interval`、`--kcp-min-rto`。每次只改变待测项；不得为通过测试放宽 Witness 门槛或延长外部超时。`--profile high-load` 会改变连接速率、采样和日志等条件，必须记录。
- 先读 `result.json`。同时检查运行状态和质量状态。`capacity` 返回每档 ID、最后通过档和首个未通过档。短测只证明对应窗口内的表现。
- 异常先读 `diagnose <run_id>`、`summary.json` 的 `failure`、`quality` 和分阶段计数，再用 `metrics <run_id> --group runtime --component <组件>` 定位证据。`root/runtime` 缺失时核对组件版本，不能以没有错误日志代替健康检查。保留原始流在本地，按需 `report <run_id> --full-report`。不要将全部原始流、日志或 XML 发到对话中。
- 缺失值 `null`、未启用的 `{}` 和观测到的 `0` 含义不同。Watcher 只代表控制面。登录分位数取各 Bots 进程相应分位数的最大值。迁移计数取各源 CellApp 的稳态差值。缺少行为证据时不宣称测过对应专项。
- 完成态报告必须保留场景、环境、阈值、运行组件和原始事件快照；质量门逐实例核对必需 Watcher 指标的到期轮次。离线重放后检查 `result.json`、`status` 和 `history` 的质量结论一致。
- 复测使用 `baseline save` 和 `compare`。遇到 `INCOMPARABLE` 说明差异，保持原阈值及就绪要求。交付包含场景、规模、构建、协议、时长、质量、关键指标、异常、局限和报告路径。
- `clean <run_id>` 先预览。只有确认要删除该轮产物才加 `--confirm`。不要清除其他任务、历史基线或资产数据。
