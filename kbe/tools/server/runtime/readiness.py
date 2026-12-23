"""管理端与负载的就绪条件。"""

from __future__ import annotations

import os
import time
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Callable
from .watcher_client import WatcherCollector, parse_target


def resolve_management_admin_token(environment: dict[str, str] | None) -> str:
    """从当前资源路径链解析统一管理 Token。
    引擎会先应用 defaults，再允许首个业务 kbengine.xml 覆盖节点；这里必须
    保持同样的两阶段优先级，确保性能 Watcher 查询与隔离集群使用同一份 token。
    """
    if not environment:
        return ""
    resource_path = environment.get("KBE_RES_PATH", "")
    if not resource_path:
        return ""

    roots = [Path(item) for item in resource_path.split(os.pathsep) if item]

    token = _read_first_management_admin_token(
        roots,
        ("server/kbengine_defaults.xml", "kbengine_defaults.xml"),
    )
    override = _read_first_management_admin_token(
        roots,
        ("server/kbengine.xml", "kbengine.xml"),
    )
    return token if override is None else override


def _read_first_management_admin_token(roots: list[Path], names: tuple[str, ...]) -> str | None:
    for root in roots:
        for name in names:
            candidate = root / name
            if not candidate.is_file():
                continue
            try:
                tree = ET.parse(candidate)
            except (OSError, ET.ParseError):
                continue
            token_node = tree.getroot().find("./management/adminToken")
            if token_node is not None:
                return (token_node.text or "").strip()
    return None


def manager_readiness_satisfied(values: dict[str, object], expected_apps: int) -> bool:
    """校验一个 Manager 聚合的 onReadyForLogin 快照。"""
    try:
        ready_flag = values["readyForLogin"]
        ready = ready_flag is True or str(ready_flag).strip().lower() in {"1", "true", "yes"}
        return (
            ready
            and int(values["readyApps"]) == expected_apps
            and int(values["totalApps"]) == expected_apps
            and float(values["minProgress"]) >= 1.0
        )
    except (KeyError, TypeError, ValueError):
        return False


def wait_for_cluster_ready_for_login(
    tools_root: Path,
    log_roots: list[Path],
    baseapp_count: int,
    cellapp_count: int,
    timeout_seconds: float,
    watcher_timeout_seconds: float,
    cluster=None,
    admin_token: str | None = None,
    check_cancelled: Callable[[], None] | None = None,
) -> dict[str, dict[str, object]]:
    """等待标准 BaseApp/CellApp onReadyForLogin 聚合状态。"""
    if timeout_seconds <= 0:
        raise ValueError("server readiness timeout must be positive")
    declarations = (
        (parse_target("BASEAPPMGR_TYPE=@baseappmgr:root/readiness"), baseapp_count),
        (parse_target("CELLAPPMGR_TYPE=@cellappmgr:root/readiness"), cellapp_count),
    )
    owners = getattr(cluster, "owners", None)
    collector = WatcherCollector(tools_root, max(watcher_timeout_seconds, 0.1), admin_token,
                                 owners=owners, machine_pid=getattr(cluster, "machine_pid", None))
    observed: dict[str, dict[str, object]] = {}
    deadline = time.monotonic() + timeout_seconds
    try:
        while time.monotonic() < deadline:
            if check_cancelled:
                check_cancelled()
            if cluster is not None:
                cluster.assert_running("server readiness")
            all_ready = True
            for unresolved, expected_apps in declarations:
                try:
                    target = (collector.resolve_owned([unresolved], deadline)[0] if owners is not None
                              else collector.resolve_target(unresolved, log_roots))
                    values = collector.query(target, deadline - time.monotonic(), check_cancelled)
                    observed[unresolved.component_name] = values
                    if not manager_readiness_satisfied(values, expected_apps):
                        all_ready = False
                except (LookupError, OSError, RuntimeError, TimeoutError, ValueError):
                    all_ready = False
            if all_ready:
                return observed
            if check_cancelled:
                check_cancelled()
            time.sleep(0.25)
    finally:
        collector.close()
    raise TimeoutError(
        f"server onReadyForLogin readiness timed out after {timeout_seconds:.1f}s: {observed}"
    )
