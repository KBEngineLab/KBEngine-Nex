"""低开销指标记录基础设施。"""

from __future__ import annotations

import json
from collections import Counter, defaultdict
import random
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Iterable, TextIO
from .quality import evaluate_quality, HEALTH_COUNTERS, health_phases

from .. import SCHEMA_VERSION


def utc_timestamp() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


@dataclass
class MetricEvent:
    """一条追加式观测记录。"""

    run_id: str
    scenario: str
    timestamp: str
    component: str
    instance: str
    metric: str
    value: float | int | str
    unit: str = ""
    tags: dict[str, str] = field(default_factory=dict)
    schema_version: int = SCHEMA_VERSION

    def to_dict(self) -> dict[str, Any]:
        # 写入是同步的，事件中只有标量和字符串标签，无需为每条采样深复制标签。
        return vars(self).copy()


class JsonlRecorder:
    """写入紧凑 JSONL，不接触引擎线程。"""

    def __init__(self, path: Path, run_id: str, scenario: str):
        self.path = path
        self.run_id = run_id
        self.scenario = scenario
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._stream: TextIO = path.open("w", encoding="utf-8", newline="\n")

    def record(
        self,
        component: str,
        instance: str,
        metric: str,
        value: float | int | str,
        unit: str = "",
        tags: dict[str, str] | None = None,
    ) -> None:
        event = MetricEvent(
            self.run_id,
            self.scenario,
            utc_timestamp(),
            component,
            instance,
            metric,
            value,
            unit,
            tags or {},
        )
        self._stream.write(json.dumps(event.to_dict(), ensure_ascii=True, separators=(",", ":")))
        self._stream.write("\n")

    def flush(self) -> None:
        self._stream.flush()

    def record_request_latency(
        self,
        component: str,
        instance: str,
        operation: str,
        started_ms: float,
        completed_ms: float,
        success: bool,
        error_code: str = "",
        slow_threshold_ms: float | None = None,
    ) -> None:
        """记录一次请求结果和延迟。"""
        latency = max(completed_ms - started_ms, 0.0)
        tags = {"operation": operation}
        if error_code:
            tags["error_code"] = error_code
        self.record(component, instance, "request.latency", latency, "ms", tags)
        result_metric = "request.success.count" if success else "request.error.count"
        self.record(component, instance, result_metric, 1, "count", {"kind": "counter", **tags})
        if slow_threshold_ms is not None and latency > slow_threshold_ms:
            self.record(component, instance, "request.slow.count", 1, "count", {"kind": "counter", **tags})

    def record_sample(
        self,
        component: str,
        instance: str,
        metric: str,
        value: float | int,
        unit: str = "",
        tags: dict[str, str] | None = None,
    ) -> None:
        """将时间序列样本写入事件流，避免报告只保留最后一次采样值。"""
        sample_tags = {"kind": "sample", **(tags or {})}
        self.record(component, instance, metric, value, unit, sample_tags)

    def close(self) -> None:
        self._stream.close()

    def __enter__(self) -> "JsonlRecorder":
        return self

    def __exit__(self, *_: object) -> None:
        self.close()


class LatencyHistogram:
    """有界采样池，用于估算分位数。"""

    def __init__(self, max_samples: int = 100_000):
        if max_samples < 100:
            raise ValueError("max_samples must be at least 100")
        self.max_samples = max_samples
        self._samples: list[float] = []
        self._ordered = True
        self._random = None
        self.minimum = self.maximum = 0.0
        self.count = 0
        self.total = 0.0

    def observe(self, milliseconds: float) -> None:
        if milliseconds < 0:
            raise ValueError("latency cannot be negative")
        self.count += 1
        self.total += milliseconds
        self.minimum = min(self.minimum, milliseconds) if self.count > 1 else milliseconds
        self.maximum = max(self.maximum, milliseconds)
        self._ordered = False
        if len(self._samples) < self.max_samples:
            self._samples.append(milliseconds)
            return
        # 每条时间序列独立采样，按过滤条件重放也能重现相同的分位数。
        if self._random is None:
            self._random = random.Random(0)
        index = self._random.randrange(self.count)
        if index < self.max_samples:
            self._samples[index] = milliseconds

    def percentile(self, percentile: float) -> float:
        if not self._samples:
            return 0.0
        if not 0 <= percentile <= 100:
            raise ValueError("percentile must be between 0 and 100")
        if not self._ordered:
            self._samples.sort()
            self._ordered = True
        ordered = self._samples
        rank = (len(ordered) - 1) * percentile / 100.0
        lower = int(rank)
        upper = min(lower + 1, len(ordered) - 1)
        return ordered[lower] + (ordered[upper] - ordered[lower]) * (rank - lower)

    def summary(self) -> dict[str, float | int]:
        return {
            "count": self.count,
            "sampled": len(self._samples),
            "p50_ms": self.percentile(50),
            "p95_ms": self.percentile(95),
            "p99_ms": self.percentile(99),
            "p999_ms": self.percentile(99.9),
            "max_ms": self.maximum,
            "mean_ms": self.total / self.count if self.count else 0.0,
            "total_ms": self.total,
        }

    def distribution(self) -> dict[str, float | int]:
        """返回可用于 CPU、字节、计数或时间的单位无关分布。"""
        return {
            "count": self.count,
            "sampled": len(self._samples),
            "p50": self.percentile(50),
            "p95": self.percentile(95),
            "p99": self.percentile(99),
            "p999": self.percentile(99.9),
            "min": self.minimum,
            "max": self.maximum,
            "mean": self.total / self.count if self.count else 0.0,
            "total": self.total,
        }


def monotonic_milliseconds() -> float:
    return time.monotonic_ns() / 1_000_000.0


def load_events(path: Path) -> Iterable[dict[str, Any]]:
    with path.open("r", encoding="utf-8") as stream:
        for line_number, line in enumerate(stream, 1):
            if not line.strip():
                continue
            try:
                event = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"invalid JSONL at line {line_number}: {exc}") from exc
            validate_event(event)
            yield event


def validate_event(event: dict[str, Any]) -> None:
    required = {"schema_version", "run_id", "scenario", "timestamp", "component", "instance", "metric", "value"}
    missing = required.difference(event)
    if missing:
        raise ValueError(f"missing metric fields: {sorted(missing)}")
    if event["schema_version"] != 1:
        raise ValueError(f"unsupported metric schema: {event['schema_version']}")


def build_summary(
    events: Iterable[dict[str, Any]],
    thresholds: dict[str, Any] | None = None,
    readiness: dict[str, Any] | None = None,
    configured_bots: int = 0,
    workload_processes: int = 1,
    *,
    runtime_components: list[str] | None = None,
    external: bool = False,
) -> dict[str, Any]:
    # 按实例和阶段核对原始流，避免某个进程的缺失值被同类组件的零计数掩盖。
    pending = {(instance, phase, f"runtime.{field}")
               for instance in runtime_components or ()
               for phase in health_phases(instance, external) for field in HEALTH_COUNTERS}
    latency: dict[str, LatencyHistogram] = defaultdict(LatencyHistogram)
    samples: dict[str, LatencyHistogram] = defaultdict(LatencyHistogram)
    sample_units: dict[str, str] = {}
    bounds = {}
    counters: Counter[str] = Counter()
    operation_counters: dict[str, Counter[str]] = defaultdict(Counter)
    phase_counters: dict[str, Counter[str]] = defaultdict(Counter)
    request_scopes: dict[str, Counter[str]] = defaultdict(Counter)
    gauges: dict[str, float] = {}
    labels: dict[str, str] = {}
    metadata: dict[str, str] = {}
    for event in events:
        if metadata and (metadata["run_id"] != event["run_id"] or metadata["scenario"] != event["scenario"]):
            raise ValueError("原始采样混入了其他运行或场景")
        metric = str(event["metric"])
        tags = event.get("tags") or {}
        operation = str(tags.get("operation", "default"))
        if metric == "request.latency":
            latency[operation].observe(float(event["value"]))
        elif tags.get("kind") == "sample":
            sample_key = f"{event['component']}.{event['instance']}.{metric}"
            samples[sample_key].observe(float(event["value"]))
            sample_units.setdefault(sample_key, str(event.get("unit", "")))
            # 计数器按实际观测时长差分。原生延迟分位数保留最后一窗，不能二次取分位数。
            edge = bounds.setdefault(sample_key, {"first": event["value"], "first_at": event["timestamp"]})
            edge.update(last=event["value"], last_at=event["timestamp"])
        elif tags.get("kind") == "label":
            labels[f"{event['component']}.{event['instance']}.{metric}"] = str(event["value"])
        elif tags.get("kind") == "counter":
            if runtime_components is not None and event["component"] == "runtime":
                key = (event["instance"], tags.get("phase"), metric)
                if key not in pending or type(event["value"]) is not int or event["value"] < 0:
                    raise ValueError(f"重复或无效的运行时计数: {key}")
                pending.remove(key)
            counters[metric] += int(float(event["value"]))
            if metric in ("request.success.count", "request.error.count", "request.timeout.count"):
                scope = "control_plane" if str(event["component"]).lower() == "watcher" else "workload"
                request_scopes[scope][metric] += int(float(event["value"]))
            if operation != "default":
                operation_counters[operation][metric] += int(float(event["value"]))
            phase = tags.get("phase")
            if phase:
                phase_counters[str(phase)][metric] += int(float(event["value"]))
        elif isinstance(event["value"], (int, float)):
            gauges[f"{event['component']}.{metric}"] = float(event["value"])
        metadata.setdefault("run_id", str(event["run_id"]))
        metadata.setdefault("scenario", str(event["scenario"]))
    success = counters.get("request.success.count", 0)
    failures = counters.get("request.error.count", 0) + counters.get("request.timeout.count", 0)
    total_requests = success + failures
    summary = {
        **metadata,
        "latency": {operation: histogram.summary() for operation, histogram in sorted(latency.items())},
        "samples": {
            name: {**histogram.distribution(), **bounds[name], "unit": sample_units.get(name, "")}
            for name, histogram in sorted(samples.items())
        },
        "counters": dict(sorted(counters.items())),
        "operation_counters": {
            operation: dict(sorted(values.items()))
            for operation, values in sorted(operation_counters.items())
        },
        "phase_counters": {
            phase: dict(sorted(values.items()))
            for phase, values in sorted(phase_counters.items())
        },
        "gauges": dict(sorted(gauges.items())),
        "labels": dict(sorted(labels.items())),
        "requests": {
            "total": total_requests,
            "success": success,
            "failures": failures,
            "success_rate_percent": (success / total_requests * 100.0) if total_requests else 0.0,
        },
        "request_scopes": {
            scope: {
                "success": values.get("request.success.count", 0),
                "failures": values.get("request.error.count", 0) + values.get("request.timeout.count", 0),
                "total": values.get("request.success.count", 0)
                + values.get("request.error.count", 0)
                + values.get("request.timeout.count", 0),
            }
            for scope, values in sorted(request_scopes.items())
        },
    }
    summary["quality"] = evaluate_quality(
        summary,
        thresholds or {},
        readiness or {},
        configured_bots,
        workload_processes,
    )
    if runtime_components is not None and not runtime_components:
        summary["quality"]["status"] = "BLOCKER"
        summary["quality"]["blockers"].append("missing runtime component manifest")
    if pending:
        instance, phase, metric = min(pending)
        summary["quality"]["status"] = "BLOCKER"
        summary["quality"]["blockers"].append(
            f"incomplete runtime counters: missing {len(pending)}, first {instance}/{phase}/{metric}")
    return summary
