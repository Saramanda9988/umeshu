"""Run desktop checks of the observation, diagnostic, and Android file contracts."""

from __future__ import annotations

import json
import os
from unittest.mock import patch
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.scenarios import DriverProtocolError, ScenarioBlockedError
from tools.scenarios.diagnostics import assert_exit_and_diagnostics, extract_primary_event
from tools.scenarios.drivers import AndroidDriver, DriverLaunchConfig, MockDriver
from tools.scenarios.isolation import IsolatedWorkspace
from tools.scenarios.report import write_host_evidence
from tools.scenarios.runner import ScenarioRunner
from tools.scenarios.schema import load_scenario, resolve_target


def _terminal(code: str, evidence: str = "producer") -> dict:
    return {
        "event": "exited", "abnormal": True, "exit_code": 53,
        "diagnostics": {
            "schema_version": 1, "primary_id": 2, "coverage": "partial", "dropped_count": 0,
            "events": [{
                "id": 2, "source": "wine.loader", "phase": "guest_load", "severity": "fatal",
                "code": code, "native_code": {"domain": "ntstatus", "value": "0xC0000017"},
                "evidence": evidence, "future": {"retained": True},
            }],
        },
    }


class _EarlyExit(MockDriver):
    """Deliver the terminal result one poll before a final line of program output."""

    def __init__(self, code: str) -> None:
        super().__init__()
        self.code = code
        self.polls = 0

    def start(self, config):
        self.reset_observations()

    def poll_observations(self):
        self.polls += 1
        if self.polls == 1:
            self.terminal_result = _terminal(self.code)
        if self.polls == 2:
            self._record_output_line("stdout", "LAST_LINE")
        if self.polls > 6:
            raise DriverProtocolError("unexpected polling after termination")

    def wait_for_exit(self, timeout_s):
        return self.terminal_result


class _LocalAndroid(AndroidDriver):
    """Run the same joined and quoted device shell command in a temporary directory."""

    def __init__(self, device: Path, run_id: str):
        super().__init__(run_id=run_id)
        self.device = device

    def _adb_run(self, args, *, stdin_bytes=None, timeout_s=20.0):
        if args == ["get-state"]:
            return subprocess.CompletedProcess(args, 0, b"device\n", b"")
        if args[:3] == ["shell", "am", "start"]:
            return subprocess.CompletedProcess(args, 0, b"", b"")
        assert args[:2] == ["shell", "-T"]
        words = shlex.split(" ".join(args[2:]))
        assert words[:4] == ["run-as", self.package, "sh", "-c"] and len(words) == 5
        if isinstance(stdin_bytes, Path):
            stdin_bytes = stdin_bytes.read_bytes()
        return subprocess.run(words[2:], cwd=self.device, input=stdin_bytes, capture_output=True, timeout=timeout_s)


class ContractTests(unittest.TestCase):
    def test_terminal_wait_drains_and_classifies_before_timeout(self):
        for code, status in [("guest_address_space_unavailable", "blocked"), ("dll_not_found", "failed")]:
            with self.subTest(code=code), tempfile.TemporaryDirectory() as tmp:
                driver = _EarlyExit(code)
                report = ScenarioRunner(driver, output_dir=Path(tmp)).run({
                    "schema_version": 1, "id": "unexpected", "fixture": "mock_missing_dll",
                    "steps": [{"wait_output": "LAST_LINE"}, {"wait_output": "NEVER_READY"}],
                })
                self.assertEqual(report["status"], status, report["verdict"])
                self.assertEqual(report["verdict"]["failed_step"]["index"], 1)
                for text in (code, "0xC0000017", "producer"):
                    self.assertIn(text, report["verdict"]["reason"])
                self.assertTrue(report["host_outcome"]["primary_event"]["future"]["retained"])
                self.assertLessEqual(driver.polls, 5)

    def test_audio_requires_a_measurement_and_honors_silence(self):
        self.assertEqual(MockDriver(capabilities=set()).capabilities, set())
        for value, minimum, expected in [(None, 0, "blocked"), (0, 1, "failed"), (0, 0, "passed"),
                                         (123, 1, "passed"), (True, 1, "error")]:
            with self.subTest(value=value, minimum=minimum), tempfile.TemporaryDirectory() as tmp:
                driver = MockDriver()
                stats = {} if value is None else {"audio_samples": value}
                bounds = {"min_samples": minimum}
                if minimum == 0:
                    bounds["max_samples"] = 0
                with patch.object(driver, "stats", return_value=stats), patch.object(driver, "start", wraps=driver.start) as start:
                    result = ScenarioRunner(driver, output_dir=Path(tmp)).run({
                        "schema_version": 1, "id": "audio-check", "fixture": "mock_vn_story",
                        "steps": [{"assert_audio": bounds, "timeout_ms": 100}, {"stop": True}],
                    })
                self.assertEqual(result["status"], expected, result["verdict"])
                self.assertEqual(start.call_args.args[0].settings["env_overrides"]["UMESHU_AUDIO_METRICS"], "1")

    def test_expected_failure_remains_a_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            report = ScenarioRunner(_EarlyExit("guest_address_space_unavailable"), output_dir=Path(tmp)).run({
                "schema_version": 1, "id": "expected", "fixture": "mock_missing_dll",
                "steps": [{"wait_output": "LAST_LINE"}, {"assert_exit": {
                    "abnormal": True, "diagnostics": {"primary_code": "guest_address_space_unavailable"},
                }}],
            })
            self.assertEqual(report["status"], "passed", report["verdict"])

    def test_no_primary_and_explicit_producer_evidence(self):
        result = _terminal("loader_init_failed", "host")
        diag = result["diagnostics"]
        self.assertIsNone(extract_primary_event({**diag, "primary_id": None}))
        check = {"diagnostics": {"require_producer_evidence": True}}
        for value in ("host", "log_hint", None):
            diag["events"][0]["evidence"] = value
            self.assertFalse(assert_exit_and_diagnostics(result, [], None, check)["passed"])
        diag["events"][0]["evidence"] = "producer"
        self.assertTrue(assert_exit_and_diagnostics(result, [], None, check)["passed"])

    def test_runtime_stats_and_blocked_capture_are_explicit(self):
        driver = MockDriver()
        with patch.object(driver, "_send_raw_command", side_effect=[
            {"id": 1, "ok": True, "presented_frames": 14},
            {"id": 2, "ok": False, "blocked": True, "error": "device_locked"},
            {"id": 3, "ok": True},
        ]):
            stats = driver.stats()
            self.assertEqual(stats["frame"], 14)
            self.assertNotIn("audio_samples", stats)
            with self.assertRaisesRegex(ScenarioBlockedError, "device_locked"):
                driver.send_command("capture")
            driver.send_command("text", {"text": "private-input"})
            self.assertNotIn("private-input", str(driver.command_log))

    def test_cleanup_requires_positive_confirmation(self):
        check = {"private_server_stopped": True}
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp)
            (log / "wineserver-wait.log").touch()
            result = {"exit_code": 0}
            self.assertFalse(assert_exit_and_diagnostics(result, [{"event": "exited"}], log, check)["passed"])
            result["private_server_stopped"] = True
            self.assertTrue(assert_exit_and_diagnostics(result, [], log, check)["passed"])

    def test_settings_use_private_file_and_recording_is_opt_in(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, {"UMESHU_RECORD_INPUTS": "1"}):
            root = Path(tmp)
            game = root / "game"
            game.mkdir()
            control = root / "control"
            driver = MockDriver()
            settings = {"env_overrides": {"WINEDEBUG": "-all"}, "text_locale": "cp932"}
            try:
                driver.start(DriverLaunchConfig(game_dir=game, exe="game.exe", control_dir=control,
                                               prefix_root=root / "prefix", settings=settings))
                self.assertEqual(json.loads((control / "settings.json").read_text()), settings)
                self.assertNotIn("WINEDEBUG", " ".join(driver._proc.args))
                driver.send_command("key", {"code": 27})
                self.assertIsNotNone(driver.wait_for_exit(timeout_s=5))
                self.assertFalse((control / "inputs.ndjson").exists())
            finally:
                driver.close()

    def test_release_continues_after_lost_acknowledgements(self):
        driver = MockDriver()
        driver._active = True
        with patch.object(driver, "is_running", return_value=True), patch.object(
            driver, "_send_raw_command", side_effect=[
                {"id": 1, "ok": True}, DriverProtocolError("missing down ack"),
                DriverProtocolError("missing up ack"), {"id": 4, "ok": True},
            ]
        ):
            driver.send_command("key_down", {"code": 65})
            with self.assertRaises(DriverProtocolError):
                driver.send_command("key_down", {"code": 66})
            releases = driver.release_held_inputs()
            self.assertEqual([(r["code"], r["ok"]) for r in releases], [(66, False), (65, True)])

    def test_workspace_rejects_existing_directories_and_indirect_writes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, workspace = root / "game", root / "ws"
            game.mkdir()
            workspace.mkdir()
            owned = workspace / "notes"
            owned.write_bytes(b"user")
            with self.assertRaises(FileExistsError):
                IsolatedWorkspace.create(game, workspace)
            self.assertEqual(owned.read_bytes(), b"user")
            with self.assertRaises(ValueError):
                IsolatedWorkspace.create(game, game / "copy")
            self.assertFalse((game / "copy").exists())
            (game / "external").symlink_to(workspace, target_is_directory=True)
            with self.assertRaises(ValueError):
                IsolatedWorkspace.create(game, root / "new")

    def test_private_reports_exclude_arguments_logs_and_old_plan_secrets(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "private-source"
            source.mkdir()
            (source / "app.exe").write_bytes(b"MZ")
            out = root / "report"
            manifest = {"games": {"my-game": {"game_dir": str(source), "exe": "app.exe",
                        "settings": {"env_overrides": {"CUSTOM": "SECRET_value"}}}}}
            result = ScenarioRunner(MockDriver(mock_mode="gdi_probe"), output_dir=out, manifest=manifest).run({
                "schema_version": 1, "id": "private", "game_key": "my-game",
                "steps": [{"wait_output": "GDI_PROBE_READY"}, {"text": "SECRET_value"},
                          {"key": "ESC"}, {"assert_exit": {"code": 0}}],
            })
            self.assertEqual(result["status"], "passed", result["verdict"])
            self.assertFalse((out / "stdout.log").exists())
            self.assertFalse((out / "inputs.ndjson").exists())
            old = _terminal("dll_not_found")
            old.update(plan={"env": {"WINEDEBUG": "-all", "CUSTOM": "SECRET_value"},
                             "args": ["SECRET_value"]}, command=["SECRET_value"], stdoutTail="SECRET_value")
            old["diagnostics"]["events"][0]["details"] = {"module": "/SECRET_value/missing.dll"}
            write_host_evidence(out / "old.json", json.dumps(old).encode())
            for file in out.iterdir():
                if file.is_file():
                    self.assertNotIn(b"SECRET_value", file.read_bytes(), file.name)
                    self.assertNotIn(b"private-source", file.read_bytes(), file.name)
            self.assertEqual(json.loads((out / "old.json").read_text())["plan"]["env"], {"WINEDEBUG": "-all"})

    def test_private_workspace_is_outside_the_export_and_recordings_survive_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch("tools.scenarios.runner.HARNESS_DIR", root):
                runner = ScenarioRunner(MockDriver(), output_dir=root / "out", keep_workspace=True, record_inputs=True)
                result = runner.run(ROOT / "tests/scenarios/vn_save_load_example.json")
                self.assertEqual(result["status"], "passed", result["verdict"])
                workspace = runner.retained_workspace
                self.assertEqual(workspace.stat().st_mode & 0o777, 0o700)
                self.assertFalse(workspace.is_relative_to(root / "out"))
                for part in ("out/phase-1", "out"):
                    recording = root / part / "inputs.ndjson"
                    self.assertGreater(recording.stat().st_size, 0)
                    self.assertEqual(recording.stat().st_mode & 0o777, 0o600)
                self.assertNotIn(str(workspace), (root / "out/result.json").read_text())

    def test_android_recording_is_preserved_when_transfer_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game = root / "source"
            game.mkdir()
            (game / "app.exe").touch()
            for fail in (False, True):
                driver = _LocalAndroid(root, f"record_{int(fail)}")
                driver.start(DriverLaunchConfig(game_dir=game, exe="app.exe", record_inputs=True))
                device = root / driver._remote_dir
                (device / "result.json").write_text('{"event":"exited"}')
                (device / "inputs.ndjson").write_bytes(b"recorded")
                driver.wait_for_exit(2)
                output = root / f"out-{int(fail)}"
                output.mkdir()
                recording = output / "inputs.ndjson"
                if fail:
                    recording.write_bytes(b"previous")
                    with self.assertRaises(FileExistsError):
                        driver.collect_artifacts(output)
                else:
                    driver.collect_artifacts(output)
                driver.close()
                self.assertEqual(recording.read_bytes(), b"previous" if fail else b"recorded")
                self.assertEqual(device.exists(), fail)

    def test_replaced_local_workspace_is_never_deleted(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.mkdir()
            workspace = IsolatedWorkspace.create(source, root / "workspace")
            workspace.work_root.rename(root / "owned")
            workspace.work_root.mkdir()
            note = workspace.work_root / "preserve"
            note.touch()
            with self.assertRaises(OSError):
                workspace.cleanup()
            self.assertTrue(note.exists())

    def test_exclusive_workspace_binary_transport_and_relaunch(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp)
            game = device / "original"
            game.mkdir()
            exe = "game file '日本語'.exe"
            payload = bytes(range(256)) * 23
            (game / exe).write_bytes(payload)
            prefix = device / "seed"
            prefix.mkdir()
            (prefix / "save").write_bytes(b"seed")
            config = DriverLaunchConfig(game_dir=game, exe=exe, prefix_root=prefix)
            driver = _LocalAndroid(device, "test")
            driver.start(config)
            run = device / "files/automation/test"
            config_json = json.loads((run / "config.json").read_text())
            self.assertFalse(config_json["record_inputs"])
            self.assertTrue(config_json["unattended"])
            self.assertEqual(driver._read_remote_bytes("files/automation/test/game/" + exe), payload)
            self.assertEqual((run / "prefixes/save").read_bytes(), b"seed")
            second = _LocalAndroid(device, "test")
            with self.assertRaises(DriverProtocolError):
                second.start(config)
            second.close()
            (run / "prefixes/save").write_bytes(b"saved")
            (run / "game/save").write_bytes(b"story")
            (run / "result.json").write_text('{"event":"exited","diagnostics":{"handed_off":true}}')
            self.assertTrue(driver.wait_for_exit(2)["handed_off"])
            driver.close_for_relaunch()
            driver.start(config)
            self.assertEqual((run / "prefixes/save").read_bytes(), b"saved")
            self.assertEqual((run / "game/save").read_bytes(), b"story")
            self.assertFalse((game / "save").exists())
            (run / "result.json").write_text('{"event":"exited"}')
            driver.wait_for_exit(2)
            (run / ".owner").write_text("different")
            driver.close()
            self.assertTrue((run / "game/save").exists())

    def test_real_public_probe_fixtures_are_separate_from_mocks(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            for arch, folder in [("x86", "i686"), ("x64", "x86_64")]:
                scenario = load_scenario(ROOT / "tests/scenarios" / f"diagnostics_missing_dll_{arch}.json")
                nested = repo / "target/diagnostic-probe" / folder
                nested.mkdir(parents=True)
                (nested / "missing.exe").touch()
                resolved = resolve_target(scenario, repo_root=repo)
                self.assertEqual(resolved.game_dir, nested.resolve())
                self.assertEqual(resolved.settings["env_overrides"]["WINEDEBUG"], "-all")
                self.assertFalse(resolved.virtual)
                with self.assertRaises(ScenarioBlockedError):
                    resolve_target(scenario, repo_root=repo, allow_virtual=True)
                wgl = load_scenario(ROOT / "tests/scenarios" / f"wgl_swap_{arch}.json")
                wgl_dir = repo / "target/wgl-probe" / folder
                wgl_dir.mkdir(parents=True)
                (wgl_dir / "wgl.exe").touch()
                wgl_target = resolve_target(wgl, repo_root=repo)
                self.assertEqual(wgl_target.game_dir, wgl_dir.resolve())
                self.assertEqual(wgl_target.settings["graphics_override"], "opengl")
                with self.assertRaises(ScenarioBlockedError):
                    resolve_target(wgl, repo_root=repo, allow_virtual=True)
                story = load_scenario(ROOT / "tests/scenarios" / f"story_save_load_{arch}.json")
                story_dir = repo / "target/story-probe" / folder
                story_dir.mkdir(parents=True)
                (story_dir / "story.exe").touch()
                self.assertEqual(resolve_target(story, repo_root=repo).game_dir, story_dir.resolve())
                with self.assertRaises(ScenarioBlockedError):
                    resolve_target(story, repo_root=repo, allow_virtual=True)
            gdi = repo / "target/gdi-probe"
            gdi.mkdir()
            (gdi / "gdi_probe_x86.exe").touch()
            self.assertEqual(resolve_target({"fixture": "gdi_probe_x86"}, repo_root=repo).game_dir, gdi.resolve())


if __name__ == "__main__":
    unittest.main()
