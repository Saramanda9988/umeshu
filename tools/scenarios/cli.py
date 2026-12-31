"""Unified command-line interface for Umeshu scenario automation, matrix, baselines, recording, and perf."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

from . import VERDICT_EXIT_CODES, ScenarioSchemaError
from .baseline import compare_against_baseline, create_baseline, update_baseline
from .drivers import AndroidDriver, AutomationDriver, MacOSDriver, MockDriver
from .matrix import load_matrix, run_matrix
from .perf import compare_perf_reports, run_perf_benchmark
from .recorder import convert_recording_file
from .runner import ScenarioRunner
from .schema import load_manifest, load_scenario


def build_driver(args: argparse.Namespace, *, mock_mode_override: str | None = None) -> AutomationDriver:
    drv_kind = args.driver
    if drv_kind == "mock":
        return MockDriver(mock_mode=mock_mode_override or getattr(args, "mock_mode", None))
    if drv_kind == "macos":
        return MacOSDriver(
            player_cmd=getattr(args, "player_bin", "umeshu-player"),
            runtime_dir=getattr(args, "runtime_dir", None),
        )
    if drv_kind == "android":
        return AndroidDriver(
            serial=getattr(args, "serial", None),
            package=getattr(args, "android_package", "io.umeshu.mobile"),
            activity=getattr(args, "android_activity", "io.umeshu.mobile/.AutomationActivity"),
            adb_bin=getattr(args, "adb_bin", "adb"),
            run_id=getattr(args, "run_id", None),
            keep_remote=bool(getattr(args, "keep_remote", False)),
        )
    raise ValueError(f"Unsupported driver: {drv_kind}")


def _add_driver_args(p: argparse.ArgumentParser) -> None:
    p.add_argument("--driver", choices=("mock", "macos", "android"), default="mock", help="Automation driver backend.")
    p.add_argument("--manifest", type=Path, default=None, help="Private game manifest JSON.")
    p.add_argument("--runtime-dir", type=Path, default=None, help="macOS Umeshu runtime directory.")
    p.add_argument("--player-bin", default="umeshu-player", help="Path to macOS umeshu-player executable.")
    p.add_argument("--serial", default=None, help="Android adb serial.")
    p.add_argument("--adb-bin", default="adb", help="Path to adb executable.")
    p.add_argument("--android-package", default="io.umeshu.mobile")
    p.add_argument("--android-activity", default="io.umeshu.mobile/.AutomationActivity")
    p.add_argument("--run-id", default=None, help="Explicit Android automation run_id.")
    p.add_argument("--keep-remote", action="store_true", help="Keep remote Android automation directory after run.")
    p.add_argument("--mock-mode", default=None, help="Override mock_player simulation mode.")
    p.add_argument("--output-dir", type=Path, default=None, help="Explicit report output directory.")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python3 -m tools.scenarios", description="Umeshu game scenario automation harness")
    sub = parser.add_subparsers(dest="command", required=True)

    # run
    p_run = sub.add_parser("run", help="Run a single scenario")
    p_run.add_argument("scenario", type=Path, help="Path to scenario JSON")
    _add_driver_args(p_run)
    p_run.add_argument("--seed-dir", type=Path, default=None, help="Save seed directory copied into isolated workspace.")
    p_run.add_argument("--keep-workspace", action="store_true", help="Keep the private local copy and complete logs.")
    p_run.add_argument("--record-inputs", action="store_true", help="Request recording inputs.ndjson during run.")
    p_run.add_argument("--perf", action="store_true", help="Run in performance mode (disables screenshots/tracing).")

    # matrix
    p_mat = sub.add_parser("matrix", help="Run a batch matrix of scenarios")
    p_mat.add_argument("matrix", type=Path, help="Path to matrix JSON")
    _add_driver_args(p_mat)
    p_mat.add_argument("--repeats", type=int, default=None, help="Override repeat count per scenario.")
    p_mat.add_argument("--perf", action="store_true", help="Run matrix in perf mode.")

    # perf
    p_perf = sub.add_parser("perf", help="Run repeated performance measurement mode for a scenario")
    p_perf.add_argument("scenario", type=Path, help="Path to scenario JSON")
    _add_driver_args(p_perf)
    p_perf.add_argument("--repeats", type=int, default=3, help="Measured iterations (default: 3).")
    p_perf.add_argument("--warmup", type=int, default=0, help="Warmup iterations (default: 0).")
    p_perf.add_argument("--seed-dir", type=Path, default=None)

    # record-convert
    p_rec = sub.add_parser("record-convert", help="Convert DIR/inputs.ndjson into a replay scenario JSON")
    p_rec.add_argument("inputs", type=Path, help="Path to inputs.ndjson")
    p_rec.add_argument("--out", required=True, type=Path, help="Output scenario JSON path")
    p_rec.add_argument("--id", required=True, dest="scenario_id", help="Scenario ID")
    p_rec.add_argument("--fixture", default=None)
    p_rec.add_argument("--game-key", default=None)
    p_rec.add_argument("--coalesce-clicks", action="store_true")
    p_rec.add_argument("--coalesce-keys", action="store_true")
    p_rec.add_argument("--use-stable-waits", action="store_true")
    p_rec.add_argument("--wait-ready", default=None)
    p_rec.add_argument("--wait-exit", default=None)

    # baseline-create
    p_bc = sub.add_parser("baseline-create", help="Create a reviewed baseline JSON")
    p_bc.add_argument("source", type=Path, help="Path to matrix-result.json or result.json")
    p_bc.add_argument("--out", required=True, type=Path)
    p_bc.add_argument("--type", required=True, choices=("windows_reference", "umeshu_historical"), dest="baseline_type")
    p_bc.add_argument("--version", required=True)
    p_bc.add_argument("--approved-by", required=True)
    p_bc.add_argument("--note", required=True)
    p_bc.add_argument("--critical", action="append", default=[])

    # baseline-update
    p_bu = sub.add_parser("baseline-update", help="Audited update of an existing baseline JSON")
    p_bu.add_argument("baseline", type=Path)
    p_bu.add_argument("source", type=Path)
    p_bu.add_argument("--version", required=True)
    p_bu.add_argument("--approved-by", required=True)
    p_bu.add_argument("--note", required=True)
    p_bu.add_argument("--type", default=None, choices=("windows_reference", "umeshu_historical"), dest="baseline_type")

    # compare
    p_cmp = sub.add_parser("compare", help="Compare candidate run/matrix against a baseline")
    p_cmp.add_argument("baseline", type=Path)
    p_cmp.add_argument("candidate", type=Path)
    p_cmp.add_argument("--critical", action="append", default=[])
    p_cmp.add_argument("--allow-missing", action="store_true")
    p_cmp.add_argument("--allow-flaky", action="store_true")
    p_cmp.add_argument("--out", type=Path, default=None)

    # perf-compare
    p_pc = sub.add_parser("perf-compare", help="Compare two perf-result.json summaries")
    p_pc.add_argument("baseline", type=Path)
    p_pc.add_argument("candidate", type=Path)
    p_pc.add_argument("--threshold-pct", type=float, default=10.0)
    p_pc.add_argument("--out", type=Path, default=None)

    # validate
    p_val = sub.add_parser("validate", help="Validate one or more scenario or matrix JSON files")
    p_val.add_argument("paths", nargs="+", type=Path)

    args = parser.parse_args(argv)

    if args.command == "run":
        manifest = load_manifest(args.manifest)
        drv = build_driver(args)
        runner = ScenarioRunner(
            drv,
            manifest=manifest,
            output_dir=args.output_dir,
            runtime_dir=args.runtime_dir,
            seed_dir=args.seed_dir,
            record_inputs=args.record_inputs,
            keep_workspace=args.keep_workspace,
            perf_mode=args.perf,
        )
        res = runner.run(args.scenario)
        if runner.retained_workspace:
            print(f"Private workspace retained at {runner.retained_workspace}", file=sys.stderr)
        if isinstance(drv, AndroidDriver) and drv.retained_remote_dir:
            print(f"Private Android workspace retained at {drv.retained_remote_dir}", file=sys.stderr)
        if args.record_inputs:
            recordings = sorted(Path(res["run_dir"]).glob("phase-*/inputs.ndjson"))
            if res.get("artifacts", {}).get("inputs_ndjson"):
                recordings.append(Path(res["run_dir"]) / "inputs.ndjson")
            if not recordings:
                print("No manual input recording was collected", file=sys.stderr)
            for path in recordings:
                print(f"Private input recording: {path}", file=sys.stderr)
        print(f"{res['status']}: {res.get('result_json_path')}")
        if res.get("verdict", {}).get("reason"):
            print(res["verdict"]["reason"], file=sys.stderr)
        return VERDICT_EXIT_CODES.get(res["status"], 3)

    if args.command == "matrix":
        manifest = load_manifest(args.manifest)
        res = run_matrix(
            args.matrix,
            lambda entry: build_driver(args, mock_mode_override=entry.get("mock_mode")),
            manifest=manifest,
            repeats=args.repeats,
            output_dir=args.output_dir,
            runtime_dir=args.runtime_dir,
            perf_mode=args.perf,
        )
        print(f"{res['status']}: {res.get('matrix_result_json')}")
        return VERDICT_EXIT_CODES.get(res["status"], 3)

    if args.command == "perf":
        manifest = load_manifest(args.manifest)
        res = run_perf_benchmark(
            args.scenario,
            lambda: build_driver(args),
            repeats=args.repeats,
            warmup=args.warmup,
            manifest=manifest,
            output_dir=args.output_dir,
            runtime_dir=args.runtime_dir,
            seed_dir=args.seed_dir,
        )
        print(json.dumps(res["metrics"], indent=2))
        return 0 if res["all_passed"] else 1

    if args.command == "record-convert":
        convert_recording_file(
            args.inputs,
            args.out,
            scenario_id=args.scenario_id,
            fixture=args.fixture,
            game_key=args.game_key,
            coalesce_clicks=args.coalesce_clicks,
            coalesce_keys=args.coalesce_keys,
            use_stable_waits=args.use_stable_waits,
            wait_ready_output=args.wait_ready,
            wait_exit_output=args.wait_exit,
            assert_exit={"code": 0, "private_server_stopped": True},
        )
        print(f"wrote {args.out}")
        return 0

    if args.command == "baseline-create":
        src = json.loads(args.source.read_text(encoding="utf-8"))
        create_baseline(
            src,
            args.out,
            baseline_type=args.baseline_type,
            version=args.version,
            approved_by=args.approved_by,
            review_note=args.note,
            critical_ids=args.critical,
        )
        print(f"created baseline {args.out}")
        return 0

    if args.command == "baseline-update":
        src = json.loads(args.source.read_text(encoding="utf-8"))
        update_baseline(
            args.baseline,
            src,
            version=args.version,
            approved_by=args.approved_by,
            review_note=args.note,
            expected_baseline_type=args.baseline_type,
        )
        print(f"updated baseline {args.baseline}")
        return 0

    if args.command == "compare":
        base = json.loads(args.baseline.read_text(encoding="utf-8"))
        cand = json.loads(args.candidate.read_text(encoding="utf-8"))
        cmp_res = compare_against_baseline(
            base,
            cand,
            critical_ids=args.critical,
            strict_missing=not args.allow_missing,
            strict_flaky=not args.allow_flaky,
        )
        text = json.dumps(cmp_res, indent=2, ensure_ascii=False)
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(text + "\n", encoding="utf-8")
        print(text)
        return 0 if cmp_res["passed"] else 1

    if args.command == "perf-compare":
        base = json.loads(args.baseline.read_text(encoding="utf-8"))
        cand = json.loads(args.candidate.read_text(encoding="utf-8"))
        cmp_res = compare_perf_reports(base, cand, regression_pct_threshold=args.threshold_pct)
        text = json.dumps(cmp_res, indent=2, ensure_ascii=False)
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(text + "\n", encoding="utf-8")
        print(text)
        return 0 if cmp_res["passed"] else 1

    if args.command == "validate":
        errors: list[str] = []
        for p in args.paths:
            try:
                raw = json.loads(p.read_text(encoding="utf-8"))
                if isinstance(raw, dict) and "scenarios" in raw:
                    load_matrix(p)
                else:
                    load_scenario(p)
                print(f"ok: {p}")
            except (OSError, json.JSONDecodeError, ScenarioSchemaError) as exc:
                errors.append(f"{p}: {exc}")
        if errors:
            for e in errors:
                print(f"error: {e}", file=sys.stderr)
            return 3
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
