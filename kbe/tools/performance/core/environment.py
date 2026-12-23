"""检查运行包与资产结构。环境快照只记录可公开的复测条件。"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import platform
from importlib import import_module
import sys
import xml.etree.ElementTree as ET

from .scenario import ROOT


def fingerprint(value: object) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def script_root(assets: Path) -> Path:
    return assets if (assets / "entities.xml").is_file() else assets / "scripts"


def asset_errors(assets: Path) -> list[str]:
    from ...server.runtime.runtime_config import find_server_config
    source = script_root(assets)
    try:
        config = find_server_config(assets)
    except FileNotFoundError:
        config = assets / "res/server/kbengine.xml"
    errors = []
    for path in (config, source / "entities.xml", source / "entity_defs/types.xml"):
        try:
            ET.parse(path)
        except (OSError, ET.ParseError, LookupError):
            errors.append(str(path))
    for component in ("base", "cell", "bots", "db", "interface", "login", "logger"):
        path = source / component / "kbemain.py"
        if not path.is_file():
            errors.append(str(path))
    return errors


def runtime_checks(binary_dir: Path, tools: Path, assets: Path, *, external=False, custom_command=False) -> dict:
    missing = []
    try:
        from ...server.runtime.topology import platform_executable_name, SINGLETON_COMPONENTS
        from ...server.runtime.watcher_client import load_pycommon
        # doctor 与实际执行加载同一套模块，不能只检查入口脚本是否存在。
        import_module(".runner", __package__)
        missing.extend(asset_errors(assets))
        components = [] if custom_command else ["bots"]
        if not external:
            components += [name for name, _ in SINGLETON_COMPONENTS] + ["baseapp", "cellapp", "loginapp"]
        for name in components:
            path = binary_dir / platform_executable_name(name)
            if not path.is_file() or not path.stat().st_size or not os.access(path, os.X_OK):
                missing.append(str(path))
        if components and sys.platform == "win32":
            # 部署包同时需要稳定 ABI 转发库和具体解释器，不能用其中一个代替另一个。
            for pattern in ("python3.dll", "python3[0-9]*.dll"):
                if not any(path.is_file() and path.stat().st_size for path in binary_dir.glob(pattern)):
                    missing.append(str(binary_dir / pattern))
        for relative in ("server/kbengine_defaults.xml", "scripts/common/Lib/encodings/__init__.py"):
            resource = ROOT / "kbe/res" / relative
            if not resource.is_file():
                missing.append(str(resource))
            elif resource.suffix == ".xml":
                try:
                    ET.parse(resource)
                except (ET.ParseError, LookupError):
                    missing.append(str(resource))
        load_pycommon(tools)
    except (ImportError, SyntaxError, AttributeError, OSError) as exc:
        missing.append(str(exc))
    return {"ready": not missing and sys.version_info >= (3, 10), "missing": missing,
            "python": platform.python_version(), "server_binary_dir": str(binary_dir)}


def snapshot(args, scenario: dict, thresholds: dict) -> dict:
    from ...server.runtime.runtime_config import find_server_config
    source = script_root(args.assets_root)
    # 业务脚本会改变实际工作量。禁止把运行配置、令牌、数据库连接和路径放进报告。
    digest = hashlib.sha256()
    for directory, folders, files in os.walk(source):
        folders[:] = sorted(folder for folder in folders if not folder.startswith(".")
                            and folder not in {"__pycache__", "logs"})
        for name in sorted(files):
            if not name.endswith((".py", ".def")) and name not in ("entities.xml", "types.xml", "plugins.xml"):
                continue
            path = Path(directory) / name
            digest.update(path.relative_to(source).as_posix().encode())
            digest.update(hashlib.sha256(path.read_bytes()).digest())
    # 只取会影响复测的公开参数，不对整份含凭据的配置做摘要。
    config = ET.parse(find_server_config(args.assets_root))
    settings = {key: config.findtext(key, "").strip() for key in (
        "gameUpdateHertz", "cellapp/defaultViewRadius/radius", "cellapp/defaultViewRadius/hysteresisArea",
        "dbmgr/databaseInterfaces/default/type", "dbmgr/databaseInterfaces/default/numConnections",
        "channelCommon/reliableUDP/tickInterval", "channelCommon/reliableUDP/minRTO",
    )}
    return {
        "schema_version": 1, "system": platform.system(), "release": platform.release(),
        "architecture": platform.machine(), "cpu": platform.processor(), "logical_cpus": os.cpu_count(),
        "python": platform.python_version(), "build": "Unknown",
        "sample_interval": args.sample_interval, "thresholds": thresholds,
        "duration_seconds": scenario["duration_seconds"], "scenario_sha256": fingerprint(scenario),
        "bots": scenario["configured_bots"], "transport": scenario["effective_bots_transport"],
        "workload_processes": scenario["effective_workload_processes"],
        "topology": scenario.get("watcher_component_ids", {}),
        "performance_probes_enabled": scenario.get("performance_probes_enabled", False),
        # 比较时直接列出显式覆盖的网络参数；未覆盖时仍由资产和引擎默认值决定。
        **{key: scenario[key] for key in (
            "reliable_udp_tick_interval_ms", "reliable_udp_min_rto_ms", "external_timeout_seconds",
        ) if key in scenario},
        "assets_sha256": digest.hexdigest(), "settings_sha256": fingerprint(settings), "bots_dev": args.bots_dev,
        "workload": "external" if args.external else "local",
        "command_sha256": fingerprint(args.command) if args.custom_command else None,
        "components_sha256": fingerprint(args.cluster_components) if args.custom_components else None,
    }


def detect_build(runtime: dict[str, dict], declared: str) -> dict:
    builds = {row.get("build") for row in runtime.values()}
    versions = {row.get("python") for row in runtime.values()}
    if not builds or not builds <= {"Release", "Debug"} or not all(versions):
        raise ValueError("组件运行信息不完整，无法验证构建类型")
    if len(builds) > 1 or builds and declared not in ("Unknown", *builds):
        raise ValueError("实测构建类型混用或与 --build-config 不一致")
    return {"build": next(iter(builds)), "embedded_python": sorted(versions)}
