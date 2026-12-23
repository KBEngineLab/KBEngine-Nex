"""从完整采样判定质量，摘要裁剪不影响质量门。"""

from __future__ import annotations

from typing import Any


HEALTH_COUNTERS = ("unknownMessages", "sendBackpressure", "sendFailures", "pythonExceptions")


def health_phases(instance: str, external: bool) -> tuple[str, ...]:
    return ("after_readiness",) if external and not instance.startswith("bots#") else ("startup", "after_readiness")


def sample_threshold_violations(
    samples: dict[str, dict[str, Any]],
    thresholds: dict[str, Any],
    *,
    diagnostic_defaults: bool = False,
) -> list[dict[str, Any]]:
    """Evaluate the same observed sample limits for quality and diagnostics."""
    defaults = {
        "script_p99_max_ms": 10.0,
        "witness_queue_p95_max": 100.0,
        "queued_segments_p95_max": 128.0,
        "growth_bytes_per_second_max": 1048576.0,
    }
    violations = []
    for name, row in samples.items():
        if name.endswith("/scriptCall/latency/p99Micros"):
            key, category, value, unit = "script_p99_max_ms", "python", row.get("last"), "ms"
            value = value / 1000.0 if value is not None else None
        elif name.endswith(("/dirtyQueued", "/volatileQueued", "/structuralQueued")):
            key, category, value, unit = "witness_queue_p95_max", "aoi", row.get("p95"), "count"
        elif name.endswith(("/queuedSegments", "/kcpQueuedSegments")):
            key, category, value, unit = "queued_segments_p95_max", "network", row.get("p95"), "count"
        elif name.endswith(".memory.private") and row.get("count", 0) >= 60:
            key, category = "growth_bytes_per_second_max", "memory"
            value, unit = row.get("growth_bytes_per_second"), "bytes/s"
        else:
            continue

        default = defaults[key] if diagnostic_defaults else 0.0
        limit = float(thresholds.get(key, default))
        if value is not None and limit > 0 and value > limit:
            violations.append({
                "category": category,
                "metric": name,
                "observed": value,
                "limit": limit,
                "unit": unit,
            })
    return violations


def check_workload(summary: dict, scenario: dict, thresholds: dict) -> None:
    """需要完整阶段数据和计数器差值的检查，在裁剪报告之前执行。"""
    blockers = summary["quality"]["blockers"]
    required_samples = scenario.get("required_watcher_samples")
    if "required_watcher_samples" in scenario:
        if not isinstance(required_samples, list) or not required_samples:
            blockers.append("missing required Watcher sample contract")
    if isinstance(required_samples, list) and required_samples:
        operation_counters = summary.get("operation_counters", {})
        seen = set()
        cellapp_requirements = []
        for requirement in required_samples:
            if not isinstance(requirement, dict):
                blockers.append("invalid required Watcher sample contract")
                continue
            instance, path, metric = (requirement.get(key) for key in ("instance", "path", "metric"))
            if not all(isinstance(value, str) and value for value in (instance, path, metric)):
                blockers.append("invalid required Watcher sample contract")
                continue
            sample_key = f"watcher.{instance}.{metric}"
            operation = f"watcher:{instance}:{path}"
            identity = (sample_key, operation)
            if identity in seen:
                blockers.append(f"duplicate required Watcher sample contract: {sample_key}")
                continue
            seen.add(identity)
            if metric == "root/witness/active" and instance.startswith("cellapp#"):
                cellapp_requirements.append((instance, path))
            due = int(operation_counters.get(operation, {}).get("schedule.due.count", 0))
            observed = summary.get("samples", {}).get(sample_key, {}).get("count", 0)
            if due <= 0 or observed != due:
                blockers.append(
                    f"incomplete steady Watcher samples: {sample_key} observed={observed}, due={due}"
                )

        if len(cellapp_requirements) > 1:
            due_counts = [
                int(operation_counters.get(
                    f"watcher:{instance}:{path}", {}
                ).get("schedule.due.count", 0))
                for instance, path in cellapp_requirements
            ]
            aggregate_count = summary.get("samples", {}).get(
                "aggregate.cellapp.root/witness/active", {}
            ).get("count", 0)
            if not due_counts or min(due_counts) <= 0 or len(set(due_counts)) != 1 or aggregate_count != due_counts[0]:
                blockers.append("incomplete per-round CellApp Witness aggregate")
    if ("root/witness/active" in scenario.get("readiness", {})
            and len(scenario.get("watcher_component_ids", {}).get("cellapp", [])) > 1
            and "aggregate.cellapp.root/witness/active" not in summary["samples"]):
        blockers.append("no complete CellApp Witness sample")
    if scenario.get("measure_login"):
        login = summary["login"]
        minimum = thresholds.get("success_rate_min_percent", 99.0)
        if any(value is None for value in login.values()):
            blockers.append("incomplete login measurements")
        elif (login["successes"] < scenario["configured_bots"] or
              login["attempts"] != login["successes"] + login["failures"] or
              login["failures"] != login["login_rejected"] + login["base_rejected"] + login["transport_errors"]):
            blockers.append("incomplete login attempts or successes")
        elif login["success_rate_percent"] < minimum:
            blockers.append(f"login success rate below {minimum:g}%")
    for key, row in summary["samples"].items():
        if "/pythonLatency/control/" in key and key.endswith(("/timeouts", "/invalidResponses", "/invalidTimestamps")):
            if row["max"] > 0:
                blockers.append(f"{key}={row['max']:g}")
    for suffix in scenario.get("require_activity", []):
        if not any(key.endswith(suffix) and (row.get("delta") or 0) > 0 for key, row in summary["samples"].items()):
            blockers.append(f"no measured activity for {suffix}")
    if blockers:
        summary["quality"]["status"] = "BLOCKER"


def evaluate_quality(
    summary: dict[str, Any],
    thresholds: dict[str, Any],
    readiness: dict[str, Any],
    configured_bots: int,
    workload_processes: int = 1,
) -> dict[str, Any]:
    """按观测结果分类；没有请求事件时明确保持 UNKNOWN，而不是伪造成功率。"""
    blockers: list[str] = []
    slow: list[str] = []
    request_result = summary.get("requests", {})
    workload_requests = summary.get("request_scopes", {}).get("workload", {})
    minimum_success = float(thresholds.get("success_rate_min_percent", 99.0))
    workload_total = int(workload_requests.get("total", 0))
    workload_success_rate = (
        float(workload_requests.get("success", 0)) / workload_total * 100.0
        if workload_total else None
    )
    if workload_total and workload_success_rate < minimum_success:
        blockers.append(f"request success rate below {minimum_success:.3f}%")
    quality_counters = summary.get("counters", {})
    process_exits = int(quality_counters.get("process.exit.count", 0))
    if process_exits > 0:
        blockers.append(f"workload process exits={process_exits}")
    readiness_failures = int(summary.get("counters", {}).get("readiness.failure.count", 0))
    if readiness_failures > 0:
        blockers.append(f"workload readiness failures={readiness_failures}")
    max_protocol_errors = int(thresholds.get("max_protocol_errors", 0))
    protocol_errors = quality_counters.get("runtime.unknownMessages", 0) + quality_counters.get("protocol.error.count", 0)
    if protocol_errors > max_protocol_errors:
        blockers.append(f"protocol errors={protocol_errors} > {max_protocol_errors}")
    max_destroyed = int(thresholds.get("max_unexpected_entity_destroyed", 0))
    destroyed = sum(value for metric, value in summary.get("counters", {}).items() if "destroy" in metric.lower())
    destroyed += sum(
        int(values["max"])
        for metric, values in summary.get("samples", {}).items()
        if "destroy" in metric.lower()
    )
    if destroyed > max_destroyed:
        blockers.append(f"destroyed entities={destroyed} > {max_destroyed}")
    network_errors = sum(
        int(values["max"])
        for metric, values in summary.get("samples", {}).items()
        if "networkerrors" in metric.lower()
    )
    if network_errors > 0:
        blockers.append(f"Bots network errors={network_errors}")
    control_plane_failures = int(summary.get("request_scopes", {}).get("control_plane", {}).get("failures", 0))
    if control_plane_failures > 0:
        slow.append(f"Watcher control-plane request failures={control_plane_failures}")
    for metric in ("runtime.sendFailures", "runtime.pythonExceptions"):
        value = int(quality_counters.get(metric, 0))
        if value > 0:
            blockers.append(f"{metric}={value}")
    for metric, expected in readiness.items():
        matches = [
            (name, values)
            for name, values in summary.get("samples", {}).items()
            if name.endswith(metric)
        ]
        if metric == "root/witness/active" and len(matches) > 1:
            totals = [item for item in matches if item[0] == f"aggregate.cellapp.{metric}"]
            if totals:
                matches = totals
        if not matches:
            blockers.append(f"readiness metric was not sampled: {metric}")
            continue
        bot_owners = [name for name, _ in matches if name.startswith(("watcher.bots#", "watcher.bots."))]
        if bot_owners and len(bot_owners) != workload_processes:
            blockers.append(f"incomplete Bots samples for {metric}: {len(bot_owners)}/{workload_processes}")

        for name, values in matches:
            # `$bots` 在 CellApp 等服务端组件上表示跨组件总和；直方图已经丢失同一
            # 采样周期的组件身份，不能再把单个 CellApp 的 0 误判为总量下降。
            bots_instance = name.startswith(("watcher.BOTS_TYPE.", "watcher.bots.", "watcher.bots#"))
            if (
                len(matches) > 1 and name.startswith("watcher.") and not bots_instance
                and (expected == "$bots" or (isinstance(expected, dict) and set(expected) == {"min"}))
            ):
                # 服务端 readiness 由控制器跨进程聚合；稳态样本保留进程局部值，
                # 因此全局下限不能再次套用到每个 CellApp/BaseApp。
                continue
            # 只均分 Bots 进程的并发数。单 CellApp 的 Witness 和控制器观测均为全量。
            expected_value = (
                configured_bots // workload_processes
                if expected == "$bots" and bots_instance and workload_processes > 1
                else configured_bots if expected == "$bots" else expected
            )
            if isinstance(expected_value, dict) and set(expected_value) == {"min"}:
                minimum_expected = expected_value["min"]
                if not isinstance(minimum_expected, (int, float)):
                    blockers.append(f"invalid readiness minimum: {metric} expected={minimum_expected!r}")
                elif values["min"] < minimum_expected:
                    blockers.append(
                        f"readiness metric dropped: {name} min={values['min']}, expected>={minimum_expected}"
                    )
            elif values["min"] != expected_value or values["max"] != expected_value:
                blockers.append(
                    f"readiness changed: {name} min={values['min']}, max={values['max']}, expected={expected_value}"
                )

    request_limit = float(thresholds.get("request_latency_p99_max_ms", 0.0))
    watcher_limit = float(thresholds.get("watcher_latency_p99_max_ms", request_limit))
    for operation, values in summary.get("latency", {}).items():
        p99_limit = watcher_limit if operation.startswith("watcher:") else request_limit
        if p99_limit > 0 and values["p99_ms"] > p99_limit:
            slow.append(f"{operation} p99={values['p99_ms']:.2f}ms > {p99_limit:.2f}ms")
    tick_limit = float(thresholds.get("tick_p99_max_ms", 0.0))
    if tick_limit > 0:
        for name, values in summary.get("samples", {}).items():
            metric_leaf = name.rsplit("/", 1)[-1].lower()
            # 累计 tickMaxMicros 包含就绪与预热阶段，不能伪装成测量窗口分位数；质量门只读取逐次 Tick 样本。
            is_tick_sample = "tick" in name.lower() and metric_leaf in ("lastmicros", "ticklastmicros")
            if is_tick_sample and values.get("unit") == "micros" and values["p99"] / 1000.0 > tick_limit:
                slow.append(f"{name} p99={values['p99'] / 1000.0:.2f}ms > {tick_limit:.2f}ms")

    owned_cpu_limit = float(thresholds.get("owned_cpu_p95_max_percent", 0.0))
    owned_cpu = summary.get("samples", {}).get("process.owned-total.cpu.percent")
    if owned_cpu_limit > 0 and owned_cpu and float(owned_cpu["p95"]) > owned_cpu_limit:
        slow.append(
            "owned process CPU "
            f"p95={float(owned_cpu['p95']):.2f}% > {owned_cpu_limit:.2f}% "
            "(local capacity saturated)"
        )

    for violation in sample_threshold_violations(summary.get("samples", {}), thresholds):
        slow.append(
            f"{violation['metric']}={violation['observed']:.2f} {violation['unit']} "
            f"> {violation['limit']:.2f} {violation['unit']}"
        )

    status = "BLOCKER" if blockers else "SLOW" if slow else "PASS"
    if not request_result.get("total", 0) and not blockers and not slow:
        status = "UNKNOWN"
    return {"status": status, "blockers": blockers, "slow": slow}
