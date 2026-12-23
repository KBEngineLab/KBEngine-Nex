"""参数化的本地 KBEngine 拓扑。"""

from __future__ import annotations

import os
from pathlib import Path


SINGLETON_COMPONENTS = (
    ("machine", 1000),
    ("logger", 2000),
    ("interfaces", 3000),
    ("dbmgr", 4000),
    ("baseappmgr", 5000),
    ("cellappmgr", 6000),
)


def platform_executable_name(name: str) -> str:
    """返回当前平台的原生可执行文件名，避免 WSL 通过互操作误启动 PE 二进制。"""
    return f"{name}.exe" if os.name == "nt" else name


def parse_components(encoded: str, expected_count: int = 9) -> list[dict]:
    components = []
    for item in filter(None, encoded.split("|")):
        fields = item.split("::")
        if len(fields) != 4:
            raise ValueError(f"无效的集群组件定义: {item}")
        executable = Path(fields[1]).expanduser().resolve()
        if not executable.is_file() or not executable.stat().st_size or not os.access(executable, os.X_OK):
            raise RuntimeError(f"组件不可执行: {executable}")
        components.append({"name": fields[0], "executable": executable,
                           "component_id": int(fields[2]), "global_order": int(fields[3])})
    if len(components) != expected_count:
        raise ValueError(f"需要 {expected_count} 个组件，实际为 {len(components)}")
    return components


def build_local_cluster_components(
    binary_dir: Path,
    baseapp_count: int,
    cellapp_count: int,
) -> tuple[str, dict[str, list[int]]]:
    """构造确定性的单机拓扑和 Watcher 组件归属表。"""
    binary_dir = binary_dir.resolve()
    if baseapp_count < 1 or cellapp_count < 1:
        raise ValueError("baseapp and cellapp counts must be positive")

    declarations: list[tuple[str, int]] = list(SINGLETON_COMPONENTS)
    baseapp_ids = list(range(7001, 7001 + baseapp_count))
    cellapp_ids = list(range(8001, 8001 + cellapp_count))
    declarations.extend(("baseapp", component_id) for component_id in baseapp_ids)
    declarations.extend(("cellapp", component_id) for component_id in cellapp_ids)
    declarations.append(("loginapp", 9000))

    specs: list[str] = []
    for global_order, (name, component_id) in enumerate(declarations, start=1):
        executable = binary_dir / platform_executable_name(name)
        if not executable.is_file():
            raise FileNotFoundError(f"server component is missing: {executable}")
        specs.append(f"{name}::{executable}::{component_id}::{global_order}")

    return "|".join(specs), {"baseapp": baseapp_ids, "cellapp": cellapp_ids}
