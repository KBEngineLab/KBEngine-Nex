"""按过滤条件流式聚合，避免把整份原始记录传给调用方。"""

from datetime import datetime
import math

from .metrics import build_summary, load_events
from .report import derive


GROUPS = {
    "cpu": ("cpu.percent",), "memory": ("memory.", "handles.active"),
    "tick": ("tick",), "network": ("network", "kcp", "/rates/"),
    "aoi": ("witness", "aoi", "spaces/"), "python": ("pythonlatency", "scriptcall", "scriptstages"),
    "watcher": ("/sampling/", "request.", "schedule."), "runtime": ("runtime.",),
    "login": ("bots/login/", "login.ready"), "migration": ("/transfers/",),
}


def metrics(path, args):
    if not math.isfinite(args.start) or args.start < 0 or args.end is not None and (
        not math.isfinite(args.end) or args.end <= args.start
    ):
        raise ValueError("时间范围需满足 0 <= start < end")

    def matching():
        origin = None
        for event in load_events(path / "raw.jsonl"):
            if event["run_id"] != args.run_id:
                raise ValueError("原始数据 run_id 不匹配")
            timestamp = datetime.fromisoformat(event["timestamp"])
            origin = origin or timestamp
            offset = (timestamp - origin).total_seconds()
            if offset < args.start or args.end is not None and offset >= args.end:
                continue
            instance = event["instance"]
            if args.instance and instance != args.instance:
                continue
            if args.component and args.component not in (
                event["component"], instance.removeprefix("cluster:").split(":")[0].split("#")[0]
            ):
                continue
            if args.metric and args.metric not in event["metric"]:
                continue
            if args.group and not any(token in event["metric"].lower() for token in GROUPS[args.group]):
                continue
            yield event

    data = build_summary(matching())
    derive(data["samples"])
    return {"run_id": args.run_id, **{k: data[k] for k in ("samples", "counters", "labels", "latency", "gauges")}}
