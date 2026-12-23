"""只维护本轮持有句柄的负载进程。"""

from __future__ import annotations

import os
import shlex
import time
import subprocess
from pathlib import Path
from typing import Any

from ...server.runtime.topology import platform_executable_name


def bots_command(args, scenario: dict, transport: str, fallback: bool) -> str:
    command = args.command or (
        f'"{args.server_binary_dir / platform_executable_name("bots")}" '
        "--cid={cid} --gus={gus} --hide=1"
    )
    if args.command:
        options = shlex.split(command, posix=os.name != "nt")
        for key in ("cid", "gus"):
            template = f"--{key}={{{key}}}"
            supplied = [word for word in options if word == f"--{key}" or word.startswith(f"--{key}=")]
            if not supplied:
                command += " " + template
            elif supplied != [template]:
                raise ValueError(f"自定义 Bots 命令请使用 {template} 或省略该参数")
    # 即使不开启 Logger，Watcher 也需要从 Machine 发现每一个 Bots 进程。
    if "--publish-component" not in command:
        command += " --publish-component"
    if args.bots_dev:
        command += " --dev"
    if args.reuse_existing_accounts or scenario.get("reuse_existing_accounts"):
        command += " --reuse-existing-accounts"
    return f"{command} --bots-transport={transport} --bots-allow-tcp-fallback={str(fallback).lower()}"


def partition_batch_size(batch_size: int, process_count: int) -> int:
    """将总 Bots 批次转换为各进程相等的批次。"""
    if batch_size < 1 or process_count < 1:
        raise ValueError("batch size and process count must be positive")
    if batch_size % process_count != 0:
        raise ValueError("aggregate bots batch size must be divisible by bots process count")
    return batch_size // process_count


def resolve_bots_schedule(scenario: dict[str, Any], bots: int) -> tuple[float, int]:
    """将场景声明的连接速率转换为精确的 Bots 添加计划。"""
    tick_time = float(scenario.get("bots_tick_time", 0.1))
    if tick_time <= 0:
        raise ValueError("bots_tick_time must be positive")
    if bots < 1:
        raise ValueError("bots must be positive")
    if "bots_tick_count" in scenario:
        tick_count = int(scenario["bots_tick_count"])
        if tick_count < 1:
            raise ValueError("bots_tick_count must be positive")
        return tick_time, tick_count
    if "connect_rate_per_second" not in scenario:
        return tick_time, max(1, min(50, bots // 10))
    connect_rate = float(scenario["connect_rate_per_second"])
    if connect_rate <= 0:
        raise ValueError("connect_rate_per_second must be positive")
    # 调整周期而不是舍入后接受速率漂移；例如 25/s 转换为每 0.08s 添加 2 个。
    tick_count = max(1, round(connect_rate * tick_time))
    return tick_count / connect_rate, tick_count


def start_workload_commands(
    command: str | None,
    process_count: int,
    cid_start: int,
    gus_start: int,
    environment: dict[str, str] | None = None,
    working_directory: Path | None = None,
    check_cancelled=None,
) -> list[subprocess.Popen[bytes]]:
    """启动本轮拥有的压测进程组；若中途失败，立即清理已经启动的成员。"""
    if not command:
        return []
    processes: list[subprocess.Popen[bytes]] = []
    try:
        for index in range(process_count):
            if check_cancelled:
                check_cancelled()
            rendered = (
                command.replace("{index}", str(index))
                .replace("{cid}", str(cid_start + index))
                .replace("{gus}", str(gus_start + index))
            )
            process = start_command(rendered, environment, working_directory)
            if process is None:
                raise ValueError("workload command cannot be empty")
            processes.append(process)
        return processes
    except BaseException:
        stop_processes(processes)
        raise


def start_command(
    command: str | None,
    environment: dict[str, str] | None = None,
    working_directory: Path | None = None,
) -> subprocess.Popen[bytes] | None:
    if not command:
        return None
    # Windows 路径引号交给 CreateProcess 解析；shlex(posix=False) 会把 argv[0]
    # 两侧引号保留下来，导致含空格的可执行文件路径无法启动。
    args: str | list[str] = command if os.name == "nt" else shlex.split(command)
    if not args:
        return None
    return subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            env=environment, cwd=working_directory,
                            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)


def first_workload_exit(processes: list[subprocess.Popen[bytes]]) -> int | None:
    """当压测组成员本应存活时，返回首个已经退出的进程代码。"""
    for process in processes:
        result = process.poll()
        if result is not None:
            return result
    return None


def stop_processes(processes: list[subprocess.Popen[bytes]]) -> None:
    """全组共享等待预算，单个进程拒绝退出不能阻止回收其他成员。"""
    for method in ("terminate", "kill"):
        for process in processes:
            if process.poll() is None:
                try:
                    getattr(process, method)()
                except OSError:
                    pass
        deadline = time.monotonic() + 5
        pending = []
        for process in processes:
            try:
                process.wait(timeout=max(0, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                pending.append(process)
        if not pending:
            return
        processes = pending
    raise ChildProcessError(f"未能回收本轮进程 {[p.pid for p in pending]}")
