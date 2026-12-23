"""无需服务器、网络或数据库的隔离回归。"""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from kbe.tools.performance.analysis.metrics import JsonlRecorder, build_summary, load_events
from kbe.tools.performance.analysis.quality import HEALTH_COUNTERS, evaluate_quality
from kbe.tools.performance.analysis.report import generate
from kbe.tools.performance.cluster.controller import PerformanceCluster
from kbe.tools.performance.cluster.readiness import (
    select_readiness_targets, wait_for_workload_ready, WorkloadReadinessError,
)
from kbe.tools.performance.collectors.sampling import record_health, runtime_snapshot
from kbe.tools.performance.collectors.watcher import parse_target
from kbe.tools.performance.core.environment import fingerprint, runtime_checks
from kbe.tools.performance.core.plan import bind_targets
from kbe.tools.performance.core.scenario import PERFORMANCE_ROOT, ROOT, validate
from kbe.tools.performance.core.workspace import Run, publish
from kbe.tools.performance.workloads.bots import stop_processes
from kbe.tools.server.runtime.watcher_client import MachineEndpointResolver, WatcherCollector


class IsolationTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def test_offline_package_with_no_engine_or_logs(self):
        package = self.root / "performance"
        shutil.copytree(PERFORMANCE_ROOT, package, ignore=shutil.ignore_patterns(
            "runs", "assets", "tests", "__pycache__"))
        outputs = self.root / "output"
        task = Run(outputs, "smoke")
        scenario = {
            "name": "smoke", "configured_bots": 1, "effective_workload_processes": 1,
            "effective_bots_transport": "kcp", "effective_workload_cids": [10000],
            "watcher_component_ids": {"baseapp": [7001], "cellapp": [8001]},
            "duration_seconds": 1, "readiness": {"root/bots/performance/clientsTotal": "$bots"},
            "watcher_targets": ["BOTS_TYPE=@bots#10000:root/bots/performance"],
            "required_watcher_samples": [{
                "instance": "bots#10000", "path": "root/bots/performance",
                "metric": "root/bots/performance/clientsTotal",
            }],
        }
        publish(task.path / "scenario.json", scenario)
        publish(task.path / "environment.json", {"scenario_sha256": fingerprint(scenario),
                                                 "build": "Release", "thresholds": {},
                                                 "runtime_components": ["bots#10000"],
                                                 "bots": 1, "workload_processes": 1, "workload": "local",
                                                 "duration_seconds": 1, "assets_sha256": "assets",
                                                 "settings_sha256": "settings",
                                                 "topology": scenario["watcher_component_ids"]})
        with JsonlRecorder(task.path / "raw.jsonl", task.id, "smoke") as recorder:
            recorder.record_request_latency("watcher", "bots", "watcher:control", 0, 1, True)
            recorder.record_sample("process", "owned-total", "cpu.percent", 5, "%")
            recorder.record("watcher", "bots#10000", "schedule.due.count", 1, "count",
                            {"kind": "counter", "operation": "watcher:bots#10000:root/bots/performance"})
            recorder.record_sample("watcher", "bots#10000", "root/bots/performance/clientsTotal", 1, "count")
            health = {"bots#10000": {"pid": 1, **dict.fromkeys(HEALTH_COUNTERS, 0)}}
            record_health(recorder, health, health, external=False)
        generate(task.path, False, task.id, "smoke")
        task.update("COMPLETED", quality="PASS")

        def command(*args, code=0):
            result = subprocess.run([sys.executable, "-B", "-E", "-S", "-m", "performance", *args,
                                     "--output-root", str(outputs), "--json"], cwd=self.root,
                                    capture_output=True, text=True, timeout=15)
            self.assertEqual(code, result.returncode, result.stdout + result.stderr)
            return json.loads(result.stdout)

        self.assertEqual(6, command("list")["count"])
        self.assertEqual(6, command("validate")["count"])
        self.assertFalse(command("doctor", "--assets-root", ".", code=5)["ready"])
        self.assertIn("error", command("run", "smoke", "--assets-root", ".", code=5))
        self.assertEqual(task.id, command("history")["runs"][0]["run_id"])
        self.assertEqual("COMPLETED", command("status", task.id)["status"])
        before = command("report", task.id)
        (task.path / "noise.log").write_text("ERROR\nAbnormal exit\nnot found msgID\n", encoding="utf-8")
        self.assertEqual(before, command("report", task.id))
        self.assertEqual("PASS", command("diagnose", task.id)["quality"]["status"])
        self.assertTrue(command("metrics", task.id, "--group", "cpu")["samples"])
        command("baseline", "save", task.id, "--name", "saved")
        self.assertEqual("COMPARABLE", command("compare", "saved", task.id)["status"])
        self.assertEqual(["saved"], command("baseline", "list")["baselines"])
        command("stop", task.id)
        self.assertFalse(command("clean", task.id)["removed"])
        self.assertTrue(command("clean", task.id, "--confirm")["removed"])

    def test_incomplete_pycommon_cannot_pass_doctor(self):
        common = self.root / "pycommon"
        common.mkdir()
        shutil.copy(ROOT / "kbe/tools/server/pycommon/Watcher.py", common)
        for external in (True, False):
            check = runtime_checks(ROOT / "kbe/bin/server", self.root, PERFORMANCE_ROOT / "assets/network_baseline",
                                   external=external)
            self.assertFalse(check["ready"])
            self.assertTrue(any("pycommon" in item for item in check["missing"]))

    def test_index_filters_other_machine_pid_and_cid(self):
        resolver = MachineEndpointResolver(self.root)
        resolver.machine_pid = 12
        resolver.owners = {("machine", 1000): 12, ("cellapp", 8001): 34}
        resolver._define = SimpleNamespace(COMPONENT_NAME={1: "cellapp"})
        records = [SimpleNamespace(componentID=cid, pid=pid, machineID=machine, intaddr="127.0.0.1", intport=port)
                   for cid, pid, machine, port in [(8001, 34, 12, 100), (8001, 56, 12, 101),
                                                   (8001, 34, 22, 102), (8002, 34, 12, 103)]]
        resolver._machines = SimpleNamespace(interfaces={1: records})
        resolver._index_discovered_components()
        self.assertEqual(("127.0.0.1", 100), resolver._cache[("cellapp", 8001)])
        self.assertNotIn(("cellapp", 8002), resolver._cache)

    def test_explicit_endpoint_replaces_automatic_source(self):
        auto = parse_target("CELLAPP_TYPE=@cellapp#8001:root/witness")
        direct = parse_target("CELLAPP_TYPE=127.0.0.1:10000:root/witness")
        args = SimpleNamespace(external=True, external_machine_pid=None)
        targets = bind_targets([auto, direct], args, {"cellapp": [8001]})
        self.assertEqual("cellapp#8001", targets[0].component_name)
        self.assertEqual([10000], [t.port for t in targets])
        with self.assertRaises(ValueError):
            bind_targets([auto], args, {"cellapp": [8001]})
        with self.assertRaises(ValueError):
            bind_targets([direct], args, {"cellapp": [8001, 8002]})
        collector = WatcherCollector(ROOT / "kbe/tools/server", owners={})
        self.addCleanup(collector.close)
        self.assertEqual(targets, collector.resolve_owned(targets * 2, time.monotonic() + 1))

    def test_external_paths_cannot_relabel_an_endpoint(self):
        collector = WatcherCollector(ROOT / "kbe/tools/server", owners={})
        self.addCleanup(collector.close)
        args = SimpleNamespace(external=True, external_machine_pid=None)
        targets = [parse_target(f"CELLAPP_TYPE=127.0.0.1:{port}:{path}")
                   for path, ports in (("root/witness", [101, 102]), ("root/tick", [102, 101]))
                   for port in ports]
        bound = bind_targets(targets, args, {"cellapp": [8010, 8011]})
        with self.assertRaisesRegex(ValueError, "端点"):
            collector.resolve_owned(bound, time.monotonic() + 1)

    def test_runtime_identity_must_match_selected_process(self):
        target = parse_target("CELLAPP_TYPE=@cellapp#8010:root/runtime")
        collector = Mock()
        collector.expected_pid.return_value = 44
        data = dict.fromkeys(HEALTH_COUNTERS, 0)
        data.update(pid=44, component="cellapp", cid=8010)
        for change in ({"pid": 45}, {"component": "bots"}, {"cid": 8011}):
            collector.query.return_value = {**data, **change}
            with self.assertRaisesRegex(RuntimeError, "不匹配"):
                runtime_snapshot(collector, [target], 1)

    def test_watcher_connect_uses_deadline_and_cancel_closes_connection(self):
        target = parse_target("BOTS_TYPE=127.0.0.1:12345:root/runtime")
        collector = WatcherCollector(ROOT / "kbe/tools/server", timeout_seconds=0.05)
        self.addCleanup(collector.close)
        connect_timeouts = []

        class FailingConnect:
            def __init__(self, _component):
                self.socket_ = None

            def connect(self, _host, _port, timeout):
                connect_timeouts.append(timeout)
                time.sleep(timeout)
                raise TimeoutError("connect timed out")

            def close(self):
                self.socket_ = None

        collector._define = SimpleNamespace(BOTS_TYPE=1)
        collector._watcher_type = FailingConnect
        started = time.monotonic()
        with self.assertRaises(TimeoutError):
            collector.query(target, 0.03)
        self.assertLess(time.monotonic() - started, 0.15)
        self.assertEqual(1, len(connect_timeouts))
        self.assertGreater(connect_timeouts[0], 0)
        self.assertLessEqual(connect_timeouts[0], 0.03)

        closed = []

        class FakeSocket:
            def settimeout(self, _timeout):
                pass

        class InterruptedWatcher:
            def __init__(self, _component):
                self.socket_ = None
                self.is_connected = False
                self.watchData = []

            def connect(self, _host, _port, _timeout):
                self.socket_ = FakeSocket()
                self.is_connected = True

            def connected(self):
                return self.is_connected

            def clearWatchData(self):
                self.watchData.clear()

            def requireQueryWatcher(self, _path, _token):
                pass

            def processOne(self, _timeout):
                self.is_connected = False
                self.socket_ = None

            def close(self):
                closed.append(True)
                self.socket_ = None
                self.is_connected = False

        collector._watcher_type = InterruptedWatcher
        with self.assertRaisesRegex(ConnectionError, "connection closed"):
            collector.query(target, 0.2)
        self.assertEqual([True], closed)
        checks = 0

        def cancel():
            nonlocal checks
            checks += 1
            if checks == 3:
                raise KeyboardInterrupt

        with self.assertRaises(KeyboardInterrupt):
            collector.query(target, 0.2, cancel)
        self.assertEqual([True, True], closed)

    def test_health_replay_requires_every_process_and_phase(self):
        path = self.root / "raw.jsonl"
        rows = {"cellapp#8001": {"pid": 11, **dict.fromkeys(HEALTH_COUNTERS, 2)},
                "bots#10000": {"pid": 22, **dict.fromkeys(HEALTH_COUNTERS, 0)}}
        with JsonlRecorder(path, "one", "smoke") as recorder:
            recorder.record_request_latency("watcher", "bots", "watcher:control", 0, 1, True)
            record_health(recorder, rows, rows, external=True)
        events = list(load_events(path))
        options = {"runtime_components": list(rows), "external": True}
        self.assertEqual("PASS", build_summary(events, **options)["quality"]["status"])
        self.assertEqual("BLOCKER", build_summary(events[:-1], **options)["quality"]["status"])
        with self.assertRaisesRegex(ValueError, "重复"):
            build_summary([*events, events[-1]], **options)

    def test_balanced_total_cannot_hide_an_underfilled_bots_process(self):
        targets = [parse_target(f"BOTS_TYPE=@bots#{cid}:root/bots/performance") for cid in (10000, 10001)]
        collector = Mock(timeout_seconds=0.01)
        collector.resolve_owned.return_value = targets
        collector.query.side_effect = lambda t, timeout, check_cancelled=None: {
            "clientsTotal": 3 if t == targets[0] else 5
        }
        with self.assertRaisesRegex(WorkloadReadinessError, "expected=4"):
            wait_for_workload_ready([Mock(poll=Mock(return_value=None)) for _ in targets], collector, targets,
                                    0.1, {"root/bots/performance/clientsTotal": "$bots"}, 8)

    def test_missing_witness_source_cannot_pass(self):
        targets = [parse_target(f"CELLAPP_TYPE=@cellapp#{cid}:root/witness") for cid in (8001, 8002)]
        collector = Mock(timeout_seconds=0.01)
        collector.resolve_owned.return_value = targets
        collector.query.side_effect = lambda t, timeout, check_cancelled=None: {
            "active": 8
        } if t == targets[0] else {}
        with self.assertRaisesRegex(WorkloadReadinessError, "1/2"):
            wait_for_workload_ready([Mock(poll=Mock(return_value=None))], collector, targets, 0.1,
                                    {"root/witness/active": "$bots"}, 8)

    def test_runtime_quality_is_structured(self):
        for key, expected in (("unknownMessages", "BLOCKER"), ("sendFailures", "BLOCKER"),
                              ("pythonExceptions", "BLOCKER"), ("sendBackpressure", "PASS")):
            data = {"requests": {"total": 1}, "counters": {f"runtime.{key}": 1}}
            self.assertEqual(expected, evaluate_quality(data, {}, {}, 1)["status"])
        with self.assertRaises(ValueError):
            validate({"name": "smoke", "bots": 8, "server_readiness": {"pattern": "ready"}})
        target = parse_target("BOTS_TYPE=@bots#10000:root/runtime")
        with patch("kbe.tools.performance.collectors.sampling.query_watcher_batch",
                   return_value=[(target, 0, 1, {}, None)]), self.assertRaises(RuntimeError):
            runtime_snapshot(Mock(), [target], 1)

    def test_readiness_requires_the_direct_parent_watcher(self):
        parent = parse_target("BOTS_TYPE=@bots:root/bots/performance")
        leaf = parse_target("BOTS_TYPE=@bots:root/bots/performance/clientsTotal")
        metric = "root/bots/performance/clientsTotal"
        self.assertEqual([parent], select_readiness_targets([parent, leaf], {metric: "$bots"}))
        with self.assertRaisesRegex(ValueError, "没有采集目标"):
            validate({
                "name": "leaf", "bots": 1,
                "watcher_targets": ["BOTS_TYPE=@bots:root/bots/performance/clientsTotal"],
                "readiness": {metric: "$bots"},
            })
        with self.assertRaisesRegex(ValueError, "路径"):
            parse_target("BOTS_TYPE=@bots:root//bots/performance")
        self.assertEqual("root/witness", parse_target("CELLAPP_TYPE=@cellapp:root/witness/").path)

    def test_stop_during_startup_reaps_only_started_children(self):
        task = Run(self.root, "cancel")
        args = SimpleNamespace(assets_root=self.root, server_binary_dir=self.root, cluster_startup_timeout=10)
        specs = [{"name": name, "component_id": i, "global_order": i, "executable": name}
                 for i, name in enumerate(("machine", "dbmgr", "baseapp"), 1)]
        cluster = PerformanceCluster(args, SimpleNamespace(components=specs, scenario={}), task)
        prefix = "kbe.tools.performance.cluster.controller."
        with patch(prefix + "subprocess.Popen") as launch, patch.object(task, "wait", side_effect=KeyboardInterrupt):
            launch.return_value.poll.return_value = None
            with self.assertRaises(KeyboardInterrupt):
                cluster.start()
            cluster.stop()
            launch.assert_called_once()
            launch.return_value.terminate.assert_called_once()
            launch.return_value.wait.assert_called_once()

    def test_timeout_kills_only_unresponsive_children(self):
        slow, exited = Mock(), Mock()
        slow.poll.return_value = None
        exited.poll.return_value = 0
        slow.wait.side_effect = [subprocess.TimeoutExpired("owned", 5), 0]
        stop_processes([slow, exited])
        slow.kill.assert_called_once()
        exited.terminate.assert_not_called()
        exited.kill.assert_not_called()
