"""独立的 KBE 性能运行器。"""

from __future__ import annotations

from contextlib import ExitStack
import os
import time

from ...server.runtime.process_metrics import ProcessGroupCollector
from ...server.runtime.readiness import resolve_management_admin_token, wait_for_cluster_ready_for_login
from ...server.runtime.watcher_client import WatcherCollector, WatcherTarget
from ..analysis.metrics import JsonlRecorder
from ..analysis.report import generate
from ..cluster.assets import prepare_assets
from ..cluster.controller import PerformanceCluster
from ..cluster.readiness import WorkloadReadinessError, wait_for_warmup, wait_for_workload_ready
from ..collectors.sampling import (
    measure, record_process_samples, watcher_instance, watcher_unit, runtime_snapshot, record_health,
)
from ..workloads.bots import start_workload_commands, stop_processes
from .environment import detect_build
from .plan import build_plan, RunPlan
from .workspace import Run, publish


def run(args, scenario: dict) -> dict:
    plan = build_plan(args, scenario)
    task = Run(args.output_root, scenario["name"])
    status = "COMPLETED"
    failure = None
    try:
        with ExitStack() as resources:
            failure = _execute(args, plan, task, resources)
            if failure:
                status = "FAILED"
    except KeyboardInterrupt:
        status = "CANCELLED"
        failure = {"phase": task.state["status"], "message": "run cancelled"}
    except Exception as exc:
        status = "FAILED"
        failure = {"phase": task.state["status"], "message": type(exc).__name__}
        if isinstance(exc, (ChildProcessError, TimeoutError, LookupError, RuntimeError)):
            failure["detail"] = str(exc)[:512]
        if isinstance(exc, ValueError):
            failure["message"] = str(exc)
            failure["configuration"] = True
    finally:
        overlay = task.path / "config-overlay/res/server/kbengine.xml"
        cleanup_error = None
        for attempt in range(3):
            try:
                overlay.unlink(missing_ok=True)
                break
            except OSError as exc:
                if attempt == 2:
                    cleanup_error = type(exc).__name__
                else:
                    time.sleep(0.05 * (attempt + 1))
        if cleanup_error:
            if status == "COMPLETED":
                status = "FAILED"
                failure = {"phase": "cleanup", "message": "temporary configuration cleanup failed",
                           "error": cleanup_error}
            elif failure is not None:
                failure["cleanup_error"] = cleanup_error
    try:
        result = generate(task.path, args.full_report, task.id, scenario["name"], status, failure)
        task.update(status, quality=result["quality"]["status"])
        return result
    except BaseException:
        task.update("FAILED", quality="UNKNOWN")
        raise


def _execute(args, plan: RunPlan, task: Run, resources: ExitStack):
    scenario = plan.scenario
    run_id = task.id
    output = task.path
    workload_root = output / "runtime/bots"
    workload_root.mkdir(parents=True)
    environment, conditions = prepare_assets(args, plan, output)
    admin_token = resolve_management_admin_token(environment)
    cluster = None
    owned_processes: dict[str, int] = {"controller": os.getpid()}
    if args.start_cluster:
        cluster = PerformanceCluster(args, plan, task)
        resources.callback(cluster.stop)
        task.check()
        owned_processes.update(cluster.start())
        wait_for_cluster_ready_for_login(
            args.tools_root, [], plan.baseapps, plan.cellapps,
            args.server_ready_timeout, args.watcher_timeout, cluster, admin_token, task.check,
        )
    task.update("READY")
    task.check()
    workload_started = time.monotonic()
    processes = start_workload_commands(
        args.command, plan.processes, plan.cid_start, plan.gus_start, environment, workload_root, task.check,
    )
    resources.callback(stop_processes, processes)
    for index, process in enumerate(processes):
        process_name = (
            "workload"
            if plan.processes == 1
            else f"workload:{plan.cid_start + index}"
        )
        owned_processes[process_name] = process.pid
    process_collector = ProcessGroupCollector(owned_processes) if owned_processes else None
    owners = dict(cluster.owners) if cluster else {}
    owners.update({("bots", plan.cid_start + i): p.pid for i, p in enumerate(processes)})
    watcher_collector = WatcherCollector(
        args.tools_root, args.watcher_timeout, admin_token, owners=owners,
        machine_pid=cluster.machine_pid if cluster else args.external_machine_pid,
    )
    resources.callback(watcher_collector.close)
    events_path = output / "raw.jsonl"
    readiness_failure: WorkloadReadinessError | None = None
    with JsonlRecorder(events_path, run_id, scenario["name"]) as recorder:
        try:
            def record_login(target, values):
                for field, value in values.items():
                    if type(value) in (int, float):
                        recorder.record_sample("login", watcher_instance(target), f"{target.path}/{field}",
                                               value, watcher_unit(field) or "count")

            watcher_targets = wait_for_workload_ready(
                processes, watcher_collector, plan.targets, args.workload_ready_timeout,
                dict(scenario.get("readiness", {})), scenario["bots"], cluster, args.watcher_concurrency,
                task.check, record_login if scenario.get("measure_login") else None,
            )
            if scenario.get("measure_login"):
                recorder.record_sample("runner", "workload", "login.readySeconds",
                                       time.monotonic() - workload_started, "seconds")
            # 小场景也要检查所有本轮进程；外部集群只检查用户授权的目标。
            health_targets = [WatcherTarget(f"{name.upper()}_TYPE", "", 0, "root/runtime", f"{name}#{cid}")
                              for name, cid in owners]
            health_targets = watcher_collector.resolve_owned(health_targets, time.monotonic() + args.watcher_timeout)
            if args.external:
                health_targets.extend(t for t in watcher_targets if t.component_type != "BOTS_TYPE")
            initial = runtime_snapshot(watcher_collector, health_targets, args.watcher_concurrency, task.check)
            conditions.update(detect_build(initial, args.build_config))
            conditions["runtime_components"] = sorted(initial)
            publish(output / "environment.json", conditions)
            task.update("WARMUP")
            wait_for_warmup(
                processes,
                max(float(scenario.get("warmup_seconds", 0.0)), 0.0),
                cluster,
                task.check,
            )
            measure(args, task, recorder, plan, processes, cluster, process_collector,
                    watcher_collector, watcher_targets)
            task.check()
            if cluster:
                cluster.assert_running("measurement end")
            final = runtime_snapshot(watcher_collector, health_targets, args.watcher_concurrency, task.check)
            record_health(recorder, initial, final, args.external)
        except WorkloadReadinessError as exc:
            readiness_failure = exc
            recorder.record(
                "runner",
                "workload",
                "readiness.failure.count",
                1,
                "count",
                {"kind": "counter", "error": type(exc).__name__},
            )
            for metric, value in sorted(exc.observed.items()):
                if isinstance(value, (int, float)):
                    recorder.record_sample("readiness", "workload", metric, value, watcher_unit(metric))
            if process_collector:
                record_process_samples(recorder, process_collector)
        finally:
            resources.close()
            recorder.flush()
    if readiness_failure is not None:
        return {"phase": "readiness", "message": str(readiness_failure)}
    return None
