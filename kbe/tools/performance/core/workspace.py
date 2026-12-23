"""磁盘上的任务清单是跨进程查询与停止的唯一依据。"""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import time
import uuid

from ..analysis.metrics import utc_timestamp
from .scenario import PERFORMANCE_ROOT


TERMINAL = {"COMPLETED", "FAILED", "CANCELLED"}
RUN_ID = re.compile(r"\d{8}-\d{6}-[0-9a-f]{8}")


def default_output() -> Path:
    if os.getenv("KBE_PERF_OUTPUT"):
        return Path(os.environ["KBE_PERF_OUTPUT"]).expanduser()
    return PERFORMANCE_ROOT / "runs"


def read_json(path: Path) -> dict:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"JSON 根节点必须是对象 {path.name}")
    return data


def publish(path: Path, value: dict, *, compact: bool = False) -> None:
    # 读者可能正在轮询状态，避免读到只写了一半的 JSON。
    temp = path.with_name(f".{path.name}.{uuid.uuid4().hex}.tmp")
    try:
        with temp.open("x", encoding="utf-8", newline="\n") as stream:
            json.dump(value, stream, ensure_ascii=False, allow_nan=False,
                      **({"separators": (",", ":")} if compact else {"indent": 2}))
            stream.write("\n")
        temp.replace(path)
    finally:
        temp.unlink(missing_ok=True)


class Run:
    def __init__(self, root: Path, name: str):
        self.id = f"{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:8]}"
        self.path = root.resolve() / f"{name}-{self.id}"
        self.path.mkdir(mode=0o700, parents=True, exist_ok=False)
        self.state = {"schema_version": 1, "run_id": self.id, "scenario": name,
                      "started_at": utc_timestamp(), "output": str(self.path)}
        self.update("STARTING")

    def update(self, status: str, **details) -> None:
        self.state.update(status=status, updated_at=utc_timestamp(), **details)
        publish(self.path / "status.json", self.state)

    def check(self) -> None:
        if (self.path / "stop.requested").exists():
            raise KeyboardInterrupt

    def wait(self, seconds: float) -> None:
        deadline = time.monotonic() + seconds
        while True:
            self.check()
            delay = deadline - time.monotonic()
            if delay <= 0:
                return
            time.sleep(min(delay, 0.25))


def history(root: Path):
    for path in sorted(root.glob("*/status.json"), reverse=True):
        if path.parent.resolve().parent == root and not path.parent.is_symlink():
            yield effective_state(path)


def effective_state(status_path: Path) -> dict:
    state = read_json(status_path)
    result_path = status_path.with_name("result.json")
    if state.get("status") in TERMINAL:
        result = {}
        try:
            result = read_json(result_path)
            quality = result.get("quality", {}).get("status") if isinstance(result.get("quality"), dict) else None
        except (OSError, ValueError):
            quality = None
        if result_path.is_file() and result.get("run_id") == state.get("run_id") and quality in (
                "PASS", "BLOCKER", "SLOW", "UNKNOWN"):
            state["quality"] = quality
        else:
            state["quality"] = "UNKNOWN"
    return state


def find_run(root: Path, run_id: str) -> Path:
    if not RUN_ID.fullmatch(run_id):
        raise ValueError("请指定完整的 run_id")
    matches = list(root.glob(f"*-{run_id}"))
    if len(matches) != 1:
        raise ValueError(f"找不到唯一的运行目录 {run_id}")
    path = matches[0].resolve()
    if path.parent != root or matches[0] != path:
        raise ValueError("运行目录不能是链接或位于输出根目录外")
    marker = path / "status.json"
    if not marker.is_file():
        marker = path / "summary.json"
    if read_json(marker)["run_id"] != run_id:
        raise ValueError("目录和运行清单不匹配")
    return path


def manage(root: Path, run_id: str, action: str, confirm: bool = False) -> dict:
    path = find_run(root, run_id)
    state = effective_state(path / "status.json")
    if action == "status":
        return {**state, "output": str(path)}
    if state["output"] != str(path) or path.name != f"{state['scenario']}-{run_id}":
        raise ValueError("只允许管理原位置的自有任务")
    if action == "stop" and state["status"] not in TERMINAL:
        (path / "stop.requested").touch(exist_ok=True)
        return {**state, "stop_requested": True}
    if action == "clean":
        if state["status"] not in TERMINAL:
            raise ValueError("无法清理活动任务")
        if confirm:
            shutil.rmtree(path)
        return {"run_id": run_id, "output": str(path), "removed": confirm}
    return state
