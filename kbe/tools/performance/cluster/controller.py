"""本地集群直接由本轮任务持有，清单仅用于诊断，不用于按历史 PID 杀进程。"""

from __future__ import annotations

import os
import subprocess
import time
from collections import Counter

from ...server.runtime.runtime_config import build_environment
from ..core.scenario import ROOT, scenario_cluster_environment
from ..core.workspace import publish
from ..workloads.bots import stop_processes


class PerformanceCluster:
    def __init__(self, args, plan, task):
        self.args = args
        self.plan = plan
        self.task = task
        self.root = task.path / "runtime/server"
        self.processes = {}
        self.owners = {}
        self.machine_pid = None

    def start(self):
        self.task.check()
        self.root.mkdir(parents=True)
        env = build_environment(ROOT, self.args.assets_root, self.task.path)
        env["KBE_BIN_PATH"] = str(self.args.server_binary_dir)
        env.update(scenario_cluster_environment(self.plan.scenario))
        deadline = time.monotonic() + self.args.cluster_startup_timeout
        for spec in self.plan.components:
            self.assert_running("startup")
            if time.monotonic() >= deadline:
                raise TimeoutError("cluster startup timed out")
            name, cid = spec["name"], spec["component_id"]
            process = subprocess.Popen(
                [str(spec["executable"]), f"--cid={cid}", f"--gus={spec['global_order']}", "--hide=1"],
                cwd=self.root, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
            )
            self.processes[(name, cid)] = process
            self.owners[(name, cid)] = process.pid
            if name == "machine":
                self.machine_pid = process.pid
            # 等待 Machine 建立发现端点；每个间隔都响应取消，不等待整组启动完毕。
            self.task.wait(1.0 if name == "machine" else 0.15)
        self.assert_running("startup")
        publish(self.root / "components.json", {"components": [
            {"name": name, "component_id": cid, "pid": pid} for (name, cid), pid in self.owners.items()
        ]})
        counts = Counter(name for name, _ in self.owners)
        return {f"cluster:{name}:{cid}" if counts[name] > 1 else f"cluster:{name}": pid
                for (name, cid), pid in self.owners.items()}

    def stop(self):
        stop_processes(list(reversed(self.processes.values())))

    def assert_running(self, phase):
        self.task.check()
        for (name, cid), process in self.processes.items():
            code = process.poll()
            if code is not None:
                raise ChildProcessError(f"{name}#{cid} exited during {phase}, code={code}")
