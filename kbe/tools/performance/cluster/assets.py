"""创建隔离的 KBE 配置覆盖层。"""

from __future__ import annotations

from pathlib import Path

from ...server.runtime.runtime_config import build_environment, create_config_overlay
from ..core.environment import snapshot
from ..core.plan import RunPlan
from ..core.scenario import ROOT, scenario_environment
from ..core.workspace import publish
from ..workloads.bots import partition_batch_size, resolve_bots_schedule


def prepare_assets(args, plan: RunPlan, output: Path) -> tuple[dict[str, str], dict]:
    scenario = plan.scenario
    workload_process_count = plan.processes
    bots_per_process = plan.bots_per_process

    per_process_scenario = dict(scenario)
    if args.bots_batch_size is not None:
        per_process_scenario["bots_tick_count"] = partition_batch_size(
            args.bots_batch_size, workload_process_count,
        )
    if args.bots_batch_interval is not None:
        if args.bots_batch_interval <= 0:
            raise ValueError("--bots-batch-interval must be positive")
        per_process_scenario["bots_tick_time"] = args.bots_batch_interval
    if "connect_rate_per_second" in per_process_scenario:
        per_process_scenario["connect_rate_per_second"] = (
            float(per_process_scenario["connect_rate_per_second"]) / workload_process_count
        )
    bots_tick_time, bots_tick_count = resolve_bots_schedule(
        per_process_scenario,
        bots_per_process,
    )
    options = {key: scenario[key] for key in (
        "external_receive_messages", "external_receive_bytes", "external_timeout_seconds",
        "reliable_udp_tick_interval_ms", "reliable_udp_min_rto_ms", "runtime_log_level",
        "server_runtime_log_level", "bots_account_suffix_start", "performance_probes_enabled",
    ) if key in scenario}
    create_config_overlay(
        args.assets_root, output, bots_per_process, tick_time=bots_tick_time, tick_count=bots_tick_count,
        baseapp_external_port_count=plan.baseapps, bots_transport=plan.transport,
        bots_allow_tcp_fallback=plan.fallback, local_cluster=args.start_cluster, **options,
    )
    environment = build_environment(ROOT, args.assets_root, output)
    if args.server_binary_dir:
        environment["KBE_BIN_PATH"] = str(args.server_binary_dir)
    environment.update(scenario_environment(scenario))
    scenario_metadata = dict(scenario)
    scenario_metadata["effective_bots_tick_time"] = bots_tick_time
    scenario_metadata["effective_bots_tick_count"] = bots_tick_count
    scenario_metadata["effective_workload_processes"] = workload_process_count
    scenario_metadata["effective_bots_per_process"] = bots_per_process
    scenario_metadata["effective_workload_cids"] = list(
        range(plan.cid_start, plan.cid_start + workload_process_count)
    )
    scenario_metadata["effective_bots_transport"] = plan.transport
    scenario_metadata["effective_bots_allow_tcp_fallback"] = plan.fallback
    scenario_metadata.update(configured_bots=scenario["bots"], watcher_concurrency=args.watcher_concurrency,
                             watcher_timeout_seconds=args.watcher_timeout, workload_gus_start=plan.gus_start,
                             reuse_existing_accounts=args.reuse_existing_accounts or scenario.get("reuse_existing_accounts", False))
    publish(output / "scenario.json", scenario_metadata)
    conditions = snapshot(args, scenario_metadata, plan.thresholds)
    publish(output / "environment.json", conditions)
    return environment, conditions
