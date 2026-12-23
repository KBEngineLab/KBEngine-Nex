"""从同一份原始流生成分层报告。裁剪只发生在质量判定之后。"""

from __future__ import annotations

from datetime import datetime
import json
from pathlib import Path
from typing import Any

from .diagnose import diagnose
from .metrics import build_summary, load_events
from .quality import check_workload
from ..core.environment import fingerprint
from ..core.workspace import publish, read_json


TRANSFER_FIELDS = {"attempts": "attempts", "successes": "successes", "failures": "failures",
                   "snapshot_bytes": "snapshotBytes", "elapsed_us": "elapsedMicros"}
COUNTERS = ("/retransmissions", "/kcpRetransmissions", "/migrationCallbackCalls", "/enterCount",
            "/leaveCount", "/pythonLatency/control/successes", "/timeouts", "/invalidResponses",
            "/invalidTimestamps") + tuple(f"/transfers/{kind}/{field}" for kind in ("teleport", "handoff")
                                         for field in TRANSFER_FIELDS.values())
MEMORY = (".memory.private", ".memory.working_set")
SUMMARY_BUDGET = 48 * 1024


def compact_size(value) -> int:
    return len(json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))


def limit_summary(brief: dict, readiness: dict) -> None:
    # 大拓扑重复生成许多进程行。只缩减默认展示范围，保留质量门与诊断证据。
    if compact_size(brief) < SUMMARY_BUDGET:
        return
    rows = brief["samples"]
    brief["samples"] = {}
    # 大量组件同时异常时，诊断和质量原因本身也可能超出预算。完整数据可从原始流重建。
    quality = brief.get("quality", {}).copy()
    if quality:
        brief["quality"] = quality
    for owner, key in ((brief, "diagnostics"), (quality, "blockers"), (quality, "slow")):
        items = owner.get(key, [])
        if compact_size(items) > 12 * 1024:
            kept = []
            size = 0
            for item in items:
                size += compact_size(item) + 1
                if size > 12 * 1024:
                    break
                kept.append(item)
            owner[key] = kept
            owner["omitted_" + key] = len(items) - len(kept)
    # 自定义事件可能带来大量计数器。只在元数据本身将耗尽预算时裁剪。
    if compact_size(brief) > SUMMARY_BUDGET - 1024:
        for key in ("counters", "phase_counters"):
            values = brief.get(key, {})
            if compact_size(values) > 3072:
                kept = {}
                size = 2
                for name, value in values.items():
                    entry_size = compact_size({name: value})
                    if size + entry_size <= 3072:
                        kept[name] = value
                        size += entry_size
                brief[key] = kept
                brief["omitted_" + key] = len(values) - len(kept)
    remaining = SUMMARY_BUDGET - compact_size(brief) - 96
    evidence = {item["metric"] for item in brief["diagnostics"]}

    def priority(key: str) -> int:
        if key in evidence or key.startswith("process.owned-total."):
            return 0
        if key.endswith(tuple(readiness) + ("/p99Micros", "/tickLastMicros", "/tick/lastMicros")):
            return 1
        if key.endswith((".cpu.percent", ".memory.private", *COUNTERS)):
            return 2
        return 3

    for key in sorted(rows, key=priority):
        size = compact_size({key: rows[key]})
        if size <= remaining:
            brief["samples"][key] = rows[key]
            remaining -= size
    brief["omitted_samples"] = len(rows) - len(brief["samples"])


def compact_samples(samples: dict, readiness: dict) -> dict:
    selected = {}
    for key, row in samples.items():
        fields = ()
        if "/sampling/" in key:
            continue
        if key.endswith(".cpu.percent"):
            fields = ("mean", "p95", "max")
        elif key.endswith(MEMORY):
            fields = ("mean", "p50", "p95", "max", "growth_bytes_per_second")
        elif key.endswith(("/tickLastMicros", "/tick/lastMicros")):
            fields = ("p50", "p95", "p99", "max", "p999")
        elif "/latency/" in key or "/pythonLatency/roundTrip/" in key:
            if key.endswith(("/count", "/p50Micros", "/p95Micros", "/p99Micros", "/p999Micros", "/maxMicros")):
                fields = ("last",)
        elif "/rates/" in key:
            fields = ("mean", "p95", "max")
        elif key.endswith(("/entitiesSize", "/aoiRelations/total", "/viewEntities", "/dirtyQueued",
                           "/volatileQueued", "/structuralQueued", "/queuedSegments", "/kcpQueuedSegments")):
            fields = ("min", "mean", "p95", "max")
        elif key.endswith(COUNTERS):
            fields = ("last", "delta", "per_second")
        elif key.endswith(("/clientsTotal", "/clientsTcp", "/clientsKcp", "/clientsStatePlay",
                            "/clientsDestroyed", "/networkErrors", "/witness/active", *readiness)):
            fields = ("min", "max", "last")
        if fields:
            values = {field: row.get(field) for field in ("count", "unit", *fields)}
            if "p999" in values and row["sampled"] < 10000:
                values["p999"] = None
            selected[key] = values
    return selected


def derive(samples: dict) -> None:
    for key, row in samples.items():
        if not key.endswith(MEMORY + COUNTERS):
            continue
        seconds = (datetime.fromisoformat(row["last_at"]) - datetime.fromisoformat(row["first_at"])).total_seconds()
        delta = row["last"] - row["first"]
        if key.endswith(MEMORY):
            row["growth_bytes_per_second"] = delta / seconds if seconds > 0 else None
        else:
            row["delta"] = delta if seconds > 0 and delta >= 0 else None
            row["per_second"] = delta / seconds if row["delta"] is not None else None


def login_summary(samples: dict, processes: int) -> dict:
    # 就绪期间反复读取同一组累计值。每个进程只取最后一份，分位数保留最慢进程的值。
    snapshots = {}
    for key, row in samples.items():
        if key.startswith("login.") and ".root/bots/login/" in key:
            instance, field = key.split(".root/bots/login/", 1)
            snapshots.setdefault(instance, {})[field] = row["last"]

    def combine(field, operation=sum):
        values = [row.get(field) for row in snapshots.values()]
        return operation(values) if len(values) == processes and None not in values else None

    attempts = combine("attempts")
    successes = combine("successes")
    ready = samples.get("runner.workload.login.readySeconds", {}).get("last")
    result = {
        "attempts": attempts, "successes": successes, "failures": combine("failures"),
        "login_rejected": combine("loginRejected"), "base_rejected": combine("baseRejected"),
        "transport_errors": combine("transportErrors"), "samples": combine("samples"),
        "success_rate_percent": 100 * successes / attempts if attempts and successes is not None else None,
        "ready_seconds": ready,
        "ready_per_second": successes / ready if ready and successes is not None else None,
    }
    for percentile in ("p50", "p95", "p99"):
        micros = combine(percentile + "Micros", max)
        result[f"max_process_{percentile}_ms"] = (
            micros / 1000 if micros is not None and combine("samples", min) else None
        )
    return result


def transfer_summary(samples: dict, cellapps: int) -> dict:
    # 只合并同类源端的稳态差值。单样本、缺进程、计数回退都不能解释为无迁移。
    result = {}
    for kind in ("teleport", "handoff"):
        for label, field in TRANSFER_FIELDS.items():
            suffix = f".root/transfers/{kind}/{field}"
            values = [row.get("delta") for key, row in samples.items()
                      if key.startswith(("watcher.cellapp.", "watcher.cellapp#")) and key.endswith(suffix)]
            result[f"{kind}_{label}"] = sum(values) if len(values) == cellapps and None not in values else None
    return result


def result_for(full: dict, scenario: dict, status: str, output: Path) -> dict:
    samples = full["samples"]
    ids = scenario.get("watcher_component_ids", {})
    processes = scenario.get("effective_workload_processes", 1)

    def aggregate(prefix, suffix, field, expected, *, total=False):
        values = [v.get(field) for k, v in samples.items()
                  if k.startswith((prefix + ".", prefix + "#", prefix + ":")) and k.endswith(suffix)]
        if len(values) != expected or not values or None in values:
            return None
        return sum(values) if total else max(values)

    def bots(metric, field="last"):
        return aggregate("watcher.bots", "/" + metric, field, processes, total=True)

    def milliseconds(value):
        return value / 1000 if value is not None else None

    def activity(suffix):
        values = [row.get("delta") for key, row in samples.items() if key.endswith(suffix)]
        return sum(values) if values and None not in values else None

    cpu = {"owned_total_p95_percent": samples.get("process.owned-total.cpu.percent", {}).get("p95")}
    tick = {}
    for component in ("baseapp", "cellapp"):
        count = len(ids.get(component, [0]))
        cpu[f"{component}_max_p95_percent"] = aggregate(
            "process.cluster:" + component, ".cpu.percent", "p95", count)
        tick[f"{component}_max_process_p99_ms"] = (
            milliseconds(aggregate("watcher." + component, "/gameTick/latency/p99Micros", "last", count))
            if scenario.get("performance_probes_enabled", True) else None
        )
    private = samples.get("process.owned-total.memory.private", {}).get("max")
    witnesses = samples.get("aggregate.cellapp.root/witness/active")
    result = {
        "schema_version": 1, "run_id": full["run_id"], "scenario": full["scenario"],
        "status": status, "quality": full["quality"], "output": str(output),
        "workload": {"bots": scenario.get("configured_bots"), "online": bots("clientsTotal"),
                     "transport": scenario.get("effective_bots_transport"),
                     "baseapps": len(ids.get("baseapp", [])) or None, "cellapps": len(ids.get("cellapp", [])) or None,
                     "duration_seconds": scenario.get("duration_seconds")},
        "cpu": cpu, "memory": {"private_total_peak_mib": private / 2**20 if private is not None else None},
        "tick": tick,
        "login": full["login"], "transfers": full["transfers"],
        "network": {"errors": bots("networkErrors"), "clients_destroyed": bots("clientsDestroyed")},
        "aoi": {"active_witnesses": witnesses["last"] if witnesses else aggregate(
                    "watcher.cellapp", "/witness/active", "last", len(ids.get("cellapp", [0])), total=True),
                "relations_peak_per_cell": (aggregate("watcher.cellapp", "/aoiRelations/total", "max",
                                                       len(ids.get("cellapp", [0])))
                                            if scenario.get("performance_probes_enabled", True) else None)},
        "activity": {suffix: activity(suffix) for suffix in scenario.get("require_activity", [])},
        "runtime": {key.removeprefix("runtime."): value for key, value in full["counters"].items()
                    if key.startswith("runtime.")},
        "watcher_requests": full["request_scopes"].get("control_plane"),
        "business_requests": full["request_scopes"].get("workload"),
        "python_probe": {"successes": bots("pythonLatency/control/successes", "delta"),
                         "timeouts": bots("pythonLatency/control/timeouts", "delta"),
                         "max_process_p99_ms": milliseconds(aggregate(
                             "watcher.bots", "/pythonLatency/roundTrip/p99Micros", "last", processes))},
        "bottlenecks": sorted({issue["category"] for issue in full["diagnostics"]}),
        "artifacts": {"summary": "summary.json", "report": "report.md", "raw": "raw.jsonl"},
    }
    if "failure" in full:
        result["failure"] = full["failure"]
    if compact_size(result["quality"]) > 1024:
        # 数十个副本可能触发同一规则。AI 首读只取前几项，完整原因仍在摘要中。
        quality = result["quality"].copy()
        for group in ("blockers", "slow"):
            quality[group + "_count"] = len(quality[group])
            quality[group] = [reason[:240] for reason in quality[group][:3]]
        result["quality"] = quality
    return result


def generate(output: Path, detailed: bool, run_id: str, name: str, status="COMPLETED", failure=None) -> dict:
    scenario_path = output / "scenario.json"
    environment_path = output / "environment.json"
    integrity_errors = []
    scenario = read_json(scenario_path) if scenario_path.exists() else {}
    environment = read_json(environment_path) if environment_path.exists() else {}
    if (environment and scenario and "scenario_sha256" in environment
            and environment["scenario_sha256"] != fingerprint(scenario)):
        raise ValueError("场景快照已变化，无法按原条件重建报告")
    raw = output / "raw.jsonl"
    if status == "COMPLETED":
        if not scenario_path.is_file():
            integrity_errors.append("missing scenario snapshot")
        if not environment_path.is_file():
            integrity_errors.append("missing environment snapshot")
        if not raw.is_file():
            integrity_errors.append("missing raw metric stream")
        required_scenario = ("name", "configured_bots", "effective_workload_processes",
                             "effective_workload_cids", "effective_bots_transport", "duration_seconds",
                             "watcher_component_ids", "watcher_targets", "readiness",
                             "required_watcher_samples")
        for key in required_scenario:
            if key not in scenario:
                integrity_errors.append(f"missing scenario field: {key}")
        if type(scenario.get("configured_bots")) is not int or scenario.get("configured_bots", 0) < 1:
            integrity_errors.append("invalid configured Bots count")
        if type(scenario.get("effective_workload_processes")) is not int or scenario.get(
                "effective_workload_processes", 0) < 1:
            integrity_errors.append("invalid workload process count")
        if scenario.get("name") != name:
            integrity_errors.append("scenario name does not match run")
        if not isinstance(scenario.get("required_watcher_samples"), list) or not scenario.get(
                "required_watcher_samples"):
            integrity_errors.append("missing required Watcher sample contract")
        if not isinstance(environment.get("thresholds"), dict):
            integrity_errors.append("missing threshold snapshot")
        runtime_components = environment.get("runtime_components")
        if not isinstance(runtime_components, list) or not runtime_components or any(
                not isinstance(item, str) or not item for item in runtime_components):
            integrity_errors.append("missing runtime component snapshot")
        if not isinstance(environment.get("scenario_sha256"), str):
            integrity_errors.append("missing scenario fingerprint")
        for key in ("assets_sha256", "settings_sha256"):
            if not isinstance(environment.get(key), str) or not environment.get(key):
                integrity_errors.append(f"missing environment field: {key}")
        if environment.get("build") not in ("Release", "Debug"):
            integrity_errors.append("unknown runtime build")
        if not isinstance(environment.get("topology"), dict):
            integrity_errors.append("missing environment topology")
        for key in ("bots", "workload_processes"):
            expected = scenario.get("configured_bots" if key == "bots" else "effective_workload_processes")
            if environment.get(key) != expected:
                integrity_errors.append(f"environment {key} does not match scenario")
        if environment.get("duration_seconds") != scenario.get("duration_seconds"):
            integrity_errors.append("environment duration does not match scenario")
        if environment.get("workload") not in ("local", "external"):
            integrity_errors.append("invalid environment workload mode")
    if not raw.exists() and status != "COMPLETED":
        raw.touch()
    readiness = scenario.get("readiness", {})
    thresholds = environment.get("thresholds", {})
    runtime_components = environment.get("runtime_components")
    full = build_summary(load_events(raw) if raw.is_file() else (), thresholds, readiness, scenario.get("configured_bots", 0),
                         scenario.get("effective_workload_processes", 1),
                         runtime_components=runtime_components,
                         external=environment.get("workload") == "external")
    if ((full.get("run_id") and full["run_id"] != run_id)
            or (full.get("scenario") and full["scenario"] != name)):
        raise ValueError("原始采样与运行清单不匹配")
    if status == "COMPLETED" and not full.get("run_id"):
        integrity_errors.append("raw metric stream has no events")
    full.setdefault("run_id", run_id)
    full.setdefault("scenario", name)
    if failure:
        full["failure"] = failure
        if status == "CANCELLED":
            full["quality"] = {"status": "UNKNOWN", "blockers": [], "slow": []}
        else:
            full["quality"]["status"] = "BLOCKER"
            full["quality"]["blockers"].append(f"failed during {failure['phase']}")
    derive(full["samples"])
    full["login"] = (login_summary(full["samples"], scenario.get("effective_workload_processes", 1))
                     if scenario.get("measure_login") else {})
    full["transfers"] = (transfer_summary(full["samples"], len(scenario.get("watcher_component_ids", {}).get("cellapp", [0])))
                         if scenario.get("performance_probes_enabled") and
                         any(":root/transfers/" in spec for spec in scenario.get("watcher_targets", [])) else {})
    if status == "COMPLETED":
        check_workload(full, scenario, thresholds)
        if integrity_errors:
            full["quality"]["status"] = "BLOCKER"
            full["quality"]["blockers"].extend(integrity_errors)
    full["diagnostics"] = diagnose(full["samples"], thresholds, environment.get("logical_cpus"))
    full["schema_version"] = 2
    full["status"] = status
    result = result_for(full, scenario, status, output)
    if detailed:
        publish(output / "summary.full.json", full, compact=True)
    brief = {k: v for k, v in full.items() if k not in ("latency", "operation_counters", "labels", "gauges")}
    brief["samples"] = compact_samples(full["samples"], readiness)
    limit_summary(brief, readiness)
    write_report(brief, output / "summary.json", output / "report.md")
    publish(output / "result.json", result)
    return result


def write_report(summary: dict[str, Any], json_path: Path, markdown_path: Path) -> None:
    publish(json_path, summary, compact=True)
    lines = [
        "# KBE Performance Report",
        "",
        f"- Run: `{summary.get('run_id', '')}`",
        f"- Scenario: `{summary.get('scenario', '')}`",
        "",
        "## Requests by scope",
        "",
        "| Scope | Total | Success | Failures |",
        "| --- | ---: | ---: | ---: |",
    ]
    for scope, row in summary["request_scopes"].items():
        lines.append(f"| {scope} | {row['total']} | {row['success']} | {row['failures']} |")
    for group, title in (("login", "Login"), ("transfers", "CellApp Transfers")):
        if summary[group]:
            lines.extend(["", f"## {title}", "", "| Metric | Value |", "| --- | ---: |"])
            for metric, value in summary[group].items():
                text = f"{value:.6g}" if value is not None else "n/a"
                lines.append(f"| `{metric}` | {text} |")
    lines.extend(["", "## Quality", "", f"- Status: `{summary.get('quality', {}).get('status', 'UNKNOWN')}`"])
    if summary.get("failure"):
        lines.append(f"- Failure phase: `{summary['failure'].get('phase', '')}`")
        lines.append(f"- Failure: {summary['failure'].get('message', '')}")
    for item in summary.get("quality", {}).get("blockers", []):
        lines.append(f"- BLOCKER: {item}")
    for item in summary.get("quality", {}).get("slow", []):
        lines.append(f"- SLOW: {item}")
    lines.extend(["", "## Diagnostics", ""])
    for item in summary["diagnostics"]:
        lines.append(f"- {item['metric']} = {item['observed']} ({item['condition']}) {item['suggestion']}")
    omitted = summary.get("omitted_diagnostics", 0) + sum(
        summary["quality"].get(key, 0) for key in ("omitted_blockers", "omitted_slow"))
    if omitted:
        lines.append(f"\n另有 {omitted} 项诊断与质量信息可用 `report --full-report` 查看。")
    if summary.get("omitted_samples"):
        lines.append(f"\n摘要省略了 {summary['omitted_samples']} 个指标，可用 `metrics` 或 `report --full-report` 查询。")
    if summary.get("omitted_counters") or summary.get("omitted_phase_counters"):
        lines.append("\n摘要省略了部分计数器，可用 `report --full-report` 查看。")
    lines.extend(["", "## Samples", "", "| Metric | Statistics | Unit |", "| --- | --- | --- |"])
    for metric, values in summary.get("samples", {}).items():
        stats = ", ".join(f"{key}={value:.6g}" if isinstance(value, (float, int)) else f"{key}=n/a"
                          for key, value in values.items() if key != "unit")
        lines.append(f"| `{metric}` | {stats} | {values['unit']} |")
    lines.extend(["", "## Counters", "", "| Metric | Value |", "| --- | ---: |"])
    for metric, value in summary.get("counters", {}).items():
        lines.append(f"| `{metric}` | {value} |")
    if summary.get("phase_counters"):
        lines.extend(["", "## Phase Counters", "", "| Phase | Metric | Value |", "| --- | --- | ---: |"])
        for phase, counters in summary["phase_counters"].items():
            for metric, value in counters.items():
                lines.append(f"| `{phase}` | `{metric}` | {value} |")
    markdown_path.parent.mkdir(parents=True, exist_ok=True)
    markdown_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
