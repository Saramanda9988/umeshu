"""Scenario execution engine: barriers, condition waits, visual/dynamic matching, relaunch, isolation, diagnostics."""

from __future__ import annotations

import json
import re
import tempfile
import time
import uuid
from pathlib import Path
from typing import Any, Callable

from . import (
    SCHEMA_VERSION,
    VERDICT_BLOCKED,
    VERDICT_ERROR,
    VERDICT_FAILED,
    VERDICT_PASSED,
    DriverProtocolError,
    ScenarioBlockedError,
    ScenarioSchemaError,
)
from .diagnostics import (
    assert_exit_and_diagnostics,
    classify_guest_address_space_outcome,
    has_unavailable_diagnostics,
    requests_experimental_guest_mode,
    summarize_host_outcome,
    verify_requested_guest_modes,
)
from .drivers import AutomationDriver, DriverLaunchConfig, FrameRecord
from .isolation import IsolatedWorkspace
from .report import build_environment_fingerprint, export_scenario, write_scenario_report
from .schema import REPO_ROOT, extract_step_kind, load_scenario, resolve_target, validate_scenario
from .vision import (
    ImageRGB,
    MotionTracker,
    StabilityTracker,
    compare_images,
    match_pixel,
    match_pixels,
    match_region_color,
)
from .vk import parse_vk

HARNESS_DIR = REPO_ROOT / "target" / "harness"


class StepFailed(Exception):
    """Raised when an observable assertion or wait condition fails."""

    def __init__(self, reason: str, *, expected: Any = None, actual: Any = None) -> None:
        super().__init__(reason)
        self.reason = reason
        self.expected = expected
        self.actual = actual


class UnexpectedExit(StepFailed):
    """A terminal result arrived before a required observation."""

    def __init__(self, terminal: dict[str, Any], expected: Any) -> None:
        outcome = summarize_host_outcome(terminal)
        primary = outcome.get("primary_event") or {}
        guest_ev, guest_verdict = classify_guest_address_space_outcome(terminal)
        self.blocked = guest_verdict == "blocked"
        cause = guest_ev or primary
        code = cause.get("code")
        parts = [str(outcome.get("summary") or outcome.get("error") or "Session ended")]
        if code:
            parts.append(str(code))
        details = cause.get("details")
        if isinstance(details, dict) and details.get("stage"):
            parts.append(f"stage={details['stage']}")
        native = cause.get("native_code")
        if isinstance(native, dict):
            parts.append(f"{native.get('domain')}={native.get('value')}")
        if cause.get("evidence"):
            parts.append(f"evidence={cause['evidence']}")
        super().__init__(
            f"Session ended before {expected!r}: " + ", ".join(parts),
            expected=expected,
            actual=outcome,
        )


def _expectation_targets_code(exp: dict[str, Any], code: str) -> bool:
    diag = exp.get("diagnostics")
    if not isinstance(diag, dict):
        return False
    if diag.get("primary_code") == code:
        return True
    return any(
        isinstance(ev, dict) and ev.get("code") == code
        for ev in diag.get("has_events", [])
    )


def _expectation_expects_failure(exp: dict[str, Any]) -> bool:
    if exp.get("abnormal") is True:
        return True
    diag = exp.get("diagnostics")
    if not isinstance(diag, dict):
        return False
    if diag.get("primary_code") is not None:
        return True
    if diag.get("primary_severity") in ("error", "fatal"):
        return True
    return any(
        isinstance(ev, dict)
        and (ev.get("code") == "guest_address_space_unavailable" or ev.get("severity") in ("error", "fatal"))
        for ev in diag.get("has_events", [])
    )


def _extract_xy(val: Any) -> tuple[int, int]:
    if isinstance(val, list):
        return (int(val[0]), int(val[1]))
    if "xy" in val:
        return (int(val["xy"][0]), int(val["xy"][1]))
    return (int(val["x"]), int(val["y"]))


def _default_exclude_rects(scenario: dict[str, Any], step_val: dict[str, Any] | None = None) -> list[tuple[int, int, int, int]]:
    raw = step_val.get("exclude_rects") if isinstance(step_val, dict) and "exclude_rects" in step_val else scenario.get("exclude_rects")
    if not raw:
        return []
    return [(int(r[0]), int(r[1]), int(r[2]), int(r[3])) for r in raw]


def _resolve_reference_path(ref: str, scenario: dict[str, Any]) -> Path:
    p = Path(ref)
    if p.is_absolute():
        return p
    if "_scenario_path" in scenario:
        cand = (Path(scenario["_scenario_path"]).parent / p).resolve()
        if cand.is_file():
            return cand
    return (REPO_ROOT / p).resolve()


class ScenarioRunner:
    """Executes a single validated scenario against an AutomationDriver in an isolated workspace."""

    def __init__(
        self,
        driver: AutomationDriver,
        *,
        manifest: dict[str, Any] | None = None,
        output_dir: Path | None = None,
        runtime_dir: Path | None = None,
        seed_dir: Path | None = None,
        record_inputs: bool = False,
        perf_mode: bool = False,
        allow_virtual: bool | None = None,
        keep_workspace: bool = False,
        repo_root: Path = REPO_ROOT,
        on_original_tamper_hook: Callable[[Path], None] | None = None,
    ) -> None:
        self.driver = driver
        self.manifest = manifest
        self.output_dir = output_dir
        self.runtime_dir = runtime_dir
        self.seed_dir = seed_dir
        self.record_inputs = record_inputs
        self.perf_mode = perf_mode
        self.allow_virtual = allow_virtual if allow_virtual is not None else (driver.platform_name == "mock")
        self.keep_workspace = keep_workspace
        self.repo_root = repo_root
        self._on_original_tamper_hook = on_original_tamper_hook
        self.retained_workspace: Path | None = None
        self.public_probe = False

    def _make_run_dir(self, scenario_id: str) -> Path:
        if self.output_dir is not None:
            self.output_dir.mkdir(parents=True, exist_ok=True)
            return self.output_dir.resolve()
        HARNESS_DIR.mkdir(parents=True, exist_ok=True)
        safe = re.sub(r"[^A-Za-z0-9._-]+", "_", scenario_id).strip("_") or "scenario"
        return Path(tempfile.mkdtemp(prefix=f"scenario-{safe}-", dir=HARNESS_DIR))

    def run(self, scenario_or_path: dict[str, Any] | Path) -> dict[str, Any]:
        self.public_probe = False
        started_mono = time.monotonic()
        sampling_mode = "perf_no_frame_capture" if self.perf_mode else "standard"

        # 1. Load & validate scenario
        try:
            if isinstance(scenario_or_path, Path):
                scenario = load_scenario(scenario_or_path)
            else:
                scenario = validate_scenario(dict(scenario_or_path))
        except ScenarioSchemaError as exc:
            sid = "invalid-scenario"
            if isinstance(scenario_or_path, dict) and isinstance(scenario_or_path.get("id"), str):
                sid = scenario_or_path["id"]
            elif isinstance(scenario_or_path, Path):
                sid = scenario_or_path.stem
            run_dir = self._make_run_dir(sid)
            report = self._finalize_report(
                run_dir=run_dir,
                scenario_id=sid,
                status=VERDICT_ERROR,
                reason=str(exc),
                sampling_mode=sampling_mode,
                duration_ms=(time.monotonic() - started_mono) * 1000.0,
            )
            return report

        scenario_id = scenario["id"]
        # Resolve sources before creating any output under a user-selected directory.
        run_dir = None
        try:
            target = resolve_target(
                scenario,
                self.manifest,
                repo_root=self.repo_root,
                allow_virtual=self.allow_virtual,
            )
            # Only repository-built probes and built-in simulators have public console output.
            self.public_probe = (
                scenario.get("fixture") is not None and target.fixture_or_key not in (self.manifest or {}).get("games", {})
            ) or any(
                target.game_dir.resolve().is_relative_to((self.repo_root / "target" / folder).resolve())
                for folder in (
                    "diagnostic-probe",
                    "dxvk-probe",
                    "story-probe",
                    "gdi-probe",
                    "wgl-probe",
                    "guest-probe",
                    Path("harness") / "guest-pe",
                )
            )
            output = (self.output_dir or HARNESS_DIR).resolve()
            for source in (target.game_dir, self.seed_dir or target.seed_dir):
                if source and output.is_relative_to(source.resolve()):
                    run_dir = Path(tempfile.mkdtemp(prefix="umeshu-invalid-output-"))
                    raise ScenarioSchemaError("Scenario output must be outside game and seed directories")
            run_dir = self._make_run_dir(scenario_id)
            self.driver.check_capabilities(list(scenario.get("capabilities", [])))
        except ScenarioBlockedError as exc:
            return self._finalize_report(
                run_dir=run_dir or self._make_run_dir(scenario_id),
                scenario_id=scenario_id,
                status=VERDICT_BLOCKED,
                reason=str(exc),
                sampling_mode=sampling_mode,
                duration_ms=(time.monotonic() - started_mono) * 1000.0,
            )
        except ScenarioSchemaError as exc:
            return self._finalize_report(
                run_dir=run_dir or self._make_run_dir(scenario_id),
                scenario_id=scenario_id,
                status=VERDICT_ERROR,
                reason=str(exc),
                sampling_mode=sampling_mode,
                duration_ms=(time.monotonic() - started_mono) * 1000.0,
            )

        # 3. Prepare isolated writable workspace
        effective_seed = self.seed_dir or target.seed_dir
        self.retained_workspace = None
        work_root = HARNESS_DIR / f"private-{uuid.uuid4().hex}"
        try:
            workspace = IsolatedWorkspace.create(
                target.game_dir,
                work_root,
                seed_dir=effective_seed,
                virtual=target.virtual,
                virtual_exe=target.exe,
            )
        except Exception as exc:  # noqa: BLE001
            return self._finalize_report(
                run_dir=run_dir,
                scenario_id=scenario_id,
                status=VERDICT_ERROR,
                reason=f"Failed to prepare isolated workspace: {exc}",
                sampling_mode=sampling_mode,
                duration_ms=(time.monotonic() - started_mono) * 1000.0,
            )

        frames_dir = run_dir / "frames"
        frames_dir.mkdir(parents=True, exist_ok=True)
        overall_timeout_s = float(scenario.get("timeout_ms", 30000)) / 1000.0
        overall_deadline = time.monotonic() + overall_timeout_s
        client_size = tuple(scenario["client_size"]) if scenario.get("client_size") else None
        barriers: dict[str, dict[str, int]] = {}
        steps_report: list[dict[str, Any]] = []
        checkpoints: list[dict[str, Any]] = []
        evidence_images: list[dict[str, Any]] = []
        last_passed_checkpoint: str | None = None
        failed_step: dict[str, Any] | None = None
        status = VERDICT_PASSED
        reason: str | None = None
        phase_idx = 0
        capture_counter = 0
        measure_audio = self.perf_mode or "audio" in scenario.get("capabilities", []) or any(
            "assert_audio" in step or any(k.startswith("audio_") for k in step.get("wait_stats", {}))
            for step in scenario["steps"]
        )

        # Perf telemetry collected in perf_mode (and lightweight counters in normal mode)
        perf_telemetry: dict[str, Any] = {
            "perf_mode": self.perf_mode,
            "first_frame_ms": None,
            "title_ready_ms": None,
            "input_latencies_ms": [],
            "fast_forward_actions": 0,
            "fast_forward_elapsed_ms": 0.0,
            "audio_underruns_start": None,
            "audio_underruns_end": None,
            "stats_samples": [],
        }
        perf_cfg = scenario.get("perf") if isinstance(scenario.get("perf"), dict) else {}
        title_checkpoint_key = perf_cfg.get("title_checkpoint")

        def next_frame_path(tag: str) -> Path:
            nonlocal capture_counter
            capture_counter += 1
            safe_tag = re.sub(r"[^A-Za-z0-9._-]+", "_", tag).strip("_") or "frame"
            return frames_dir / f"{capture_counter:03d}-{safe_tag}.png"

        active_env_overrides: dict[str, str] = {}

        def launch_phase(extra_args: list[str] | None = None, extra_settings: dict[str, Any] | None = None) -> None:
            nonlocal phase_idx, active_env_overrides
            phase_idx += 1
            control_dir = workspace.control_dir if phase_idx == 1 else workspace.new_control_dir(phase_idx)
            merged_settings = dict(target.settings)
            if extra_settings:
                merged_settings.update(extra_settings)
            if measure_audio:
                env = dict(merged_settings.get("env_overrides", {}))
                env["UMESHU_AUDIO_METRICS"] = "1"
                merged_settings["env_overrides"] = env
            raw_env = merged_settings.get("env_overrides")
            active_env_overrides = (
                {str(k): str(v) for k, v in raw_env.items()}
                if isinstance(raw_env, dict)
                else {}
            )
            launch_cfg = DriverLaunchConfig(
                game_dir=workspace.game_dir,
                exe=target.exe,
                args=list(extra_args if extra_args is not None else target.args),
                settings=merged_settings,
                client_size=client_size,  # type: ignore[arg-type]
                runtime_dir=self.runtime_dir,
                prefix_root=workspace.prefix_root,
                control_dir=control_dir,
                session_id=f"{scenario_id}-{phase_idx}-{uuid.uuid4().hex[:6]}",
                mock_mode=target.mock_mode,
                public_probe=self.public_probe,
                record_inputs=self.record_inputs,
                perf_mode=self.perf_mode,
            )
            barriers["phase_start"] = self.driver.latest_seqs()
            self.driver.start(launch_cfg)
            if self.perf_mode:
                # Sample initial stats once session comes up (for first frame & initial audio underruns)
                t_poll_end = min(overall_deadline, time.monotonic() + 5.0)
                while time.monotonic() < t_poll_end:
                    self.driver.poll_observations()
                    try:
                        st = self.driver.stats(timeout_s=1.0)
                        perf_telemetry["stats_samples"].append({"at_ms": self.driver.elapsed_ms(), "stats": st})
                        if st.get("frame", 0) >= 1 and perf_telemetry["first_frame_ms"] is None:
                            perf_telemetry["first_frame_ms"] = self.driver.elapsed_ms()
                        if perf_telemetry["audio_underruns_start"] is None and isinstance(st.get("audio_underruns"), int):
                            perf_telemetry["audio_underruns_start"] = st["audio_underruns"]
                        break
                    except DriverProtocolError:
                        if not self.driver.is_running():
                            break
                        time.sleep(0.02)

        def save_barrier(kind: str, label: str | None) -> None:
            self.driver.poll_observations()
            snap = self.driver.latest_seqs()
            barriers[kind] = snap
            barriers["last_action"] = snap
            if label:
                barriers[label] = snap

        def get_barrier(after: str | None) -> dict[str, int] | None:
            if not after:
                return None
            if after not in barriers:
                raise StepFailed(
                    f"Unknown 'after' barrier reference {after!r}",
                    expected=f"prior action matching {after!r}",
                    actual=sorted(barriers.keys()),
                )
            return barriers[after]

        def step_deadline(step: dict[str, Any], default_s: float = 10.0) -> float:
            step_t = float(step["timeout_ms"]) / 1000.0 if "timeout_ms" in step else default_s
            return min(overall_deadline, time.monotonic() + step_t)

        def poll_until_terminal() -> dict[str, Any] | None:
            self.driver.poll_observations()
            if self.driver.terminal_result is None and self.driver.is_running():
                return None
            # Final output can arrive between the last stream read and result.json.
            # Drain once more, then let the caller check the requested condition.
            self.driver.poll_observations()
            if self.driver.terminal_result is None:
                self.driver.wait_for_exit(timeout_s=0.2)
            if self.driver.terminal_result is None:
                raise DriverProtocolError("Player exited without a terminal result")
            return self.driver.terminal_result

        def capture_fresh(tag: str, barrier: dict[str, int] | None, require_new: bool, deadline: float) -> FrameRecord:
            last_stale_info: dict[str, Any] | None = None
            while True:
                rec = self.driver.capture(next_frame_path(tag), timeout_s=max(0.5, min(7.0, deadline - time.monotonic())))
                if perf_telemetry["first_frame_ms"] is None and rec.frame >= 1:
                    perf_telemetry["first_frame_ms"] = rec.captured_ms
                if barrier is not None and require_new:
                    is_newer = (
                        rec.frame > barrier["last_frame_number"]
                        or rec.generation > barrier["last_generation"]
                    )
                    if not is_newer:
                        last_stale_info = {
                            "frame": rec.frame,
                            "generation": rec.generation,
                            "barrier_frame": barrier["last_frame_number"],
                            "barrier_generation": barrier["last_generation"],
                        }
                        if time.monotonic() >= deadline:
                            raise StepFailed(
                                "Stale frame returned after action barrier (frame/generation did not advance)",
                                expected={
                                    "frame_gt": barrier["last_frame_number"],
                                    "or_generation_gt": barrier["last_generation"],
                                },
                                actual=last_stale_info,
                            )
                        time.sleep(0.025)
                        continue
                return rec

        def record_evidence(label: str, rec: FrameRecord, extra: dict[str, Any] | None = None) -> None:
            entry = dict(rec.metadata)
            entry["label"] = label
            entry["path"] = str(rec.png_path)
            if extra:
                entry.update(extra)
            evidence_images.append(entry)

        saw_assert_exit = False
        held_release_log: list[dict[str, Any]] = []

        try:
            launch_phase()

            for idx, step in enumerate(scenario["steps"]):
                kind, val = extract_step_kind(step, idx)
                label = step.get("label") or step.get("name") or step.get("checkpoint") or f"step-{idx}-{kind}"
                st_t0 = time.monotonic()
                st_entry: dict[str, Any] = {
                    "index": idx,
                    "label": label,
                    "kind": kind,
                    "status": "running",
                }
                steps_report.append(st_entry)

                if time.monotonic() > overall_deadline:
                    raise StepFailed(f"Scenario overall timeout ({scenario.get('timeout_ms')} ms) exceeded before {label}")

                # --- INPUT STEPS ---
                if kind in ("click", "move", "mouse_down", "mouse_up"):
                    save_barrier(kind, step.get("label") or step.get("name"))
                    x, y = _extract_xy(val)
                    params: dict[str, Any] = {"x": x, "y": y}
                    if isinstance(val, dict) and "button" in val:
                        params["button"] = val["button"]
                    t_in0 = time.monotonic()
                    resp = self.driver.send_command(kind, params, timeout_s=max(1.0, step_deadline(step, 5.0) - time.monotonic()))
                    in_ms = round((time.monotonic() - t_in0) * 1000.0, 2)
                    perf_telemetry["input_latencies_ms"].append(in_ms)
                    if not resp.get("ok"):
                        raise StepFailed(f"{kind} command failed: {resp.get('error')}", expected={"ok": True}, actual=resp)
                    st_entry["result"] = {"target": params, "response": resp, "latency_ms": in_ms}

                elif kind in ("key", "key_down", "key_up"):
                    save_barrier(kind, step.get("label") or step.get("name"))
                    code = parse_vk(val["code"] if isinstance(val, dict) and "code" in val else (val["key"] if isinstance(val, dict) else val))
                    params = {"code": code}
                    if isinstance(val, dict) and "hold_ms" in val:
                        params["hold_ms"] = val["hold_ms"]
                    t_in0 = time.monotonic()
                    resp = self.driver.send_command(kind, params, timeout_s=max(1.0, step_deadline(step, 5.0) - time.monotonic()))
                    in_ms = round((time.monotonic() - t_in0) * 1000.0, 2)
                    perf_telemetry["input_latencies_ms"].append(in_ms)
                    if perf_cfg.get("fast_forward_label") and label == perf_cfg.get("fast_forward_label"):
                        perf_telemetry["fast_forward_actions"] += 1
                        perf_telemetry["fast_forward_elapsed_ms"] += in_ms
                    if not resp.get("ok"):
                        raise StepFailed(f"{kind} command failed: {resp.get('error')}", expected={"ok": True}, actual=resp)
                    st_entry["result"] = {"target": params, "response": resp, "latency_ms": in_ms}

                elif kind == "text":
                    save_barrier(kind, step.get("label") or step.get("name"))
                    txt = val["text"] if isinstance(val, dict) else val
                    t_in0 = time.monotonic()
                    resp = self.driver.send_command("text", {"text": txt}, timeout_s=max(1.0, step_deadline(step, 5.0) - time.monotonic()))
                    in_ms = round((time.monotonic() - t_in0) * 1000.0, 2)
                    perf_telemetry["input_latencies_ms"].append(in_ms)
                    if not resp.get("ok"):
                        raise StepFailed(f"text command failed: {resp.get('error')}", expected={"ok": True}, actual=resp)
                    st_entry["result"] = {"target": {"text_length": len(txt)}, "response": resp, "latency_ms": in_ms}

                # --- WAIT OUTPUT / EVENT / STATS / SLEEP ---
                elif kind == "wait_output":
                    if isinstance(val, str):
                        pattern, is_regex, stream, after = val, False, "any", None
                    else:
                        pattern = val.get("pattern", val.get("contains", ""))
                        is_regex = bool(val.get("regex", False))
                        stream = str(val.get("stream", "any"))
                        after = val.get("after")
                    barrier = get_barrier(after)
                    min_seq = (barrier or barriers["phase_start"])["output_seq"]
                    compiled = re.compile(pattern) if is_regex else None
                    dl = step_deadline(step, 10.0)
                    matched_rec = None
                    while True:
                        terminal = poll_until_terminal()
                        for rec in self.driver.outputs:
                            if rec.seq <= min_seq:
                                continue
                            if stream != "any" and rec.stream != stream:
                                continue
                            ok = bool(compiled.search(rec.text)) if compiled else (pattern in rec.text)
                            if ok:
                                matched_rec = rec
                                break
                        if matched_rec is not None:
                            break
                        if terminal is not None:
                            raise UnexpectedExit(terminal, pattern)
                        if time.monotonic() >= dl:
                            recent = [r.text for r in self.driver.outputs if r.seq > min_seq][-10:]
                            raise StepFailed(
                                f"Timed out waiting for output matching {pattern!r}",
                                expected={"pattern": pattern, "regex": is_regex, "stream": stream, "after": after},
                                actual={"recent_output": recent},
                            )
                        time.sleep(0.015)
                    st_entry["actual"] = {"seq": matched_rec.seq, "stream": matched_rec.stream, "text": matched_rec.text}
                    if title_checkpoint_key and (label == title_checkpoint_key or pattern == title_checkpoint_key):
                        perf_telemetry["title_ready_ms"] = matched_rec.observed_ms
                    elif perf_telemetry["title_ready_ms"] is None and ("READY" in pattern or "TITLE" in pattern):
                        perf_telemetry["title_ready_ms"] = matched_rec.observed_ms

                elif kind == "wait_event":
                    ev_name = val if isinstance(val, str) else val["event"]
                    after = val.get("after") if isinstance(val, dict) else None
                    barrier = get_barrier(after)
                    min_seq = (barrier or barriers["phase_start"])["event_seq"]
                    dl = step_deadline(step, 10.0)
                    matched_ev = None
                    while True:
                        terminal = poll_until_terminal()
                        for ev in self.driver.events:
                            if ev.seq <= min_seq:
                                continue
                            if ev.event == ev_name:
                                matched_ev = ev
                                break
                        if matched_ev is not None:
                            break
                        if terminal is not None:
                            raise UnexpectedExit(terminal, ev_name)
                        if time.monotonic() >= dl:
                            seen = [e.event for e in self.driver.events if e.seq > min_seq]
                            raise StepFailed(
                                f"Timed out waiting for event {ev_name!r}",
                                expected={"event": ev_name},
                                actual={"seen_events": seen},
                            )
                        time.sleep(0.015)
                    st_entry["actual"] = {"seq": matched_ev.seq, "event": matched_ev.event, "data": matched_ev.data}

                elif kind == "wait_stats":
                    dl = step_deadline(step, 10.0)
                    last_stats: dict[str, Any] = {}
                    while True:
                        last_stats = self.driver.stats(timeout_s=max(0.5, min(3.0, dl - time.monotonic())))
                        ok = True
                        for k, cond in val.items():
                            actual_v = last_stats.get(k)
                            if isinstance(cond, dict):
                                if "gte" in cond and (actual_v is None or actual_v < cond["gte"]):
                                    ok = False
                                if "gt" in cond and (actual_v is None or actual_v <= cond["gt"]):
                                    ok = False
                                if "lte" in cond and (actual_v is None or actual_v > cond["lte"]):
                                    ok = False
                                if "eq" in cond and actual_v != cond["eq"]:
                                    ok = False
                            elif actual_v != cond:
                                ok = False
                        if ok:
                            break
                        if time.monotonic() >= dl:
                            if any(k.startswith("audio_") and last_stats.get(k) is None for k in val):
                                raise ScenarioBlockedError("Audio measurement unavailable for the requested stats")
                            raise StepFailed(
                                "Timed out waiting for stats condition",
                                expected=val,
                                actual=last_stats,
                            )
                        time.sleep(0.025)
                    perf_telemetry["stats_samples"].append({"at_ms": self.driver.elapsed_ms(), "stats": last_stats})
                    st_entry["actual"] = last_stats

                elif kind in ("sleep", "wait_ms"):
                    dur_s = float(val) / 1000.0
                    end = min(overall_deadline, time.monotonic() + dur_s)
                    while time.monotonic() < end:
                        terminal = poll_until_terminal()
                        if terminal is not None:
                            raise UnexpectedExit(terminal, label)
                        time.sleep(min(0.02, max(0.0, end - time.monotonic())))
                    st_entry["actual"] = {"waited_ms": val}

                # --- VISUAL MATCHING STEPS (STATIC & DYNAMIC) ---
                elif kind == "wait_pixel":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    x, y = int(val["xy"][0]), int(val["xy"][1])
                    exp_rgb = (int(val["rgb"][0]), int(val["rgb"][1]), int(val["rgb"][2]))
                    tol = float(val.get("tolerance", 0.0))
                    barrier = get_barrier(val.get("after"))
                    require_new = bool(val.get("require_new_frame", barrier is not None))
                    dl = step_deadline(step, 10.0)
                    last_res: dict[str, Any] | None = None
                    last_rec: FrameRecord | None = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        res = match_pixel(rec.image, x, y, exp_rgb, tolerance=tol)
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(f"{label}-failed", rec)
                            raise StepFailed(
                                f"Pixel ({x},{y}) did not match {list(exp_rgb)} (actual={res.get('actual')})",
                                expected={"xy": [x, y], "rgb": list(exp_rgb), "tolerance": tol, "after": val.get("after")},
                                actual={**res, "frame": rec.frame, "generation": rec.generation},
                            )
                        time.sleep(0.025)
                    assert last_rec is not None and last_res is not None
                    record_evidence(label, last_rec)
                    st_entry["actual"] = {**last_res, "frame": last_rec.frame, "generation": last_rec.generation}

                elif kind == "wait_pixels":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    if isinstance(val, dict):
                        items = val["pixels"]
                        tol = float(val.get("tolerance", 0.0))
                        barrier = get_barrier(val.get("after"))
                        require_new = bool(val.get("require_new_frame", barrier is not None))
                    else:
                        items = val
                        tol = 0.0
                        barrier = None
                        require_new = False
                    dl = step_deadline(step, 10.0)
                    last_res = None
                    last_rec = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        res = match_pixels(rec.image, items, default_tolerance=tol)
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(f"{label}-failed", rec)
                            raise StepFailed(
                                "Multi-pixel check did not match on single frame",
                                expected=items,
                                actual={**res, "frame": rec.frame, "generation": rec.generation},
                            )
                        time.sleep(0.025)
                    assert last_rec is not None and last_res is not None
                    record_evidence(label, last_rec)
                    st_entry["actual"] = {**last_res, "frame": last_rec.frame, "generation": last_rec.generation}

                elif kind == "wait_region":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    rect = (int(val["rect"][0]), int(val["rect"][1]), int(val["rect"][2]), int(val["rect"][3]))
                    excl = _default_exclude_rects(scenario, val)
                    barrier = get_barrier(val.get("after"))
                    require_new = bool(val.get("require_new_frame", barrier is not None))
                    dl = step_deadline(step, 10.0)
                    ref_img = ImageRGB.from_png(_resolve_reference_path(val["reference"], scenario)) if "reference" in val else None
                    last_res = None
                    last_rec = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        if ref_img is not None:
                            diff_p = frames_dir / f"{capture_counter:03d}-{label}-diff.png"
                            thumb_p = frames_dir / f"{capture_counter:03d}-{label}-thumb.png"
                            res = compare_images(
                                rec.image,
                                ref_img,
                                rect=rect,
                                exclude_rects=excl,
                                allow_resize=bool(val.get("allow_resize", False)),
                                cross_backend=bool(val.get("cross_backend", False)),
                                pixel_tolerance=float(val.get("pixel_tolerance", val.get("tolerance", 20.0))),
                                max_mean_abs_diff=float(val.get("max_mean_abs_diff", 0.0)),
                                min_psnr_db=val.get("min_psnr_db"),
                                max_changed_ratio=float(val.get("max_changed_ratio", 0.0)),
                                key_pixels=val.get("key_pixels"),
                                diff_out=diff_p,
                                thumb_out=thumb_p,
                            )
                        else:
                            exp_rgb = (int(val["rgb"][0]), int(val["rgb"][1]), int(val["rgb"][2]))
                            res = match_region_color(
                                rec.image,
                                rect,
                                exp_rgb,
                                tolerance=float(val.get("tolerance", 0.0)),
                                exclude_rects=excl,
                                max_outlier_ratio=float(val.get("max_outlier_ratio", 0.0)),
                            )
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(
                                f"{label}-failed",
                                rec,
                                {"diff_png": res.get("diff_png"), "thumb_png": res.get("thumb_png")},
                            )
                            raise StepFailed(
                                f"Region check failed: {res.get('reason') or 'mismatch'}",
                                expected=val,
                                actual=res,
                            )
                        time.sleep(0.025)
                    assert last_rec is not None and last_res is not None
                    record_evidence(
                        label,
                        last_rec,
                        {"diff_png": last_res.get("diff_png"), "thumb_png": last_res.get("thumb_png")},
                    )
                    st_entry["actual"] = last_res

                elif kind == "wait_image":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    ref_path = _resolve_reference_path(val["reference"], scenario)
                    if not ref_path.is_file():
                        raise ScenarioBlockedError(f"Reference image not found: {ref_path}")
                    ref_img = ImageRGB.from_png(ref_path)
                    rect = tuple(int(v) for v in val["rect"]) if val.get("rect") else None
                    excl = _default_exclude_rects(scenario, val)
                    barrier = get_barrier(val.get("after"))
                    require_new = bool(val.get("require_new_frame", barrier is not None))
                    dl = step_deadline(step, 10.0)
                    last_res = None
                    last_rec = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        diff_p = frames_dir / f"{capture_counter:03d}-{label}-diff.png"
                        thumb_p = frames_dir / f"{capture_counter:03d}-{label}-thumb.png"
                        res = compare_images(
                            rec.image,
                            ref_img,
                            rect=rect,  # type: ignore[arg-type]
                            exclude_rects=excl,
                            allow_resize=bool(val.get("allow_resize", False)),
                            cross_backend=bool(val.get("cross_backend", False)),
                            max_aspect_diff=float(val.get("max_aspect_diff", 0.02)),
                            pixel_tolerance=float(val.get("pixel_tolerance", 20.0)),
                            max_mean_abs_diff=float(val.get("max_mean_abs_diff", 0.0)),
                            min_psnr_db=val.get("min_psnr_db"),
                            max_changed_ratio=float(val.get("max_changed_ratio", 0.0)),
                            key_pixels=val.get("key_pixels"),
                            diff_out=diff_p,
                            thumb_out=thumb_p,
                        )
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(
                                f"{label}-failed",
                                rec,
                                {"diff_png": res.get("diff_png"), "thumb_png": res.get("thumb_png")},
                            )
                            raise StepFailed(
                                f"Reference image mismatch ({ref_path.name}): {res.get('reason')}",
                                expected=val,
                                actual=res,
                            )
                        time.sleep(0.03)
                    assert last_rec is not None and last_res is not None
                    record_evidence(
                        label,
                        last_rec,
                        {"diff_png": last_res.get("diff_png"), "thumb_png": last_res.get("thumb_png")},
                    )
                    st_entry["actual"] = last_res

                elif kind in ("wait_change", "wait_motion"):
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    rect = tuple(int(v) for v in val["rect"]) if val.get("rect") else None
                    excl = _default_exclude_rects(scenario, val)
                    barrier = get_barrier(val.get("after"))
                    require_new = bool(val.get("require_new_frame", barrier is not None))
                    tracker = MotionTracker(
                        rect=rect,  # type: ignore[arg-type]
                        exclude_rects=excl,
                        min_changed_ratio=float(val.get("min_changed_ratio", 0.005)),
                        min_mean_abs_diff=float(val.get("min_mean_abs_diff", 0.5)),
                        pixel_tolerance=float(val.get("pixel_tolerance", 12.0)),
                        min_changed_frames=int(val.get("min_changed_frames", 1)),
                    )
                    # If referencing a prior action and a frame existed right before it, seed baseline from that frame.
                    if barrier is not None and barrier["frame_seq"] > 0:
                        for f in reversed(self.driver.frames):
                            if f.seq <= barrier["frame_seq"]:
                                tracker.baseline = tracker.previous = f.image
                                break
                    dl = step_deadline(step, 10.0)
                    last_res = None
                    last_rec = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        res = tracker.feed(rec.image)
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(f"{label}-failed", rec)
                            raise StepFailed(
                                f"Expected dynamic visual change did not occur (changed_frames={tracker.changed_frames})",
                                expected=val,
                                actual=res,
                            )
                        time.sleep(float(val.get("interval_ms", 40)) / 1000.0)
                    assert last_rec is not None and last_res is not None
                    record_evidence(label, last_rec)
                    st_entry["actual"] = last_res

                elif kind == "wait_stable":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    rect = tuple(int(v) for v in val["rect"]) if val.get("rect") else None
                    excl = _default_exclude_rects(scenario, val)
                    barrier = get_barrier(val.get("after"))
                    require_new = bool(val.get("require_new_frame", barrier is not None))
                    tracker = StabilityTracker(
                        stable_ms=float(val.get("stable_ms", 300)),
                        rect=rect,  # type: ignore[arg-type]
                        exclude_rects=excl,
                        max_changed_ratio=float(val.get("max_changed_ratio", 0.001)),
                        max_mean_abs_diff=float(val.get("max_mean_abs_diff", 1.0)),
                        pixel_tolerance=float(val.get("pixel_tolerance", 10.0)),
                    )
                    dl = step_deadline(step, 10.0)
                    last_res = None
                    last_rec = None
                    while True:
                        rec = capture_fresh(label, barrier, require_new, dl)
                        last_rec = rec
                        res = tracker.feed(rec.image, now_ms=time.monotonic() * 1000.0)
                        last_res = res
                        if res["matched"]:
                            break
                        if time.monotonic() >= dl:
                            record_evidence(f"{label}-failed", rec)
                            raise StepFailed(
                                f"Visual region did not stabilize within timeout (stable_elapsed_ms={res.get('stable_elapsed_ms')})",
                                expected=val,
                                actual=res,
                            )
                        time.sleep(float(val.get("interval_ms", 40)) / 1000.0)
                    assert last_rec is not None and last_res is not None
                    record_evidence(label, last_rec)
                    st_entry["actual"] = last_res

                # --- EXPLICIT EVIDENCE / AUDIO / LIFECYCLE STEPS ---
                elif kind == "capture":
                    if self.perf_mode:
                        st_entry["status"] = "skipped_perf_mode"
                        st_entry["elapsed_ms"] = 0.0
                        continue
                    cp_name = val if isinstance(val, str) else (val.get("label", label) if isinstance(val, dict) else label)
                    rec = self.driver.capture(next_frame_path(cp_name))
                    thumb_p = frames_dir / f"{capture_counter:03d}-{cp_name}-thumb.png"
                    rec.image.thumbnail(320).save_png(thumb_p)
                    record_evidence(cp_name, rec, {"thumb_png": str(thumb_p)})
                    st_entry["actual"] = rec.metadata

                elif kind == "stats":
                    st_data = self.driver.stats()
                    perf_telemetry["stats_samples"].append({"at_ms": self.driver.elapsed_ms(), "stats": st_data})
                    if st_data.get("frame", 0) > 0 and perf_telemetry["first_frame_ms"] is None:
                        perf_telemetry["first_frame_ms"] = self.driver.elapsed_ms()
                    if isinstance(st_data.get("audio_underruns"), int):
                        if perf_telemetry["audio_underruns_start"] is None:
                            perf_telemetry["audio_underruns_start"] = st_data["audio_underruns"]
                        perf_telemetry["audio_underruns_end"] = st_data["audio_underruns"]
                    st_entry["actual"] = st_data

                elif kind == "assert_audio":
                    bounds = val if isinstance(val, dict) else {}
                    minimum = bounds.get("min_samples", 1)
                    maximum = bounds.get("max_samples")
                    dl = step_deadline(step, 2.0)
                    while True:
                        terminal = poll_until_terminal()
                        if terminal is not None:
                            st_data = terminal.get("diagnostics") or {}
                        else:
                            st_data = self.driver.stats(timeout_s=max(0.5, dl - time.monotonic()))
                        samples = st_data.get("audio_samples")
                        if samples is not None:
                            if type(samples) is not int or samples < 0:
                                raise DriverProtocolError("audio_samples must be a non-negative integer")
                            if samples >= minimum:
                                break
                        if terminal is not None or time.monotonic() >= dl:
                            break
                        time.sleep(0.05)
                    if samples is None:
                        raise ScenarioBlockedError("No measured audio_samples for this session")
                    actual = {"audio_samples": samples, "audio_underruns": st_data.get("audio_underruns")}
                    if samples < minimum or (maximum is not None and samples > maximum):
                        raise StepFailed("Non-silent sample count outside requested bounds",
                                         expected=bounds or {"min_samples": 1}, actual=actual)
                    st_entry["actual"] = actual

                elif kind == "stop":
                    save_barrier("stop", step.get("label") or step.get("name"))
                    resp = self.driver.stop()
                    st_entry["actual"] = resp

                elif kind == "relaunch":
                    held_release_log.extend(self.driver.release_held_inputs())
                    if self.driver.is_running():
                        self.driver.stop()
                    term = self.driver.terminal_result or self.driver.wait_for_exit(timeout_s=5.0)
                    if not term or term.get("automation_error"):
                        raise DriverProtocolError("Missing or invalid terminal result before relaunch")
                    if term.get("abnormal") and not saw_assert_exit:
                        raise UnexpectedExit(term, "normal exit before relaunch")
                    if not saw_assert_exit:
                        guest_failures = verify_requested_guest_modes(active_env_overrides, term)
                        if guest_failures:
                            if has_unavailable_diagnostics(term):
                                raise ScenarioBlockedError(
                                    "Host diagnostic receiver unavailable (host.diagnostics.unavailable); "
                                    "cannot verify requested guest layout mode before relaunch"
                                )
                            raise StepFailed(
                                "; ".join(guest_failures),
                                expected={"env_overrides": active_env_overrides},
                                actual={"host_result": term, "failures": guest_failures},
                            )
                    self.driver.poll_observations()
                    previous = run_dir / f"phase-{phase_idx}"
                    artifacts = self.driver.collect_artifacts(previous)
                    self.driver.close_for_relaunch()
                    saw_assert_exit = False
                    extra_args = val.get("args") if isinstance(val, dict) else None
                    extra_settings = val.get("settings") if isinstance(val, dict) else None
                    barriers.clear()
                    launch_phase(extra_args=extra_args, extra_settings=extra_settings)
                    st_entry["actual"] = {"phase": phase_idx, "isolated_game_dir": str(workspace.game_dir),
                                          "previous_artifacts": {key: f"{previous.name}/{name}"
                                                                 for key, name in artifacts.items() if name}}

                elif kind == "assert_exit":
                    saw_assert_exit = True
                    exp = val if isinstance(val, dict) else {}
                    expect_failure_exit = _expectation_expects_failure(exp)
                    dl = step_deadline(step, 15.0)
                    term = self.driver.wait_for_exit(timeout_s=max(0.5, dl - time.monotonic()))
                    if term is None:
                        raise StepFailed(
                            "Timed out waiting for game session to exit",
                            expected=exp,
                            actual={"running": self.driver.is_running()},
                        )
                    log_dir = getattr(self.driver, "_log_dir", None)
                    raw_events = [e.data for e in self.driver.events]
                    ev_check = assert_exit_and_diagnostics(term, raw_events, log_dir, exp)
                    if ev_check["passed"] and not expect_failure_exit:
                        guest_failures = verify_requested_guest_modes(active_env_overrides, term)
                        if guest_failures:
                            ev_check = {
                                **ev_check,
                                "passed": False,
                                "failures": [*ev_check["failures"], *guest_failures],
                            }
                    st_entry["actual"] = ev_check
                    if not ev_check["passed"]:
                        if not _expectation_targets_code(exp, "guest_address_space_unavailable"):
                            _, guest_verdict = classify_guest_address_space_outcome(term)
                            if guest_verdict == "blocked":
                                raise UnexpectedExit(term, label)
                        if (
                            (
                                isinstance(exp.get("diagnostics"), dict)
                                or requests_experimental_guest_mode(active_env_overrides)
                            )
                            and not _expectation_targets_code(exp, "host.diagnostics.unavailable")
                            and has_unavailable_diagnostics(term)
                        ):
                            raise ScenarioBlockedError(
                                "Host diagnostic receiver unavailable (host.diagnostics.unavailable); "
                                "cannot verify required diagnostic assertions"
                            )
                        raise StepFailed(
                            "; ".join(ev_check["failures"]),
                            expected=exp,
                            actual={"host_result": term, "failures": ev_check["failures"]},
                        )

                st_entry["status"] = "passed"
                st_entry["elapsed_ms"] = round((time.monotonic() - st_t0) * 1000.0, 2)
                last_passed_checkpoint = label
                checkpoints.append({"index": idx, "label": label, "kind": kind, "elapsed_ms": st_entry["elapsed_ms"]})

        except StepFailed as exc:
            status = VERDICT_BLOCKED if isinstance(exc, UnexpectedExit) and exc.blocked else VERDICT_FAILED
            reason = exc.reason
            if steps_report:
                steps_report[-1]["status"] = status
                steps_report[-1]["error"] = exc.reason
                steps_report[-1]["expected"] = exc.expected
                steps_report[-1]["actual"] = exc.actual
                failed_step = steps_report[-1]
            if not self.perf_mode and self.driver.is_running():
                try:
                    fail_rec = self.driver.capture(next_frame_path("failure"), timeout_s=2.0)
                    record_evidence("failure-capture", fail_rec)
                except Exception:  # noqa: BLE001
                    pass
        except ScenarioBlockedError as exc:
            status = VERDICT_BLOCKED
            reason = str(exc)
            if steps_report:
                steps_report[-1]["status"] = "blocked"
                steps_report[-1]["error"] = reason
                failed_step = steps_report[-1]
        except (DriverProtocolError, ScenarioSchemaError, ValueError, OSError) as exc:
            status = VERDICT_ERROR
            reason = str(exc)
            if isinstance(exc, DriverProtocolError) and steps_report:
                try:
                    terminal = poll_until_terminal()
                except (DriverProtocolError, OSError):
                    terminal = None
                if (terminal is not None and terminal.get("abnormal") is True
                        and summarize_host_outcome(terminal).get("primary_event")):
                    end = UnexpectedExit(terminal, steps_report[-1]["label"])
                    reason = end.reason
                    status = VERDICT_BLOCKED if end.blocked else VERDICT_FAILED
                    steps_report[-1]["actual"] = end.actual
            if steps_report:
                steps_report[-1]["status"] = status
                steps_report[-1]["error"] = reason
                failed_step = steps_report[-1]
        finally:
            # Final stats snapshot for perf_mode before teardown
            if self.perf_mode and self.driver.is_running():
                try:
                    end_stats = self.driver.stats(timeout_s=1.0)
                    perf_telemetry["stats_samples"].append({"at_ms": self.driver.elapsed_ms(), "stats": end_stats})
                    if isinstance(end_stats.get("audio_underruns"), int):
                        perf_telemetry["audio_underruns_end"] = end_stats["audio_underruns"]
                except Exception:  # noqa: BLE001
                    pass

            # A malformed event or disconnected device must not hide the first
            # failure or bypass the original-directory integrity check.
            artifacts = {}
            try:
                held_release_log.extend(self.driver.release_held_inputs())
                if any(not release.get("ok") for release in held_release_log) and status == VERDICT_PASSED:
                    status, reason = VERDICT_ERROR, "Could not release all synthetic inputs"
                if self.driver.is_running() and self.driver.terminal_result is None:
                    self.driver.stop()
                    self.driver.wait_for_exit(timeout_s=3.0)
                self.driver.poll_observations()
                artifacts = self.driver.collect_artifacts(run_dir)
            except (DriverProtocolError, ScenarioBlockedError, OSError, ValueError) as exc:
                if status == VERDICT_PASSED:
                    status, reason = VERDICT_ERROR, f"Could not collect final evidence: {exc}"
            finally:
                try:
                    self.driver.close()
                except (DriverProtocolError, ScenarioBlockedError, OSError, ValueError) as exc:
                    if status == VERDICT_PASSED:
                        status, reason = VERDICT_ERROR, f"Could not close session: {exc}"

        # Optional test hook to verify tamper detection
        if self._on_original_tamper_hook is not None:
            self._on_original_tamper_hook(workspace.original_game_dir)

        # Always verify original game_dir was NEVER modified!
        integrity = workspace.verify_original_unchanged()
        if not integrity["ok"]:
            status = VERDICT_FAILED
            reason = (
                f"Original game_dir was modified during run! "
                f"added={integrity['added']}, removed={integrity['removed']}, modified={integrity['modified']}"
            )

        host_outcome = summarize_host_outcome(self.driver.terminal_result)
        final_diag = host_outcome.get("diagnostics")
        if self.perf_mode and isinstance(final_diag, dict):
            if type(final_diag.get("audio_underruns")) is int:
                perf_telemetry["audio_underruns_end"] = final_diag["audio_underruns"]
            if type(final_diag.get("audio_samples")) is int:
                perf_telemetry["audio_samples"] = final_diag["audio_samples"]
        if (self.driver.terminal_result or {}).get("automation_error"):
            status = VERDICT_ERROR
            reason = self.driver.terminal_result["automation_error"]

        # If diagnostics payload itself was corrupt and not already caught, escalate to error.
        if not host_outcome["diagnostics_valid"] and status == VERDICT_PASSED:
            status = VERDICT_ERROR
            reason = f"Corrupt diagnostics schema: {host_outcome['diagnostics_issues']}"

        # If no assert_exit was present and host exited abnormally unexpectedly, fail scenario.
        if status == VERDICT_PASSED and not host_outcome.get("available"):
            status, reason = VERDICT_ERROR, "Missing terminal session result"
        if status == VERDICT_PASSED and not saw_assert_exit and host_outcome.get("abnormal") is True:
            end = UnexpectedExit(self.driver.terminal_result or {}, "normal session completion")
            status = VERDICT_BLOCKED if end.blocked else VERDICT_FAILED
            reason = end.reason
        if status == VERDICT_PASSED and not saw_assert_exit:
            guest_failures = verify_requested_guest_modes(active_env_overrides, self.driver.terminal_result)
            if guest_failures:
                if has_unavailable_diagnostics(self.driver.terminal_result):
                    status = VERDICT_BLOCKED
                    reason = (
                        "Host diagnostic receiver unavailable (host.diagnostics.unavailable); "
                        "cannot verify requested guest layout mode"
                    )
                else:
                    status = VERDICT_FAILED
                    reason = "; ".join(guest_failures)

        # Cleanup workspace unless requested to keep
        if self.keep_workspace or self.driver.recording_pending:
            self.retained_workspace = work_root
        else:
            try:
                workspace.cleanup()
            except OSError as exc:
                if status == VERDICT_PASSED:
                    status, reason = VERDICT_ERROR, f"Could not clean up workspace: {exc}"

        return self._finalize_report(
            run_dir=run_dir,
            scenario_id=scenario_id,
            status=status,
            reason=reason,
            sampling_mode=sampling_mode,
            duration_ms=(time.monotonic() - started_mono) * 1000.0,
            host_outcome=host_outcome,
            steps_report=steps_report,
            checkpoints=checkpoints,
            last_passed_checkpoint=last_passed_checkpoint,
            failed_step=failed_step,
            evidence_images=evidence_images,
            artifacts=artifacts,
            game_dir_integrity=integrity,
            held_release_log=held_release_log,
            perf_telemetry=perf_telemetry,
            target_meta={
                "fixture_or_key": target.fixture_or_key,
                "exe": target.exe,
                "version": target.version,
                "patch_sha256": target.patch_sha256,
                "seed_digest": workspace.seed_digest,
                "critical": bool(scenario.get("critical", False)),
            },
        )

    def _finalize_report(
        self,
        *,
        run_dir: Path,
        scenario_id: str,
        status: str,
        reason: str | None,
        sampling_mode: str,
        duration_ms: float,
        host_outcome: dict[str, Any] | None = None,
        steps_report: list[dict[str, Any]] | None = None,
        checkpoints: list[dict[str, Any]] | None = None,
        last_passed_checkpoint: str | None = None,
        failed_step: dict[str, Any] | None = None,
        evidence_images: list[dict[str, Any]] | None = None,
        artifacts: dict[str, str | None] | None = None,
        game_dir_integrity: dict[str, Any] | None = None,
        held_release_log: list[dict[str, Any]] | None = None,
        perf_telemetry: dict[str, Any] | None = None,
        target_meta: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        host_out = host_outcome or summarize_host_outcome(None)
        payload: dict[str, Any] = {
            "schema_version": SCHEMA_VERSION,
            "scenario_id": scenario_id,
            "run_dir": str(run_dir),
            "status": status,
            "counted_as_passed": status == VERDICT_PASSED,
            "duration_ms": round(duration_ms, 2),
            "verdict": {
                "status": status,
                "reason": reason,
                "last_passed_checkpoint": last_passed_checkpoint,
                "failed_step": failed_step,
                "expected": failed_step.get("expected") if failed_step else None,
                "actual": failed_step.get("actual") if failed_step else None,
                "linked_diagnostic_ids": host_out.get("linked_diagnostic_ids", []),
            },
            "host_outcome": host_out,
            "target": target_meta or {},
            "steps": steps_report or [],
            "checkpoints": checkpoints or [],
            "evidence_images": evidence_images or [],
            "artifacts": artifacts or {},
            "held_inputs_released": held_release_log or [],
            "command_log": list(self.driver.command_log),
            "game_dir_integrity": game_dir_integrity,
            "perf": perf_telemetry,
            "environment": build_environment_fingerprint(
                driver_name=self.driver.platform_name,
                sampling_mode=sampling_mode,
            ),
        }
        exported = export_scenario(payload, public_probe=self.public_probe)
        result_path, html_path = write_scenario_report(run_dir, exported)
        if not self.public_probe:
            # Matrix summaries reuse this verdict, never the raw host response.
            payload["verdict"] = exported["verdict"]
            payload["target"] = exported["target"]
        payload["result_json_path"] = str(result_path)
        payload["report_html_path"] = str(html_path)
        return payload
