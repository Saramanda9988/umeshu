"""End-to-end scenario, counter-example, matrix, baseline, perf, and verify.py integration tests."""

from __future__ import annotations

import copy
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SCENARIOS_DIR = REPO_ROOT / "tests" / "scenarios"
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.scenarios import (  # noqa: E402
    VERDICT_BLOCKED,
    VERDICT_ERROR,
    VERDICT_FAILED,
    VERDICT_PASSED,
    ScenarioSchemaError,
)
from tools.scenarios.baseline import (  # noqa: E402
    compare_against_baseline,
    create_baseline,
    update_baseline,
)
from tools.scenarios.drivers import MockDriver  # noqa: E402
from tools.scenarios.matrix import run_matrix  # noqa: E402
from tools.scenarios.perf import compare_perf_reports, run_perf_benchmark  # noqa: E402
from tools.scenarios.runner import ScenarioRunner  # noqa: E402
from tools.scenarios.schema import load_scenario  # noqa: E402


class ScenarioEndToEndTest(unittest.TestCase):
    def test_all_public_example_scenarios_pass(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name in (
                "gdi_click_and_key_x86.json",
                "gdi_click_and_key_x64.json",
                "vn_save_load_example.json",
                "dynamic_animation_example.json",
                "diagnostics_missing_dll.json",
            ):
                sc_path = SCENARIOS_DIR / name
                res = ScenarioRunner(MockDriver(), output_dir=root / sc_path.stem).run(sc_path)
                self.assertEqual(res["status"], VERDICT_PASSED, f"{name} failed: {res.get('verdict')}")
                self.assertTrue(res["counted_as_passed"])
                self.assertTrue(Path(res["result_json_path"]).is_file())
                self.assertTrue(Path(res["report_html_path"]).is_file())
                self.assertTrue(res["game_dir_integrity"]["ok"])
                run = root / sc_path.stem
                self.assertTrue((run / "host-result.json").is_file())
                if name == "vn_save_load_example.json":
                    self.assertTrue((run / "phase-1/host-result.json").is_file())
                    self.assertIn("VN_SAVED", (run / "phase-1/stdout.log").read_text())
                    self.assertIn("VN_LOADED", (run / "stdout.log").read_text())

                if name == "diagnostics_missing_dll.json":
                    # Host reported abnormal exit, yet scenario passed because expected diagnostics matched!
                    self.assertTrue(res["host_outcome"]["abnormal"])
                    self.assertEqual(res["host_outcome"]["exit_code"], 1)
                    self.assertEqual(res["host_outcome"]["primary_event"]["code"], "dll_not_found")
                    self.assertEqual(res["verdict"]["linked_diagnostic_ids"], [8, 9, 10])

    def test_counter_examples_must_fail_block_or_error(self) -> None:
        """Verifies all counter-examples from diagnostics-study report.md Section 4."""
        base_sc = load_scenario(SCENARIOS_DIR / "gdi_click_and_key_x86.json")
        base_sc.pop("_scenario_path", None)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            # 1. Altered expected RGB MUST FAIL
            wrong_rgb = copy.deepcopy(base_sc)
            wrong_rgb["id"] = "counter-wrong-rgb"
            wrong_rgb["timeout_ms"] = 4000
            wrong_rgb["steps"][4]["wait_pixel"]["rgb"] = [10, 20, 30]
            wrong_rgb["steps"][4]["timeout_ms"] = 250
            res_rgb = ScenarioRunner(MockDriver(mock_mode="gdi_probe"), output_dir=root / "rgb").run(wrong_rgb)
            self.assertEqual(res_rgb["status"], VERDICT_FAILED)
            self.assertFalse(res_rgb["counted_as_passed"])
            self.assertTrue(len(res_rgb["evidence_images"]) >= 1)

            # 2. Deleted click action MUST FAIL
            no_click = copy.deepcopy(base_sc)
            no_click["id"] = "counter-no-click"
            no_click["timeout_ms"] = 4000
            no_click["steps"] = [s for s in no_click["steps"] if "click" not in s]
            no_click["steps"][2]["timeout_ms"] = 250
            res_noclick = ScenarioRunner(MockDriver(mock_mode="gdi_probe"), output_dir=root / "noclick").run(no_click)
            self.assertEqual(res_noclick["status"], VERDICT_FAILED)

            # 3. Stale window frame returned after click MUST FAIL
            stale_sc = copy.deepcopy(base_sc)
            stale_sc["id"] = "counter-stale-frame"
            stale_sc["timeout_ms"] = 4000
            stale_sc["steps"][4]["timeout_ms"] = 250
            res_stale = ScenarioRunner(MockDriver(mock_mode="stale_frame"), output_dir=root / "stale").run(stale_sc)
            self.assertEqual(res_stale["status"], VERDICT_FAILED)
            self.assertIn("Stale frame", res_stale["verdict"]["reason"])

            # 4. Silently dropped click MUST FAIL
            drop_sc = copy.deepcopy(base_sc)
            drop_sc["id"] = "counter-drop-click"
            drop_sc["timeout_ms"] = 4000
            drop_sc["steps"][3]["timeout_ms"] = 250
            res_drop = ScenarioRunner(MockDriver(mock_mode="drop_click"), output_dir=root / "drop").run(drop_sc)
            self.assertEqual(res_drop["status"], VERDICT_FAILED)

            # 5. Missing screen recording permission MUST report `blocked` (NOT passed, NOT failed)
            res_perm = ScenarioRunner(
                MockDriver(mock_mode="permission_blocked"), output_dir=root / "perm"
            ).run(base_sc)
            self.assertEqual(res_perm["status"], VERDICT_BLOCKED)
            self.assertFalse(res_perm["counted_as_passed"])

            # 6. Corrupt response JSON, wrong response ID, unexplained crash mid-command -> `error`
            for mode in ("corrupt_response", "wrong_id_response", "crash_on_input"):
                res_err = ScenarioRunner(MockDriver(mock_mode=mode), output_dir=root / mode).run(base_sc)
                self.assertEqual(res_err["status"], VERDICT_ERROR, f"{mode} should yield error, got {res_err}")

            # 7. Dynamic negative cases: static_only fails wait_motion; never_settles fails wait_stable
            dyn_sc = load_scenario(SCENARIOS_DIR / "dynamic_animation_example.json")
            dyn_sc.pop("_scenario_path", None)
            dyn_sc["timeout_ms"] = 3000
            dyn_sc["steps"][1]["timeout_ms"] = 250
            res_static = ScenarioRunner(MockDriver(mock_mode="static_only"), output_dir=root / "static").run(dyn_sc)
            self.assertEqual(res_static["status"], VERDICT_FAILED)

            dyn_sc2 = copy.deepcopy(dyn_sc)
            dyn_sc2["steps"][1]["timeout_ms"] = 2000
            dyn_sc2["steps"][2]["timeout_ms"] = 300
            res_never = ScenarioRunner(MockDriver(mock_mode="never_settles"), output_dir=root / "never").run(dyn_sc2)
            self.assertEqual(res_never["status"], VERDICT_FAILED)

            # 8. Public scenario embedding local `game_dir` is rejected as schema error
            bad_sc = copy.deepcopy(base_sc)
            bad_sc["game_dir"] = "/Users/private/MyGame"
            res_schema = ScenarioRunner(MockDriver(), output_dir=root / "bad-schema").run(bad_sc)
            self.assertEqual(res_schema["status"], VERDICT_ERROR)

    def test_matrix_coverage_and_blocked_private_game(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            missing_private = {
                "schema_version": 1,
                "id": "private-vn-missing",
                "game_key": "unlisted-commercial-vn",
                "steps": [{"wait_output": "READY"}],
            }
            mat = {
                "schema_version": 1,
                "id": "mixed-matrix",
                "repeats": 2,
                "scenarios": [
                    {"path": str(SCENARIOS_DIR / "gdi_click_and_key_x86.json"), "critical": True},
                    {"inline": missing_private},
                ],
            }
            res = run_matrix(mat, lambda entry: MockDriver(), output_dir=root / "mat-out")
            self.assertEqual(res["status"], VERDICT_BLOCKED)
            self.assertFalse(res["counted_as_passed"])
            self.assertEqual(res["coverage"]["passed_scenarios"], 1)
            self.assertEqual(res["coverage"]["blocked_scenarios"], 1)
            self.assertEqual(len(res["coverage"]["absent_or_blocked"]), 1)
            self.assertTrue(Path(res["matrix_result_json"]).is_file())
            self.assertTrue(Path(res["matrix_report_html"]).is_file())

    def test_baseline_audit_separation_and_cross_version_comparison(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            base_run = {
                "fingerprint": {"driver": "macos", "sampling_mode": "standard", "device": "m3-max"},
                "scenarios": {
                    "crit-gdi": {"status": "failed", "critical": True, "flaky": False, "repeats": 2, "passed_repeats": 0},
                    "story-a": {"status": "passed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 2},
                    "story-b": {"status": "failed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 0},
                    "story-c": {"status": "passed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 2},
                    "story-d": {"status": "passed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 2},
                },
            }
            # Rejects unapproved baseline creation
            with self.assertRaises(ScenarioSchemaError):
                create_baseline(
                    base_run,
                    root / "bad.json",
                    baseline_type="umeshu_historical",
                    version="v1",
                    approved_by="",
                    review_note="no reviewer",
                )

            base_path = root / "umeshu_v1.json"
            baseline = create_baseline(
                base_run,
                base_path,
                baseline_type="umeshu_historical",
                version="v1",
                approved_by="qa-lead",
                review_note="initial verified v1 baseline",
            )
            self.assertEqual(baseline["baseline_type"], "umeshu_historical")

            # Rejects mixing windows_reference into umeshu_historical baseline
            with self.assertRaises(ScenarioSchemaError):
                update_baseline(
                    base_path,
                    base_run,
                    version="v2",
                    approved_by="qa-lead",
                    review_note="wrong type",
                    expected_baseline_type="windows_reference",
                )

            # Candidate has:
            # - crit-gdi still failing -> MUST trigger critical_failures even though it was failing in baseline!
            # - story-a regressed (passed -> failed) -> new_failures
            # - story-b fixed (failed -> passed) -> fixed
            # - story-c flaky (passed 1/2) -> flaky
            # - story-d blocked -> missing_samples
            cand_run = {
                "fingerprint": {"driver": "macos", "sampling_mode": "standard", "device": "m3-max"},
                "scenarios": {
                    "crit-gdi": {"status": "failed", "critical": True, "flaky": False, "repeats": 2, "passed_repeats": 0},
                    "story-a": {"status": "failed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 0},
                    "story-b": {"status": "passed", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 2},
                    "story-c": {"status": "failed", "critical": False, "flaky": True, "repeats": 2, "passed_repeats": 1},
                    "story-d": {"status": "blocked", "critical": False, "flaky": False, "repeats": 2, "passed_repeats": 0},
                },
            }
            cmp_res = compare_against_baseline(baseline, cand_run)
            self.assertFalse(cmp_res["passed"])
            self.assertEqual([x["scenario_id"] for x in cmp_res["critical_failures"]], ["crit-gdi"])
            self.assertEqual([x["scenario_id"] for x in cmp_res["existing_failures"]], ["crit-gdi"])
            self.assertEqual({x["scenario_id"] for x in cmp_res["new_failures"]}, {"story-a", "story-c"})
            self.assertEqual([x["scenario_id"] for x in cmp_res["fixed"]], ["story-b"])
            self.assertEqual([x["scenario_id"] for x in cmp_res["flaky"]], ["story-c"])
            self.assertEqual([x["scenario_id"] for x in cmp_res["missing_samples"]], ["story-d"])

            # Audited update succeeds and records audit history
            updated = update_baseline(
                base_path,
                cand_run,
                version="v2",
                approved_by="release-mgr",
                review_note="reviewed v2 baseline update",
                expected_baseline_type="umeshu_historical",
            )
            self.assertEqual(len(updated["audit"]["history"]), 2)

    def test_perf_mode_disables_screenshots_and_compares_variance_aware(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            perf_res = run_perf_benchmark(
                SCENARIOS_DIR / "perf_example.json",
                lambda: MockDriver(mock_mode="perf_story"),
                repeats=3,
                warmup=1,
                output_dir=root / "perf-out",
            )
            self.assertTrue(perf_res["all_passed"])
            self.assertTrue(perf_res["screenshots_disabled_verified"])
            self.assertEqual(perf_res["sampling_mode"], "perf_no_frame_capture")
            m = perf_res["metrics"]
            self.assertIsNotNone(m["first_frame_ms"]["p50"])
            self.assertIsNotNone(m["title_ready_ms"]["p50"])
            self.assertIsNotNone(m["input_latency_ms"]["p95"])
            self.assertIsNotNone(m["fast_forward_rate_per_s"]["p50"])
            self.assertEqual(m["audio_underruns_max"], 0)

            # Variance-aware comparison: small delta inside noise band passes; large regression fails
            base_synth = {
                "scenario_id": "perf-story",
                "metrics": {
                    "first_frame_ms": {"p50": 100.0, "iqr": 20.0, "stddev": 15.0},
                    "title_ready_ms": {"p50": 300.0, "iqr": 10.0, "stddev": 8.0},
                    "input_latency_ms": {"p50": 10.0, "p95": 15.0, "p99": 20.0, "iqr": 2.0, "stddev": 1.5},
                    "fast_forward_rate_per_s": {"p50": 50.0, "iqr": 3.0, "stddev": 2.0},
                    "audio_underruns_max": 0,
                },
            }
            noisy_ok = copy.deepcopy(base_synth)
            noisy_ok["metrics"]["first_frame_ms"]["p50"] = 115.0  # +15% but within IQR=20 noise band!
            cmp_ok = compare_perf_reports(base_synth, noisy_ok)
            self.assertTrue(cmp_ok["passed"])
            self.assertEqual(cmp_ok["metrics"]["first_frame_ms.p50"]["status"], "within_noise")

            regressed = copy.deepcopy(base_synth)
            regressed["metrics"]["input_latency_ms"]["p95"] = 28.0
            regressed["metrics"]["audio_underruns_max"] = 2
            cmp_bad = compare_perf_reports(base_synth, regressed)
            self.assertFalse(cmp_bad["passed"])
            self.assertIn("input_latency_ms.p95", cmp_bad["regressions"])
            self.assertIn("audio_underruns_max", cmp_bad["regressions"])

    def test_verify_py_scenario_suite_cli(self) -> None:
        proc = subprocess.run(
            [
                sys.executable,
                str(REPO_ROOT / "tools" / "verify.py"),
                "scenario",
                "--scenario",
                str(SCENARIOS_DIR / "gdi_click_and_key_x86.json"),
                "--driver",
                "mock",
            ],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, f"stdout={proc.stdout}\nstderr={proc.stderr}")
        self.assertIn("passed:", proc.stdout)
        report_line = [ln for ln in proc.stdout.splitlines() if ln.startswith("passed:")][-1]
        report_path = Path(report_line.split("passed:", 1)[1].strip())
        self.assertTrue(report_path.is_file())
        data = json.loads(report_path.read_text(encoding="utf-8"))
        self.assertEqual(data["suite"], "scenario")
        self.assertEqual(data["status"], "passed")


if __name__ == "__main__":
    unittest.main()
