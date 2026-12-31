"""Interactive subprocess tests for MacOSDriver, AndroidDriver (via mock adb), recorder, isolation, and held-input safety."""

from __future__ import annotations

import json
import os
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest.mock import patch

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.scenarios import (  # noqa: E402
    VERDICT_BLOCKED,
    VERDICT_ERROR,
    VERDICT_FAILED,
    VERDICT_PASSED,
    DriverProtocolError,
)
from tools.scenarios.drivers import (  # noqa: E402
    AndroidDriver,
    DriverLaunchConfig,
    MacOSDriver,
    MockDriver,
    validate_android_rel_path,
    validate_android_run_id,
)
from tools.scenarios.isolation import IsolatedWorkspace  # noqa: E402
from tools.scenarios.recorder import convert_recording_file, convert_recording_to_scenario  # noqa: E402
from tools.scenarios.runner import ScenarioRunner  # noqa: E402
from tools.scenarios.vk import parse_vk, vk_name  # noqa: E402


def _create_mock_adb_script(root: Path, *, mode: str = "normal", device_state: str = "device", bad_log_dir: str | None = None) -> Path:
    """Create a fast executable mock `adb` implementing `get-state`, `shell [-T] run-as`, `shell am start`, and `exec-out run-as`."""
    device_root = root / "android_device_data"
    device_root.mkdir(parents=True, exist_ok=True)
    log_file = root / "adb_invocations.log"
    helper_py = root / "mock_adb_launch.py"
    helper_py.write_text(
        textwrap.dedent(
            f"""\
            import json, sys, subprocess
            from pathlib import Path

            REPO_ROOT = {str(REPO_ROOT)!r}
            DEVICE_ROOT = Path({str(device_root)!r})
            BAD_LOG_DIR = {bad_log_dir!r}
            run_id = sys.argv[1]
            app_dir = DEVICE_ROOT / "io.umeshu.mobile"
            auto_dir = app_dir / "files" / "automation" / run_id
            rel_log = BAD_LOG_DIR if BAD_LOG_DIR is not None else f"files/automation/{{run_id}}/logs"
            worker_code = (
                "import json, sys, time\\n"
                "from pathlib import Path\\n"
                f"sys.path.insert(0, {{REPO_ROOT!r}})\\n"
                "from tools.scenarios.mock_player import SimulatedSession, _atomic_write_json\\n"
                "auto_dir = Path(sys.argv[1])\\n"
                "rel_log = sys.argv[2]\\n"
                "cfg = json.loads((auto_dir / 'config.json').read_text(encoding='utf-8'))\\n"
                "cs = cfg.get('client_size') or [640, 480]\\n"
                "sim = SimulatedSession(\\n"
                "    automation_dir=auto_dir,\\n"
                "    game_dir=auto_dir / 'game',\\n"
                "    exe=cfg['exe'],\\n"
                "    runtime_dir=auto_dir / 'rt',\\n"
                "    prefix_root=auto_dir / 'prefix',\\n"
                "    args=cfg.get('args', []),\\n"
                "    mode=cfg.get('mock_mode') or 'gdi_probe',\\n"
                "    width=int(cs[0]), height=int(cs[1]),\\n"
                "    record_inputs=bool(cfg.get('record_inputs', False)),\\n"
                "    relative_log_dir=rel_log,\\n"
                ")\\n"
                "sim.startup()\\n"
                "req_p = auto_dir / 'request.json'\\n"
                "resp_p = auto_dir / 'response.json'\\n"
                "while not sim.should_exit:\\n"
                "    if req_p.is_file():\\n"
                "        raw = req_p.read_text(encoding='utf-8')\\n"
                "        req_p.unlink(missing_ok=True)\\n"
                "        resp = sim.handle_request(json.loads(raw))\\n"
                "        if resp is not None: _atomic_write_json(resp_p, resp)\\n"
                "    else:\\n"
                "        time.sleep(0.01)\\n"
                "sim.finalize()\\n"
            )
            subprocess.Popen(
                [sys.executable, "-c", worker_code, str(auto_dir), rel_log],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            """
        ),
        encoding="utf-8",
    )

    adb_script = root / "mock_adb.sh"
    adb_script.write_text(
        textwrap.dedent(
            f"""\
            #!/bin/sh
            DEVICE_ROOT={str(device_root)!r}
            LOG_FILE={str(log_file)!r}
            MODE={mode!r}
            DEVICE_STATE={device_state!r}
            HELPER_PY={str(helper_py)!r}
            PYTHON_BIN={sys.executable!r}

            printf '%s\\n' "$*" >> "$LOG_FILE"
            if [ "$1" = "-s" ]; then
                shift 2
            fi
            if [ "$1" = "get-state" ]; then
                if [ "$DEVICE_STATE" != "device" ]; then
                    echo "error: device $DEVICE_STATE" >&2
                    exit 1
                fi
                echo "device"
                exit 0
            fi
            if [ "$1" = "shell" ]; then
                shift
                if [ "$1" = "-T" ]; then
                    shift
                fi
                CMDLINE="$*"
                set -- $CMDLINE
                if [ "$1" = "run-as" ]; then
                    PKG=$(echo "$2" | tr -d "'")
                    if [ "$MODE" = "not_debuggable" ]; then
                        echo "run-as: package not debuggable: $PKG" >&2
                        exit 1
                    fi
                    APP_DIR="$DEVICE_ROOT/$PKG"
                    mkdir -p "$APP_DIR"
                    cd "$APP_DIR" || exit 1
                    # Strip `run-as <pkg> ` prefix and execute the remainder under sh (matching real adb shell).
                    REST=$(printf '%s' "$CMDLINE" | sed 's/^run-as [^ ]* //')
                    eval "$REST"
                    exit $?
                fi
                if [ "$1" = "am" ] && [ "$2" = "start" ]; then
                    if [ "$MODE" = "missing_activity" ]; then
                        echo "Error: Activity class does not exist."
                        exit 1
                    fi
                    RUN_ID=""
                    while [ $# -gt 0 ]; do
                        if [ "$1" = "run_id" ]; then
                            RUN_ID="$2"
                            break
                        fi
                        shift
                    done
                    "$PYTHON_BIN" "$HELPER_PY" "$RUN_ID"
                    echo "Starting: Intent {{ cmp=io.umeshu.mobile/.AutomationActivity (has extras) }}"
                    exit 0
                fi
            fi
            if [ "$1" = "exec-out" ] && [ "$2" = "run-as" ]; then
                PKG="$3"
                shift 3
                APP_DIR="$DEVICE_ROOT/$PKG"
                mkdir -p "$APP_DIR"
                cd "$APP_DIR" || exit 1
                exec "$@"
            fi
            echo "Unexpected mock adb args: $*" >&2
            exit 1
            """
        ),
        encoding="utf-8",
    )
    adb_script.chmod(adb_script.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return adb_script


def _run_virtual_gdi_probe(driver: AndroidDriver | MacOSDriver, output_dir: Path) -> dict:
    # Use a temporary fixture root so these driver tests exercise the same
    # virtual GDI executable with and without local cross-compiled probes.
    runner = ScenarioRunner(driver, output_dir=output_dir, repo_root=output_dir.parent, allow_virtual=True)
    return runner.run(REPO_ROOT / "tests" / "scenarios" / "gdi_click_and_key_x86.json")


class ScenarioDriversAndIsolationTest(unittest.TestCase):
    def test_final_response_published_during_exit_poll(self) -> None:
        # Simulate the precise interleaving: the driver misses response.json,
        # then the player publishes its reply and exits while observations load.
        for platform in ("android", "macos"):
            for reply, error in (
                (b'{"id":1,"ok":true}', None),
                (b'{"id":9,"ok":true}', "Response id mismatch"),
                (None, "before responding"),
            ):
                with self.subTest(platform=platform, reply=reply), tempfile.TemporaryDirectory() as td:
                    control = Path(td)
                    response = control / "response.json"
                    if platform == "android":
                        driver = AndroidDriver()
                        driver._remote_dir = td
                        driver._write_remote_atomic = lambda path, data: Path(path).write_bytes(data)
                        driver._remove_remote_file = lambda path: Path(path).unlink(missing_ok=True)
                        driver._read_remote_bytes = lambda path: Path(path).read_bytes() if Path(path).exists() else None
                    else:
                        driver = MacOSDriver()
                        driver._control_dir = control

                    def publish_exit() -> None:
                        if reply is not None:
                            response.write_bytes(reply)
                        driver.terminal_result = {"event": "exited", "exit_code": 0}

                    with patch.object(driver, "poll_observations", side_effect=publish_exit) as poll:
                        if error:
                            with self.assertRaisesRegex(DriverProtocolError, error):
                                driver.send_command("key", {"code": 27})
                        else:
                            self.assertTrue(driver.send_command("key", {"code": 27})["ok"])
                        poll.assert_called_once()
                        self.assertFalse(response.exists())

    def test_vk_mapping_roundtrip(self) -> None:
        self.assertEqual(parse_vk("SPACE"), 0x20)
        self.assertEqual(parse_vk("VK_ESCAPE"), 0x1B)
        self.assertEqual(parse_vk("return"), 0x0D)
        self.assertEqual(parse_vk(65), 0x41)
        self.assertEqual(vk_name(0x20), "SPACE")
        self.assertEqual(vk_name(0x1B), "ESC")

    def test_macos_driver_cli_and_all_commands(self) -> None:
        """Exercises full MacOSDriver file-RPC command set via MockDriver subprocess."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            game_dir = root / "game"
            game_dir.mkdir()
            (game_dir / "gdi_probe_x86.exe").write_bytes(b"MZ" + b"\x00" * 128)
            control = root / "control"
            prefix = root / "prefix"

            drv = MockDriver(mock_mode="gdi_probe")
            try:
                drv.start(
                    DriverLaunchConfig(
                        game_dir=game_dir,
                        exe="gdi_probe_x86.exe",
                        args=["--width", "640", "--height", "480"],
                        control_dir=control,
                        prefix_root=prefix,
                        record_inputs=True,
                    )
                )
                self.assertTrue(drv.send_command("move", {"x": 20, "y": 60})["ok"])
                self.assertTrue(drv.send_command("mouse_down", {"x": 40, "y": 80, "button": "left"})["ok"])
                self.assertTrue(drv.send_command("mouse_up", {"x": 40, "y": 80, "button": "left"})["ok"])
                self.assertTrue(drv.send_command("click", {"x": 40, "y": 80})["ok"])
                self.assertTrue(drv.send_command("key_down", {"code": parse_vk("CTRL")})["ok"])
                self.assertTrue(drv.send_command("key_up", {"code": parse_vk("CTRL")})["ok"])
                self.assertTrue(drv.send_command("key", {"code": parse_vk("SPACE")})["ok"])
                self.assertTrue(drv.send_command("text", {"text": "Hello"})["ok"])

                frame = drv.capture(root / "cap.png")
                self.assertEqual((frame.width, frame.height), (640, 480))
                self.assertGreaterEqual(frame.frame, 1)
                self.assertGreaterEqual(frame.generation, 1)

                st = drv.stats()
                self.assertTrue(st["ok"])
                self.assertEqual(st["held_keys"], [])

                # Request and response files must be cleaned up after RPC exchange
                self.assertFalse((control / "request.json").exists())
                self.assertFalse((control / "response.json").exists())

                drv.send_command("key", {"code": parse_vk("ESC")})
                term = drv.wait_for_exit(timeout_s=5.0)
                self.assertIsNotNone(term)
                assert term is not None
                self.assertEqual(term["exit_code"], 0)
                self.assertFalse(term["abnormal"])
                self.assertTrue((control / "inputs.ndjson").is_file())
            finally:
                drv.close()

    def test_macos_driver_missing_binary_is_blocked(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            drv = MacOSDriver(player_cmd=str(root / "umeshu-player"), runtime_dir=root)
            res = _run_virtual_gdi_probe(drv, root / "out")
            self.assertEqual(res["status"], VERDICT_BLOCKED)
            self.assertIn("macOS player binary not found", res["verdict"]["reason"])
            self.assertFalse(res["counted_as_passed"])

    def test_android_driver_requires_built_probe_by_default(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            drv = AndroidDriver(adb_bin=_create_mock_adb_script(root))
            runner = ScenarioRunner(drv, output_dir=root / "out", repo_root=root)
            res = runner.run(REPO_ROOT / "tests" / "scenarios" / "gdi_click_and_key_x86.json")
            self.assertEqual(res["status"], VERDICT_BLOCKED)
            self.assertFalse((root / "adb_invocations.log").exists())

    def test_android_driver_end_to_end_and_path_validation(self) -> None:
        """Exercises real AndroidDriver subprocess calls through mock `adb` (am start, run-as, exec-out)."""
        self.assertEqual(validate_android_run_id("run_abc-01"), "run_abc-01")
        for bad_id in ("", "../escape", "has space", "a" * 49, "a/b"):
            with self.assertRaises(ValueError):
                validate_android_run_id(bad_id)

        self.assertEqual(validate_android_rel_path("files/automation/r1/logs"), "files/automation/r1/logs")
        for bad_rel in ("", "/etc/passwd", "../secret", "files/../../secret", "a\\b"):
            with self.assertRaises(DriverProtocolError):
                validate_android_rel_path(bad_rel)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            mock_adb = _create_mock_adb_script(root)
            drv = AndroidDriver(serial="emulator-5554", adb_bin=mock_adb, run_id="test_android_01")
            res = _run_virtual_gdi_probe(drv, root / "android-out")
            self.assertEqual(res["status"], VERDICT_PASSED, res.get("verdict"))
            self.assertTrue(res["counted_as_passed"])
            self.assertEqual(res["host_outcome"]["exit_code"], 0)
            self.assertTrue(res["game_dir_integrity"]["ok"])

            # Verify expected adb invocations happened
            invocations = (root / "adb_invocations.log").read_text(encoding="utf-8").splitlines()
            self.assertTrue(
                any(
                    "-s emulator-5554 shell am start -n io.umeshu.mobile/.AutomationActivity --es run_id test_android_01" in ln
                    for ln in invocations
                )
            )
            self.assertTrue(any("run-as io.umeshu.mobile" in ln for ln in invocations))

    def test_android_driver_rejects_traversal_log_dir_and_handles_blocked_states(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # 1. Traversal in preparing.log_dir MUST fail with error (DriverProtocolError)
            bad_adb = _create_mock_adb_script(root / "badlog", bad_log_dir="../outside_app")
            drv_bad = AndroidDriver(adb_bin=bad_adb, run_id="test_bad_logdir")
            res_bad = _run_virtual_gdi_probe(drv_bad, root / "out-bad")
            self.assertEqual(res_bad["status"], VERDICT_ERROR)
            self.assertIn("Path traversal", res_bad["verdict"]["reason"])

            # 2. Unauthorized device -> blocked
            unauth_adb = _create_mock_adb_script(root / "unauth", device_state="unauthorized")
            drv_unauth = AndroidDriver(adb_bin=unauth_adb, run_id="test_unauth")
            res_unauth = _run_virtual_gdi_probe(drv_unauth, root / "out-unauth")
            self.assertEqual(res_unauth["status"], VERDICT_BLOCKED)
            self.assertIn("unauthorized", res_unauth["verdict"]["reason"])

            # 3. Not debuggable package -> blocked
            nd_adb = _create_mock_adb_script(root / "notdbg", mode="not_debuggable")
            drv_nd = AndroidDriver(adb_bin=nd_adb, run_id="test_notdbg")
            res_nd = _run_virtual_gdi_probe(drv_nd, root / "out-nd")
            self.assertEqual(res_nd["status"], VERDICT_BLOCKED)
            self.assertIn("not debuggable", res_nd["verdict"]["reason"])

    def test_recording_to_replay_and_auto_release_balance(self) -> None:
        """Records real inputs.ndjson, converts to replay scenario, and replays it to pass."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            out1 = root / "record-run"
            drv1 = MockDriver(mock_mode="gdi_probe")
            res1 = ScenarioRunner(drv1, output_dir=out1, record_inputs=True).run(
                REPO_ROOT / "tests" / "scenarios" / "gdi_click_and_key_x86.json"
            )
            self.assertEqual(res1["status"], VERDICT_PASSED)
            inputs_file = out1 / "inputs.ndjson"
            self.assertTrue(inputs_file.is_file())

            replay_json = root / "replayed.json"
            converted = convert_recording_file(
                inputs_file,
                replay_json,
                scenario_id="replayed-gdi",
                fixture="gdi_probe_x86",
                wait_ready_output="GDI_PROBE_READY",
                wait_exit_output="UMESHU_GDI_PROBE_EXIT",
                assert_exit={"code": 0, "private_server_stopped": True},
                insert_wait_hints=False,
            )
            self.assertEqual(converted["schema_version"], 1)

            # Execute generated replay scenario!
            drv2 = MockDriver(mock_mode="gdi_probe")
            res2 = ScenarioRunner(drv2, output_dir=root / "replay-run").run(replay_json)
            self.assertEqual(res2["status"], VERDICT_PASSED, res2.get("verdict"))

            # Also verify press/release coalescing & dangling key_down auto-release
            raw_rec = [
                {"at_ms": 10, "cmd": "move", "x": 10, "y": 10},
                {"at_ms": 20, "cmd": "move", "x": 40, "y": 80},
                {"at_ms": 30, "cmd": "mouse_down", "x": 40, "y": 80, "button": "left"},
                {"at_ms": 80, "cmd": "mouse_up", "x": 40, "y": 80, "button": "left"},
                {"at_ms": 200, "cmd": "key_down", "code": 0x11},
            ]
            sc_raw = convert_recording_to_scenario(raw_rec, scenario_id="raw-order", fixture="gdi_probe_x86")
            step_kinds = [next(k for k in s if k not in ("note", "label", "timeout_ms")) for s in sc_raw["steps"]]
            self.assertIn("mouse_down", step_kinds)
            self.assertIn("mouse_up", step_kinds)
            self.assertEqual(step_kinds[-1], "key_up", "Dangling key_down must be auto-released")

            sc_coal = convert_recording_to_scenario(
                raw_rec[:4], scenario_id="coalesced", fixture="gdi_probe_x86", coalesce_clicks=True
            )
            coal_kinds = [next(k for k in s if k not in ("note", "label", "timeout_ms")) for s in sc_coal["steps"]]
            self.assertIn("click", coal_kinds)

    def test_isolation_no_hardlinks_seed_and_tamper_detection(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            orig_game = root / "orig_game"
            orig_game.mkdir()
            (orig_game / "game.exe").write_bytes(b"MZ" + b"\x01" * 100)
            (orig_game / "data.bin").write_bytes(b"ORIGINAL")

            seed = root / "seed"
            (seed / "saves").mkdir(parents=True)
            (seed / "saves" / "slot1.json").write_text('{"scene":2,"branch":"B"}\n', encoding="utf-8")

            ws = IsolatedWorkspace.create(orig_game, root / "ws", seed_dir=seed)
            # Not a hard link!
            self.assertNotEqual((orig_game / "data.bin").stat().st_ino, (ws.game_dir / "data.bin").stat().st_ino)
            # Mutating isolated copy does NOT affect original
            (ws.game_dir / "data.bin").write_bytes(b"MUTATED_IN_ISOLATED")
            self.assertEqual((orig_game / "data.bin").read_bytes(), b"ORIGINAL")
            self.assertTrue((ws.game_dir / "saves" / "slot1.json").is_file())
            self.assertTrue(ws.verify_original_unchanged()["ok"])

            # Tampering with original game_dir during a ScenarioRunner run MUST FAIL the run
            manifest = {"games": {"tamper_game": {"game_dir": str(orig_game), "exe": "game.exe", "mock_mode": "gdi_probe"}}}
            scenario = {
                "schema_version": 1,
                "id": "tamper-check",
                "game_key": "tamper_game",
                "steps": [
                    {"wait_output": "GDI_PROBE_READY"},
                    {"key": "ESC"},
                    {"assert_exit": {"code": 0}},
                ],
            }

            def tamper(p: Path) -> None:
                (p / "leaked.tmp").write_text("oops", encoding="utf-8")

            res = ScenarioRunner(
                MockDriver(mock_mode="gdi_probe"),
                manifest=manifest,
                output_dir=root / "tamper-out",
                on_original_tamper_hook=tamper,
            ).run(scenario)
            self.assertEqual(res["status"], VERDICT_FAILED)
            self.assertFalse(res["game_dir_integrity"]["ok"])
            self.assertIn("leaked.tmp", res["game_dir_integrity"]["added"])

    def test_held_inputs_automatically_released_on_timeout(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td) / "held-out"
            scenario = {
                "schema_version": 1,
                "id": "held-release-on-timeout",
                "fixture": "gdi_probe_x86",
                "timeout_ms": 5000,
                "steps": [
                    {"wait_output": "GDI_PROBE_READY"},
                    {"key_down": "CTRL"},
                    {"mouse_down": {"xy": [40, 80], "button": "left"}},
                    {"wait_output": "NEVER_APPEARS", "timeout_ms": 150},
                ],
            }
            res = ScenarioRunner(MockDriver(mock_mode="gdi_probe"), output_dir=out_dir).run(scenario)
            self.assertEqual(res["status"], VERDICT_FAILED)
            released_cmds = [r["cmd"] for r in res["held_inputs_released"]]
            self.assertIn("key_up", released_cmds)
            self.assertIn("mouse_up", released_cmds)
            stdout_log = (out_dir / "stdout.log").read_text(encoding="utf-8")
            self.assertIn("MOCK_KEY_UP code=17", stdout_log)


if __name__ == "__main__":
    unittest.main()
