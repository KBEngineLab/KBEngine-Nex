"""管理端与负载的就绪条件。"""

from __future__ import annotations

import subprocess
import time
from concurrent.futures import ThreadPoolExecutor
from collections import Counter
from typing import Callable, TYPE_CHECKING

from ..collectors.watcher import WatcherTarget

if TYPE_CHECKING:
    from .controller import PerformanceCluster
    from ...server.runtime.watcher_client import WatcherCollector


class WorkloadReadinessError(RuntimeError):
    """携带最后一份完整 Watcher 快照的就绪失败。"""

    def __init__(self, message: str, observed: dict[str, object] | None = None):
        super().__init__(message)
        self.observed = dict(observed or {})


def wait_for_workload_ready(
    processes: list[subprocess.Popen[bytes]],
    watcher_collector: WatcherCollector | None,
    watcher_targets: list[WatcherTarget],
    timeout_seconds: float,
    readiness: dict[str, object],
    configured_bots: int,
    cluster: PerformanceCluster | None = None,
    query_concurrency: int = 1,
    check_cancelled: Callable[[], None] | None = None,
    record_login: Callable[[WatcherTarget, dict], None] | None = None,
) -> list[WatcherTarget]:
    """将进程和 Watcher 启动期排除在请求成功率与延迟窗口之外。"""
    from ..workloads.bots import first_workload_exit
    if not processes or watcher_collector is None or not watcher_targets:
        return watcher_targets
    deadline = time.monotonic() + timeout_seconds
    last_error: Exception | None = None
    last_observed: dict[str, object] = {}
    last_resolved_targets: list[WatcherTarget] = []
    resolved_targets: list[WatcherTarget] | None = None
    while time.monotonic() < deadline:
        if check_cancelled:
            check_cancelled()
        if cluster is not None:
            cluster.assert_running("workload readiness")
        workload_exit = first_workload_exit(processes)
        if workload_exit is not None:
            raise WorkloadReadinessError(
                f"workload exited before readiness with code {workload_exit}",
                last_observed,
            )
        try:
            if resolved_targets is None:
                resolved_targets = watcher_collector.resolve_owned(watcher_targets, deadline)
                last_resolved_targets = resolved_targets
                # 端点解析完成后归属不再变化，每次轮询只统计当前批次实际返回的样本。
                sources = {key: set(select_readiness_targets(resolved_targets, {key: value}))
                           for key, value in readiness.items()}
                selected = set().union(*sources.values())
                readiness_targets = [target for target in resolved_targets
                                     if target in selected or record_login and target.path == "root/bots/login"]
            observed: dict[str, object] = {}
            received = Counter()
            aggregate_readiness = len(readiness_targets) > 1

            def query(target):
                if check_cancelled:
                    check_cancelled()
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("workload readiness deadline exhausted")
                return watcher_collector.query(target, remaining, check_cancelled)

            # 每个目标拥有独立 Watcher 连接，因此可按组件并行读取；聚合仍在主线程按稳定顺序完成。
            worker_count = min(max(query_concurrency, 1), max(len(readiness_targets), 1))
            with ThreadPoolExecutor(max_workers=worker_count) as executor:
                query_results = list(executor.map(query, readiness_targets))

            login_successes = 0
            for target, values in zip(readiness_targets, query_results):
                if record_login and target.path == "root/bots/login":
                    record_login(target, values)
                    login_successes += int(values.get("successes", 0))
                for metric, value in values.items():
                    full_metric = f"{target.path}/{metric}".replace("//", "/")
                    if full_metric in sources:
                        if target not in sources[full_metric]:
                            continue
                        received[full_metric] += 1
                        if type(value) not in (int, float):
                            raise ValueError(f"就绪指标必须为数值: {full_metric}")
                        if target.component_type == "BOTS_TYPE" and readiness[full_metric] == "$bots":
                            # 每个进程独立创建固定数量的客户端。总数正确也不能掩盖某个进程欠载。
                            expected_count = configured_bots // len(processes)
                            if value != expected_count:
                                raise RuntimeError(f"{target.component_name} {full_metric}={value}, expected={expected_count}")
                    if aggregate_readiness and full_metric in readiness:
                        previous = observed.get(full_metric, 0)
                        observed[full_metric] = previous + value
                    elif aggregate_readiness:
                        observed[f"{target.component_name}/{full_metric}"] = value
                    else:
                        observed[full_metric] = value
            last_observed = observed
            if record_login and login_successes < configured_bots:
                raise RuntimeError(f"登录成功 {login_successes}/{configured_bots}")
            for metric, expected in readiness.items():
                if not sources[metric] or received[metric] != len(sources[metric]):
                    raise RuntimeError(f"缺少就绪样本 {metric}: {received[metric]}/{len(sources[metric])}")
                if not readiness_value_matches(observed.get(metric), expected, configured_bots):
                    raise RuntimeError(
                        f"readiness {metric}={observed.get(metric)!r}, expected={expected!r}"
                    )
            return [target for target in resolved_targets if not record_login or target.path != "root/bots/login"]
        except (LookupError, OSError, RuntimeError) as exc:
            last_error = exc
            time.sleep(min(0.25, max(0, deadline - time.monotonic())))
    if check_cancelled:
        check_cancelled()
    failure_snapshot = collect_readiness_failure_snapshot(
        watcher_collector,
        last_resolved_targets,
        last_observed,
        time.monotonic() + min(watcher_collector.timeout_seconds, 10.0),
        check_cancelled,
    )
    raise WorkloadReadinessError(
        f"workload readiness timed out after {timeout_seconds:.1f}s: {last_error}",
        failure_snapshot,
    )


def collect_readiness_failure_snapshot(
    watcher_collector: WatcherCollector,
    resolved_targets: list[WatcherTarget],
    readiness_observed: dict[str, object],
    deadline: float | None = None,
    check_cancelled: Callable[[], None] | None = None,
) -> dict[str, object]:
    """readiness 失败后采集一次按组件区分的诊断快照。
    正常轮询只查询 readiness 所属目标；失败时再保留每个组件的 KCP/IOCP 状态。
    同一组件只查询叶子路径，避免同时读取 ``root`` 及其全部子树造成重复开销。
    """
    snapshot = dict(readiness_observed)
    leaf_targets = [
        target
        for target in resolved_targets
        if not any(
            other is not target
            and _watcher_component_identity(other) == _watcher_component_identity(target)
            and other.path.startswith(f"{target.path}/")
            for other in resolved_targets
        )
    ]
    for target in leaf_targets:
        if check_cancelled:
            check_cancelled()
        remaining = None if deadline is None else deadline - time.monotonic()
        if remaining is not None and remaining <= 0:
            break
        try:
            values = watcher_collector.query(target, remaining, check_cancelled)
        except (LookupError, OSError, RuntimeError, TimeoutError, ValueError):
            continue
        instance = target.component_name or (
            f"{target.component_type}@{target.host}:{target.port}"
        )
        for metric, value in values.items():
            full_metric = f"{target.path}/{metric}".replace("//", "/")
            snapshot[f"{instance}/{full_metric}"] = value
    return snapshot


def _watcher_component_identity(target: WatcherTarget) -> tuple[str, str, int, str]:
    """返回与 Watcher 路径无关的已解析组件身份。"""
    return target.component_type, target.host, target.port, target.component_name


def select_readiness_targets(
    watcher_targets: list[WatcherTarget],
    readiness: dict[str, object],
) -> list[WatcherTarget]:
    """为每个就绪指标选择路径最具体的 Watcher 数据源。
    通用 ``root`` 路径也会匹配所有子指标；最长前缀归属可避免反复遍历完整
    BaseApp/CellApp 指标树，并防止其覆盖专用的 Bots 就绪数据。
    """
    selected: set[int] = set()
    for metric in readiness:
        owner_path, separator, _ = metric.rpartition("/")
        if not separator or not owner_path:
            raise ValueError(f"readiness metric must name a direct Watcher child: {metric}")
        candidates = [
            (index, target)
            for index, target in enumerate(watcher_targets)
            if owner_path == target.path
        ]
        if not candidates:
            continue
        longest_path = max(len(target.path) for _, target in candidates)
        owners = [
            (index, target)
            for index, target in candidates
            if len(target.path) == longest_path
        ]
        owner_shapes = {(target.component_type, target.path) for _, target in owners}
        if len(owner_shapes) != 1:
            descriptions = ", ".join(
                f"{target.component_type}={target.host}:{target.port}:{target.path}"
                for _, target in owners
            )
            raise ValueError(f"ambiguous readiness target for {metric}: {descriptions}")
        selected.update(index for index, _ in owners)
    return [target for index, target in enumerate(watcher_targets) if index in selected]


def readiness_value_matches(observed: object, expected: object, configured_bots: int) -> bool:
    """匹配精确就绪值，或显式声明的数值下限。"""
    expected_value = configured_bots if expected == "$bots" else expected
    if isinstance(expected_value, dict):
        if set(expected_value) != {"min"}:
            raise ValueError(f"unsupported readiness predicate: {expected_value!r}")
        minimum = expected_value["min"]
        return (
            isinstance(observed, (int, float))
            and isinstance(minimum, (int, float))
            and observed >= minimum
        )
    return observed == expected_value


def wait_for_warmup(
    processes: list[subprocess.Popen[bytes]],
    seconds: float,
    cluster: PerformanceCluster | None = None,
    check_cancelled: Callable[[], None] | None = None,
) -> None:
    from ..workloads.bots import first_workload_exit
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if check_cancelled:
            check_cancelled()
        if cluster is not None:
            cluster.assert_running("warmup")
        workload_exit = first_workload_exit(processes)
        if workload_exit is not None:
            raise RuntimeError(f"workload exited during warmup with code {workload_exit}")
        time.sleep(min(0.25, max(deadline - time.monotonic(), 0.0)))
