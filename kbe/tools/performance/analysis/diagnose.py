"""按观测值和阈值给出排查方向，保留指标名用于复核。"""

from collections import defaultdict
from statistics import median

from .quality import sample_threshold_violations


def diagnose(samples: dict, thresholds: dict, cpus: int | None) -> list[dict]:
    issues = []
    loads = defaultdict(dict)

    suggestions = {
        "python": "检查慢脚本与 GC 采样",
        "aoi": "对照可见关系数和发送预算",
        "network": "对照重传与发送背压",
        "memory": "比较更长窗口内的私有内存和句柄趋势",
    }
    for violation in sample_threshold_violations(samples, thresholds, diagnostic_defaults=True):
        issues.append({
            "category": violation["category"],
            "metric": violation["metric"],
            "observed": round(violation["observed"], 5),
            "condition": f"> {violation['limit']:g} {violation['unit']}",
            "suggestion": suggestions[violation["category"]],
        })

    def flag(group, metric, value, limit, suggestion):
        if value is not None and limit > 0 and value > limit:
            issues.append({"category": group, "metric": metric, "observed": round(value, 5),
                           "condition": f"> {limit:g}", "suggestion": suggestion})

    tick_limit = thresholds.get("tick_p99_max_ms", 50)
    for name, row in samples.items():
        if name == "process.owned-total.cpu.percent":
            flag("cpu", name, row["p95"], thresholds.get("owned_cpu_p95_max_percent", 90),
                 "检查压测机 CPU 余量与负载端占比")
        elif name.endswith(".cpu.percent") and name.startswith("process.cluster:") and cpus:
            group = name.split(":")[1].split(".")[0]
            loads[group][name] = row["p95"]
            flag("cpu", name, row["p95"], 90 / cpus, "复核主线程是否接近单核预算")
        elif name.endswith(("tickLastMicros", "/tick/lastMicros", "/gameTick/latency/p99Micros")):
            value = row["last"] if name.endswith("p99Micros") else row["p99"]
            flag("bots" if ".bots" in name else "tick", name, value, tick_limit * 1000, "检查 Tick 预算及负载分布")
        elif name.endswith("/pythonLatency/roundTrip/p99Micros"):
            flag("python", name, row["last"], thresholds.get("request_latency_p99_max_ms", 200) * 1000,
                 "按 Python 调用链分段复核原生窗口，检查预热、客户端调度和传输等待")
        elif name.endswith("/sampling/actualIntervalMs"):
            configured = samples.get(name.rsplit("/", 1)[0] + "/configuredIntervalMs")
            if configured and row["count"] > 2:
                flag("watcher", name, row["p95"], configured["last"] * 1.5, "检查采样超时与查询并发")
    for group, rows in loads.items():
        if group in ("cellapp", "baseapp") and len(rows) > 1:
            hottest = max(rows, key=rows.get)
            flag("imbalance", hottest, rows[hottest], max(median(rows.values()) * 2, 30 / cpus),
                 "对照各实例 Entity 数、Space 与 AOI 分布")
    return issues
