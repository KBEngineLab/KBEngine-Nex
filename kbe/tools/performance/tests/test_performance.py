"""离线验证压测工具的配置、报告及任务管理，不连接引擎或数据库。"""

import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from kbe.tools.performance import cli
from kbe.tools.performance.analysis.diagnose import diagnose
from kbe.tools.performance.analysis.metrics import JsonlRecorder, LatencyHistogram
from kbe.tools.performance.analysis.report import (
    SUMMARY_BUDGET, compact_size, generate, limit_summary, login_summary, transfer_summary,
)
from kbe.tools.performance.analysis.quality import HEALTH_COUNTERS, check_workload, evaluate_quality
from kbe.tools.performance.cluster.assets import prepare_assets
from kbe.tools.performance.collectors.watcher import WatcherSchedule
from kbe.tools.performance.collectors.sampling import record_health
from kbe.tools.performance.core.environment import asset_errors, detect_build, fingerprint, snapshot
from kbe.tools.performance.core.plan import build_plan
from kbe.tools.performance.core import runner as runner_module
from kbe.tools.performance.core.scenario import (
    PERFORMANCE_ROOT, SCENARIOS, load_scenario, merge_watcher_target_specs, resolve_readiness, validate,
)
from kbe.tools.performance.core.workspace import Run, default_output, publish, read_json
from kbe.tools.server.runtime.runtime_config import create_config_overlay, isolated_environment
from kbe.tools.server.runtime.watcher_client import parse_target


class PerformanceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.assets = PERFORMANCE_ROOT / "assets/network_baseline"

    def command(self, *args, code=0):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            actual = cli.main([*args, "--output-root", str(self.root), "--json"])
        self.assertEqual(actual, code, output.getvalue())
        return json.loads(output.getvalue())

    def test_all_builtin_scenarios(self):
        result = self.command("validate")
        self.assertEqual(6, result["count"])
        self.assertCountEqual(["smoke", "baseline", "stress", "capacity", "soak", "login_storm"],
                              [row["id"] for row in result["scenarios"]])
        self.assertEqual(self.command("list"), result)
        self.assertEqual(10, load_scenario(SCENARIOS / "soak.json")["sample_interval"])
        configured = load_scenario(SCENARIOS / "baseline.json")
        configured["bots"] = 8
        configured["readiness"]["root/witness/active"] = {"min_fraction": 0.95}
        validate(configured)
        readiness = resolve_readiness(configured)
        self.assertEqual({"min": 8}, readiness["root/witness/active"])
        self.assertEqual("$bots", readiness["root/bots/performance/clientsTotal"])
        configured["readiness"]["root/witness/active"]["min_fraction"] = 1.1
        with self.assertRaises(ValueError):
            validate(configured)
        run = ("run", "--assets-root", str(self.assets))
        self.command(*run, "smoke", "--max-bots", "1", code=2)
        self.command(*run, "smoke", "--duration", "nan", code=2)
        self.command(*run, "capacity", "--steps", "4,2", code=2)
        self.command(*run, "capacity", "--steps", "2,4", "--bots-processes", "3", code=2)
        self.command(*run, "capacity", "--steps", "4,8", "--max-bots", "6", code=2)
        self.assertEqual([], self.command("history")["runs"])

    def test_module_entrypoint_from_tools_directory(self):
        result = subprocess.run(
            [sys.executable, "-B", "-m", "performance", "validate", "--json"],
            cwd=PERFORMANCE_ROOT.parent,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertEqual(6, json.loads(result.stdout)["count"])

        doctor = subprocess.run(
            [sys.executable, "-B", "-m", "performance", "doctor",
             "--assets-root", str(self.assets), "--external", "--json"],
            cwd=PERFORMANCE_ROOT.parent,
            capture_output=True,
            text=True,
        )
        self.assertIn(doctor.returncode, (0, 5), doctor.stdout + doctor.stderr)
        report = json.loads(doctor.stdout)
        self.assertFalse(any("No module named" in item for item in report["missing"]))

        standalone = self.root / "standalone"
        standalone.mkdir()
        shutil.copytree(
            PERFORMANCE_ROOT,
            standalone / "performance",
            ignore=shutil.ignore_patterns("__pycache__", "runs", "tests"),
        )
        offline = subprocess.run(
            [sys.executable, "-B", "-m", "performance", "validate", "--json"],
            cwd=standalone,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertEqual(6, json.loads(offline.stdout)["count"])

    def test_bad_config_fails_before_start(self):
        for extra in ({"bots": True}, {"watcher_targets": "target"}, {"readiness": []},
                      {"bots_tick_count": 0}, {"external_timeout_seconds": -1}, {"reliable_udp_min_rto_ms": 70000},
                      {"reliable_udp_tick_interval_ms": 0}, {"bots_account_suffix_start": False},
                      {"fixture": "local"}, {"operation_mix": {}}, {"database_connections": 12},
                      {"database_host": "local"}, {"measure_login": True}, {"measure_login": "true"},
                      {"workload_environment": {"KBE_PERF_MODE": "relogin"}},
                      {"duration_seconds": float("inf")}, {"watcher_intervals": {"bad": 1}},
                      {"cluster_environment": {"KBE_PERF_DB_PASSWORD": "dummy"}},
                      {"workload_environment": {"PATH": "invalid"}}, {"name": "../test"}):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                validate({"name": "one", "bots": 1, **extra})
        path = self.root / "a.json"
        for parent in ("a.json", "../b.json"):
            publish(path, {"extends": parent})
            self.command("validate", str(path), code=2)
        publish(path, {"name": "a", "bots": 1, "thresholds": "limits.json"})
        publish(self.root / "limits.json", {"tick_p99_max_ms": "bad"})
        self.command("validate", str(path), code=2)
        publish(path, {"name": "a", "bots": 1,
                       "watcher_targets": ["BOTS_TYPE=@bots:root/bots/performance"],
                       "thresholds": "limits.json"})
        publish(self.root / "limits.json", {"blocker_consecutive_samples": 10})
        self.command("validate", str(path), code=2)

    def offline_plan(self, name, *options, **settings):
        path = SCENARIOS / f"{name}.json"
        args = cli.parser_for_cli().parse_args([
            "run", "--scenario", str(path), "--external", "--command", f'"{sys.executable}"',
            "--external-machine-pid", "123",
            "--assets-root", str(self.assets), *options,
        ])
        args.scenario = path
        with patch("kbe.tools.performance.core.plan.runtime_checks", return_value={"ready": True}):
            return args, build_plan(args, {**load_scenario(path), **settings})

    def test_readiness_targets_are_due_at_measurement_start(self):
        _, plan = self.offline_plan(
            "stress", "--profile", "high-load", "--performance-probes", "off",
            "--bots", "8", "--bots-processes", "8", "--duration", "6",
            watcher_component_ids={"baseapp": [7001, 7002, 7003], "cellapp": list(range(8001, 8007))},
        )
        plan.schedule.start(100)
        owners = [t for t in plan.targets if t.path in ("root/bots/performance", "root/witness")]
        self.assertEqual(14, len(owners))
        self.assertTrue(all(plan.schedule.due(t, 100) for t in owners))
        self.assertTrue(any(not plan.schedule.due(t, 100) for t in plan.targets))
        self.assertFalse(any(t.path.startswith(("root/transfers/", "root/spaces", "root/scriptStages",
                                                "root/witness/", "root/cprofiles/")) for t in plan.targets))

    def test_run_overrides_reach_xml_and_snapshots(self):
        args, plan = self.offline_plan(
            "soak", "--performance-probes", "on", "--kcp-interval", "250", "--kcp-min-rto", "50",
            "--external-timeout", "120", reliable_udp_tick_interval_ms=20, reliable_udp_min_rto_ms=30,
        )
        self.assertTrue(any(t.path == "root/transfers/handoff" for t in plan.targets))
        _, conditions = prepare_assets(args, plan, self.root)
        config = ET.parse(self.root / "config-overlay/res/server/kbengine.xml")
        scenario = read_json(self.root / "scenario.json")
        self.assertEqual(fingerprint(scenario), conditions["scenario_sha256"])
        self.assertEqual("true", config.findtext("performanceProbes/enabled"))
        self.assertTrue(scenario["performance_probes_enabled"])
        for field, node, value in (("reliable_udp_tick_interval_ms", "reliableUDP/tickInterval", 250),
                                   ("reliable_udp_min_rto_ms", "reliableUDP/minRTO", 50),
                                   ("external_timeout_seconds", "timeout/external", 120)):
            self.assertEqual(value, float(config.findtext("channelCommon/" + node)))
            self.assertEqual(value, scenario[field])
            self.assertEqual(value, conditions[field])

    def test_high_load_profile_is_explicit_and_preserves_scale(self):
        _, default = self.offline_plan("stress")
        self.assertNotIn("profile", default.scenario)
        self.assertNotIn("reliable_udp_tick_interval_ms", default.scenario)
        self.assertEqual(50, default.scenario["connect_rate_per_second"])
        args, plan = self.offline_plan(
            "stress", "--profile", "high-load", "--bots", "4000", "--bots-processes", "8",
            "--baseapp-count", "3", "--cellapp-count", "6", "--duration", "60", "--warmup", "30",
            "--witness-min-fraction", "0.95", "--watcher-concurrency", "4",
        )
        self.assertEqual((8, 500, 3, 6), (plan.processes, plan.bots_per_process, plan.baseapps, plan.cellapps))
        self.assertEqual(4, args.watcher_concurrency)
        self.assertEqual(10, args.watcher_timeout)
        self.assertEqual(60, plan.scenario["duration_seconds"])
        self.assertEqual(100, plan.scenario["connect_rate_per_second"])
        self.assertEqual({"min": 3800}, plan.scenario["readiness"]["root/witness/active"])
        self.assertEqual("$bots", plan.scenario["readiness"]["root/bots/performance/clientsTotal"])
        self.assertEqual(0, plan.scenario["readiness"]["root/bots/performance/networkErrors"])
        self.assertTrue(plan.scenario["performance_probes_enabled"])
        self.assertEqual(30, plan.scenario["watcher_intervals"]["CELLAPP_TYPE:root/witness"])
        _, off = self.offline_plan("stress", "--performance-probes", "off", "--kcp-interval", "250")
        self.assertNotIn("external_timeout_seconds", off.scenario)
        self.assertEqual("$bots", off.scenario["readiness"]["root/witness/active"])

    def test_invalid_experiment_options_fail_before_start(self):
        cases = [
            ("stress", "--performance-probes", "false"), ("login_storm", "--performance-probes", "off"),
            ("stress", "--kcp-interval", "9"), ("stress", "--kcp-interval", "1001"),
            ("stress", "--kcp-min-rto", "0"), ("stress", "--kcp-min-rto", "60001"),
            ("stress", "--bots-transport", "tcp", "--kcp-interval", "10"),
            ("login_storm", "--kcp-min-rto", "50"), ("stress", "--external-timeout", "nan"),
            ("stress", "--witness-min-fraction", "0"), ("stress", "--witness-min-fraction", "1.01"),
        ]
        with patch("kbe.tools.performance.core.runner._execute") as execute:
            for options in cases:
                with self.subTest(options=options):
                    self.command("run", *options, "--assets-root", str(self.assets), code=2)
            execute.assert_not_called()
        self.assertEqual([], self.command("history")["runs"])

    def test_multi_cell_witness_gate_uses_same_round_total(self):
        metric = "root/witness/active"
        scenario = {"readiness": {metric: {"min": 8}}, "watcher_component_ids": {"cellapp": [8001, 8002]},
                    "required_watcher_samples": [
                        {"instance": f"cellapp#{cid}", "path": "root/witness", "metric": metric}
                        for cid in (8001, 8002)
                    ]}
        samples = {f"watcher.cellapp#{cid}.{metric}": {"min": 8, "max": 8, "count": 1}
                   for cid in (8001, 8002)}
        operations = {f"watcher:cellapp#{cid}:root/witness": {"schedule.due.count": 1}
                      for cid in (8001, 8002)}
        summary = {"requests": {"total": 1}, "samples": samples, "operation_counters": operations}

        def status():
            summary["quality"] = evaluate_quality(summary, {}, scenario["readiness"], 8)
            check_workload(summary, scenario, {})
            return summary["quality"]["status"]

        self.assertEqual("BLOCKER", status())
        total = samples[f"aggregate.cellapp.{metric}"] = {"min": 8, "max": 8, "count": 1}
        self.assertEqual("PASS", status())
        total["count"] = 0
        self.assertEqual("BLOCKER", status())
        total["count"] = 1
        total["min"] = 7
        self.assertEqual("BLOCKER", status())

    def test_controller_latency_has_its_own_limit(self):
        summary = {"requests": {"total": 2}, "latency": {
            "watcher:cellapp:root": {"p99_ms": 300}, "login": {"p99_ms": 100},
        }}
        quality = evaluate_quality(summary, {"watcher_latency_p99_max_ms": 200,
                                             "request_latency_p99_max_ms": 500}, {}, 0)
        self.assertEqual("SLOW", quality["status"])
        self.assertEqual(["watcher:cellapp:root p99=300.00ms > 200.00ms"], quality["slow"])

    def test_assets_required_for_all_run_modes(self):
        for args in (("run", "smoke"), ("run", "capacity"), ("doctor",), ("run", "smoke", "--external")):
            self.assertIn("--assets-root", self.command(*args, code=2)["error"])
        for args in (("--database-host", "localhost"), ("--use-assets-database",)):
            self.command("run", "smoke", "--assets-root", str(self.assets), *args, code=2)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(2, cli.main([
                "run", "smoke", "--assets-root", str(self.assets), "--database-password", "secret-value", "--json",
            ]))
        self.assertNotIn("secret-value", output.getvalue())
        self.command("run", "smoke", "--external", "--command", "bots", "--assets-root", str(self.root), code=5)
        self.assertEqual([], self.command("history")["runs"])
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(PERFORMANCE_ROOT / "runs", default_output())

    def test_assets_layout_and_incomplete_xml(self):
        self.assertFalse(asset_errors(self.assets))
        shutil.copytree(self.assets, self.root / "scripts")
        config = self.root / "kbengine.xml"
        config.write_text("<root/>", encoding="utf-8")
        self.assertFalse(asset_errors(self.root))
        entry = self.root / "scripts/bots/kbemain.py"
        entry.unlink()
        config.write_text("<root>", encoding="utf-8")
        self.assertCountEqual([str(config), str(entry)], asset_errors(self.root))

    def test_database_comes_from_assets_only(self):
        with patch.dict(os.environ, {"KBE_PERF_MODE": "dense", "KBE_PERF_DB_PASSWORD": "dummy"}, clear=True):
            self.assertEqual({}, isolated_environment())
            config = self.root / "kbengine.xml"
            source = ("<root><dbmgr><databaseInterfaces><default><databaseName>original</databaseName>"
                      "<numConnections>7</numConnections><auth><password>sentinel</password><encrypt>true</encrypt>"
                      "</auth></default><extra/></databaseInterfaces></dbmgr></root>")
            config.write_text(source, encoding="utf-8")
            path = create_config_overlay(self.root, self.root, 2)
            self.assertEqual(source, config.read_text(encoding="utf-8"))
            self.assertEqual(ET.tostring(ET.parse(config).find("dbmgr")), ET.tostring(ET.parse(path).find("dbmgr")))
            args = cli.parser_for_cli().parse_args(["run", "smoke", "--assets-root", str(self.root)])
            args.custom_command = args.custom_components = False
            scenario = {"configured_bots": 2, "effective_workload_processes": 1,
                        "effective_bots_transport": "tcp", "duration_seconds": 3}
            before = snapshot(args, scenario, {})
            self.assertNotIn("sentinel", json.dumps(before))
            config.write_text(source.replace("sentinel", "changed"), encoding="utf-8")
            self.assertEqual(before, snapshot(args, scenario, {}))
            config.write_text(source.replace(">7<", ">8<"), encoding="utf-8")
            self.assertNotEqual(before, snapshot(args, scenario, {}))

    def test_build_detection_rejects_mixed_builds(self):
        info = {"bots": {"build": "Debug", "python": "3.15.3"}}
        self.assertEqual("Debug", detect_build(info, "Unknown")["build"])
        with self.assertRaises(ValueError):
            detect_build(info, "Release")
        with self.assertRaises(ValueError):
            detect_build({**info, "cellapp": {"build": "Release", "python": "3.15.3"}}, "Unknown")

    def test_capacity_stops_at_first_non_pass(self):
        def simulate(args, scenario):
            quality = "PASS" if args.bots == 2 else "SLOW"
            return {"status": "COMPLETED", "quality": {"status": quality}, "run_id": str(args.bots)}

        with patch.object(cli, "run", side_effect=simulate) as runner:
            result = self.command("run", "capacity", "--assets-root", str(self.assets), "--steps", "2,4,8", code=3)
        self.assertEqual(2, runner.call_count)
        self.assertEqual(2, result["highest_passing_bots"])
        self.assertEqual(4, result["first_non_passing_bots"])
        self.assertEqual([2, 4], [step["bots"] for step in result["steps"]])

    def test_stop_and_explicit_cleanup_are_scoped(self):
        task = Run(self.root, "smoke")
        other = Run(self.root, "smoke")
        self.assertEqual(2, len(self.command("status")["runs"]))
        self.command("clean", task.id, "--confirm", code=2)
        self.command("clean", "../smoke", "--confirm", code=2)
        self.assertTrue(self.command("stop", task.id)["stop_requested"])
        with self.assertRaises(KeyboardInterrupt):
            task.check()
        other.check()
        task.update("CANCELLED")
        self.assertFalse(self.command("clean", task.id)["removed"])
        self.assertTrue(task.path.exists())
        self.assertTrue(self.command("clean", task.id, "--confirm")["removed"])
        self.assertFalse(task.path.exists())
        self.assertTrue(other.path.exists())

    def test_quality_uses_bot_partitions_and_server_total(self):
        readiness = {"root/bots/performance/clientsTotal": "$bots", "root/witness/active": "$bots"}
        samples = {f"watcher.bots#{cid}.root/bots/performance/clientsTotal": {"min": 250, "max": 250}
                   for cid in range(8)}
        witness = samples["watcher.cellapp#8001.root/witness/active"] = {"min": 2000, "max": 2000}
        summary = {"requests": {"total": 1}, "samples": samples}
        self.assertEqual("PASS", evaluate_quality(summary, {}, readiness, 2000, 8)["status"])
        missing = samples.pop("watcher.bots#7.root/bots/performance/clientsTotal")
        self.assertEqual("BLOCKER", evaluate_quality(summary, {}, readiness, 2000, 8)["status"])
        samples["watcher.bots#7.root/bots/performance/clientsTotal"] = missing
        witness["min"] = 1999
        self.assertEqual("BLOCKER", evaluate_quality(summary, {}, readiness, 2000, 8)["status"])
        self.assertEqual("UNKNOWN", evaluate_quality({}, {}, {}, 1)["status"])

    def recorded(self, name="example", **extra):
        task = Run(self.root, name)
        scenario = {
            "name": name, "configured_bots": 1, "effective_workload_processes": 1,
            "effective_bots_transport": "kcp", "effective_workload_cids": [10000],
            "watcher_component_ids": {"baseapp": [7001], "cellapp": [8001]},
            "duration_seconds": 1,
            "watcher_targets": ["BOTS_TYPE=@bots#10000:root/bots/performance"],
            "readiness": {"root/bots/performance/clientsTotal": "$bots"},
            "required_watcher_samples": [{
                "instance": "bots#10000", "path": "root/bots/performance",
                "metric": "root/bots/performance/clientsTotal",
            }],
            **extra,
        }
        publish(task.path / "scenario.json", scenario)
        publish(task.path / "environment.json", {"scenario_sha256": fingerprint(scenario),
                                                 "build": "Release", "thresholds": {},
                                                 "runtime_components": ["bots#10000"],
                                                 "bots": 1, "workload_processes": 1,
                                                 "workload": "local", "duration_seconds": 1,
                                                 "assets_sha256": "assets", "settings_sha256": "settings",
                                                 "topology": scenario["watcher_component_ids"]})
        with JsonlRecorder(task.path / "raw.jsonl", task.id, name) as stream:
            stream.record_request_latency("watcher", "bots", "watcher:control", 0, 1, True)
            stream.record_sample("process", "owned-total", "cpu.percent", 25, "%")
            stream.record("watcher", "bots#10000", "schedule.due.count", 1, "count",
                          {"kind": "counter", "operation": "watcher:bots#10000:root/bots/performance"})
            stream.record_sample("watcher", "bots#10000", "root/bots/performance/clientsTotal", 1, "count")
            stream.record_sample("watcher", "bots", "root/other", 42)
            stream.record_sample("watcher", "cellapp#8001", "root/tick/lastMicros", 75000, "micros")
            health = {"bots#10000": {"pid": 1, **dict.fromkeys(HEALTH_COUNTERS, 0)}}
            record_health(stream, health, health, external=False)
        result = generate(task.path, False, task.id, name)
        task.update("COMPLETED", quality=result["quality"]["status"])
        return task

    def test_report_roundtrip_and_filter(self):
        task = self.recorded()
        result = read_json(task.path / "result.json")
        self.assertLess((task.path / "result.json").stat().st_size, 3072)
        self.assertEqual("PASS", result["quality"]["status"])
        self.assertIsNone(result["business_requests"])
        self.assertEqual(1, result["watcher_requests"]["total"])
        self.assertFalse((task.path / "summary.full.json").exists())
        key = "watcher.bots.root/other"
        self.assertNotIn(key, read_json(task.path / "summary.json")["samples"])
        rebuilt = self.command("report", task.id, "--full-report")
        self.assertEqual(result, rebuilt)
        self.assertIn(key, read_json(task.path / "summary.full.json")["samples"])
        self.assertEqual("tick", self.command("diagnose", task.id)["diagnostics"][0]["category"])
        data = self.command("metrics", task.id, "--group", "tick", "--component", "cellapp",
                            "--instance", "cellapp#8001", "--metric", "lastMicros", "--start", "0", "--end", "10")
        self.assertEqual(["watcher.cellapp#8001.root/tick/lastMicros"], list(data["samples"]))
        self.command("metrics", task.id, "--start", "5", "--end", "5", code=2)
        self.assertTrue((task.path / "report.md").is_file())

    def test_missing_activity_cannot_pass(self):
        task = self.recorded(require_activity=["/migrationCallbackCalls"])
        self.assertEqual("BLOCKER", self.command("report", task.id, code=1)["quality"]["status"])
        self.command("baseline", "save", task.id, "--name", "bad", code=2)

    def test_missing_required_sample_blocks_report(self):
        task = self.recorded()
        raw = task.path / "raw.jsonl"
        events = [json.loads(line) for line in raw.read_text(encoding="utf-8").splitlines()]
        events = [event for event in events if not (
            event["component"] == "watcher"
            and event["metric"] == "root/bots/performance/clientsTotal"
        )]
        raw.write_text("".join(json.dumps(event, separators=(",", ":")) + "\n" for event in events),
                       encoding="utf-8")
        result = self.command("report", task.id, code=1)
        self.assertEqual("BLOCKER", result["quality"]["status"])
        self.assertIn("incomplete steady Watcher samples", " ".join(result["quality"]["blockers"]))

    def test_missing_environment_snapshot_cannot_leave_stale_pass(self):
        task = self.recorded()
        (task.path / "environment.json").unlink()
        result = self.command("report", task.id, code=1)
        self.assertEqual("BLOCKER", result["quality"]["status"])
        self.assertEqual("BLOCKER", self.command("status", task.id)["quality"])
        self.assertEqual("BLOCKER", self.command("history")["runs"][0]["quality"])

    def test_terminal_status_without_result_cannot_expose_pass(self):
        task = Run(self.root, "incomplete")
        task.update("COMPLETED", quality="PASS")
        self.assertEqual("UNKNOWN", self.command("status", task.id)["quality"])
        self.assertEqual("UNKNOWN", self.command("history")["runs"][0]["quality"])

    def test_overlay_cleanup_retries_and_always_publishes_terminal_report(self):
        args = SimpleNamespace(output_root=self.root, full_report=False)
        plan = SimpleNamespace()

        def execute(_args, _plan, task, _resources):
            overlay = task.path / "config-overlay/res/server/kbengine.xml"
            overlay.parent.mkdir(parents=True, exist_ok=True)
            overlay.write_text("<root/>", encoding="utf-8")
            if task.state["scenario"] == "cancel":
                raise KeyboardInterrupt

        def generate(output, _detailed, run_id, name, status, failure):
            return {"run_id": run_id, "scenario": name, "status": status,
                    "quality": {"status": "BLOCKER" if status == "FAILED" else "PASS"},
                    **({"failure": failure} if failure else {})}

        real_unlink = Path.unlink
        transient_calls = 0

        def transient_unlink(path, *positional, **keyword):
            nonlocal transient_calls
            if path.name == "kbengine.xml":
                transient_calls += 1
                if transient_calls == 1:
                    raise PermissionError("temporary lock")
            return real_unlink(path, *positional, **keyword)

        with patch.object(runner_module, "build_plan", return_value=plan), \
                patch.object(runner_module, "_execute", side_effect=execute), \
                patch.object(runner_module, "generate", side_effect=generate), \
                patch.object(Path, "unlink", transient_unlink):
            completed = runner_module.run(args, {"name": "transient"})
        self.assertEqual("COMPLETED", completed["status"])
        self.assertEqual(2, transient_calls)
        completed_task = next(self.root.glob("transient-*"))
        self.assertFalse((completed_task / "config-overlay/res/server/kbengine.xml").exists())

        def permanent_unlink(path, *positional, **keyword):
            if path.name == "kbengine.xml":
                raise PermissionError("persistent lock")
            return real_unlink(path, *positional, **keyword)

        with patch.object(runner_module, "build_plan", return_value=plan), \
                patch.object(runner_module, "_execute", side_effect=execute), \
                patch.object(runner_module, "generate", side_effect=generate), \
                patch.object(Path, "unlink", permanent_unlink):
            failed = runner_module.run(args, {"name": "permanent"})
        self.assertEqual("FAILED", failed["status"])
        self.assertEqual("cleanup", failed["failure"]["phase"])
        failed_task = next(self.root.glob("permanent-*"))
        self.assertEqual("FAILED", read_json(failed_task / "status.json")["status"])

        with patch.object(runner_module, "build_plan", return_value=plan), \
                patch.object(runner_module, "_execute", side_effect=execute), \
                patch.object(runner_module, "generate", side_effect=generate):
            cancelled = runner_module.run(args, {"name": "cancel"})
        self.assertEqual("CANCELLED", cancelled["status"])
        cancelled_task = next(self.root.glob("cancel-*"))
        self.assertEqual("CANCELLED", read_json(cancelled_task / "status.json")["status"])

    def test_login_accounting_and_quality(self):
        samples = {"runner.workload.login.readySeconds": {"last": 2}}
        scenario = {"measure_login": True, "configured_bots": 8}
        for cid in (1, 2):
            values = dict(attempts=4, successes=4, failures=0, loginRejected=0, baseRejected=0,
                          transportErrors=0, samples=4, p50Micros=500, p95Micros=900, p99Micros=cid * 1000)
            for key, value in values.items():
                samples[f"login.bots#{cid}.root/bots/login/{key}"] = {"last": value}

        def quality():
            summary = {"samples": samples, "login": login_summary(samples, 2),
                       "quality": {"blockers": [], "status": "PASS"}}
            check_workload(summary, scenario, {})
            return summary["quality"]["status"]

        self.assertEqual("PASS", quality())
        login = login_summary(samples, 2)
        self.assertEqual(4, login["ready_per_second"])
        self.assertEqual(2, login["max_process_p99_ms"])
        for key, value in (("attempts", 5), ("failures", 1), ("transportErrors", 1)):
            samples[f"login.bots#1.root/bots/login/{key}"]["last"] = value
        self.assertEqual("BLOCKER", quality())
        samples.pop("login.bots#2.root/bots/login/successes")
        self.assertIsNone(login_summary(samples, 2)["successes"])
        self.assertEqual("BLOCKER", quality())
        self.command("report", self.recorded(measure_login=True).id, code=1)

    def test_transfers_are_measured_by_kind_and_source(self):
        samples = {f"watcher.cellapp#{cid}.root/transfers/{kind}/successes": {"delta": value}
                   for kind, value in (("teleport", 1), ("handoff", 4)) for cid in (1, 2)}
        samples["watcher.bots.root/pythonLatency/control/successes"] = {"delta": 5}
        results = transfer_summary(samples, 2)
        self.assertEqual(2, results["teleport_successes"])
        self.assertEqual(8, results["handoff_successes"])
        self.assertIsNone(results["handoff_attempts"])
        self.assertIsNone(transfer_summary(samples, 3)["teleport_successes"])

    def test_large_summary_prioritizes_diagnostics_and_reports_omissions(self):
        rows = {f"watcher.cellapp#{index}.root/network/rates/packetsSentPerSecond": {"mean": index}
                for index in range(1000)}
        last = next(reversed(rows))
        brief = {"samples": rows, "diagnostics": [{"metric": last}]}
        limit_summary(brief, {})
        self.assertIn(last, brief["samples"])
        self.assertEqual(1000, len(brief["samples"]) + brief["omitted_samples"])
        self.assertGreater(brief["omitted_samples"], 0)
        self.assertLessEqual(compact_size(brief), SUMMARY_BUDGET)

    def test_summary_budget_with_many_errors_and_counters(self):
        counters = {f"metric.{index}.count": index for index in range(5000)}
        quality = {"status": "BLOCKER", "blockers": list(counters), "slow": list(counters)}
        brief = {"samples": {}, "diagnostics": [{"metric": key} for key in counters], "quality": quality,
                 "counters": counters, "phase_counters": {"measurement": counters}}
        limit_summary(brief, {})
        self.assertLess(compact_size(brief), SUMMARY_BUDGET)
        self.assertEqual("BLOCKER", brief["quality"]["status"])
        self.assertEqual(5000, len(quality["blockers"]))
        self.assertEqual(5000, len(brief["counters"]) + brief["omitted_counters"])
        self.assertEqual(1, brief["omitted_phase_counters"])

    def test_baseline_is_immutable_and_checks_conditions(self):
        a, b = self.recorded(), self.recorded()
        self.command("baseline", "save", a.id, "--name", "stable")
        self.command("baseline", "save", a.id, "--name", "stable", code=2)
        self.command("baseline", "save", a.id, "--name", "../escape", code=2)
        self.assertEqual(["stable"], self.command("baseline", "list")["baselines"])
        self.assertEqual("COMPARABLE", self.command("compare", "stable", b.id)["status"])
        env = read_json(b.path / "environment.json")
        publish(b.path / "environment.json", {**env, "build": "Debug"})
        self.assertEqual(["build"], self.command("compare", "stable", b.id, code=4)["differences"])
        publish(b.path / "scenario.json", {"name": "edited"})
        self.command("compare", "stable", b.id, code=2)
        self.command("report", b.id, code=2)

    def test_reservoir_and_native_units(self):
        a, b = LatencyHistogram(100), LatencyHistogram(100)
        for n in range(2000):
            a.observe(n)
            b.observe(n)
        self.assertEqual(a.distribution(), b.distribution())
        self.assertEqual(1999, a.distribution()["max"])
        self.assertEqual(100, a.distribution()["sampled"])
        target = parse_target("CELLAPP_TYPE=@cellapp:root/stats")
        normalized = parse_target("CELLAPP_TYPE=@cellapp:root/stats/")
        self.assertEqual(target, normalized)
        self.assertEqual(
            ["CELLAPP_TYPE=@cellapp:root/witness"],
            merge_watcher_target_specs(
                ["CELLAPP_TYPE=@cellapp:root/witness/"],
                ["CELLAPP_TYPE=@cellapp:root/witness"],
            ),
        )
        for invalid in ("CELLAPP_TYPE=@cellapp:root//stats", "CELLAPP_TYPE=@cellapp:root/./stats",
                        "CELLAPP_TYPE=@cellapp:root/../stats", "CELLAPP_TYPE=@cellapp:root/sta ts"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                parse_target(invalid)
        schedule = WatcherSchedule([target], 10, {"CELLAPP_TYPE:root/stats": 2})
        self.assertEqual(10, schedule.interval(target))
        self.assertEqual([], diagnose({}, {}, None))


if __name__ == "__main__":
    unittest.main()
