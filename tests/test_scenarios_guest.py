"""Unit and contract tests for guest address-space scenarios, diagnostics, and Android/macOS paths."""

from __future__ import annotations

import copy
import json
import os
import shlex
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from typing import Any
from unittest.mock import patch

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
from tools.scenarios.diagnostics import (  # noqa: E402
    BLOCKED_GUEST_FAILURE_STAGES,
    FAILED_GUEST_FAILURE_STAGES,
    assert_exit_and_diagnostics,
    classify_guest_address_space_event,
    classify_guest_address_space_outcome,
    verify_requested_guest_modes,
)
from tools.scenarios.drivers import (  # noqa: E402
    AndroidDriver,
    DriverLaunchConfig,
    MacOSDriver,
    MockDriver,
)
from tools.scenarios.matrix import load_matrix  # noqa: E402
from tools.scenarios.report import export_event, export_session, write_host_evidence  # noqa: E402
from tools.scenarios.runner import ScenarioRunner  # noqa: E402
from tools.scenarios.schema import load_scenario, validate_scenario  # noqa: E402


def _guest_layout_event(
    *,
    event_id: int = 2,
    state: str = "active",
    guest_arch: str = "x86",
    guest32_mode: str | None = "window",
    shared_data_mode: str = "fixed",
    host_page_size: Any = 4096,
    process_role: str = "game",
    evidence: str = "producer",
    source: str = "wine.virtual",
    phase: str = "guest_load",
    severity: str = "info",
    system_process: bool = False,
    module: str = "ntdll",
    extra_details: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Build a summarized `guest_layout` event matching `crates/umeshu-host/src/diagnostic_wire.rs`."""
    details: dict[str, Any] = {
        "state": state,
        "guest_arch": guest_arch,
        "shared_data_mode": shared_data_mode,
        "module": module,
    }
    if guest32_mode is not None:
        details["guest32_mode"] = guest32_mode
    if host_page_size is not None:
        details["host_page_size"] = host_page_size
    if extra_details:
        details.update(extra_details)
    status_hex = f"0x{host_page_size:08X}" if type(host_page_size) is int and host_page_size >= 0 else "0x00000000"
    ev: dict[str, Any] = {
        "id": event_id,
        "seq": event_id,
        "phase": phase,
        "source": source,
        "severity": severity,
        "code": "guest_layout",
        "evidence": evidence,
        "process_role": process_role,
        "system_process": system_process,
        "module": module,
        "native_code": {"domain": "host_page_size", "value": status_hex},
        "pid": 101 if process_role == "game" else 202,
        "guest_pid": 0,
        "guest_tid": 0,
        "parent_guest_pid": 0,
        "elapsed_ms": 12,
        "details": details,
    }
    if state in ("requested", "active"):
        ev["detail"] = state
    return ev


def _guest_unavailable_event(
    *,
    event_id: int = 2,
    stage: str | None = "shared_reserve",
    status_hex: str = "0xC0000017",
    guest_address: str | None = None,
    address_redacted: bool = False,
    guest_arch: str | None = None,
    guest32_mode: str | None = None,
    shared_data_mode: str | None = None,
    process_role: str = "game",
    system_process: bool = False,
    evidence: str = "producer",
) -> dict[str, Any]:
    details: dict[str, Any] = {"module": "ntdll"}
    if stage is not None:
        details["stage"] = stage
    if guest_arch is not None:
        details["guest_arch"] = guest_arch
    if guest32_mode is not None:
        details["guest32_mode"] = guest32_mode
    if shared_data_mode is not None:
        details["shared_data_mode"] = shared_data_mode
    if guest_address is not None:
        details["guest_address"] = guest_address
    if address_redacted:
        details["address_redacted"] = True
    ev: dict[str, Any] = {
        "id": event_id,
        "seq": event_id,
        "phase": "guest_load",
        "source": "wine.virtual",
        "severity": "fatal",
        "code": "guest_address_space_unavailable",
        "evidence": evidence,
        "process_role": process_role,
        "system_process": system_process,
        "module": "ntdll",
        "native_code": {"domain": "ntstatus", "value": status_hex},
        "pid": 101 if process_role == "game" else 202,
        "elapsed_ms": 8,
        "details": details,
    }
    if stage is not None:
        ev["detail"] = stage
    if guest_address is not None:
        ev["address"] = guest_address
    return ev


def _probe_result(
    *,
    exit_code: int = 42,
    events: list[dict[str, Any]] | None = None,
    primary_id: int | None = None,
    abnormal: bool | None = None,
    private_server_stopped: bool = True,
    producer_seen: bool = True,
    dropped_count: int = 0,
    guest_failure: bool = False,
    log_dir: str | None = None,
) -> dict[str, Any]:
    ev_list = list(events or [])
    if abnormal is None:
        abnormal = exit_code != 0 or guest_failure
    if primary_id is None and exit_code != 0 and not guest_failure:
        next_id = max((e["id"] for e in ev_list if isinstance(e.get("id"), int)), default=0) + 1
        ev_list.append(
            {
                "id": next_id,
                "source": "host.process",
                "phase": "run",
                "severity": "error",
                "code": "host.process.exit",
                "evidence": "host",
                "native_code": {"domain": "exit_code", "value": exit_code},
            }
        )
        primary_id = next_id
    payload: dict[str, Any] = {
        "event": "exited",
        "exit_code": exit_code,
        "signal": None,
        "stopped": False,
        "handed_off": False,
        "abnormal": abnormal,
        "private_server_stopped": private_server_stopped,
        "summary": f"probe exited with code {exit_code}",
        "diagnostics": {
            "schema_version": 1,
            "coverage": "partial",
            "primary_id": primary_id,
            "dropped_count": dropped_count,
            "guest_failure": guest_failure,
            "producer_seen": producer_seen,
            "events": ev_list,
        },
    }
    if log_dir is not None:
        payload["log_dir"] = log_dir
    return payload


def _make_manifest(root: Path) -> dict[str, Any]:
    games: dict[str, dict[str, str]] = {}
    for key, subdir, exe in (
        ("guest_probe_x86", "x86", "guest_probe_x86.exe"),
        ("guest_probe_x86_laa", "x86-laa", "guest_probe_x86_laa.exe"),
        ("guest_probe_x86_noreloc", "x86-noreloc", "guest_probe_x86_noreloc.exe"),
        ("guest_probe_x64", "x64", "guest_probe_x64.exe"),
        ("guest_probe_x64_noreloc", "x64-noreloc", "guest_probe_x64_noreloc.exe"),
        ("guest_launcher_x64", "mixed-x64-x86", "guest_launcher_x64.exe"),
    ):
        d = root / subdir
        d.mkdir(parents=True, exist_ok=True)
        (d / exe).write_bytes(b"MZ" + b"\x00" * 64)
        games[key] = {"game_dir": str(d), "exe": exe}
    return {"games": games}


class _ScriptedDriver(MockDriver):
    """In-memory AutomationDriver delivering scripted stdout lines and terminal diagnostics."""

    def __init__(
        self,
        *,
        stdout_lines: list[str],
        terminal: dict[str, Any],
        platform_name: str = "macos",
        capabilities: set[str] | None = None,
    ) -> None:
        super().__init__(capabilities=capabilities)
        self.platform_name = platform_name
        self._scripted_stdout = list(stdout_lines)
        self._scripted_terminal = copy.deepcopy(terminal)
        self.started_configs: list[DriverLaunchConfig] = []
        self._delivered = False

    def start(self, config: DriverLaunchConfig) -> None:
        self.started_configs.append(config)
        self.reset_observations()
        self._delivered = False
        self._active = True

    def is_running(self) -> bool:
        return self._active and self.terminal_result is None

    def poll_observations(self) -> None:
        if not self._delivered:
            self._delivered = True
            for line in self._scripted_stdout:
                self._record_output_line("stdout", line)
            self.terminal_result = copy.deepcopy(self._scripted_terminal)
            self._active = False

    def wait_for_exit(self, timeout_s: float) -> dict[str, Any] | None:
        self.poll_observations()
        return self.terminal_result

    def collect_artifacts(self, out_dir: Path) -> dict[str, str | None]:
        out_dir.mkdir(parents=True, exist_ok=True)
        if self.terminal_result is not None:
            write_host_evidence(out_dir / "host-result.json", json.dumps(self.terminal_result).encode("utf-8"))
            return {
                "events_ndjson": None,
                "result_json": "host-result.json",
                "inputs_ndjson": None,
                "stdout_log": None,
                "stderr_log": None,
                "session_report_json": None,
            }
        return {}

    def close(self) -> None:
        self._active = False


class _LocalAndroidGuestDriver(AndroidDriver):
    """AndroidDriver backed by a local sandbox dir executing the exact `adb`/`run-as` shell commands."""

    def __init__(
        self,
        device_root: Path,
        run_id: str,
        *,
        stdout_lines: list[str],
        terminal: dict[str, Any],
        omit_preparing_log_dir: bool = False,
        bad_exited_log_dir: str | None = None,
    ) -> None:
        super().__init__(run_id=run_id, poll_interval_s=0.005)
        self.device_root = device_root
        self._stdout_lines = list(stdout_lines)
        self._terminal = copy.deepcopy(terminal)
        self._omit_preparing_log_dir = omit_preparing_log_dir
        self._bad_exited_log_dir = bad_exited_log_dir
        self.seen_config_json: dict[str, Any] | None = None

    def _adb_run(self, args: list[str], *, stdin_bytes: bytes | Path | None = None, timeout_s: float = 20.0):
        if args == ["get-state"]:
            return subprocess.CompletedProcess(args, 0, b"device\n", b"")
        if args[:3] == ["shell", "am", "start"]:
            run_dir = self.device_root / "files" / "automation" / self._run_id
            self.seen_config_json = json.loads((run_dir / "config.json").read_text(encoding="utf-8"))
            log_rel = f"files/automation/{self._run_id}/logs/session-1"
            log_dir = self.device_root / log_rel
            log_dir.mkdir(parents=True, exist_ok=True)
            (log_dir / "stdout.log").write_text("\n".join(self._stdout_lines) + "\n", encoding="utf-8")
            (log_dir / "stderr.log").write_text("", encoding="utf-8")
            preparing = {"event": "preparing", "prefix_dir": f"files/automation/{self._run_id}/prefixes/prefix"}
            if not self._omit_preparing_log_dir:
                preparing["log_dir"] = log_rel
            exited = copy.deepcopy(self._terminal)
            exited["log_dir"] = self._bad_exited_log_dir if self._bad_exited_log_dir is not None else log_rel
            (run_dir / "events.ndjson").write_text(
                json.dumps(preparing) + "\n" + json.dumps({"event": "launched", "pid": 101}) + "\n" + json.dumps(exited) + "\n",
                encoding="utf-8",
            )
            (run_dir / "result.json").write_text(json.dumps(exited) + "\n", encoding="utf-8")
            return subprocess.CompletedProcess(args, 0, b"Starting: Intent\n", b"")
        assert args[:2] == ["shell", "-T"]
        words = shlex.split(" ".join(args[2:]))
        assert words[:4] == ["run-as", self.package, "sh", "-c"] and len(words) == 5
        if isinstance(stdin_bytes, Path):
            stdin_bytes = stdin_bytes.read_bytes()
        return subprocess.run(words[2:], cwd=self.device_root, input=stdin_bytes, capture_output=True, timeout=timeout_s)


def _create_fake_macos_player(
    root: Path,
    *,
    stdout_lines: list[str],
    terminal: dict[str, Any],
) -> tuple[Path, Path]:
    """Create an executable fake `umeshu-player` recording env & settings.json and emitting events/result."""
    root.mkdir(parents=True, exist_ok=True)
    captured_path = root / "captured_launch.json"
    script = root / "fake_umeshu_player.py"
    script.write_text(
        textwrap.dedent(
            f"""\
            #!{sys.executable}
            import argparse, json, os, sys
            from pathlib import Path

            parser = argparse.ArgumentParser()
            parser.add_argument("--automation", required=True, type=Path)
            parser.add_argument("--game-dir", required=True, type=Path)
            parser.add_argument("--exe", required=True)
            parser.add_argument("--runtime-dir", required=True, type=Path)
            parser.add_argument("--prefix-root", required=True, type=Path)
            parser.add_argument("--arg", action="append", default=[])
            args = parser.parse_args()

            auto_dir = args.automation.resolve()
            settings = json.loads((auto_dir / "settings.json").read_text(encoding="utf-8"))
            Path({str(captured_path)!r}).write_text(
                json.dumps({{
                    "settings": settings,
                    "env_guest32": os.environ.get("UMESHU_GUEST32_MODE"),
                    "env_shared": os.environ.get("UMESHU_SHARED_DATA_MODE"),
                    "args": args.arg,
                    "exe": args.exe,
                }}),
                encoding="utf-8",
            )
            log_dir = args.prefix_root.resolve() / "logs" / "session-1"
            log_dir.mkdir(parents=True, exist_ok=True)
            (log_dir / "stdout.log").write_text({(chr(10).join(stdout_lines) + chr(10))!r}, encoding="utf-8")
            (log_dir / "stderr.log").write_text("", encoding="utf-8")
            term = {json.dumps(terminal)!r}
            term_obj = json.loads(term)
            events = [
                {{"event": "preparing", "log_dir": str(log_dir)}},
                {{"event": "launched", "pid": 101}},
                term_obj,
            ]
            (auto_dir / "events.ndjson").write_text(
                "".join(json.dumps(e) + "\\n" for e in events), encoding="utf-8"
            )
            (auto_dir / "result.json").write_text(json.dumps(term_obj) + "\\n", encoding="utf-8")
            """
        ),
        encoding="utf-8",
    )
    script.chmod(script.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return script, captured_path


_BASIC_X86_OUTPUT = [
    "GUEST_PROBE_START version=1 arch=x86 ptr_size=4",
    "GUEST_IMAGE base=0x400000 preferred=0x400000 delta=0x0 reloc=1 stripped=0 dynbase=1 laa=0",
    "GUEST_BASIC_MEMORY_OK",
    "GUEST_BASIC_KUSER_OK",
    "GUEST_BASIC_THREAD_OK",
    "GUEST_BASIC_PASS",
]
_ADV_X86_OUTPUT = [
    "GUEST_PROBE_START version=1 arch=x86 ptr_size=4",
    "GUEST_IMAGE base=0x400000 preferred=0x400000 delta=0x0 reloc=1 stripped=0 dynbase=1 laa=0",
    "GUEST_ADV_EXCEPTIONS_OK",
    "GUEST_ADV_THREADS_OK count=25 distinct_tebs=25",
    "GUEST_ADV_IPC_OK",
    "GUEST_ADV_PASS",
]
_BASIC_X64_OUTPUT = [
    "GUEST_PROBE_START version=1 arch=x64 ptr_size=8",
    "GUEST_IMAGE base=0x140000000 preferred=0x140000000 delta=0x0 reloc=1 stripped=0 dynbase=1",
    "GUEST_BASIC_MEMORY_OK",
    "GUEST_BASIC_KUSER_OK",
    "GUEST_BASIC_THREAD_OK",
    "GUEST_BASIC_PASS",
]
_ADV_X64_OUTPUT = [
    "GUEST_PROBE_START version=1 arch=x64 ptr_size=8",
    "GUEST_IMAGE base=0x140000000 preferred=0x140000000 delta=0x0 reloc=1 stripped=0 dynbase=1",
    "GUEST_ADV_EXCEPTIONS_OK",
    "GUEST_ADV_THREADS_OK count=25 distinct_tebs=25",
    "GUEST_ADV_IPC_OK",
    "GUEST_ADV_PASS",
]


class GuestScenarioContractTest(unittest.TestCase):
    def test_all_guest_scenarios_and_matrices_validate_and_require_active_guest_layout(self) -> None:
        guest_files = sorted(SCENARIOS_DIR.glob("guest*.json"))
        self.assertGreaterEqual(len(guest_files), 16)

        experimental_seen: set[str] = set()
        for path in guest_files:
            raw = json.loads(path.read_text(encoding="utf-8"))
            if "scenarios" in raw:
                mat = load_matrix(path)
                self.assertGreater(len(mat["scenarios"]), 0, path.name)
                continue

            sc = load_scenario(path)
            self.assertIn("diagnostics", sc.get("capabilities", []), path.name)
            env = sc.get("settings", {}).get("env_overrides", {})
            assert_steps = [s["assert_exit"] for s in sc["steps"] if "assert_exit" in s]
            self.assertEqual(len(assert_steps), 1, path.name)
            diag_exp = assert_steps[0]["diagnostics"]

            g32 = env.get("UMESHU_GUEST32_MODE")
            shared = env.get("UMESHU_SHARED_DATA_MODE")
            if g32 == "window" or shared == "relocated":
                experimental_seen.add(path.name)
                has_events = diag_exp.get("has_events", [])
                layout_matchers = [m for m in has_events if m.get("code") == "guest_layout"]
                self.assertEqual(len(layout_matchers), 1, f"{path.name} must verify active guest_layout")
                m = layout_matchers[0]
                self.assertEqual(m.get("source"), "wine.virtual")
                self.assertEqual(m.get("phase"), "guest_load")
                self.assertEqual(m.get("severity"), "info")
                self.assertEqual(m.get("evidence"), "producer")
                self.assertEqual(m.get("process_role"), "game")
                details = m["details"]
                self.assertEqual(details.get("state"), "active")
                self.assertEqual(details.get("host_page_size"), {"gt": 0})
                if g32 == "window":
                    self.assertEqual(details.get("guest_arch"), "x86")
                    self.assertEqual(details.get("guest32_mode"), "window")
                    self.assertEqual(details.get("shared_data_mode"), shared or "fixed")
                else:
                    self.assertEqual(details.get("guest_arch"), "x64")
                    self.assertEqual(details.get("shared_data_mode"), "relocated")
                    self.assertNotIn("guest32_mode", details)
                    self.assertIn("guest32_mode", m.get("absent_details", []))
            else:
                self.assertIn("guest_address_space_unavailable", diag_exp.get("forbid_codes", []), path.name)
                self.assertGreaterEqual(len(diag_exp.get("forbid_events", [])), 2, path.name)

        self.assertEqual(
            experimental_seen,
            {
                "guest_basic_x86_window.json",
                "guest_advanced_x86_window_relocated.json",
                "guest_basic_x64_relocated.json",
                "guest_advanced_x64_relocated.json",
            },
        )

    def test_schema_validates_all_existing_public_scenarios_and_rejects_malformed_diag_matchers(self) -> None:
        for path in sorted(SCENARIOS_DIR.glob("*.json")):
            raw = json.loads(path.read_text(encoding="utf-8"))
            if "scenarios" in raw:
                load_matrix(path)
            else:
                load_scenario(path)

        base = {
            "schema_version": 1,
            "id": "schema-check",
            "fixture": "mock_missing_dll",
            "steps": [{"assert_exit": {"code": 42, "diagnostics": {}}}],
        }
        bad_diags: list[Any] = [
            "not-a-dict",
            {"min_coverage": "bogus"},
            {"max_dropped_count": True},
            {"max_dropped_count": -1},
            {"has_events": {"code": "guest_layout"}},
            {"has_events": [{}]},
            {"has_events": [{"code": "guest_layout", "details": ["state"]}]},
            {"has_events": [{"code": "guest_layout", "details": {"host_page_size": {"gt": True}}}]},
            {"has_events": [{"code": "guest_layout", "details": {"guest_arch": {"in": "x86"}}}]},
            {"has_events": [{"code": "guest_layout", "absent_details": "guest32_mode"}]},
            {"forbid_events": [{"code": "guest_layout", "absent_details": [""]}]},
            {"forbid_codes": [123]},
            {"primary_absent_details": [None]},
        ]
        for bad in bad_diags:
            sc = copy.deepcopy(base)
            sc["steps"][0]["assert_exit"]["diagnostics"] = bad
            with self.subTest(bad=bad), self.assertRaises(ScenarioSchemaError):
                validate_scenario(sc)

    def test_window_and_relocated_scenarios_pass_with_matching_active_guest_layout(self) -> None:
        cases = [
            (
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [
                    _guest_layout_event(
                        event_id=1,
                        state="requested",
                        guest_arch="unknown",
                        guest32_mode="window",
                        shared_data_mode="fixed",
                        host_page_size=4096,
                    ),
                    _guest_layout_event(
                        event_id=2,
                        state="active",
                        guest_arch="x86",
                        guest32_mode="window",
                        shared_data_mode="fixed",
                        host_page_size=4096,
                    ),
                ],
                {"state": "active", "guest_arch": "x86", "guest32_mode": "window", "shared_data_mode": "fixed", "host_page_size": 4096},
            ),
            (
                "guest_advanced_x86_window_relocated.json",
                _ADV_X86_OUTPUT,
                [
                    _guest_layout_event(
                        event_id=1,
                        state="requested",
                        guest_arch="unknown",
                        guest32_mode="window",
                        shared_data_mode="relocated",
                        host_page_size=4096,
                    ),
                    _guest_layout_event(
                        event_id=2,
                        state="active",
                        guest_arch="x86",
                        guest32_mode="window",
                        shared_data_mode="relocated",
                        host_page_size=4096,
                    ),
                ],
                {"state": "active", "guest_arch": "x86", "guest32_mode": "window", "shared_data_mode": "relocated", "host_page_size": 4096},
            ),
            (
                "guest_basic_x64_relocated.json",
                _BASIC_X64_OUTPUT,
                [
                    _guest_layout_event(
                        event_id=1,
                        state="requested",
                        guest_arch="unknown",
                        guest32_mode="identity",
                        shared_data_mode="relocated",
                        host_page_size=16384,
                    ),
                    _guest_layout_event(
                        event_id=2,
                        state="active",
                        guest_arch="x64",
                        guest32_mode=None,
                        shared_data_mode="relocated",
                        host_page_size=16384,
                    ),
                ],
                {"state": "active", "guest_arch": "x64", "shared_data_mode": "relocated", "host_page_size": 16384},
            ),
            (
                "guest_advanced_x64_relocated.json",
                _ADV_X64_OUTPUT,
                [
                    _guest_layout_event(
                        event_id=1,
                        state="active",
                        guest_arch="x64",
                        guest32_mode=None,
                        shared_data_mode="relocated",
                        host_page_size=16384,
                    ),
                ],
                {"state": "active", "guest_arch": "x64", "shared_data_mode": "relocated", "host_page_size": 16384},
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")
            for filename, lines, events, expected_details in cases:
                with self.subTest(scenario=filename):
                    out = root / filename.replace(".json", "")
                    drv = _ScriptedDriver(stdout_lines=lines, terminal=_probe_result(exit_code=42, events=events))
                    res = ScenarioRunner(drv, manifest=manifest, output_dir=out).run(SCENARIOS_DIR / filename)
                    self.assertEqual(res["status"], VERDICT_PASSED, res.get("verdict"))
                    self.assertTrue(res["counted_as_passed"])
                    # Verify exported result.json retains guest_layout semantic details.
                    saved = json.loads((out / "result.json").read_text(encoding="utf-8"))
                    saved_layouts = [
                        e for e in saved["host_outcome"]["diagnostics"]["events"]
                        if e.get("code") == "guest_layout" and e.get("details", {}).get("state") == "active"
                    ]
                    self.assertEqual(len(saved_layouts), 1)
                    for k, v in expected_details.items():
                        self.assertEqual(saved_layouts[0]["details"].get(k), v)
                    if expected_details["guest_arch"] == "x64":
                        self.assertNotIn("guest32_mode", saved_layouts[0]["details"])

    def test_window_and_relocated_negative_cases_reject_old_runtime_and_mismatches(self) -> None:
        negatives: list[tuple[str, str, list[str], list[dict[str, Any]]]] = [
            # Old runtime ignores UMESHU_GUEST32_MODE=window and emits no guest_layout at all
            ("x86-window-old-runtime-no-guest-layout", "guest_basic_x86_window.json", _BASIC_X86_OUTPUT, []),
            # Only `requested` emitted, never `active`
            (
                "x86-window-requested-only",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="requested", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed")],
            ),
            # Wrong 32-bit mode: active identity instead of window
            (
                "x86-window-wrong-guest32-mode",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="identity", shared_data_mode="fixed")],
            ),
            # Wrong shared_data_mode: relocated when fixed was requested
            (
                "x86-window-wrong-shared-mode",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="relocated")],
            ),
            # Wrong guest_arch: unknown or x64 on x86 scenario
            (
                "x86-window-wrong-arch",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="unknown", guest32_mode="window", shared_data_mode="fixed")],
            ),
            # Background/non-game process emitted guest_layout, not game process
            (
                "x86-window-wrong-process-role",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed", process_role="unknown")],
            ),
            # Host-synthesized instead of producer evidence
            (
                "x86-window-wrong-evidence",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed", evidence="host")],
            ),
            # Missing / zero / bool host_page_size
            (
                "x86-window-zero-page-size",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed", host_page_size=0)],
            ),
            (
                "x86-window-bool-page-size",
                "guest_basic_x86_window.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed", host_page_size=True)],
            ),
            # x86 window + relocated: fixed instead of relocated
            (
                "x86-window-relocated-still-fixed",
                "guest_advanced_x86_window_relocated.json",
                _ADV_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed")],
            ),
            # x64 relocated: old runtime ignores UMESHU_SHARED_DATA_MODE=relocated
            ("x64-relocated-old-runtime-no-layout", "guest_basic_x64_relocated.json", _BASIC_X64_OUTPUT, []),
            # x64 relocated: only requested, not active
            (
                "x64-relocated-requested-only",
                "guest_basic_x64_relocated.json",
                _BASIC_X64_OUTPUT,
                [_guest_layout_event(state="requested", guest_arch="unknown", guest32_mode="identity", shared_data_mode="relocated", host_page_size=16384)],
            ),
            # x64 relocated: stray guest32_mode present on pure x64 event (violates diagnostic_wire.rs contract)
            (
                "x64-relocated-unexpected-guest32-mode",
                "guest_basic_x64_relocated.json",
                _BASIC_X64_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x64", guest32_mode="identity", shared_data_mode="relocated", host_page_size=16384)],
            ),
            # x64 relocated: wrong arch x86
            (
                "x64-relocated-wrong-arch",
                "guest_advanced_x64_relocated.json",
                _ADV_X64_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode=None, shared_data_mode="relocated", host_page_size=16384)],
            ),
            # x64 relocated: wineboot/system emitted relocated, game did not
            (
                "x64-relocated-system-process-only",
                "guest_basic_x64_relocated.json",
                _BASIC_X64_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x64", guest32_mode=None, shared_data_mode="relocated", host_page_size=16384, process_role="system", system_process=True)],
            ),
            # Baseline x86 identity scenario must fail if window mode unexpectedly activated
            (
                "baseline-x86-unexpected-window",
                "guest_basic_x86.json",
                _BASIC_X86_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed")],
            ),
            # Baseline x64 fixed scenario must fail if relocated mode unexpectedly activated
            (
                "baseline-x64-unexpected-relocated",
                "guest_basic_x64.json",
                _BASIC_X64_OUTPUT,
                [_guest_layout_event(state="active", guest_arch="x64", guest32_mode=None, shared_data_mode="relocated", host_page_size=16384)],
            ),
        ]

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")
            for name, filename, lines, events in negatives:
                with self.subTest(case=name):
                    drv = _ScriptedDriver(stdout_lines=lines, terminal=_probe_result(exit_code=42, events=events))
                    res = ScenarioRunner(drv, manifest=manifest, output_dir=root / name).run(SCENARIOS_DIR / filename)
                    self.assertEqual(res["status"], VERDICT_FAILED, f"{name}: {res.get('verdict')}")
                    self.assertFalse(res["counted_as_passed"])

    def test_runner_guard_rejects_ignored_window_or_relocated_even_without_explicit_has_events(self) -> None:
        """Even a scenario without explicit guest_layout has_events cannot false-pass when env requests window/relocated."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")
            minimal_window_sc = {
                "schema_version": 1,
                "id": "manifest-window-no-explicit-matcher",
                "game_key": "guest_probe_x86",
                "settings": {"env_overrides": {"UMESHU_GUEST32_MODE": "window"}},
                "steps": [
                    {"wait_output": "GUEST_BASIC_PASS"},
                    {"assert_exit": {"code": 42}},
                ],
            }
            # Negative: old runtime emits no guest_layout -> must FAIL
            drv_old = _ScriptedDriver(stdout_lines=_BASIC_X86_OUTPUT, terminal=_probe_result(exit_code=42, events=[]))
            res_old = ScenarioRunner(drv_old, manifest=manifest, output_dir=root / "old").run(minimal_window_sc)
            self.assertEqual(res_old["status"], VERDICT_FAILED, res_old["verdict"])

            # Positive: runtime emits active x86 window layout -> PASS
            ev_ok = [_guest_layout_event(state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed")]
            drv_new = _ScriptedDriver(stdout_lines=_BASIC_X86_OUTPUT, terminal=_probe_result(exit_code=42, events=ev_ok))
            res_new = ScenarioRunner(drv_new, manifest=manifest, output_dir=root / "new").run(minimal_window_sc)
            self.assertEqual(res_new["status"], VERDICT_PASSED, res_new["verdict"])

            # Negative: no assert_exit step at all with relocated env and missing guest_layout -> FAIL
            no_assert_sc = {
                "schema_version": 1,
                "id": "relocated-no-assert-exit",
                "game_key": "guest_probe_x64",
                "settings": {"env_overrides": {"UMESHU_SHARED_DATA_MODE": "relocated"}},
                "steps": [{"wait_output": "GUEST_BASIC_PASS"}],
            }
            drv_no_assert = _ScriptedDriver(
                stdout_lines=_BASIC_X64_OUTPUT,
                terminal=_probe_result(exit_code=0, abnormal=False, events=[]),
            )
            res_no_assert = ScenarioRunner(drv_no_assert, manifest=manifest, output_dir=root / "no-assert").run(no_assert_sc)
            self.assertEqual(res_no_assert["status"], VERDICT_FAILED, res_no_assert["verdict"])

            # Positive: mixed x64 launcher spawns x86 window child (child has process_role="unknown")
            mixed_events = [
                _guest_layout_event(event_id=1, state="active", guest_arch="x64", guest32_mode=None, shared_data_mode="fixed", process_role="game"),
                _guest_layout_event(event_id=2, state="active", guest_arch="x86", guest32_mode="window", shared_data_mode="fixed", process_role="unknown"),
            ]
            self.assertEqual(
                verify_requested_guest_modes(
                    {"UMESHU_GUEST32_MODE": "window"},
                    _probe_result(exit_code=42, events=mixed_events),
                ),
                [],
            )

    def test_guest_address_space_unavailable_distinguishes_blocked_vs_failed_stages(self) -> None:
        # Direct classifier coverage across every stage in crates/umeshu-host/src/diagnostic_wire.rs
        self.assertEqual(classify_guest_address_space_event(_guest_unavailable_event(stage=None)), "blocked")
        for stage in sorted(BLOCKED_GUEST_FAILURE_STAGES):
            self.assertEqual(classify_guest_address_space_event(_guest_unavailable_event(stage=stage)), "blocked", stage)
        self.assertEqual(
            classify_guest_address_space_event(_guest_unavailable_event(stage="guest_config", status_hex="0xC00000BB")),
            "blocked",
        )
        self.assertEqual(
            classify_guest_address_space_event(_guest_unavailable_event(stage="guest_config", status_hex="0xC000000D")),
            "failed",
        )
        for stage in sorted(FAILED_GUEST_FAILURE_STAGES):
            self.assertEqual(classify_guest_address_space_event(_guest_unavailable_event(stage=stage)), "failed", stage)
        self.assertEqual(classify_guest_address_space_event(_guest_unavailable_event(stage="unknown")), "failed")
        self.assertIsNone(classify_guest_address_space_event({"code": "dll_not_found"}))

        # End-to-end ScenarioRunner verification (both early exit in wait_output AND direct assert_exit)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")

            for stage, status_hex, expected_verdict in (
                (None, "0xC0000017", VERDICT_BLOCKED),
                ("shared_reserve", "0xC0000017", VERDICT_BLOCKED),
                ("shared_remap", "0xC0000017", VERDICT_BLOCKED),
                ("guest_window_reserve", "0xC0000017", VERDICT_BLOCKED),
                ("guest_window_unsupported", "0xC00000BB", VERDICT_BLOCKED),
                ("guest_page_protection", "0xC00000BB", VERDICT_BLOCKED),
                ("guest_thread_abi", "0xC00000BB", VERDICT_BLOCKED),
                ("guest_bridge_unsupported", "0xC00000BB", VERDICT_BLOCKED),
                ("guest_config", "0xC00000BB", VERDICT_BLOCKED),
                ("guest_config", "0xC000000D", VERDICT_FAILED),
                ("guest_abi", "0xC0000059", VERDICT_FAILED),
                ("guest_fex_abi", "0xC0000059", VERDICT_FAILED),
                ("guest_address_range", "0xC0000141", VERDICT_FAILED),
                ("guest_window_alias", "0xC0000017", VERDICT_FAILED),
                ("unknown", "0xC0000017", VERDICT_FAILED),
            ):
                ev = _guest_unavailable_event(event_id=2, stage=stage, status_hex=status_hex)
                term = _probe_result(
                    exit_code=1,
                    events=[
                        _guest_layout_event(event_id=1, state="requested", guest_arch="unknown", guest32_mode="window", shared_data_mode="fixed"),
                        ev,
                    ],
                    primary_id=2,
                    abnormal=True,
                    guest_failure=True,
                )
                label = f"early-{stage or 'legacy'}-{status_hex}"
                with self.subTest(case=label):
                    drv = _ScriptedDriver(stdout_lines=[], terminal=term)
                    res = ScenarioRunner(drv, manifest=manifest, output_dir=root / label).run(
                        SCENARIOS_DIR / "guest_basic_x86_window.json"
                    )
                    self.assertEqual(res["status"], expected_verdict, res.get("verdict"))
                    self.assertFalse(res["counted_as_passed"])
                    if stage is not None:
                        self.assertIn(stage, res["verdict"]["reason"])
                        self.assertEqual(res["host_outcome"]["primary_event"]["details"]["stage"], stage)

                # Direct assert_exit (without prior wait_output) must ALSO distinguish blocked vs failed
                direct_sc = {
                    "schema_version": 1,
                    "id": f"direct-{stage or 'legacy'}-{status_hex}",
                    "game_key": "guest_probe_x86",
                    "settings": {"env_overrides": {"UMESHU_GUEST32_MODE": "window"}},
                    "steps": [{"assert_exit": {"code": 42, "private_server_stopped": True}}],
                }
                with self.subTest(case=f"direct-{label}"):
                    drv2 = _ScriptedDriver(stdout_lines=[], terminal=term)
                    res2 = ScenarioRunner(drv2, manifest=manifest, output_dir=root / f"d-{label}").run(direct_sc)
                    self.assertEqual(res2["status"], expected_verdict, res2.get("verdict"))

            # Child process early guest_failure when primary_event is generic host.process.exit
            child_blocked = _probe_result(
                exit_code=1,
                events=[
                    _guest_unavailable_event(event_id=1, stage="guest_page_protection", status_hex="0xC00000BB", process_role="unknown"),
                ],
                abnormal=True,
                guest_failure=False,
            )
            self.assertEqual(classify_guest_address_space_outcome(child_blocked)[1], "blocked")
            drv_cb = _ScriptedDriver(stdout_lines=[], terminal=child_blocked)
            res_cb = ScenarioRunner(drv_cb, manifest=manifest, output_dir=root / "child-blocked").run(
                SCENARIOS_DIR / "guest_basic_x64_launches_x86.json"
            )
            self.assertEqual(res_cb["status"], VERDICT_BLOCKED, res_cb["verdict"])

            # Failed stage in child takes precedence over blocked stage
            child_mixed = _probe_result(
                exit_code=1,
                events=[
                    _guest_unavailable_event(event_id=1, stage="guest_page_protection", status_hex="0xC00000BB", process_role="unknown"),
                    _guest_unavailable_event(event_id=2, stage="guest_fex_abi", status_hex="0xC0000059", process_role="unknown"),
                ],
                abnormal=True,
                guest_failure=False,
            )
            self.assertEqual(classify_guest_address_space_outcome(child_mixed)[1], "failed")
            drv_cm = _ScriptedDriver(stdout_lines=[], terminal=child_mixed)
            res_cm = ScenarioRunner(drv_cm, manifest=manifest, output_dir=root / "child-failed").run(
                SCENARIOS_DIR / "guest_basic_x64_launches_x86.json"
            )
            self.assertEqual(res_cm["status"], VERDICT_FAILED, res_cm["verdict"])

            # Explicit negative rejection scenario expecting guest_address_space_unavailable MUST PASS
            reject_sc = {
                "schema_version": 1,
                "id": "expect-fex-abi-rejection",
                "game_key": "guest_probe_x86",
                "settings": {"env_overrides": {"UMESHU_GUEST32_MODE": "window"}},
                "steps": [
                    {
                        "assert_exit": {
                            "abnormal": True,
                            "diagnostics": {
                                "primary_code": "guest_address_space_unavailable",
                                "primary_details": {"stage": "guest_fex_abi"},
                                "primary_native_code": {"domain": "ntstatus", "value": "0xC0000059"},
                            },
                        }
                    }
                ],
            }
            fex_term = _probe_result(
                exit_code=1,
                events=[_guest_unavailable_event(event_id=1, stage="guest_fex_abi", status_hex="0xC0000059")],
                primary_id=1,
                abnormal=True,
                guest_failure=True,
            )
            res_rej = ScenarioRunner(
                _ScriptedDriver(stdout_lines=[], terminal=fex_term),
                manifest=manifest,
                output_dir=root / "reject-pass",
            ).run(reject_sc)
            self.assertEqual(res_rej["status"], VERDICT_PASSED, res_rej["verdict"])

            # Explicit rejection scenario with mismatched exit_code remains FAILED (not reclassified to blocked)
            expect_blocked_wrong_code = {
                "schema_version": 1,
                "id": "expect-shared-reserve-wrong-code",
                "game_key": "guest_probe_x86",
                "steps": [
                    {
                        "assert_exit": {
                            "code": 99,
                            "abnormal": True,
                            "diagnostics": {"primary_code": "guest_address_space_unavailable"},
                        }
                    }
                ],
            }
            sr_term = _probe_result(
                exit_code=1,
                events=[_guest_unavailable_event(event_id=1, stage="shared_reserve", status_hex="0xC0000017")],
                primary_id=1,
                abnormal=True,
                guest_failure=True,
            )
            res_wrong = ScenarioRunner(
                _ScriptedDriver(stdout_lines=[], terminal=sr_term),
                manifest=manifest,
                output_dir=root / "reject-wrong-code",
            ).run(expect_blocked_wrong_code)
            self.assertEqual(res_wrong["status"], VERDICT_FAILED, res_wrong["verdict"])

    def test_macos_driver_guest_paths_env_isolation_and_blocked_capabilities(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")
            rt_dir = root / "runtime"
            rt_dir.mkdir()

            # 1. Missing runtime_dir -> blocked
            drv_no_rt = MacOSDriver(player_cmd=sys.executable, runtime_dir=root / "missing-rt")
            res_no_rt = ScenarioRunner(drv_no_rt, manifest=manifest, output_dir=root / "mac-no-rt").run(
                SCENARIOS_DIR / "guest_basic_x64_relocated.json"
            )
            self.assertEqual(res_no_rt["status"], VERDICT_BLOCKED)

            # 2. Positive macOS run passes settings.json env_overrides AND strips leaked parent shell env
            active_term = _probe_result(
                exit_code=42,
                events=[
                    _guest_layout_event(
                        event_id=1,
                        state="active",
                        guest_arch="x64",
                        guest32_mode=None,
                        shared_data_mode="relocated",
                        host_page_size=16384,
                    )
                ],
            )
            player_bin, captured = _create_fake_macos_player(root / "mac-ok-bin", stdout_lines=_BASIC_X64_OUTPUT, terminal=active_term)
            with patch.dict(
                os.environ,
                {"UMESHU_GUEST32_MODE": "window", "UMESHU_SHARED_DATA_MODE": "fixed"},
            ):
                drv_mac = MacOSDriver(player_cmd=player_bin, runtime_dir=rt_dir)
                res_mac = ScenarioRunner(drv_mac, manifest=manifest, output_dir=root / "mac-ok").run(
                    SCENARIOS_DIR / "guest_basic_x64_relocated.json"
                )
            self.assertEqual(res_mac["status"], VERDICT_PASSED, res_mac.get("verdict"))
            cap = json.loads(captured.read_text(encoding="utf-8"))
            # Parent shell env was scrubbed so baseline/x64 scenarios are never polluted
            self.assertIsNone(cap["env_guest32"])
            self.assertIsNone(cap["env_shared"])
            # Scenario settings.json still forwards explicit env_overrides
            self.assertEqual(cap["settings"]["env_overrides"]["UMESHU_SHARED_DATA_MODE"], "relocated")

            # 3. macOS x18 thread ABI missing -> blocked
            x18_term = _probe_result(
                exit_code=1,
                events=[_guest_unavailable_event(event_id=1, stage="guest_thread_abi", status_hex="0xC00000BB")],
                primary_id=1,
                abnormal=True,
                guest_failure=True,
            )
            player_x18, _ = _create_fake_macos_player(root / "mac-x18-bin", stdout_lines=[], terminal=x18_term)
            res_x18 = ScenarioRunner(
                MacOSDriver(player_cmd=player_x18, runtime_dir=rt_dir),
                manifest=manifest,
                output_dir=root / "mac-x18",
            ).run(SCENARIOS_DIR / "guest_basic_x64_relocated.json")
            self.assertEqual(res_x18["status"], VERDICT_BLOCKED, res_x18.get("verdict"))

            # 4. macOS host diagnostic socket unavailable -> blocked (not misreported as failed)
            diag_unavail_term = _probe_result(
                exit_code=42,
                events=[
                    {
                        "id": 1,
                        "source": "host",
                        "phase": "prepare",
                        "severity": "error",
                        "code": "host.diagnostics.unavailable",
                        "evidence": "host",
                    }
                ],
                primary_id=1,
                producer_seen=False,
            )
            player_du, _ = _create_fake_macos_player(root / "mac-du-bin", stdout_lines=_BASIC_X64_OUTPUT, terminal=diag_unavail_term)
            res_du = ScenarioRunner(
                MacOSDriver(player_cmd=player_du, runtime_dir=rt_dir),
                manifest=manifest,
                output_dir=root / "mac-du",
            ).run(SCENARIOS_DIR / "guest_basic_x64_relocated.json")
            self.assertEqual(res_du["status"], VERDICT_BLOCKED, res_du.get("verdict"))
            self.assertIn("host.diagnostics.unavailable", res_du["verdict"]["reason"])

            # 5. macOS old runtime ignoring UMESHU_SHARED_DATA_MODE (with healthy diagnostics channel) -> failed
            old_term = _probe_result(exit_code=42, events=[], producer_seen=True)
            player_old, _ = _create_fake_macos_player(root / "mac-old-bin", stdout_lines=_BASIC_X64_OUTPUT, terminal=old_term)
            res_old = ScenarioRunner(
                MacOSDriver(player_cmd=player_old, runtime_dir=rt_dir),
                manifest=manifest,
                output_dir=root / "mac-old",
            ).run(SCENARIOS_DIR / "guest_basic_x64_relocated.json")
            self.assertEqual(res_old["status"], VERDICT_FAILED, res_old.get("verdict"))

    def test_android_driver_guest_paths_log_dir_fallback_and_blocked_vs_failed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = _make_manifest(root / "pe")

            # 1. Positive Android path: `preparing` omits `log_dir`, recovered safely from `exited`/`result.json`
            active_term = _probe_result(
                exit_code=42,
                events=[
                    _guest_layout_event(
                        event_id=1,
                        state="active",
                        guest_arch="x86",
                        guest32_mode="window",
                        shared_data_mode="fixed",
                        host_page_size=4096,
                    )
                ],
            )
            dev_ok = root / "dev-ok"
            dev_ok.mkdir()
            drv_ok = _LocalAndroidGuestDriver(
                dev_ok,
                "guest_win_ok",
                stdout_lines=_BASIC_X86_OUTPUT,
                terminal=active_term,
                omit_preparing_log_dir=True,
            )
            res_ok = ScenarioRunner(drv_ok, manifest=manifest, output_dir=root / "and-ok").run(
                SCENARIOS_DIR / "guest_basic_x86_window.json"
            )
            self.assertEqual(res_ok["status"], VERDICT_PASSED, res_ok.get("verdict"))
            assert drv_ok.seen_config_json is not None
            self.assertEqual(drv_ok.seen_config_json["settings"]["env_overrides"]["UMESHU_GUEST32_MODE"], "window")
            self.assertEqual(drv_ok.seen_config_json["settings"]["env_overrides"]["UMESHU_SHARED_DATA_MODE"], "fixed")

            # 2. Android traversal in exited/result.json log_dir MUST be rejected as error
            dev_bad = root / "dev-bad"
            dev_bad.mkdir()
            drv_bad = _LocalAndroidGuestDriver(
                dev_bad,
                "guest_bad_log",
                stdout_lines=_BASIC_X86_OUTPUT,
                terminal=active_term,
                omit_preparing_log_dir=True,
                bad_exited_log_dir="../escape",
            )
            res_bad = ScenarioRunner(drv_bad, manifest=manifest, output_dir=root / "and-bad").run(
                SCENARIOS_DIR / "guest_basic_x86_window.json"
            )
            self.assertEqual(res_bad["status"], VERDICT_ERROR, res_bad.get("verdict"))

            # 3. Android 16K device without subpage protection (`guest_page_protection`) -> blocked
            dev_16k = root / "dev-16k"
            dev_16k.mkdir()
            term_16k = _probe_result(
                exit_code=1,
                events=[_guest_unavailable_event(event_id=1, stage="guest_page_protection", status_hex="0xC00000BB")],
                primary_id=1,
                abnormal=True,
                guest_failure=True,
            )
            drv_16k = _LocalAndroidGuestDriver(dev_16k, "guest_16k", stdout_lines=[], terminal=term_16k)
            res_16k = ScenarioRunner(drv_16k, manifest=manifest, output_dir=root / "and-16k").run(
                SCENARIOS_DIR / "guest_basic_x86_window.json"
            )
            self.assertEqual(res_16k["status"], VERDICT_BLOCKED, res_16k.get("verdict"))

            # 4. Android FEX ABI mismatch (`guest_fex_abi`) -> failed (NOT blocked!)
            dev_fex = root / "dev-fex"
            dev_fex.mkdir()
            term_fex = _probe_result(
                exit_code=1,
                events=[_guest_unavailable_event(event_id=1, stage="guest_fex_abi", status_hex="0xC0000059")],
                primary_id=1,
                abnormal=True,
                guest_failure=True,
            )
            drv_fex = _LocalAndroidGuestDriver(dev_fex, "guest_fex", stdout_lines=[], terminal=term_fex)
            res_fex = ScenarioRunner(drv_fex, manifest=manifest, output_dir=root / "and-fex").run(
                SCENARIOS_DIR / "guest_basic_x86_window.json"
            )
            self.assertEqual(res_fex["status"], VERDICT_FAILED, res_fex.get("verdict"))

            # 5. Android old runtime ignoring UMESHU_GUEST32_MODE -> failed (NOT passed!)
            dev_old = root / "dev-old"
            dev_old.mkdir()
            drv_old = _LocalAndroidGuestDriver(
                dev_old,
                "guest_old",
                stdout_lines=_BASIC_X86_OUTPUT,
                terminal=_probe_result(exit_code=42, events=[]),
            )
            res_old = ScenarioRunner(drv_old, manifest=manifest, output_dir=root / "and-old").run(
                SCENARIOS_DIR / "guest_basic_x86_window.json"
            )
            self.assertEqual(res_old["status"], VERDICT_FAILED, res_old.get("verdict"))

            # 6. Android `am start` Permission Denial (even with rc=0) -> blocked
            perm_adb = root / "perm_adb.sh"
            perm_adb.write_text(
                "#!/bin/sh\n"
                "if [ \"$1\" = get-state ]; then echo device; exit 0; fi\n"
                "if [ \"$1\" = shell ] && [ \"$2\" = am ]; then echo 'java.lang.SecurityException: Permission Denial'; exit 0; fi\n"
                "exit 0\n",
                encoding="utf-8",
            )
            perm_adb.chmod(perm_adb.stat().st_mode | stat.S_IXUSR)
            res_perm = ScenarioRunner(
                AndroidDriver(adb_bin=perm_adb, run_id="perm_test"),
                manifest=manifest,
                output_dir=root / "and-perm",
            ).run(SCENARIOS_DIR / "guest_basic_x86_window.json")
            self.assertEqual(res_perm["status"], VERDICT_BLOCKED, res_perm.get("verdict"))

            # 7. Missing driver capability or missing manifest -> blocked
            res_nocap = ScenarioRunner(
                _ScriptedDriver(stdout_lines=[], terminal=active_term, capabilities=set()),
                manifest=manifest,
                output_dir=root / "no-cap",
            ).run(SCENARIOS_DIR / "guest_basic_x86_window.json")
            self.assertEqual(res_nocap["status"], VERDICT_BLOCKED, res_nocap.get("verdict"))

            res_nomanifest = ScenarioRunner(
                _ScriptedDriver(stdout_lines=[], terminal=active_term),
                manifest=None,
                output_dir=root / "no-manifest",
            ).run(SCENARIOS_DIR / "guest_basic_x86_window.json")
            self.assertEqual(res_nomanifest["status"], VERDICT_BLOCKED, res_nomanifest.get("verdict"))

    def test_report_export_preserves_guest_fields_and_redacts_host_bases(self) -> None:
        ev_layout = _guest_layout_event(
            state="active",
            guest_arch="x86",
            guest32_mode="window",
            shared_data_mode="relocated",
            host_page_size=4096,
            extra_details={"address_redacted": True, "secret_note": "DO_NOT_EXPORT"},
        )
        exported = export_event(ev_layout)
        self.assertEqual(
            exported["details"],
            {
                "state": "active",
                "guest_arch": "x86",
                "guest32_mode": "window",
                "shared_data_mode": "relocated",
                "host_page_size": 4096,
                "address_redacted": True,
                "module": "ntdll",
            },
        )
        self.assertNotIn("secret_note", exported["details"])

        # Safe low guest address is preserved
        ev_low = _guest_unavailable_event(
            stage="shared_reserve",
            guest_address="0x000000007FFE0000",
        )
        self.assertEqual(export_event(ev_low)["details"]["stage"], "shared_reserve")
        self.assertEqual(export_event(ev_low)["details"]["guest_address"], "0x000000007FFE0000")

        # Real 4 GiB-aligned host base / aliased B+K / x86 >=4GiB / untrusted stage must be stripped!
        for bad_ev in (
            _guest_unavailable_event(stage="guest_window_reserve", guest_address="0x0000001000000000"),
            _guest_unavailable_event(stage="guest_window_alias", guest_address="0x000000107FFE0000"),
            _guest_unavailable_event(
                stage="guest_page_protection",
                guest_arch="x86",
                guest32_mode="window",
                guest_address="0x0000001000401000",
            ),
            _guest_unavailable_event(stage="guest_address_range", guest_address="0x0000000000401000"),
        ):
            out_ev = export_event(bad_ev)
            self.assertNotIn("guest_address", out_ev.get("details", {}))
            self.assertNotIn("address", out_ev)

        # High x64 guest address on guest_page_protection is allowed
        ev_x64_prot = _guest_unavailable_event(
            stage="guest_page_protection",
            guest_arch="x64",
            shared_data_mode="relocated",
            guest_address="0x0000000140001000",
        )
        self.assertEqual(export_event(ev_x64_prot)["details"]["guest_address"], "0x0000000140001000")

        # Untrusted stage containing hex or path is dropped
        ev_bad_stage = _guest_unavailable_event(stage="guest_window_reserve 0x1000000000")
        self.assertNotIn("stage", export_event(ev_bad_stage).get("details", {}))

        # Session plan env export preserves validated guest mode enums while stripping secrets
        session = export_session(
            {
                "event": "exited",
                "plan": {
                    "schema_version": 1,
                    "arch": "x86",
                    "env": {
                        "WINEDEBUG": "-all",
                        "UMESHU_GUEST32_MODE": "window",
                        "UMESHU_SHARED_DATA_MODE": "relocated",
                        "SECRET_TOKEN": "should-not-leak",
                    },
                },
            }
        )
        self.assertEqual(
            session["plan"]["env"],
            {
                "WINEDEBUG": "-all",
                "UMESHU_GUEST32_MODE": "window",
                "UMESHU_SHARED_DATA_MODE": "relocated",
            },
        )

    def test_backward_compatibility_and_public_probe_detection(self) -> None:
        # Legacy assert_exit_and_diagnostics behavior remains unchanged
        legacy_res = {
            "exit_code": 0,
            "abnormal": False,
            "private_server_stopped": True,
            "diagnostics": {
                "schema_version": 1,
                "coverage": "partial",
                "primary_id": None,
                "dropped_count": 0,
                "events": [],
            },
        }
        check = assert_exit_and_diagnostics(
            legacy_res,
            [],
            None,
            {"code": [0, 42], "private_server_stopped": True, "diagnostics": {"forbid_codes": ["dll_not_found"]}},
        )
        self.assertTrue(check["passed"], check)

        # Repository-built guest-pe probe under target/harness/guest-pe is recognized as public_probe
        with tempfile.TemporaryDirectory() as td:
            fake_repo = Path(td)
            pe_dir = fake_repo / "target" / "harness" / "guest-pe" / "x86"
            pe_dir.mkdir(parents=True)
            (pe_dir / "guest_probe_x86.exe").write_bytes(b"MZ")
            manifest = {"games": {"guest_probe_x86": {"game_dir": str(pe_dir), "exe": "guest_probe_x86.exe"}}}
            drv = _ScriptedDriver(
                stdout_lines=_BASIC_X86_OUTPUT,
                terminal=_probe_result(
                    exit_code=42,
                    events=[
                        _guest_layout_event(
                            state="active",
                            guest_arch="x86",
                            guest32_mode="window",
                            shared_data_mode="fixed",
                        )
                    ],
                ),
            )
            runner = ScenarioRunner(drv, manifest=manifest, output_dir=fake_repo / "out", repo_root=fake_repo)
            res = runner.run(SCENARIOS_DIR / "guest_basic_x86_window.json")
            self.assertEqual(res["status"], VERDICT_PASSED, res.get("verdict"))
            self.assertTrue(runner.public_probe)


if __name__ == "__main__":
    unittest.main()
