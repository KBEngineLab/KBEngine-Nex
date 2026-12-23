from __future__ import annotations

import math
import re
import time
from dataclasses import dataclass
from typing import Any


@dataclass(frozen=True)
class WatcherTarget:
    component_type: str
    host: str
    port: int
    path: str
    component_name: str = ""


def parse_target(value: str) -> WatcherTarget:
    """离线校验场景语法；组件能否被定位由运行时检查。"""
    kind, _, endpoint = value.partition("=")
    if re.fullmatch(r"[A-Z][A-Z0-9_]*_TYPE", kind):
        if endpoint.startswith("@"):
            selector, _, path = endpoint[1:].partition(":")
            name = kind.removesuffix("_TYPE").lower()
            if path and re.fullmatch(rf"{name}(?:#[1-9]\d*)?", selector.lower()):
                return WatcherTarget(kind, "", 0, normalize_watcher_path(path), selector.lower())
        else:
            host, _, address = endpoint.partition(":")
            port, _, path = address.partition(":")
            if host and port.isdecimal() and 0 < int(port) <= 65535 and path:
                return WatcherTarget(kind, host, int(port), normalize_watcher_path(path))
    raise ValueError("Watcher 目标必须为 TYPE=HOST:PORT:PATH 或 TYPE=@COMPONENT:PATH，组件类型必须一致")


def normalize_watcher_path(value: str) -> str:
    if not isinstance(value, str) or not value or any(character.isspace() for character in value):
        raise ValueError("Watcher 路径不能为空或包含空白")
    path = value.strip("/")
    parts = path.split("/")
    if not path or any(part in ("", ".", "..") for part in parts):
        raise ValueError(f"Watcher 路径无效: {value}")
    return path


def watcher_target_key(target: WatcherTarget) -> str:
    """返回与临时端点无关的稳定场景键，供采样周期配置使用。"""
    return f"{target.component_type}:{target.path}"


class WatcherSchedule:
    """为不同 Watcher 目标维护独立的稳态采样周期。"""

    def __init__(
        self,
        targets: list[WatcherTarget],
        default_interval_seconds: float,
        interval_overrides: dict[str, Any] | None = None,
        immediate: tuple[WatcherTarget, ...] = (),
    ):
        default_interval = _validate_interval(default_interval_seconds, "default")
        overrides = dict(interval_overrides or {})
        known_keys = {watcher_target_key(target) for target in targets}
        unknown_keys = sorted(set(overrides) - known_keys)
        if unknown_keys:
            raise ValueError(f"watcher interval has unknown target(s): {', '.join(unknown_keys)}")
        self._intervals = {
            _watcher_target_identity(target): max(default_interval, _validate_interval(
                overrides.get(watcher_target_key(target), default_interval),
                watcher_target_key(target),
            ))
            for target in targets
        }
        self._phase_offsets: dict[tuple[str, str, int, str], float] = {}
        targets_by_interval: dict[float, list[WatcherTarget]] = {}
        for target in targets:
            targets_by_interval.setdefault(
                self._intervals[_watcher_target_identity(target)], []
            ).append(target)

        for interval, interval_targets in targets_by_interval.items():
            # Runner 只能在基础采样周期上调度。将低频目标分散到可观测秒槽，避免
            # 五秒目录在同一 Tick 同步打断全部服务进程。
            slot_count = max(1, int(math.floor(interval / default_interval + 1e-9)))
            for index, target in enumerate(interval_targets):
                self._phase_offsets[_watcher_target_identity(target)] = (
                    index % slot_count
                ) * default_interval
        # 短测也必须在预热后重新验证在线状态。让同一就绪指标的所有实例在同轮采集。
        for target in immediate:
            self._phase_offsets[_watcher_target_identity(target)] = 0.0
        self._next_due: dict[tuple[str, str, int, str], float] = {}

    def start(self, now: float | None = None) -> None:
        """在测量开始时锚定确定性的错峰偏移。
        Readiness 查询不使用该调度器。显式初始化可避免启动耗时改变目标槽位，
        保证多轮 A/B 压测使用相同采样相位。
        """
        current = time.monotonic() if now is None else now
        for key, offset in self._phase_offsets.items():
            self._next_due.setdefault(key, current + offset)

    def due(self, target: WatcherTarget, now: float | None = None) -> bool:
        """判断目标在给定单调时钟时刻是否到达采样时间。"""
        key = _watcher_target_identity(target)
        current = time.monotonic() if now is None else now
        tolerance = min(self._intervals[key] * 0.1, 0.1)
        return current + tolerance >= self._next_due.get(key, float("-inf"))

    def mark_sampled(self, target: WatcherTarget, now: float | None = None) -> None:
        """查询完成后设置下一次截止时间，失败查询也不能立即重试形成控制面风暴。"""
        key = _watcher_target_identity(target)
        current = time.monotonic() if now is None else now
        interval = self._intervals[key]
        deadline = self._next_due.get(key)
        if deadline is None:
            self._next_due[key] = current + interval
            return
        next_deadline = deadline + interval
        if next_deadline <= current:
            skipped = math.floor((current - next_deadline) / interval) + 1
            next_deadline += skipped * interval
        self._next_due[key] = next_deadline

    def interval(self, target: WatcherTarget) -> float:
        """返回目标的实际采样周期。"""
        return self._intervals[_watcher_target_identity(target)]

    def phase_offset(self, target: WatcherTarget) -> float:
        """返回测量阶段的错峰偏移。"""
        return self._phase_offsets[_watcher_target_identity(target)]


def _watcher_target_identity(target: WatcherTarget) -> tuple[str, str, int, str]:
    if target.component_name:
        # 动态端口每轮都会变化；组件名才是启动前配置与就绪后解析之间的稳定身份。
        return target.component_type, target.component_name, 0, target.path
    return target.component_type, target.host, target.port, target.path


def _validate_interval(value: Any, name: str) -> float:
    try:
        interval = float(value)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"watcher interval must be a finite number: {name}") from exc
    if not math.isfinite(interval) or interval < 0.1:
        raise ValueError(f"watcher interval must be >= 0.1 seconds: {name}")
    return interval
