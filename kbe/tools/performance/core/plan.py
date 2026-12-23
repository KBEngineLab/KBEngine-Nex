"""在创建运行目录、启动进程之前确定负载、组件和采样计划。"""

from __future__ import annotations

from dataclasses import dataclass
import math
import os
from pathlib import Path
import shutil
import shlex

from ...server.runtime.topology import build_local_cluster_components, parse_components, SINGLETON_COMPONENTS
from ..cluster.readiness import select_readiness_targets
from ..collectors.watcher import WatcherSchedule, WatcherTarget, parse_target
from ..workloads.bots import bots_command, partition_batch_size
from .environment import runtime_checks
from .scenario import (
    ROOT, apply_profile, configure_transport_readiness, expand_bots_watcher_targets, expand_component_watcher_targets,
    load_thresholds, merge_watcher_target_specs, partition_workload_bots, resolve_readiness, validate,
)


@dataclass(frozen=True)
class RunPlan:
    scenario: dict
    thresholds: dict
    baseapps: int
    cellapps: int
    processes: int
    cid_start: int
    gus_start: int
    bots_per_process: int
    transport: str
    fallback: bool
    targets: list[WatcherTarget]
    schedule: WatcherSchedule | None
    components: list[dict]


def bind_targets(targets, args, component_ids):
    # 同类型同路径的显式端点替换自动目标。多实例必须完整指定，避免少算或重复求和。
    explicit = {}
    for target in targets:
        if target.host:
            if not args.external or target.component_type == "BOTS_TYPE":
                raise ValueError("本轮启动的组件必须按 PID 和 CID 发现，不能手动指定地址")
            key = (target.component_type, target.path)
            explicit.setdefault(key, []).append(target)
    bound = []
    for target in targets:
        name = target.component_type.removesuffix("_TYPE").lower()
        key = (target.component_type, target.path)
        if key in explicit:
            if not target.host:
                continue
            group = explicit[key]
            ids = component_ids.get(name)
            if len(group) != (len(ids) if ids else 1):
                raise ValueError(f"{key} 需完整指定所有实例的地址")
            selector = f"{name}#{ids[group.index(target)]}" if ids else name
            target = WatcherTarget(target.component_type, target.host, target.port, target.path, selector)
        elif args.external and name != "bots" and not args.external_machine_pid:
            raise ValueError("--external 自动发现要求 --external-machine-pid 或显式指定服务端 Watcher 地址")
        elif "#" in target.component_name and name in component_ids:
            if int(target.component_name.split("#")[1]) not in component_ids[name]:
                raise ValueError(f"Watcher 目标不属于本轮拓扑: {target.component_name}")
        elif not args.external and name not in component_ids:
            raise ValueError(f"本地集群没有组件 {name}")
        bound.append(target)
    return list(dict.fromkeys(bound))


def configure_scenario(args, scenario: dict) -> dict:
    scenario = apply_profile(scenario, args.profile) if args.profile else scenario.copy()
    overrides = {
        "bots": args.bots,
        "duration_seconds": args.duration,
        "workload_cid_start": args.workload_cid_start,
        "workload_gus_start": args.workload_gus_start,
        "workload_processes": args.workload_processes,
        "warmup_seconds": args.warmup,
        "reliable_udp_tick_interval_ms": args.kcp_interval,
        "reliable_udp_min_rto_ms": args.kcp_min_rto,
        "external_timeout_seconds": args.external_timeout,
    }
    scenario.update({key: value for key, value in overrides.items() if value is not None})
    if args.performance_probes is not None:
        scenario["performance_probes_enabled"] = args.performance_probes == "on"
    if args.witness_min_fraction is not None:
        readiness = scenario.get("readiness", {})
        if "root/witness/active" not in readiness:
            raise ValueError("--witness-min-fraction 需要场景声明 root/witness/active 就绪条件")
        scenario["readiness"] = {**readiness, "root/witness/active": {"min_fraction": args.witness_min_fraction}}
    if args.kcp_interval is not None or args.kcp_min_rto is not None:
        if (args.bots_transport or scenario.get("bots_transport", "kcp")) != "kcp":
            raise ValueError("--kcp-interval 和 --kcp-min-rto 仅适用于 KCP 传输")
        # ikcp_nodelay 会把更小的间隔提升至 10ms，不能让实验参数与实际调度不符。
        if args.kcp_interval is not None and args.kcp_interval < 10:
            raise ValueError("--kcp-interval 不能低于 10 毫秒")
    validate(scenario)
    scenario["readiness"] = resolve_readiness(scenario)
    return scenario


def build_plan(args, scenario: dict) -> RunPlan:
    scenario = configure_scenario(args, scenario)
    if args.sample_interval is None:
        args.sample_interval = scenario.get("sample_interval", 1.0)
    if scenario["bots"] > args.max_bots:
        raise ValueError("超过 --max-bots 设置的负载上限")
    args.tools_root = args.tools_root or ROOT / "kbe/tools/server"
    args.custom_command = bool(args.command)
    args.custom_components = bool(args.cluster_components)
    args.start_cluster = not args.external
    if args.external and not (args.command or args.server_binary_dir):
        raise ValueError("--external 需要 --command 或 --server-binary-dir")
    for value in (args.server_ready_timeout, args.workload_ready_timeout, args.sample_interval,
                  args.watcher_timeout, args.bots_batch_interval):
        if value is not None and (not math.isfinite(value) or value <= 0):
            raise ValueError("时间参数必须为有限正数")
    if not 10 <= args.cluster_startup_timeout <= 150 or args.sample_interval < 0.1:
        raise ValueError("启动超时范围 10..150 秒，采样周期至少 0.1 秒")
    if args.external_machine_pid is not None and (args.start_cluster or args.external_machine_pid <= 0):
        raise ValueError("--external-machine-pid 仅可在外部模式指定正整数")
    checks = runtime_checks(args.server_binary_dir or ROOT / "kbe/bin/server", args.tools_root, args.assets_root,
                            external=args.external, custom_command=args.custom_command)
    if not checks["ready"]:
        raise RuntimeError(f"运行环境不完整 {checks['missing']}")
    if args.command:
        words = shlex.split(args.command, posix=os.name != "nt")
        executable = words[0].strip('"') if words else ""
        path = shutil.which(executable) if executable else None
        if not path:
            raise RuntimeError("找不到 --command 指定的可执行文件")
        if os.name == "nt":
            args.command = f'"{Path(path).resolve()}"' + args.command.strip()[len(words[0]):]
        else:
            args.command = shlex.join([str(Path(path).resolve()), *words[1:]])
    thresholds = load_thresholds(args.scenario, scenario, args.thresholds)
    # 子进程切换到隔离目录前冻结所有用户路径，避免相对 KBE_RES_PATH 随 cwd 失效。
    for option in ("scenario", "assets_root", "tools_root", "thresholds"):
        path = getattr(args, option)
        if path is not None:
            setattr(args, option, path.resolve())
    args.server_binary_dir = resolve_server_binary_dir(
        args.server_binary_dir,
        args.start_cluster,
    )
    bots_transport = str(args.bots_transport or scenario.get("bots_transport", "kcp")).lower()
    if bots_transport not in {"kcp", "tcp"}:
        raise ValueError("bots_transport must be 'kcp' or 'tcp'")
    bots_allow_tcp_fallback = bool(
        args.bots_allow_tcp_fallback
        if args.bots_allow_tcp_fallback is not None
        else scenario.get("bots_allow_tcp_fallback", True)
    )
    scenario = configure_transport_readiness(scenario, bots_transport)
    args.watcher_timeout = float(
        args.watcher_timeout
        if args.watcher_timeout is not None
        else scenario.get("watcher_timeout_seconds", 2.0)
    )
    if args.watcher_timeout <= 0:
        raise ValueError("--watcher-timeout must be positive")
    args.watcher_concurrency = int(
        args.watcher_concurrency
        if args.watcher_concurrency is not None
        else scenario.get("watcher_concurrency", 1)
    )
    if not 1 <= args.watcher_concurrency <= 128:
        raise ValueError("--watcher-concurrency 范围为 1..128")
    scenario.setdefault("duration_seconds", 30)
    configured_bots = scenario["bots"]
    workload_process_count = scenario.get("workload_processes", 1)
    workload_cid_start = scenario.get("workload_cid_start", 10000)
    workload_gus_start = scenario.get("workload_gus_start", 40)
    if args.bots_batch_size is not None:
        partition_batch_size(args.bots_batch_size, workload_process_count)
    declared_component_ids = dict(scenario.get("watcher_component_ids", {}))
    baseapp_count = int(args.baseapp_count if args.baseapp_count is not None else
                        len(declared_component_ids.get("baseapp", [7001])))
    cellapp_count = int(args.cellapp_count if args.cellapp_count is not None else
                        len(declared_component_ids.get("cellapp", [8001])))
    if not 1 <= baseapp_count <= 128 or not 1 <= cellapp_count <= 128:
        raise ValueError("BaseApp 和 CellApp 数量范围为 1..128")
    components = []
    if args.start_cluster:
        generated_components, generated_component_ids = build_local_cluster_components(
            args.server_binary_dir, baseapp_count, cellapp_count,
        )
        if not args.cluster_components:
            args.cluster_components = generated_components
        components = parse_components(args.cluster_components, len(SINGLETON_COMPONENTS) + 1 + baseapp_count + cellapp_count)
        cids = [spec["component_id"] for spec in components]
        if len(set(cids)) != len(cids) or min(cids) < 1 or set(cids).intersection(
                range(workload_cid_start, workload_cid_start + workload_process_count)):
            raise ValueError("组件与 Bots 的 CID 必须是互不重复的正整数")
        for name, count in {**dict.fromkeys(dict(SINGLETON_COMPONENTS), 1), "loginapp": 1,
                            "baseapp": baseapp_count, "cellapp": cellapp_count}.items():
            ids = [s["component_id"] for s in components if s["name"] == name]
            if len(ids) != count:
                raise ValueError(f"--cluster-components 中 {name} 数量不匹配")
            if name in generated_component_ids:
                generated_component_ids[name] = ids
        scenario["watcher_component_ids"] = generated_component_ids
    elif args.cluster_components:
        raise ValueError("--external 不能指定 --cluster-components")
    else:
        for name, count, start in (("baseapp", baseapp_count, 7001), ("cellapp", cellapp_count, 8001)):
            if name in declared_component_ids and len(declared_component_ids[name]) != count:
                raise ValueError(f"{name} 数量与场景指定的 CID 不一致")
            declared_component_ids.setdefault(name, list(range(start, start + count)))
        scenario["watcher_component_ids"] = declared_component_ids
    args.command = bots_command(args, scenario, bots_transport, bots_allow_tcp_fallback)
    bots_per_process = partition_workload_bots(configured_bots, workload_process_count)
    watcher_target_specs = merge_watcher_target_specs(
        list(scenario.get("watcher_targets", [])),
        args.watcher_target,
    )
    if not scenario.get("performance_probes_enabled"):
        # 关闭探针后这些窗口和 Space 快照没有有效数据，查询会造成假零值。
        disabled = ("root/transfers", "root/spaces", "root/scriptStages", "root/cprofiles",
                    "root/network/messageProcessing")
        def disabled_probe(path):
            return path.startswith("root/witness/") or any(
                path == prefix or path.startswith(prefix + "/") for prefix in disabled
            )

        watcher_target_specs = [
            spec for spec in watcher_target_specs
            if not disabled_probe(parse_target(spec).path)
        ]
        scenario["watcher_intervals"] = {
            key: value for key, value in scenario.get("watcher_intervals", {}).items()
            if not disabled_probe(key.partition(":")[2])
        }
    scenario["watcher_targets"] = watcher_target_specs
    watcher_targets = expand_bots_watcher_targets(
        [parse_target(value) for value in watcher_target_specs],
        workload_process_count,
        workload_cid_start,
    )
    component_ids = dict(scenario["watcher_component_ids"])
    for spec in components:
        component_ids.setdefault(spec["name"], [spec["component_id"]])
    component_ids["bots"] = list(range(workload_cid_start, workload_cid_start + workload_process_count))
    watcher_targets = expand_component_watcher_targets(watcher_targets, component_ids)
    watcher_targets = bind_targets(list(dict.fromkeys(watcher_targets)), args, component_ids)
    if not watcher_targets:
        raise ValueError("至少需要一个 Watcher 目标")
    ready_targets = select_readiness_targets(watcher_targets, scenario["readiness"])
    for metric, expected in scenario["readiness"].items():
        sources = select_readiness_targets(ready_targets, {metric: expected})
        if not sources:
            raise ValueError(f"就绪指标没有有效目标 {metric}")
        name = sources[0].component_type.removesuffix("_TYPE").lower()
        if len(sources) != len(component_ids.get(name, [0])):
            raise ValueError(f"就绪指标没有覆盖所有 {name} 实例: {metric}")
    scenario["required_watcher_samples"] = [
        {"instance": target.component_name or target.component_type,
         "path": target.path, "metric": metric}
        for metric in scenario["readiness"]
        for target in select_readiness_targets(watcher_targets, {metric: scenario["readiness"][metric]})
    ]
    watcher_schedule = (
        WatcherSchedule(
            watcher_targets,
            args.sample_interval,
            dict(scenario.get("watcher_intervals", {})),
            immediate=tuple(ready_targets),
        )
        if watcher_targets
        else None
    )
    if scenario.get("measure_login"):
        # 登录指标只在就绪阶段采样，避免稳态窗口重复采集固定的累计值。
        watcher_targets = [t for t in watcher_targets if t.path != "root/bots/login"]
        watcher_targets += expand_bots_watcher_targets(
            [parse_target("BOTS_TYPE=@bots:root/bots/login")], workload_process_count, workload_cid_start,
        )
    return RunPlan(scenario, thresholds, baseapp_count, cellapp_count, workload_process_count,
                   workload_cid_start, workload_gus_start, bots_per_process, bots_transport,
                   bots_allow_tcp_fallback, watcher_targets, watcher_schedule, components)


def resolve_server_binary_dir(configured: Path | None, start_cluster: bool) -> Path | None:
    """仅在运行器接管集群时解析稳定运行目录，避免覆盖自定义 workload 命令。"""
    if configured is not None:
        return configured.resolve()
    if start_cluster:
        return ROOT / "kbe/bin/server"
    return None
