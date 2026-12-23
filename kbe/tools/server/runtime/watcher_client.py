"""外部 Watcher 采样器。"""

from __future__ import annotations

import json
import re
import socket
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable


def load_pycommon(tools_root: Path):
    """校验实际导入来源，不能让本机同名包或缓存补齐不完整的运行包。"""
    root = tools_root.resolve()
    sys.path.insert(0, str(root))
    try:
        from pycommon import Define, Machines, ManagementConfig, MessageStream, ServerApp, Watcher
        for module in (Define, Machines, ManagementConfig, MessageStream, ServerApp, Watcher):
            if Path(module.__file__).resolve().parent != root / "pycommon":
                raise ImportError(f"{module.__name__} 不属于 {root}")
        return Define, Watcher.Watcher, Machines, MessageStream
    finally:
        sys.path.pop(0)


@dataclass(frozen=True)
class WatcherTarget:
    component_type: str
    host: str
    port: int
    path: str
    component_name: str = ""


def parse_target(value: str) -> WatcherTarget:
    """解析 TYPE=HOST:PORT:PATH 或 TYPE=@COMPONENT:PATH。"""
    try:
        component_type, endpoint = value.split("=", 1)
        if not re.fullmatch(r"[A-Z][A-Z0-9_]*_TYPE", component_type):
            raise ValueError
        if endpoint.startswith("@"):
            component_name, path = endpoint[1:].split(":", 1)
            if not re.fullmatch(r"[A-Za-z0-9_]+(?:#[1-9]\d*)?", component_name) or not path:
                raise ValueError
            return WatcherTarget(component_type, "", 0, normalize_watcher_path(path), component_name)
        host, port, path = endpoint.split(":", 2)
        if not host or not path or not 0 < int(port) <= 65535:
            raise ValueError
        return WatcherTarget(component_type, host, int(port), normalize_watcher_path(path))
    except (ValueError, TypeError) as exc:
        raise ValueError("watcher target must be TYPE=HOST:PORT:PATH or TYPE=@COMPONENT:PATH") from exc


def normalize_watcher_path(value: str) -> str:
    if not isinstance(value, str) or not value or any(character.isspace() for character in value):
        raise ValueError("watcher path must be non-empty and contain no whitespace")
    path = value.strip("/")
    if not path or any(part in ("", ".", "..") for part in path.split("/")):
        raise ValueError(f"invalid watcher path: {value}")
    return path


def resolve_target(
    target: WatcherTarget,
    log_roots: list[Path],
    machine_resolver: MachineEndpointResolver | None = None,
) -> WatcherTarget:
    """从本轮自有日志解析组件的临时内部端点。"""
    if not target.component_name:
        return target
    component_name, separator, component_id = target.component_name.partition("#")
    if separator and (not component_id or not component_id.isdigit()):
        raise ValueError(f"invalid component selector: {target.component_name}")
    component_id_pattern = (
        rf"componentID:{re.escape(component_id)}(?:,|\s)" if separator else ""
    )

    # 集群清单不受 INFO 日志级别影响，优先用于服务端组件；独立 Bots 再走
    # 日志或 Machine 发现。
    for root in log_roots:
        manifest_path = root.parent / "components.json"
        if not manifest_path.is_file():
            continue
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        for item in manifest:
            if str(item.get("name", "")).lower() != component_name.lower():
                continue
            if separator and int(item.get("component_id", 0)) != int(component_id):
                continue
            host = str(item.get("intaddr", ""))
            port = int(item.get("intport", 0))
            if host and port > 0:
                return WatcherTarget(
                    target.component_type, host, port, target.path, target.component_name,
                )
    pattern = re.compile(
        rf"componentType:{re.escape(component_name)}(?:,|\s).*?"
        rf"{component_id_pattern}.*?intaddr:([^,]+), intport:(\d+)",
        re.IGNORECASE,
    )
    for root in log_roots:
        if not root.exists():
            continue
        for path in root.rglob("*.log"):
            try:
                match = pattern.search(path.read_text(encoding="utf-8", errors="replace"))
            except OSError:
                continue
            if match:
                return WatcherTarget(
                    target.component_type,
                    match.group(1).strip(),
                    int(match.group(2)),
                    target.path,
                    target.component_name,
                )
    if machine_resolver is not None:
        return machine_resolver.resolve(target)
    raise LookupError(f"component endpoint is not available yet: {target.component_name}")


class MachineEndpointResolver:
    """在固定 UDP 回复端口上缓存 KBMachine 组件发现结果。
    Machine 会为新的请求键同步刷新组件健康状态。复用同一 socket 可命中其重复
    请求缓存，避免 readiness 轮询反复扫描全部进程并制造额外服务端负载。
    """

    def __init__(self, tools_root: Path):
        self.tools_root = tools_root
        self._machines: Any | None = None
        self._define: Any | None = None
        self._machines_module: Any | None = None
        self._message_stream: Any | None = None
        self._cache: dict[tuple[str, int | None], tuple[str, int]] = {}
        self.machine_pid: int | None = None
        self.owners: dict[tuple[str, int], int] | None = None
        self.pids: dict[tuple[str, int | None], int] = {}

    def _initialize(self) -> None:
        if self._machines is not None:
            return
        self._define, _, self._machines_module, self._message_stream = load_pycommon(self.tools_root)
        self._machines = self._machines_module.Machines()

    def _index_discovered_components(self) -> None:
        assert self._machines is not None and self._define is not None
        for component_type, infos in self._machines.interfaces.items():
            name = str(self._define.COMPONENT_NAME[int(component_type)]).lower()
            for info in infos:
                key = (name, int(info.componentID))
                if self.owners is not None:
                    if self.machine_pid is not None and info.machineID != self.machine_pid:
                        continue
                    if key in self.owners:
                        if info.pid != self.owners[key]:
                            continue
                    elif name == "bots" or self.machine_pid is None or any(n == "machine" for n, _ in self.owners):
                        continue
                    if not info.intaddr or not info.intport:
                        continue
                endpoint = (str(info.intaddr), int(info.intport))
                self._cache[key] = endpoint
                self.pids[key] = info.pid
                self._cache.setdefault((name, None), endpoint)
                self.pids.setdefault((name, None), info.pid)

    def _refresh(
        self,
        desired: set[tuple[str, int | None]],
        deadline: float | None = None,
    ) -> None:
        self._initialize()
        assert self._machines is not None
        assert self._machines_module is not None and self._message_stream is not None

        message = self._message_stream.MessageStreamWriter(
            self._machines_module.MachineInterface_onQueryAllInterfaceInfos
        )
        message.writeInt32(self._machines.uid)
        message.writeString(self._machines.username)
        message.writeUint16(socket.htons(self._machines.replyPort))
        def on_response(data: bytes, _address: tuple[str, int]) -> bool:
            self._machines.parseQueryData(data)
            self._index_discovered_components()
            return desired.issubset(self._cache) or (
                deadline is not None and time.monotonic() >= deadline
            )

        # 找到目标组件后立即停止；Machines.queryAllInterfaces 会等待 UDP 静默，
        # 大响应流下时长无上限，会使运行器外层 readiness 超时失效。
        remaining = 0.5 if deadline is None else max(deadline - time.monotonic(), 0.01)
        self._machines.sendAndReceive(
            message.build(), "127.0.0.1" if self.owners is not None else "<broadcast>", trycount=0,
            timeout=min(0.5, remaining), callback=on_response,
        )

    @staticmethod
    def _target_key(target: WatcherTarget) -> tuple[str, int | None]:
        component_name, separator, component_id = target.component_name.partition("#")
        return component_name.lower(), int(component_id) if separator else None

    def resolve_many(
        self,
        targets: list[WatcherTarget],
        deadline: float | None = None,
    ) -> list[WatcherTarget]:
        """最多通过一次 Machine 广播解析本批全部动态端点。
        高进程数压测会包含数十个 Bots 组件 ID；逐 ID 广播会放大 Machine 工作量，
        甚至在首次 Watcher 请求前耗尽整个 readiness 窗口。
        """
        keys = [self._target_key(target) for target in targets]
        missing = {key for key in keys if key not in self._cache}
        if missing:
            if deadline is not None and time.monotonic() >= deadline:
                raise TimeoutError("component endpoint discovery deadline exhausted")
            self._refresh(missing, deadline)

        resolved: list[WatcherTarget] = []
        for target, key in zip(targets, keys):
            endpoint = self._cache.get(key)
            if endpoint is None:
                raise LookupError(
                    f"component endpoint is not registered with Machine: {target.component_name}"
                )
            resolved.append(WatcherTarget(
                target.component_type,
                endpoint[0],
                endpoint[1],
                target.path,
                target.component_name,
            ))
        return resolved

    def resolve(self, target: WatcherTarget) -> WatcherTarget:
        return self.resolve_many([target])[0]

    def close(self) -> None:
        if self._machines is not None:
            self._machines.stopListen()
            self._machines = None
        self._cache = {}
        self.pids.clear()


@dataclass(frozen=True)
class WatcherQueryStats:
    """保存最近一次响应的元数据，与业务 Watcher 值分离，避免污染指标树。"""

    value_count: int
    response_bytes_estimated: int
    connection_reused: bool


class WatcherCollector:
    def __init__(
        self,
        tools_root: Path,
        timeout_seconds: float = 5.0,
        admin_token: str | None = None,
        *,
        owners: dict[tuple[str, int], int] | None = None,
        machine_pid: int | None = None,
    ):
        self.tools_root = tools_root
        self.timeout_seconds = timeout_seconds
        self.admin_token = (admin_token or "").strip()
        self._watchers: dict[tuple[str, str, int, str], Any] = {}
        self._last_stats: dict[tuple[str, str, int, str], WatcherQueryStats] = {}
        self._machine_resolver = MachineEndpointResolver(tools_root)
        self._machine_resolver.owners = owners
        self._machine_resolver.machine_pid = machine_pid
        self._define, self._watcher_type, _, _ = load_pycommon(tools_root)

    def resolve_owned(self, targets: list[WatcherTarget], deadline: float) -> list[WatcherTarget]:
        """显式目标与按进程注册的目标共用去重校验，绝不从文件猜测端点。"""
        resolver = self._machine_resolver
        if resolver.owners is None:
            raise ValueError("缺少本轮组件归属信息")
        dynamic = [t for t in targets if t.component_name and not t.host]
        discovered = iter(resolver.resolve_many(dynamic, deadline))
        resolved = []
        endpoints = {}
        selectors = {}
        addresses = {}
        seen = set()
        for target in targets:
            item = next(discovered) if target.component_name and not target.host else target
            if item.host not in addresses:
                addresses[item.host] = socket.gethostbyname(item.host)
            endpoint = (addresses[item.host], item.port)
            selector = (item.component_type, item.component_name)
            if endpoints.setdefault(endpoint, selector) != selector:
                raise ValueError(f"不同组件指向相同 Watcher 端点: {endpoint}")
            if selectors.setdefault(selector, endpoint) != endpoint:
                raise ValueError(f"{item.component_name} 对应多个不同 Watcher 端点")
            key = (*endpoint, item.path)
            if key in seen:
                continue
            seen.add(key)
            # 固定解析得到的 IPv4 地址，避免健康快照与采样再次解析到不同进程。
            resolved.append(type(item)(item.component_type, *endpoint, item.path, item.component_name))
        return resolved

    def expected_pid(self, target: WatcherTarget) -> int | None:
        resolver = self._machine_resolver
        return resolver.pids.get(resolver._target_key(target))

    def resolve_target(self, target: WatcherTarget, log_roots: list[Path]) -> WatcherTarget:
        """依次通过清单、日志和单个缓存 Machine 会话解析端点。"""
        return resolve_target(target, log_roots, self._machine_resolver)

    def resolve_targets(
        self,
        targets: list[WatcherTarget],
        log_roots: list[Path],
        deadline: float | None = None,
    ) -> list[WatcherTarget]:
        """优先解析清单和日志，再批量发现剩余的 Machine 目标。"""
        endpoints: dict[tuple[str, int | None], tuple[str, int]] = {}
        manifest_paths = {
            root.parent / "components.json" for root in log_roots
            if (root.parent / "components.json").is_file()
        }
        for path in manifest_paths:
            if deadline is not None and time.monotonic() >= deadline:
                raise TimeoutError("component endpoint discovery deadline exhausted")
            try:
                manifest = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            for item in manifest:
                name = str(item.get("name", "")).lower()
                host = str(item.get("intaddr", ""))
                port = int(item.get("intport", 0))
                component_id = int(item.get("component_id", 0))
                if name and host and port > 0:
                    endpoints[(name, component_id)] = (host, port)
                    endpoints.setdefault((name, None), (host, port))

        # 本轮日志只建立一次索引；Bots 常以 WARN 级别运行，没有端点日志时统一
        # 交给下方的一次 Machine 广播发现。
        endpoint_pattern = re.compile(
            r"componentType:([^,\s]+)(?:,|\s).*?componentID:(\d+)(?:,|\s).*?"
            r"intaddr:([^,]+), intport:(\d+)",
            re.IGNORECASE,
        )
        scanned_logs: set[Path] = set()
        for root in log_roots:
            if not root.exists():
                continue
            for path in root.rglob("*.log"):
                if path in scanned_logs:
                    continue
                scanned_logs.add(path)
                if deadline is not None and time.monotonic() >= deadline:
                    raise TimeoutError("component endpoint discovery deadline exhausted")
                try:
                    content = path.read_text(encoding="utf-8", errors="replace")
                except OSError:
                    continue
                for match in endpoint_pattern.finditer(content):
                    name = match.group(1).lower()
                    endpoint = (match.group(3).strip(), int(match.group(4)))
                    endpoints[(name, int(match.group(2)))] = endpoint
                    endpoints.setdefault((name, None), endpoint)

        resolved: list[WatcherTarget | None] = [None] * len(targets)
        unresolved: list[WatcherTarget] = []
        unresolved_indexes: list[int] = []
        for index, target in enumerate(targets):
            if not target.component_name:
                resolved[index] = target
                continue
            component_name, separator, component_id = target.component_name.partition("#")
            if separator and (not component_id or not component_id.isdigit()):
                raise ValueError(f"invalid component selector: {target.component_name}")
            key = (
                component_name.lower(),
                int(component_id) if separator and component_id.isdigit() else None,
            )
            endpoint = endpoints.get(key)
            if endpoint is not None:
                resolved[index] = WatcherTarget(
                    target.component_type, endpoint[0], endpoint[1], target.path,
                    target.component_name,
                )
            else:
                unresolved.append(target)
                unresolved_indexes.append(index)

        if unresolved:
            dynamic = self._machine_resolver.resolve_many(unresolved, deadline)
            for index, target in zip(unresolved_indexes, dynamic):
                resolved[index] = target
        if any(target is None for target in resolved):
            raise LookupError("one or more component endpoints could not be resolved")
        return [target for target in resolved if target is not None]

    def _get_watcher(
        self,
        target: WatcherTarget,
        deadline: float,
        check_cancelled: Callable[[], None] | None = None,
    ) -> tuple[Any, bool]:
        """按端点复用控制连接，减少每次采样的 TCP 建连和调度抖动。"""
        key = (target.component_type, target.host, target.port, target.path)
        watcher = self._watchers.get(key)
        if watcher is None:
            while True:
                if check_cancelled:
                    check_cancelled()
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(f"watcher connect timed out: {target.path}")
                watcher = self._watcher_type(getattr(self._define, target.component_type))
                try:
                    watcher.connect(target.host, target.port, min(remaining, 0.25))
                except TimeoutError:
                    watcher.close()
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f"watcher connect timed out: {target.path}")
                    continue
                self._watchers[key] = watcher
                return watcher, False
        return watcher, True

    def query(
        self,
        target: WatcherTarget,
        timeout_seconds: float | None = None,
        check_cancelled: Callable[[], None] | None = None,
    ) -> dict[str, Any]:
        """查询一次快照，并允许调用方用剩余全局预算收紧单次超时。"""
        key = (target.component_type, target.host, target.port, target.path)
        effective_timeout = self.timeout_seconds
        if timeout_seconds is not None:
            remaining = float(timeout_seconds)
            if remaining <= 0:
                raise TimeoutError(f"watcher query timed out: {target.path}")
            effective_timeout = min(effective_timeout, remaining)
        deadline = time.monotonic() + effective_timeout
        if check_cancelled:
            check_cancelled()
        watcher, connection_reused = self._get_watcher(target, deadline, check_cancelled)

        # Machine 可能在稀疏采样间关闭空闲控制连接；仅对复用连接在调用方原始
        # 截止时间内透明重连一次，既恢复采样又避免无限重试掩盖真实故障。
        for attempt in range(2):
            try:
                if check_cancelled:
                    check_cancelled()
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(f"watcher query timed out: {target.path}")
                watcher.socket_.settimeout(remaining)
                if hasattr(watcher, "clearWatchData"):
                    watcher.clearWatchData()
                watcher.requireQueryWatcher(target.path, self.admin_token)
                while True:
                    if check_cancelled:
                        check_cancelled()
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f"watcher query timed out: {target.path}")
                    if not watcher.connected():
                        raise ConnectionError(f"watcher connection closed: {target.path}")
                    # 复用连接时，上一轮的目录回包可能晚于本轮请求到达。
                    response = next((row for row in watcher.watchData if row["type"] == 0), None)
                    if response is not None:
                        break
                    watcher.processOne(min(0.25, max(deadline - time.monotonic(), 0.001)))
                values = flatten_values(response["values"])
                self._last_stats[key] = WatcherQueryStats(
                    len(values),
                    estimate_response_bytes(response),
                    connection_reused,
                )
                return values
            except BaseException as exc:
                self._watchers.pop(key, None)
                try:
                    watcher.close()
                except (AttributeError, OSError):
                    pass
                if not isinstance(exc, Exception):
                    raise
                if attempt == 0 and connection_reused and time.monotonic() < deadline:
                    watcher, connection_reused = self._get_watcher(target, deadline, check_cancelled)
                    continue
                raise

        raise RuntimeError("unreachable Watcher retry state")

    def last_query_stats(self, target: WatcherTarget) -> WatcherQueryStats | None:
        """返回目标最近一次成功查询的响应元数据。"""
        return self._last_stats.get((target.component_type, target.host, target.port, target.path))

    def close(self) -> None:
        """统一释放本轮采集器持有的控制连接。"""
        watchers, self._watchers = self._watchers, {}
        for watcher in watchers.values():
            try:
                watcher.close()
            except (AttributeError, OSError):
                pass
        self._machine_resolver.close()


def estimate_response_bytes(value: Any) -> int:
    """估算 JSON 等价响应大小，仅用于趋势比较，不宣称为线协议字节数。"""
    try:
        return len(json.dumps(value, ensure_ascii=True, separators=(",", ":")).encode("utf-8"))
    except (TypeError, ValueError):
        return len(repr(value).encode("utf-8", errors="replace"))


def flatten_values(values: dict[str, Any], prefix: str = "") -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in values.items():
        name = f"{prefix}/{key}" if prefix else str(key)
        if isinstance(value, dict):
            result.update(flatten_values(value, name))
        else:
            result[name] = value
    return result
