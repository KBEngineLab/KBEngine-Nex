"""内置与外部场景共用相同的继承、参数、Watcher 校验。"""

from __future__ import annotations

import json
import math
import re
from pathlib import Path

from ..cluster.readiness import readiness_value_matches, select_readiness_targets
from ..collectors.watcher import WatcherSchedule, WatcherTarget, normalize_watcher_path, parse_target


PERFORMANCE_ROOT = Path(__file__).resolve().parents[1]
# 离线包可直接放在盘符根目录下，不要求其上还有三层工程目录。
ROOT = PERFORMANCE_ROOT.parent.parent.parent
SCENARIOS = PERFORMANCE_ROOT / "scenarios"
PROFILES = {"high-load": PERFORMANCE_ROOT / "profiles/high-load.json"}
THRESHOLD_KEYS = {
    "success_rate_min_percent", "request_latency_p99_max_ms", "watcher_latency_p99_max_ms",
    "tick_p99_max_ms", "owned_cpu_p95_max_percent", "max_unexpected_entity_destroyed",
    "max_protocol_errors", "script_p99_max_ms", "witness_queue_p95_max",
    "queued_segments_p95_max", "growth_bytes_per_second_max",
}


def scenario_path(value: str) -> Path:
    if re.fullmatch(r"[A-Za-z0-9_-]+", value):
        path = SCENARIOS / (value + ".json")
        if not path.is_file():
            raise ValueError(f"未知场景 {value}，用 list 查看内置场景或用 --scenario 指定 JSON 文件")
        return path
    return Path(value).expanduser().resolve()


def apply_profile(scenario: dict, name: str) -> dict:
    profile = load_scenario(PROFILES[name])
    # 目标与采样间隔必须成组替换，否则会残留已不采集的路径。就绪条件和进程环境则保留场景原有项。
    for key in ("readiness", "cluster_environment"):
        if key in profile:
            profile[key] = {**scenario.get(key, {}), **profile[key]}
    return {**scenario, **profile, "profile": name}


def validate_steps(steps, processes: int) -> None:
    if not isinstance(steps, list) or not steps or any(type(n) is not int for n in steps):
        raise ValueError("capacity_steps 必须是非空整数数组")
    if steps != sorted(set(steps)):
        raise ValueError("容量档位必须严格递增")
    for value in steps:
        partition_workload_bots(value, processes)


def check_public_config(value) -> None:
    # 场景与阈值会原样存档，数据库配置只允许由资产提供。
    if isinstance(value, dict):
        for key, item in value.items():
            if re.search(r"password|passwd|token|secret|credential|KBE_PERF_DB_|^database(?:_|$)", key, re.I):
                raise ValueError("场景与阈值文件不得包含连接信息或密钥")
            check_public_config(item)
    elif isinstance(value, list):
        for item in value:
            check_public_config(item)
    elif isinstance(value, float) and not math.isfinite(value):
        raise ValueError("配置中的数值必须有限")


def resolve_readiness(scenario: dict) -> dict:
    # 以实际负载计算绝对下限，向上取整，避免小规模复测误用原场景的固定人数。
    resolved = {}
    for key, value in scenario.get("readiness", {}).items():
        if isinstance(value, dict) and set(value) == {"min_fraction"}:
            ratio = value["min_fraction"]
            if type(ratio) not in (int, float) or not 0 < ratio <= 1:
                raise ValueError(f"就绪比例必须大于 0 且不超过 1，指标 {key}")
            value = {"min": math.ceil(scenario["bots"] * ratio)}
        resolved[key] = value
    return resolved


def validate(scenario: dict) -> None:
    if not isinstance(scenario, dict) or not isinstance(scenario.get("name"), str) or not re.fullmatch(
        r"[A-Za-z0-9_-]+", scenario["name"]
    ):
        raise ValueError("场景 name 只能包含字母、数字、下划线和连字符")
    check_public_config(scenario)
    for key in ("fixture", "operation_mix", "assets_root", "server_readiness"):
        if key in scenario:
            raise ValueError(f"不支持场景字段 {key}，负载行为由 --assets-root 指定的资产提供")
    for key in ("watcher_component_ids", "watcher_intervals", "readiness"):
        if not isinstance(scenario.get(key, {}), dict):
            raise ValueError(f"{key} 必须是对象")
    if not scenario.get("readiness"):
        raise ValueError("场景至少需要一个 readiness 条件")
    normalized_intervals = {}
    for key, value in scenario.get("watcher_intervals", {}).items():
        component_type, separator, path = key.partition(":")
        if not separator or not re.fullmatch(r"[A-Z][A-Z0-9_]*_TYPE", component_type):
            raise ValueError(f"Watcher interval 目标无效: {key}")
        normalized_key = f"{component_type}:{normalize_watcher_path(path)}"
        if normalized_key in normalized_intervals:
            raise ValueError(f"Watcher interval 目标重复: {normalized_key}")
        normalized_intervals[normalized_key] = value
    scenario["watcher_intervals"] = normalized_intervals
    for key in ("watcher_targets", "require_activity"):
        items = scenario.get(key, [])
        if not isinstance(items, list) or any(not isinstance(item, str) or not item for item in items):
            raise ValueError(f"{key} 必须是字符串数组")
    target_specs = [parse_target(item) for item in scenario.get("watcher_targets", [])]
    if not target_specs:
        raise ValueError("场景至少需要一个 watcher_targets 采集目标")
    for key in ("bots", "workload_processes", "watcher_concurrency", "workload_cid_start", "workload_gus_start",
                "bots_tick_count", "bots_account_suffix_start", "external_receive_messages", "external_receive_bytes",
                "reliable_udp_tick_interval_ms", "reliable_udp_min_rto_ms"):
        value = scenario.get(key, 1)
        if type(value) is not int or value < 1:
            raise ValueError(f"{key} 必须为正整数")
    for key in ("duration_seconds", "warmup_seconds", "watcher_timeout_seconds", "connect_rate_per_second",
                "sample_interval", "bots_tick_time", "external_timeout_seconds", "slow_request_threshold_ms"):
        value = scenario.get(key, 1)
        zero_allowed = key in ("warmup_seconds", "slow_request_threshold_ms")
        if type(value) not in (float, int) or not math.isfinite(value) or value < 0 or (not value and not zero_allowed):
            raise ValueError(f"{key} 无效")
    if scenario.get("reliable_udp_tick_interval_ms", 1) > 1000 or scenario.get("reliable_udp_min_rto_ms", 1) > 60000:
        raise ValueError("KCP 调度间隔上限为 1000 毫秒，最小 RTO 上限为 60000 毫秒")
    for key in ("runtime_log_level", "server_runtime_log_level"):
        level = scenario.get(key, "info")
        if not isinstance(level, str) or level.strip().lower() not in ("debug", "info", "warn", "error", "off"):
            raise ValueError(f"{key} 日志级别无效")
    if scenario.get("bots_transport", "kcp") not in ("tcp", "kcp"):
        raise ValueError("bots_transport 只支持 kcp 或 tcp")
    for key in ("performance_probes_enabled", "bots_allow_tcp_fallback", "reuse_existing_accounts", "measure_login"):
        if key in scenario and type(scenario[key]) is not bool:
            raise ValueError(f"{key} 必须为布尔值")
    count = scenario.get("workload_processes", 1)
    if count > 256 or scenario.get("watcher_concurrency", 1) > 128:
        raise ValueError("Bots 进程上限为 256，Watcher 并发上限为 128")
    partition_workload_bots(scenario.get("bots", 0), count)
    if "capacity_steps" in scenario:
        validate_steps(scenario["capacity_steps"], count)
    if scenario.get("sample_interval", 1) < 0.1:
        raise ValueError("采样周期至少 0.1 秒")
    if scenario.get("measure_login") and not scenario.get("performance_probes_enabled"):
        raise ValueError("登录测量必须启用 performance_probes_enabled")
    scenario_environment(scenario)
    scenario_cluster_environment(scenario)
    targets = expand_component_watcher_targets(
        target_specs,
        scenario.get("watcher_component_ids", {}),
    )
    WatcherSchedule(targets, 1.0, scenario.get("watcher_intervals", {}))
    for key, value in resolve_readiness(scenario).items():
        if not select_readiness_targets(targets, {key: value}):
            raise ValueError(f"就绪指标没有采集目标 {key}")
        if value != "$bots" and type(value) not in (int, float) and not (
            isinstance(value, dict) and set(value) == {"min"} and type(value["min"]) in (int, float)
        ):
            raise ValueError(f"无效的就绪条件 {key}")
        readiness_value_matches(0, value, scenario["bots"])


def configure_transport_readiness(scenario: dict[str, object], transport: str) -> dict[str, object]:
    """将协议就绪条件绑定到选定的 BaseApp 传输，阻止 TCP/KCP 样本混入同一轮报告。"""
    configured = dict(scenario)
    readiness_value = configured.get("readiness")
    if not isinstance(readiness_value, dict):
        return configured

    readiness = dict(readiness_value)
    kcp_metric = "root/bots/performance/clientsKcp"
    tcp_metric = "root/bots/performance/clientsTcp"
    # 只有声明了协议指标的场景才扩展此契约，避免给不采集 Bots Watcher 的通用场景增加隐式依赖。
    if kcp_metric not in readiness and tcp_metric not in readiness:
        return configured

    readiness[kcp_metric] = "$bots" if transport == "kcp" else 0
    readiness[tcp_metric] = "$bots" if transport == "tcp" else 0
    configured["readiness"] = readiness
    return configured


def partition_workload_bots(configured_bots: int, process_count: int) -> int:
    """将全局 Bots 数量等分到各压测进程，避免 XML 的单进程语义造成重复创建。"""
    if process_count < 1:
        raise ValueError("workload process count must be positive")
    if configured_bots < 1:
        raise ValueError("configured Bots must be positive")
    if configured_bots % process_count != 0:
        raise ValueError(
            f"configured Bots ({configured_bots}) must be divisible by workload processes "
            f"({process_count})"
        )
    return configured_bots // process_count


def expand_bots_watcher_targets(
    targets: list[WatcherTarget],
    process_count: int,
    cid_start: int,
) -> list[WatcherTarget]:
    """将未指定组件 ID 的 Bots 目标扩展到本轮拥有的每个 Bots 进程。"""
    expanded: list[WatcherTarget] = []
    for target in targets:
        if target.component_name.lower() != "bots":
            expanded.append(target)
            continue
        expanded.extend(
            WatcherTarget(
                target.component_type,
                target.host,
                target.port,
                target.path,
                f"bots#{cid_start + index}",
            )
            for index in range(process_count)
        )
    return expanded


def expand_component_watcher_targets(
    targets: list[WatcherTarget],
    configured_ids: dict[object, object],
) -> list[WatcherTarget]:
    """将指定服务端 Watcher 扩展到场景声明的全部组件实例。
    已经带 CID 的目标保持不变。
    """
    component_ids: dict[str, tuple[int, ...]] = {}
    for component_name, raw_ids in configured_ids.items():
        name = str(component_name).lower()
        if not name or not isinstance(raw_ids, list):
            raise ValueError("watcher_component_ids values must be arrays")
        ids = tuple(raw_ids)
        if not ids or any(type(value) is not int or value <= 0 for value in ids) or len(set(ids)) != len(ids):
            raise ValueError(f"watcher_component_ids contains invalid IDs: {component_name}")
        component_ids[name] = ids

    expanded: list[WatcherTarget] = []
    for target in targets:
        name = target.component_name.lower()
        ids = component_ids.get(name)
        if not ids or "#" in target.component_name:
            expanded.append(target)
            continue
        expanded.extend(
            WatcherTarget(
                target.component_type,
                target.host,
                target.port,
                target.path,
                f"{target.component_name}#{component_id}",
            )
            for component_id in ids
        )
    return expanded


def merge_watcher_target_specs(scenario_specs: list[object], cli_specs: list[str]) -> list[str]:
    """按稳定顺序合并版本化场景目标和命令行追加目标，并消除完全相同的重复查询。"""
    merged: list[str] = []
    seen: set[str] = set()
    for value in (*scenario_specs, *cli_specs):
        parsed = parse_target(str(value))
        if parsed.component_name:
            endpoint = f"@{parsed.component_name}"
        else:
            endpoint = f"{parsed.host}:{parsed.port}"
        target = f"{parsed.component_type}={endpoint}:{parsed.path}"
        if target in seen:
            continue
        seen.add(target)
        merged.append(target)
    return merged


def load_scenario(path: Path, loading: set[Path] | None = None) -> dict[str, object]:
    """加载版本化场景，并支持同目录内的可选继承。"""
    resolved = path.resolve()
    active = set() if loading is None else set(loading)
    if resolved in active:
        raise ValueError(f"cyclic performance scenario inheritance: {resolved}")
    active.add(resolved)
    scenario = json.loads(resolved.read_text(encoding="utf-8"))
    if not isinstance(scenario, dict):
        raise ValueError("场景根节点必须是对象")
    parent_name = scenario.pop("extends", None)
    additive_targets = scenario.pop("watcher_targets_add", [])
    if not isinstance(additive_targets, list) or any(not isinstance(x, str) for x in additive_targets):
        raise ValueError("watcher_targets_add 必须是字符串数组")
    if parent_name is None:
        if additive_targets:
            raise ValueError("watcher_targets_add requires an extended scenario")
        return scenario
    if not isinstance(parent_name, str) or not parent_name.endswith(".json") or Path(parent_name).name != parent_name:
        raise ValueError(f"scenario extends must name a sibling file: {parent_name}")
    parent_path = (resolved.parent / str(parent_name)).resolve()
    if parent_path.parent != resolved.parent:
        raise ValueError(f"scenario extends escaped its directory: {parent_name}")
    merged = load_scenario(parent_path, active)
    for key, value in scenario.items():
        if isinstance(value, dict) and isinstance(merged.get(key), dict):
            merged[key] = {**dict(merged[key]), **value}
        else:
            merged[key] = value
    merged["watcher_targets"] = merge_watcher_target_specs(
        list(merged.get("watcher_targets", [])),
        [str(value) for value in additive_targets],
    )
    return merged


def scenario_environment(scenario: dict[str, object], key: str = "workload_environment") -> dict[str, str]:
    """只把明确声明的非敏感压测选项传给对应的子进程。"""
    configured = scenario.get(key, {})
    if not isinstance(configured, dict):
        raise ValueError(f"{key} must be an object")
    environment: dict[str, str] = {}
    for name, value in configured.items():
        if not re.fullmatch(r"KBE_PERF_(?!DB_|MODE$)[A-Z0-9_]+", name):
            raise ValueError(f"unsupported {key} key: {name}")
        if type(value) not in (str, int, float):
            raise ValueError(f"{key} value must be scalar: {name}")
        environment[name] = str(value)
    return environment


def scenario_cluster_environment(scenario: dict[str, object]) -> dict[str, str]:
    return scenario_environment(scenario, "cluster_environment")


def load_thresholds(scenario_path: Path, scenario: dict[str, object], explicit: Path | None) -> dict[str, object]:
    path = explicit
    if path is None and scenario.get("thresholds"):
        path = scenario_path.parent / str(scenario["thresholds"])
    if path is None:
        return {}
    data = json.loads(path.resolve().read_text(encoding="utf-8"))
    check_public_config(data)
    if isinstance(data, dict) and "max_log_errors" in data:
        raise ValueError("不再使用日志判定质量，请移除 max_log_errors")
    if not isinstance(data, dict) or any(
        type(value) not in (float, int)
        or value < 0
        or (type(value) is float and not math.isfinite(value))
        for value in data.values()
    ):
        raise ValueError("阈值文件必须是有限的非负数值对象")
    unsupported = sorted(set(data) - THRESHOLD_KEYS)
    if unsupported:
        raise ValueError(f"不支持的阈值: {', '.join(unsupported)}")
    if data.get("success_rate_min_percent", 0) > 100:
        raise ValueError("成功率阈值不能超过 100%")
    for key in ("max_unexpected_entity_destroyed", "max_protocol_errors"):
        if key in data and type(data[key]) is not int:
            raise ValueError(f"{key} 必须是整数")
    return data
