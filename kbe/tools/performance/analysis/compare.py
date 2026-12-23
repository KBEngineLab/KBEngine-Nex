"""保存可独立于原始事件流使用的只读基线，先核对实验条件再计算差值。"""

from __future__ import annotations

import json
from pathlib import Path
import re

from ..core.environment import fingerprint
from ..core.workspace import RUN_ID, find_run, read_json


def reference(root: Path, name: str) -> Path:
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,95}", name) or RUN_ID.fullmatch(name):
        raise ValueError("基线名称无效")
    return root / "baselines" / (name + ".json")


def capture(root: Path, key: str) -> dict:
    if not RUN_ID.fullmatch(key):
        return read_json(reference(root, key))
    path = find_run(root, key)
    result = read_json(path / "result.json")
    env = read_json(path / "environment.json") if (path / "environment.json").exists() else {}
    scenario = read_json(path / "scenario.json")
    if env and env["scenario_sha256"] != fingerprint(scenario):
        raise ValueError("场景快照已变化")
    if result["run_id"] != key or result["scenario"] != scenario["name"]:
        raise ValueError("结果与场景不匹配")
    metrics = {}
    for group in ("cpu", "tick", "memory", "network", "aoi", "runtime", "python_probe", "activity", "login", "transfers"):
        for name, value in result.get(group, {}).items():
            metrics[f"{group}.{name}"] = value
    return {"schema_version": 1, "run_id": key, "status": result["status"], "quality": result["quality"]["status"],
            "environment": env, "scenario": scenario["name"], "metrics": metrics}


def save(root: Path, key: str, name: str) -> dict:
    if not RUN_ID.fullmatch(key):
        raise ValueError("基线来源必须为 run_id")
    data = capture(root, key)
    if data["quality"] != "PASS" or data["status"] != "COMPLETED" or not data["environment"]:
        raise ValueError("仅接受已完成、通过质量检查且有环境快照的运行")
    if data["environment"].get("build") not in ("Release", "Debug"):
        raise ValueError("构建类型未知，无法保存可复测基线")
    path = reference(root, name)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, ensure_ascii=False, indent=2)
    return {"name": name, "run_id": key, "path": str(path)}


def compare(left: dict, right: dict) -> dict:
    a, b = left["environment"], right["environment"]
    differences = sorted(key for key in a.keys() | b.keys() if a.get(key) != b.get(key))
    if not a or not b:
        differences.append("missing_environment")
    if any(env.get("build") not in ("Release", "Debug") for env in (a, b)):
        differences.append("unknown_build")
    if left["scenario"] != right["scenario"]:
        differences.append("scenario")
    if any(item["status"] != "COMPLETED" or item["quality"] not in ("PASS", "SLOW") for item in (left, right)):
        differences.append("invalid_run")
    if differences:
        return {"status": "INCOMPARABLE", "differences": differences}
    changes = {}
    for name, before in left["metrics"].items():
        after = right["metrics"].get(name)
        if before is None or after is None:
            continue
        changes[name] = {"before": before, "after": after, "delta": after - before,
                         "percent": round((after / before - 1) * 100, 4) if before else None}
    if not changes:
        return {"status": "INCOMPARABLE", "differences": ["missing_metrics"]}
    return {"status": "COMPARABLE", "before": left["run_id"], "after": right["run_id"],
            "quality": [left["quality"], right["quality"]], "changes": changes}
