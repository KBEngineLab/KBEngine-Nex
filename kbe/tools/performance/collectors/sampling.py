"""采样时序、计数器差分及 Watcher 单位归一化。"""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import time
from typing import Callable

from ...server.runtime.process_metrics import ProcessGroupCollector
from ...server.runtime.watcher_client import WatcherCollector, WatcherTarget
from ..analysis.metrics import JsonlRecorder, monotonic_milliseconds
from ..analysis.quality import HEALTH_COUNTERS, health_phases
from ..workloads.bots import first_workload_exit


def watcher_unit(metric: str) -> str:
    lowered = metric.lower()
    if "/cprofiles/" in lowered and lowered.endswith(("lasttime", "sumtime", "lastinttime", "suminttime")):
        return "stamps"
    if lowered.endswith("micros"):
        return "micros"
    if "bytes" in lowered:
        return "bytes"
    if any(token in lowered for token in ("count", "total", "clients", "destroyed", "errors",
                                         "attempts", "successes", "failures")):
        return "count"
    return ""


def watcher_instance(target: WatcherTarget) -> str:
    """使用稳定的组件选择器，避免同类型多实例被提前合并。"""
    return target.component_name or target.component_type


def query_watcher_batch(
    collector: WatcherCollector,
    targets: list[WatcherTarget],
    concurrency: int,
    check_cancelled: Callable[[], None] | None = None,
) -> list[tuple[WatcherTarget, float, float, dict[str, object] | None, Exception | None]]:
    """并行查询相互独立的组件/路径连接，并按输入顺序返回，保证报告可复现。"""
    if not targets:
        return []

    def query_one(
        target: WatcherTarget,
    ) -> tuple[WatcherTarget, float, float, dict[str, object] | None, Exception | None]:
        started = monotonic_milliseconds()
        try:
            if check_cancelled:
                check_cancelled()
            values = collector.query(target, check_cancelled=check_cancelled)
        except (OSError, RuntimeError, TimeoutError, ValueError) as exc:
            return target, started, monotonic_milliseconds(), None, exc
        return target, started, monotonic_milliseconds(), values, None

    worker_count = min(max(int(concurrency), 1), len(targets))
    with ThreadPoolExecutor(max_workers=worker_count) as executor:
        return list(executor.map(query_one, targets))


def record_watcher_samples(
    recorder: JsonlRecorder,
    target: WatcherTarget,
    values: dict[str, object],
    sample_now: float,
    stamps_per_second: dict[tuple[str, str, int], float],
    cprofile_previous: dict[tuple[str, str, int, str], tuple[int, float, float, float]],
    counter_previous: dict[tuple[str, str, int, str], tuple[float, float]] | None = None,
) -> None:
    """记录原始 Watcher 值，并把 cprofile 累计 stamp 归一化为可发布的窗口指标。"""
    instance = watcher_instance(target)
    endpoint = target.component_name or target.host
    endpoint_port = 0 if target.component_name else target.port
    component_key = (target.component_type, endpoint, endpoint_port)
    if target.path.endswith("/stats"):
        stamp_rate = values.get("stampsPerSecond")
        if isinstance(stamp_rate, (int, float)) and stamp_rate > 0:
            stamps_per_second[component_key] = float(stamp_rate)

    stamp_rate = stamps_per_second.get(component_key)
    latency_stat_metrics = {
        "meanMicros",
        "p50Micros",
        "p95Micros",
        "p99Micros",
        "p999Micros",
        "maxMicros",
    }
    has_latency_distribution = "count" in values and any(
        metric in values for metric in latency_stat_metrics
    )
    latency_count = values.get("count") if has_latency_distribution else None
    network_counter_rates = {
        "numPacketsSent": ("packetsSentPerSecond", "packets/s"),
        "numPacketsReceived": ("packetsReceivedPerSecond", "packets/s"),
        "numBytesSent": ("bytesSentPerSecond", "bytes/s"),
        "numBytesReceived": ("bytesReceivedPerSecond", "bytes/s"),
    }
    for metric, value in values.items():
        metric_name = f"{target.path}/{metric}".replace("//", "/")
        if isinstance(value, str):
            if value:
                recorder.record(
                    "watcher",
                    instance,
                    metric_name,
                    value,
                    tags={"kind": "label"},
                )
            continue
        if not isinstance(value, (int, float)):
            continue
        if latency_count == 0 and metric in latency_stat_metrics:
            continue
        if metric in ("p999Micros", "latency/p999Micros") and not values.get(
            metric.replace("p999Micros", "p999Available"), False
        ):
            continue
        recorder.record_sample(
            "watcher",
            instance,
            metric_name,
            value,
            watcher_unit(metric_name),
        )
        rate_definition = network_counter_rates.get(metric) if target.path in (
            "root/network",
            "root/bots/performance",
        ) else None
        if counter_previous is not None and rate_definition is not None:
            counter_key = (*component_key, metric)
            current = (float(value), sample_now)
            previous_counter = counter_previous.get(counter_key)
            counter_previous[counter_key] = current
            if previous_counter is not None and current[0] >= previous_counter[0]:
                elapsed = max(current[1] - previous_counter[1], 1e-6)
                recorder.record_sample(
                    "watcher",
                    instance,
                    f"{target.path}/rates/{rate_definition[0]}",
                    (current[0] - previous_counter[0]) / elapsed,
                    rate_definition[1],
                )
        if stamp_rate and "/cprofiles/" in target.path and metric in (
            "lastTime",
            "sumTime",
            "lastIntTime",
            "sumIntTime",
        ):
            recorder.record_sample(
                "watcher",
                instance,
                f"{target.path}/{metric}Micros",
                float(value) / stamp_rate * 1_000_000.0,
                "micros",
            )

    if not stamp_rate or "/cprofiles/" not in target.path:
        return
    count = values.get("count")
    sum_time = values.get("sumTime")
    sum_int_time = values.get("sumIntTime")
    if not all(isinstance(value, (int, float)) for value in (count, sum_time, sum_int_time)):
        return
    profile_key = (*component_key, target.path)
    current = (int(count), float(sum_time), float(sum_int_time), sample_now)
    previous = cprofile_previous.get(profile_key)
    cprofile_previous[profile_key] = current
    if previous is None:
        return
    delta_count = max(current[0] - previous[0], 0)
    delta_sum_micros = max(current[1] - previous[1], 0.0) / stamp_rate * 1_000_000.0
    delta_self_micros = max(current[2] - previous[2], 0.0) / stamp_rate * 1_000_000.0
    elapsed = max(sample_now - previous[3], 1e-6)
    prefix = f"{target.path}/window"
    recorder.record_sample("watcher", instance, f"{prefix}/callCount", delta_count, "count")
    recorder.record_sample("watcher", instance, f"{prefix}/callsPerSecond", delta_count / elapsed, "count/s")
    recorder.record_sample("watcher", instance, f"{prefix}/totalMicros", delta_sum_micros, "micros")
    recorder.record_sample("watcher", instance, f"{prefix}/selfMicros", delta_self_micros, "micros")
    if delta_count > 0:
        recorder.record_sample("watcher", instance, f"{prefix}/meanMicros", delta_sum_micros / delta_count, "micros")
        recorder.record_sample("watcher", instance, f"{prefix}/meanSelfMicros", delta_self_micros / delta_count, "micros")


def record_process_samples(recorder: JsonlRecorder, collector: ProcessGroupCollector) -> None:
    """记录采集器通过一次系统查询取得的一批进程快照。"""
    samples = collector.sample()
    total_cpu_percent = 0.0
    total_working_set_bytes = 0
    private_bytes = 0
    for process_name, sample in samples.items():
        total_cpu_percent += sample.cpu_percent
        total_working_set_bytes += sample.working_set_bytes
        recorder.record_sample("process", process_name, "cpu.percent", sample.cpu_percent, "%")
        recorder.record_sample("process", process_name, "memory.working_set", sample.working_set_bytes, "bytes")
        if sample.private_bytes is not None:
            private_bytes += sample.private_bytes
            recorder.record_sample("process", process_name, "memory.private", sample.private_bytes, "bytes")
        if sample.peak_working_set_bytes is not None:
            recorder.record_sample(
                "process",
                process_name,
                "memory.working_set_peak",
                sample.peak_working_set_bytes,
                "bytes",
            )
        recorder.record_sample("process", process_name, "threads.active", sample.thread_count, "count")
        if sample.handle_count is not None:
            recorder.record_sample("process", process_name, "handles.active", sample.handle_count, "count")

    recorder.record_sample("process", "owned-total", "processes.active", len(samples), "count")
    if samples and len(samples) == collector.expected_count:
        # 缺少任一进程的数据时，部分合计不能代表整组私有内存。
        if all(sample.private_bytes is not None for sample in samples.values()):
            recorder.record_sample("process", "owned-total", "memory.private", private_bytes, "bytes")
        # 进程级分位数不能相加得到同一时刻的整机占用；在单次 OS 快照内先聚合，
        # 才能区分引擎长尾与压测机自身容量耗尽。
        recorder.record_sample("process", "owned-total", "cpu.percent", total_cpu_percent, "%")
        recorder.record_sample(
            "process", "owned-total", "memory.working_set", total_working_set_bytes, "bytes"
        )


def runtime_snapshot(collector, targets, concurrency, check_cancelled=None):
    # 每个进程只读一次，不把运行信息查询计入测量窗口的延迟分布。
    unique = {}
    for item in targets:
        key = (item.host, item.port)
        unique[key] = WatcherTarget(item.component_type, *key, "root/runtime", item.component_name)
    rows = {}
    for target, _, _, values, error in query_watcher_batch(
            collector, list(unique.values()), concurrency, check_cancelled):
        name = watcher_instance(target)
        if error or not values or type(values.get("pid")) is not int or values["pid"] <= 0 or any(
                type(values.get(key)) is not int or values[key] < 0 for key in HEALTH_COUNTERS):
            raise RuntimeError(f"{name} 缺少 root/runtime 运行信息，请检查引擎版本")
        component, _, cid = name.partition("#")
        if values.get("component") != component or type(values.get("cid")) is not int or (
                cid and int(cid) != values["cid"]):
            raise RuntimeError(f"{name} 的 Watcher 组件类型或 CID 不匹配")
        pid = collector.expected_pid(target)
        if pid is not None and pid != values["pid"]:
            raise RuntimeError(f"{name} 的运行时 PID 与 Machine 注册信息不匹配")
        if name in rows:
            raise RuntimeError(f"{name} 对应多个不同端点")
        rows[name] = values
    return rows


def record_health(recorder, initial, final, external):
    for name, values in final.items():
        if initial[name]["pid"] != values["pid"]:
            raise RuntimeError(f"{name} 在采样期间重启")
        for key in HEALTH_COUNTERS:
            before = initial[name][key]
            if values[key] < before:
                raise RuntimeError(f"{name} 的 {key} 计数器回退")
            # 外部服务的历史错误不属于本轮；本轮自己拉起的进程还需覆盖启动期。
            for phase in health_phases(name, external):
                count = before if phase == "startup" else values[key] - before
                recorder.record("runtime", name, f"runtime.{key}", count, "count",
                                {"kind": "counter", "phase": phase})


def drain_watcher_windows(
    watcher_collector: WatcherCollector,
    watcher_targets: list[WatcherTarget],
    concurrency: int = 1,
    check_cancelled: Callable[[], None] | None = None,
) -> list[tuple[WatcherTarget, Exception]]:
    """丢弃 readiness/warmup 阶段累积的窗口指标，避免启动排队污染稳态 P99。
    readiness 已通过后，控制面超时不能终止健康负载。稳态采样本就按目标隔离
    查询失败，因此窗口清理保持相同边界，并将失败作为指标暴露。
    """
    return [
        (target, error)
        for target, _started, _finished, _values, error in query_watcher_batch(
            watcher_collector, watcher_targets, concurrency, check_cancelled
        )
        if error is not None
    ]


def measure(args, task, recorder, plan, processes, cluster, process_collector,
            watcher_collector, watcher_targets):
    scenario = plan.scenario
    duration = scenario["duration_seconds"]
    interval = args.sample_interval
    watcher_schedule = plan.schedule
    if watcher_collector:
        for target, error in drain_watcher_windows(
            watcher_collector, watcher_targets, args.watcher_concurrency, task.check
        ):
            recorder.record(
                "watcher",
                watcher_instance(target),
                "windowDrain.error.count",
                1,
                "count",
                {"kind": "counter", "error": type(error).__name__},
            )
    watcher_sample_times: dict[tuple[str, str, int, str], float] = {}
    watcher_stamps_per_second: dict[tuple[str, str, int], float] = {}
    cprofile_previous: dict[tuple[str, str, int, str], tuple[int, float, float, float]] = {}
    watcher_counter_previous: dict[
        tuple[str, str, int, str], tuple[float, float]
    ] = {}
    if watcher_collector:
        for target in watcher_targets:
            instance = watcher_instance(target)
            recorder.record_sample(
                "watcher",
                instance,
                f"{target.path}/sampling/configuredIntervalMs",
                watcher_schedule.interval(target) * 1000.0 if watcher_schedule else interval * 1000.0,
                "ms",
            )
            if watcher_schedule is not None:
                recorder.record_sample(
                    "watcher",
                    instance,
                    f"{target.path}/sampling/configuredPhaseOffsetMs",
                    watcher_schedule.phase_offset(target) * 1000.0,
                    "ms",
                )
    task.update("RUNNING", duration_seconds=duration)
    started = time.monotonic()
    if watcher_schedule is not None:
        watcher_schedule.start(started)
    next_sample = started
    while time.monotonic() - started < duration:
        task.check()
        workload_exit = first_workload_exit(processes)
        if workload_exit is not None:
            recorder.record("runner", "workload", "process.exit.count", 1, "count", {"kind": "counter"})
            break
        if cluster is not None:
            cluster.assert_running("measurement")
        if process_collector:
            record_process_samples(recorder, process_collector)
        if watcher_collector:
            sample_now = time.monotonic()
            due_targets: list[WatcherTarget] = []
            for target in watcher_targets:
                instance = watcher_instance(target)
                target_id = (target.component_type, target.host, target.port, target.path)
                operation = f"watcher:{instance}:{target.path}"
                if watcher_schedule is not None and not watcher_schedule.due(target, sample_now):
                    recorder.record(
                        "watcher",
                        instance,
                        "schedule.skipped.count",
                        1,
                        "count",
                        {"kind": "counter", "operation": operation},
                    )
                    continue
                recorder.record(
                    "watcher",
                    instance,
                    "schedule.due.count",
                    1,
                    "count",
                    {"kind": "counter", "operation": operation},
                )
                previous_sample = watcher_sample_times.get(target_id)
                if previous_sample is not None:
                    recorder.record_sample(
                        "watcher",
                        instance,
                        f"{target.path}/sampling/actualIntervalMs",
                        (sample_now - previous_sample) * 1000.0,
                        "ms",
                    )
                watcher_sample_times[target_id] = sample_now
                due_targets.append(target)
                if watcher_schedule is not None:
                    # 查询并发时截止时间必须在投递前统一推进，避免快响应目标改变同轮判断。
                    watcher_schedule.mark_sampled(target, sample_now)

            witnesses = []
            for target, request_started_ms, request_finished_ms, values, error in query_watcher_batch(
                watcher_collector,
                due_targets,
                args.watcher_concurrency,
                task.check,
            ):
                instance = watcher_instance(target)
                operation = f"watcher:{instance}:{target.path}"
                if error is not None:
                    recorder.record_request_latency(
                        "watcher",
                        instance,
                        operation,
                        request_started_ms,
                        request_finished_ms,
                        False,
                        type(error).__name__,
                        float(scenario.get("slow_request_threshold_ms", 0.0)) or None,
                    )
                    recorder.record("watcher", instance, "query.error.count", 1, "count", {"kind": "counter", "error": type(error).__name__})
                else:
                    if target.path == "root/witness" and target.component_type == "CELLAPP_TYPE":
                        if type(values.get("active")) is int:
                            witnesses.append(values["active"])
                        if not scenario.get("performance_probes_enabled"):
                            values = {key: value for key, value in values.items() if key == "active"}
                    recorder.record_request_latency(
                        "watcher",
                        instance,
                        operation,
                        request_started_ms,
                        request_finished_ms,
                        True,
                        slow_threshold_ms=float(scenario.get("slow_request_threshold_ms", 0.0)) or None,
                    )
                    record_watcher_samples(
                        recorder,
                        target,
                        values,
                        sample_now,
                        watcher_stamps_per_second,
                        cprofile_previous,
                        watcher_counter_previous,
                    )
                    query_stats = watcher_collector.last_query_stats(target)
                    if query_stats is not None:
                        recorder.record_sample(
                            "watcher",
                            instance,
                            f"{target.path}/sampling/responseValues",
                            query_stats.value_count,
                            "count",
                        )
                        recorder.record_sample(
                            "watcher",
                            instance,
                            f"{target.path}/sampling/responseBytesEstimated",
                            query_stats.response_bytes_estimated,
                            "bytes_estimated",
                        )
                        recorder.record_sample(
                            "watcher",
                            instance,
                            f"{target.path}/sampling/connectionReused",
                            int(query_stats.connection_reused),
                            "count",
                        )
            # 不能把各 CellApp 在不同时刻的最小值相加，跨进程交接也会改变分布。
            if plan.cellapps > 1 and len(witnesses) == plan.cellapps:
                recorder.record_sample("aggregate", "cellapp", "root/witness/active", sum(witnesses), "count")
        recorder.flush()
        next_sample += interval
        delay = next_sample - time.monotonic()
        if delay > 0:
            task.wait(min(delay, max(0.0, started + duration - time.monotonic())))
        elif delay < -interval:
            next_sample = time.monotonic()
