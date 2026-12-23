"""Performance 的人机共用入口。JSON 模式仅向标准输出写入一个对象。"""

from __future__ import annotations

import argparse
from copy import copy
from datetime import datetime, timezone
import json
from pathlib import Path
import signal
import sys

from .analysis.compare import capture, compare, save
from .analysis.report import generate
from .analysis.query import GROUPS, metrics
from .core.environment import runtime_checks
from .core.scenario import (
    PROFILES, ROOT, SCENARIOS, load_scenario, load_thresholds, scenario_path, validate, validate_steps,
)
from .core.workspace import TERMINAL, default_output, find_run, history, manage, publish, read_json


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def run(args, scenario):
    # 只有真正启动负载时才需要引擎包。缺包也必须遵循 CLI 的 JSON 错误契约。
    try:
        from .core.runner import run as execute
    except (ImportError, SyntaxError) as exc:
        raise RuntimeError(f"无法加载 kbe/tools/server/runtime: {exc}") from exc
    return execute(args, scenario)


def run_options(parser):
    parser.add_argument("name", nargs="?")
    parser.add_argument("--scenario")
    parser.add_argument("--profile", choices=PROFILES,
                        help="大规模实验的连接速率、采样、日志与接收窗口设置，不改变人数和拓扑")
    parser.add_argument("--performance-probes", choices=("on", "off"),
                        help="覆盖本轮性能探针开关，登录测量必须开启")
    parser.add_argument("--witness-min-fraction", type=float, metavar="RATIO",
                        help="将 Witness 就绪条件改为至少达到该比例的 Bots 数量，范围 (0, 1]")
    parser.add_argument("--warmup", type=float)
    parser.add_argument("--full-report", action="store_true")
    parser.add_argument("--max-bots", type=int, default=10000)
    parser.add_argument("--steps", help="容量场景的递增档位，如 100,250,500")
    parser.add_argument("--build-config", choices=("Release", "Debug", "Unknown"), default="Unknown")
    parser.add_argument("--external-machine-pid", type=int, help="接入已有集群时指定本机 Machine 的 PID")
    parser.add_argument("--duration", type=float)
    parser.add_argument("--sample-interval", type=float)
    parser.add_argument("--command", help="Command line to run the workload")
    parser.add_argument("--workload-processes", "--bots-processes", dest="workload_processes", type=int,
                        help="Number of Bots workload processes")
    parser.add_argument("--workload-cid-start", type=int, help="First workload component ID")
    parser.add_argument("--workload-gus-start", type=int, help="First workload group order ID")
    parser.add_argument("--assets-root", type=Path, required=True, help="完整资产根目录，数据库沿用资产配置")
    parser.add_argument("--bots", type=int, help="Override the scenario Bots count")
    parser.add_argument("--bots-batch-size", type=int,
                        help="Aggregate Bots added per batch across all Bots processes")
    parser.add_argument("--bots-batch-interval", type=float,
                        help="Seconds between Bots connection batches")
    parser.add_argument("--bots-dev", action="store_true",
                        help="Enable Bots Logger forwarding for IDE development")
    parser.add_argument("--reuse-existing-accounts", action="store_true",
                        help="Skip account creation and authenticate pre-provisioned deterministic Bots accounts")
    parser.add_argument("--bots-transport", choices=("kcp", "tcp"),
                        help="BaseApp gameplay transport; LoginApp remains TCP")
    parser.add_argument("--kcp-interval", type=int, metavar="MS", help="KCP 调度间隔，10..1000 毫秒")
    parser.add_argument("--kcp-min-rto", type=int, metavar="MS", help="KCP 最小重传超时，1..60000 毫秒")
    parser.add_argument("--external-timeout", type=float, metavar="SECONDS", help="外部连接超时，单位为秒")
    fallback_group = parser.add_mutually_exclusive_group()
    fallback_group.add_argument("--bots-allow-tcp-fallback", dest="bots_allow_tcp_fallback",
                                action="store_true",
                                help="Allow configured KCP clients to fall back to TCP")
    fallback_group.add_argument("--bots-no-tcp-fallback", dest="bots_allow_tcp_fallback",
                                action="store_false",
                                help="Fail KCP clients instead of mixing TCP fallback into the run")
    parser.set_defaults(bots_allow_tcp_fallback=None)
    parser.add_argument("--tools-root", type=Path, help="kbe/tools/server root for Watcher queries")
    parser.add_argument("--watcher-target", action="append", default=[], metavar="TYPE=HOST:PORT:PATH|TYPE=@COMPONENT:PATH")
    parser.add_argument("--watcher-timeout", type=float,
                        help="Watcher request timeout; defaults to watcher_timeout_seconds in the scenario")
    parser.add_argument("--watcher-concurrency", type=int,
                        help="Parallel Watcher queries; defaults to watcher_concurrency in the scenario")
    parser.add_argument("--workload-ready-timeout", type=float, default=300.0)
    parser.add_argument("--thresholds", type=Path, help="Quality thresholds JSON; defaults to the scenario reference")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--start-cluster", action="store_true", help="启动本轮集群（默认）")
    mode.add_argument("--external", action="store_true", help="连接外部测试集群")
    parser.add_argument("--server-binary-dir", type=Path,
                        help="Server binary directory; defaults to kbe/bin/server with --start-cluster")
    parser.add_argument("--baseapp-count", type=int, help="Number of local BaseApp processes")
    parser.add_argument("--cellapp-count", type=int, help="Number of local CellApp processes")
    parser.add_argument("--cluster-components", help="Pipe-separated NAME::EXE::CID::GUS component specification")
    parser.add_argument("--cluster-startup-timeout", type=int, default=90)
    parser.add_argument("--server-ready-timeout", type=float, default=240.0,
                        help="Seconds to wait for BaseAppMgr and CellAppMgr onReadyForLogin readiness")


def parser_for_cli():
    parser = Parser(prog="python -m kbe.tools.performance", description="KBEngine Nex Performance")
    commands = parser.add_subparsers(dest="action", required=True)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--json", action="store_true")
    common.add_argument("--output-root", type=Path, default=default_output())

    def command(name, help_text):
        return commands.add_parser(name, parents=[common], help=help_text)

    doctor = command("doctor", "检查运行包和测试资产")
    doctor.add_argument("--server-binary-dir", type=Path, default=ROOT / "kbe/bin/server")
    doctor.add_argument("--tools-root", type=Path, default=ROOT / "kbe/tools/server")
    doctor.add_argument("--assets-root", type=Path, required=True)
    doctor.add_argument("--external", action="store_true")
    command("list", "列出内置场景")
    command("validate", "校验指定或全部场景").add_argument("name", nargs="?")
    command("history", "按时间查询运行历史")
    run_options(command("run", "运行场景"))
    for name, text in (("status", "运行状态"), ("stop", "请求停止"), ("clean", "预览或清理指定运行"),
                       ("diagnose", "查看诊断证据"), ("report", "重新聚合"), ("metrics", "查询原始指标")):
        sub = command(name, text)
        sub.add_argument("run_id", nargs="?" if name == "status" else None)
        if name == "clean":
            sub.add_argument("--confirm", action="store_true")
        if name == "report":
            sub.add_argument("--full-report", action="store_true")
        if name == "metrics":
            sub.add_argument("--group", choices=GROUPS)
            for flag in ("metric", "component", "instance"):
                sub.add_argument("--" + flag)
            sub.add_argument("--start", type=float, default=0)
            sub.add_argument("--end", type=float)
    baseline = command("baseline", "建立或列出基线")
    baseline.add_argument("operation", choices=("save", "list"))
    baseline.add_argument("run_id", nargs="?")
    baseline.add_argument("--name")
    comparison = command("compare", "对比运行或已保存基线")
    comparison.add_argument("before")
    comparison.add_argument("after")
    return parser


def exit_code(result):
    if result["status"] == "CANCELLED":
        return 130
    if result.get("failure", {}).get("configuration"):
        return 2
    if result["status"] == "FAILED" and result["failure"]["phase"] != "readiness":
        return 5
    return {"PASS": 0, "BLOCKER": 1, "SLOW": 3, "UNKNOWN": 4}[result["quality"]["status"]]


def run_scenario(args):
    scenario = load_scenario(args.scenario)
    if "capacity_steps" not in scenario:
        if args.steps is not None:
            raise ValueError("--steps 仅支持容量场景")
        result = run(args, scenario)
        return result, exit_code(result)

    steps = scenario.pop("capacity_steps")
    if args.steps is not None:
        steps = [int(value) for value in args.steps.split(",")]
    processes = args.workload_processes if args.workload_processes is not None else scenario.get("workload_processes", 1)
    validate_steps(steps, processes)
    if args.bots is not None:
        steps = [value for value in steps if value < args.bots] + [args.bots]
        validate_steps(steps, processes)
    if steps[-1] > args.max_bots:
        raise ValueError("容量档位超过 --max-bots 上限")
    # 每档独立预热和收尾，使 CPU、内存峰值和累计计数器能归属到唯一负载。
    measured = []
    highest = None
    for bots in steps:
        current = copy(args)
        current.bots = bots
        result = run(current, scenario.copy())
        code = exit_code(result)
        measured.append({"bots": bots, "run_id": result["run_id"], "quality": result["quality"]["status"],
                         "status": result["status"]})
        if code:
            break
        highest = bots
    return {"schema_version": 1, "scenario": scenario["name"], "steps": measured,
            "highest_passing_bots": highest, "first_non_passing_bots": bots if code else None,
            "status": result["status"], "quality": result["quality"]}, code


def dispatch(args):
    action = args.action
    root = args.output_root = args.output_root.expanduser().resolve()
    if action == "doctor":
        checks = runtime_checks(args.server_binary_dir, args.tools_root, args.assets_root, external=args.external)
        return checks, 0 if checks["ready"] else 5
    if action in ("list", "validate"):
        name = getattr(args, "name", None)
        paths = [scenario_path(name)] if name else sorted(SCENARIOS.glob("*.json"))
        rows = []
        for path in paths:
            scenario = load_scenario(path)
            validate(scenario)
            load_thresholds(path, scenario, None)
            rows.append({"id": path.stem, "name": scenario["name"], "bots": scenario["bots"],
                         "duration_seconds": scenario.get("duration_seconds", 30),
                         "measure_login": scenario.get("measure_login", False)})
        return {"scenarios": rows, "count": len(rows)}, 0
    if action == "run":
        if bool(args.name) == bool(args.scenario):
            raise ValueError("请指定一个场景名或 --scenario 路径")
        args.scenario = scenario_path(args.name or args.scenario)
        return run_scenario(args)
    if action == "history" or action == "status" and not args.run_id:
        rows = [row for row in history(root) if action == "history" or row["status"] not in TERMINAL]
        return {"runs": sorted(rows, key=lambda row: row["started_at"], reverse=True)}, 0
    if action in ("status", "stop", "clean"):
        return manage(root, args.run_id, action, getattr(args, "confirm", False)), 0
    if action == "baseline":
        if args.operation == "list":
            return {"baselines": sorted(p.stem for p in (root / "baselines").glob("*.json"))}, 0
        if not args.run_id or not args.name:
            raise ValueError("baseline save 需要 run_id 和 --name")
        return save(root, args.run_id, args.name), 0
    if action == "compare":
        result = compare(capture(root, args.before), capture(root, args.after))
        return result, 4 if result["status"] == "INCOMPARABLE" else 0
    path = find_run(root, args.run_id)
    if action == "metrics":
        return metrics(path, args), 0
    if action == "diagnose":
        data = read_json(path / "summary.json")
        return {"quality": data["quality"], "diagnostics": data.get("diagnostics", [])}, 0
    state = read_json(path / "status.json") if (path / "status.json").is_file() else {}
    if state and state["status"] not in TERMINAL:
        raise ValueError("不能重建运行中的报告")
    previous = read_json(path / "result.json") if (path / "result.json").exists() else read_json(path / "summary.json")
    result = generate(path, args.full_report, args.run_id, previous["scenario"],
                      previous.get("status", "FAILED" if previous.get("failure") else "COMPLETED"), previous.get("failure"))
    if state:
        state["quality"] = result["quality"]["status"]
        state["updated_at"] = datetime.now(timezone.utc).isoformat(timespec="milliseconds")
        publish(path / "status.json", state)
    return result, exit_code(result)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    try:
        # argparse 会把未知参数及其值拼进错误消息，旧命令可能包含数据库口令。
        if any(arg == "--database" or arg.startswith(("--database-", "--database=", "--db-", "--use-assets-database"))
               for arg in argv):
            raise ValueError("数据库配置由 --assets-root 指定的资产提供，不接受数据库参数")
        args = parser_for_cli().parse_args(argv)
        if args.action == "run":
            signal.signal(signal.SIGTERM, signal.default_int_handler)
        data, code = dispatch(args)
    except KeyboardInterrupt:
        data, code = {"status": "CANCELLED"}, 130
    except (ValueError, TypeError, KeyError, AttributeError, FileNotFoundError, FileExistsError) as exc:
        data, code = {"error": str(exc)}, 2
    except (OSError, RuntimeError) as exc:
        data, code = {"error": str(exc)}, 5
    machine = "--json" in argv
    print(json.dumps(data, ensure_ascii=machine, indent=None if machine else 2, allow_nan=False))
    return code
