"""Shared dual-platform (macOS + Android) and mock automation drivers over the file-RPC contract."""

from __future__ import annotations

import abc
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import time
import uuid
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

from . import DriverProtocolError, ScenarioBlockedError
from .vision import ImageRGB
from .report import write_host_evidence

_ANDROID_RUN_ID_RE = re.compile(r"^[a-zA-Z0-9_-]{1,48}$")
_BLOCKED_ERROR_HINTS = (
    "permission",
    "screen_recording",
    "accessibility",
    "ambiguous_target",
    "no_window_target",
    "blocked",
    "missing_capability",
    "unauthorized",
    "not debuggable",
)


@dataclass
class OutputRecord:
    seq: int
    stream: str  # "stdout" | "stderr"
    text: str
    observed_ms: float


@dataclass
class EventRecord:
    seq: int
    event: str
    data: dict[str, Any]
    observed_ms: float


@dataclass
class FrameRecord:
    seq: int
    frame: int
    generation: int
    width: int
    height: int
    captured_ms: float
    png_path: Path
    _image: ImageRGB | None
    metadata: dict[str, Any] = field(default_factory=dict)

    @property
    def image(self) -> ImageRGB:
        # Long waits keep only one decoded frame. Older barriers use their evidence PNG.
        return self._image if self._image is not None else ImageRGB.from_png(self.png_path)


@dataclass
class DriverLaunchConfig:
    game_dir: Path
    exe: str
    args: list[str] = field(default_factory=list)
    settings: dict[str, Any] = field(default_factory=dict)
    client_size: tuple[int, int] | None = None
    runtime_dir: Path | None = None
    prefix_root: Path | None = None
    control_dir: Path | None = None
    session_id: str = ""
    mock_mode: str | None = None
    record_inputs: bool = False
    perf_mode: bool = False
    public_probe: bool = False


def atomic_write_json(path: Path, payload: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.parent / f".{path.name}.tmp.{os.getpid()}.{uuid.uuid4().hex[:8]}"
    data = (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def validate_android_run_id(run_id: str) -> str:
    if not isinstance(run_id, str) or not _ANDROID_RUN_ID_RE.fullmatch(run_id):
        raise ValueError(f"Invalid Android run_id {run_id!r}: must match ^[a-zA-Z0-9_-]{{1,48}}$")
    return run_id


def validate_android_rel_path(rel_path: str) -> str:
    """Validate an app-private relative path (rejects absolute paths, `..`, backslashes, control chars)."""
    if not isinstance(rel_path, str) or not rel_path.strip():
        raise DriverProtocolError(f"Android relative path must be non-empty, got {rel_path!r}")
    if rel_path.startswith("/") or "\\" in rel_path or "\x00" in rel_path or "\n" in rel_path or "\r" in rel_path:
        raise DriverProtocolError(f"Disallowed Android relative path: {rel_path!r}")
    parts = [p for p in rel_path.split("/") if p]
    if not parts or any(p in (".", "..") for p in parts):
        raise DriverProtocolError(f"Path traversal or dot segment rejected in Android path: {rel_path!r}")
    return "/".join(parts)


def _is_blocked_error(resp: dict[str, Any]) -> bool:
    if resp.get("blocked") is True:
        return True
    err = str(resp.get("error") or "").lower()
    return any(hint in err for hint in _BLOCKED_ERROR_HINTS)


class AutomationDriver(abc.ABC):
    """Shared base class for macOS, Android, and subprocess simulator drivers."""

    platform_name: str = "generic"
    supported: frozenset[str] = frozenset()

    def __init__(self, *, capabilities: set[str] | None = None, poll_interval_s: float = 0.02) -> None:
        self.capabilities = set(self.supported if capabilities is None else capabilities)
        self.poll_interval_s = poll_interval_s
        self._started_mono: float = 0.0
        self._next_req_id: int = 1
        self._next_output_seq: int = 1
        self._next_event_seq: int = 1
        self._next_frame_seq: int = 1

        self.outputs: list[OutputRecord] = []
        self.events: list[EventRecord] = []
        self.frames: list[FrameRecord] = []
        self.terminal_result: dict[str, Any] | None = None
        self.command_log: list[dict[str, Any]] = []

        self._held_keys: list[int] = []
        self._held_buttons: list[tuple[int, int, str]] = []
        self._session_id: str = ""
        self._active: bool = False
        self._record_inputs = False
        self.recording_pending = False
        self._public_probe = False

    def _save_recording(self, path: Path, raw: bytes) -> None:
        # Refuse to overwrite a previous recording or follow a stale link.
        with path.open("xb") as output:
            os.fchmod(output.fileno(), 0o600)
            output.write(raw)
            output.flush()
            os.fsync(output.fileno())
        self.recording_pending = False

    def elapsed_ms(self) -> float:
        if self._started_mono <= 0.0:
            return 0.0
        return round((time.monotonic() - self._started_mono) * 1000.0, 2)

    def reset_observations(self) -> None:
        """Reset per-launch observation buffers while preserving sequence monotonicity across relaunch."""
        self.terminal_result = None
        self.frames.clear()
        self._held_keys.clear()
        self._held_buttons.clear()

    def check_capabilities(self, required: list[str]) -> None:
        missing = [cap for cap in required if cap not in self.capabilities]
        if missing:
            raise ScenarioBlockedError(
                f"Driver {self.platform_name!r} lacks required capabilities: {', '.join(missing)}"
            )

    def _record_output_line(self, stream: str, line: str) -> None:
        self.outputs.append(
            OutputRecord(
                seq=self._next_output_seq,
                stream=stream,
                text=line,
                observed_ms=self.elapsed_ms(),
            )
        )
        self._next_output_seq += 1

    def _record_event(self, ev: dict[str, Any]) -> None:
        if ev.get("event") == "preparing" and isinstance(ev.get("session_id"), str):
            self._session_id = ev["session_id"]
        self.events.append(
            EventRecord(
                seq=self._next_event_seq,
                event=str(ev.get("event", "")),
                data=ev,
                observed_ms=self.elapsed_ms(),
            )
        )
        self._next_event_seq += 1

    def latest_seqs(self) -> dict[str, int]:
        last_frame = self.frames[-1] if self.frames else None
        return {
            "output_seq": self._next_output_seq - 1,
            "event_seq": self._next_event_seq - 1,
            "frame_seq": self._next_frame_seq - 1,
            "last_frame_number": last_frame.frame if last_frame else -1,
            "last_generation": last_frame.generation if last_frame else -1,
        }

    @abc.abstractmethod
    def start(self, config: DriverLaunchConfig) -> None:
        """Launch target session."""

    @abc.abstractmethod
    def is_running(self) -> bool:
        """Return True if target session is still active."""

    @abc.abstractmethod
    def poll_observations(self) -> None:
        """Ingest newly appended events.ndjson, stdout/stderr logs, and result.json."""

    def _wait_for_response(self, read: Callable[[], bytes | None], timeout_s: float) -> bytes | None:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            raw = read()
            if raw is not None:
                return raw
            self.poll_observations()
            if not self.is_running():
                # The reply may have been published between the first read and
                # observing exit. Drain it once, even if polling used the deadline.
                return read()
            time.sleep(self.poll_interval_s)
        return None

    @abc.abstractmethod
    def _send_raw_command(self, request: dict[str, Any], timeout_s: float) -> dict[str, Any]:
        """Atomically submit request.json and await/consume response.json."""

    @abc.abstractmethod
    def _fetch_captured_png(self, dest_png: Path) -> Path:
        """Copy or pull DIR/frame.png to `dest_png`."""

    @abc.abstractmethod
    def wait_for_exit(self, timeout_s: float) -> dict[str, Any] | None:
        """Wait for target process/activity to exit and return terminal result.json."""

    @abc.abstractmethod
    def collect_artifacts(self, out_dir: Path) -> dict[str, str | None]:
        """Copy events.ndjson, logs, inputs.ndjson, session-report.json, and result.json to `out_dir`."""

    @abc.abstractmethod
    def close(self) -> None:
        """Terminate process/activity if still running and clean up transient driver handles."""

    def close_for_relaunch(self) -> None:
        """Close the process while keeping its sandbox available to the next launch."""
        self.close()

    def send_command(self, cmd: str, params: dict[str, Any] | None = None, *, timeout_s: float = 10.0) -> dict[str, Any]:
        req_id = self._next_req_id
        self._next_req_id += 1
        req: dict[str, Any] = {"id": req_id, "cmd": cmd}
        if params:
            req.update(params)

        # A timeout can lose the acknowledgement after a down event reached the game.
        if cmd in ("key_down", "mouse_down"):
            self._track_held_input(cmd, params or {})
        t0 = time.monotonic()
        resp = self._send_raw_command(req, timeout_s=timeout_s)
        dt_ms = round((time.monotonic() - t0) * 1000.0, 2)

        if not isinstance(resp, dict):
            raise DriverProtocolError(f"Non-object response for cmd={cmd!r} id={req_id}: {resp!r}")
        if resp.get("id") != req_id:
            raise DriverProtocolError(f"Response id mismatch for cmd={cmd!r}: expected {req_id}, got {resp.get('id')!r}")
        if not isinstance(resp.get("ok"), bool):
            raise DriverProtocolError(f"Response missing boolean 'ok' for cmd={cmd!r} id={req_id}: {resp!r}")

        entry = {
            "id": req_id,
            "cmd": cmd,
            "params": {"text_length": len(req.get("text", ""))} if cmd == "text" else params or {},
            "ok": resp["ok"],
            "error": resp.get("error"),
            "latency_ms": dt_ms,
            "at_ms": self.elapsed_ms(),
        }
        self.command_log.append(entry)

        if not resp["ok"]:
            if _is_blocked_error(resp):
                raise ScenarioBlockedError(f"Command {cmd!r} blocked: {resp.get('error') or 'blocked'}")
        elif cmd in ("key_up", "mouse_up"):
            self._track_held_input(cmd, params or {})
        return resp

    def _track_held_input(self, cmd: str, params: dict[str, Any]) -> None:
        if cmd == "key_down" and isinstance(params.get("code"), int):
            code = params["code"]
            if code not in self._held_keys:
                self._held_keys.append(code)
        elif cmd == "key_up" and isinstance(params.get("code"), int):
            code = params["code"]
            if code in self._held_keys:
                self._held_keys.remove(code)
        elif cmd == "mouse_down":
            x = int(params.get("x", 0))
            y = int(params.get("y", 0))
            btn = str(params.get("button", "left"))
            self._held_buttons = [b for b in self._held_buttons if b[2] != btn]
            self._held_buttons.append((x, y, btn))
        elif cmd == "mouse_up":
            btn = str(params.get("button", "left"))
            self._held_buttons = [b for b in self._held_buttons if b[2] != btn]

    def release_held_inputs(self) -> list[dict[str, Any]]:
        """Release all tracked pressed keys and mouse buttons in reverse order."""
        released: list[dict[str, Any]] = []
        if not self._active or not self.is_running():
            self._held_keys.clear()
            self._held_buttons.clear()
            return released
        while self._held_keys:
            code = self._held_keys.pop()
            try:
                resp = self.send_command("key_up", {"code": code}, timeout_s=2.0)
                released.append({"cmd": "key_up", "code": code, "ok": resp.get("ok")})
            except Exception as exc:  # noqa: BLE001
                released.append({"cmd": "key_up", "code": code, "ok": False, "error": str(exc)})
        while self._held_buttons:
            x, y, btn = self._held_buttons.pop()
            try:
                resp = self.send_command("mouse_up", {"x": x, "y": y, "button": btn}, timeout_s=2.0)
                released.append({"cmd": "mouse_up", "x": x, "y": y, "button": btn, "ok": resp.get("ok")})
            except Exception as exc:  # noqa: BLE001
                released.append({"cmd": "mouse_up", "button": btn, "ok": False, "error": str(exc)})
        return released

    def capture(self, dest_png: Path, *, timeout_s: float = 10.0) -> FrameRecord:
        deadline = time.monotonic() + timeout_s
        while True:
            resp = self.send_command("capture", {}, timeout_s=max(0.1, deadline - time.monotonic()))
            if resp.get("error") != "no frame presented" or time.monotonic() >= deadline:
                break
            time.sleep(0.03)
        if not resp.get("ok"):
            raise DriverProtocolError(f"capture failed: {resp.get('error') or 'unknown error'}")
        for num_field in ("frame", "width", "height", "generation"):
            val = resp.get(num_field)
            if isinstance(val, bool) or not isinstance(val, int):
                raise DriverProtocolError(f"capture response missing integer {num_field!r}: {resp!r}")
        saved = self._fetch_captured_png(dest_png)
        try:
            img = ImageRGB.from_png(saved)
        except (OSError, ValueError) as exc:
            raise DriverProtocolError(f"Captured PNG unreadable at {saved}: {exc}") from exc
        if img.width != resp["width"] or img.height != resp["height"]:
            raise DriverProtocolError(
                f"Captured PNG size {img.width}x{img.height} != response {resp['width']}x{resp['height']}"
            )
        rec = FrameRecord(
            seq=self._next_frame_seq,
            frame=resp["frame"],
            generation=resp["generation"],
            width=img.width,
            height=img.height,
            captured_ms=self.elapsed_ms(),
            png_path=saved,
            _image=img,
            metadata={
                "session_id": self._session_id,
                "seq": self._next_frame_seq,
                "frame": resp["frame"],
                "generation": resp["generation"],
                "width": img.width,
                "height": img.height,
                "window_id": resp.get("window_id"),
                "colorspace": resp.get("colorspace", "sRGB"),
                "backend": resp.get("backend", self.platform_name),
                "source": resp.get("source", resp.get("capture_layer", "unknown")),
                "capture_layer": resp.get("capture_layer", resp.get("source", "unknown")),
                "captured_ms": self.elapsed_ms(),
                "sha256": img.sha256(),
                "png_path": str(saved),
            },
        )
        self._next_frame_seq += 1
        if self.frames:
            self.frames[-1]._image = None
        self.frames.append(rec)
        return rec

    def stats(self, *, timeout_s: float = 5.0) -> dict[str, Any]:
        resp = self.send_command("stats", {}, timeout_s=timeout_s)
        if not resp.get("ok"):
            raise DriverProtocolError(f"stats failed: {resp.get('error') or 'unknown error'}")
        if "presented_frames" in resp:
            resp.setdefault("frame", resp["presented_frames"])
            resp.setdefault("presents", resp["presented_frames"])
        return resp

    def stop(self, *, timeout_s: float = 5.0) -> dict[str, Any] | None:
        if not self._active or not self.is_running():
            return None
        try:
            return self.send_command("stop", {}, timeout_s=timeout_s)
        except DriverProtocolError:
            # Target may exit immediately upon receiving stop before writing response.json.
            self.poll_observations()
            return None


class MacOSDriver(AutomationDriver):
    """macOS `umeshu-player --automation DIR` subprocess driver."""

    platform_name = "macos"
    supported = frozenset({"capture", "input", "stats", "diagnostics", "audio"})

    def __init__(
        self,
        player_cmd: str | Path | list[str] = "umeshu-player",
        *,
        runtime_dir: Path | None = None,
        extra_cli_args: list[str] | None = None,
        env_overrides: dict[str, str] | None = None,
        capabilities: set[str] | None = None,
        poll_interval_s: float = 0.015,
    ) -> None:
        super().__init__(capabilities=capabilities, poll_interval_s=poll_interval_s)
        if isinstance(player_cmd, list):
            self.player_cmd = [str(x) for x in player_cmd]
        else:
            self.player_cmd = [str(player_cmd)]
        self.default_runtime_dir = runtime_dir
        self.extra_cli_args = list(extra_cli_args or [])
        self.env_overrides = dict(env_overrides or {})

        self._proc: subprocess.Popen[bytes] | None = None
        self._control_dir: Path | None = None
        self._log_dir: Path | None = None
        self._events_offset: int = 0
        self._stdout_offset: int = 0
        self._stderr_offset: int = 0
        self._events_buf: bytes = b""
        self._stdout_buf: bytes = b""
        self._stderr_buf: bytes = b""
        self._player_stdout_path: Path | None = None
        self._player_stderr_path: Path | None = None
        self._player_stdout_fh: Any = None
        self._player_stderr_fh: Any = None

    def _resolve_executable(self) -> list[str]:
        exe = self.player_cmd[0]
        p = Path(exe)
        if p.is_file() or os.sep in exe:
            if not p.is_file():
                raise ScenarioBlockedError(f"macOS player binary not found: {exe}")
            if not os.access(p, os.X_OK):
                raise ScenarioBlockedError(f"macOS player binary is not executable: {exe}")
            return [str(p), *self.player_cmd[1:]]
        found = shutil.which(exe)
        if not found:
            raise ScenarioBlockedError(f"macOS player executable not found in PATH: {exe}")
        return [found, *self.player_cmd[1:]]

    def start(self, config: DriverLaunchConfig) -> None:
        if config.control_dir is None:
            raise ValueError("DriverLaunchConfig.control_dir is required")
        if config.prefix_root is None:
            raise ValueError("DriverLaunchConfig.prefix_root is required")
        runtime_dir = config.runtime_dir or self.default_runtime_dir
        if runtime_dir is None and self.platform_name == "macos":
            env_rt = os.environ.get("UMESHU_RUNTIME_DIR")
            if env_rt:
                runtime_dir = Path(env_rt)
        if runtime_dir is None:
            if self.platform_name == "macos":
                raise ScenarioBlockedError("macOS runtime_dir is required (--runtime-dir or UMESHU_RUNTIME_DIR)")
            runtime_dir = config.control_dir / "mock-runtime"
            runtime_dir.mkdir(parents=True, exist_ok=True)
        elif self.platform_name == "macos" and not runtime_dir.is_dir():
            raise ScenarioBlockedError(f"macOS runtime_dir does not exist: {runtime_dir}")

        base_cmd = self._resolve_executable()
        self._control_dir = config.control_dir.resolve()
        self._control_dir.mkdir(parents=True, exist_ok=True)
        # Keep application settings out of the process list. Player validates
        # its own session, prefix and executable overrides after loading this.
        for name in ("settings.json", "request.json", "response.json", "frame.png", "result.json",
                     "inputs.ndjson", "events.ndjson", "player.stdout.log", "player.stderr.log"):
            if (self._control_dir / name).exists() or (self._control_dir / name).is_symlink():
                raise DriverProtocolError("Automation control directory has already been used")
        atomic_write_json(self._control_dir / "settings.json", config.settings)

        self._log_dir = None
        self._events_offset = 0
        self._stdout_offset = 0
        self._stderr_offset = 0
        self._events_buf = b""
        self._stdout_buf = b""
        self._stderr_buf = b""
        self.reset_observations()
        self._record_inputs = config.record_inputs
        self.recording_pending = config.record_inputs
        self._public_probe = config.public_probe
        self._session_id = config.session_id or uuid.uuid4().hex[:12]

        cmd = [
            *base_cmd,
            "--automation",
            str(self._control_dir),
            "--game-dir",
            str(config.game_dir.resolve()),
            "--exe",
            config.exe,
            "--runtime-dir",
            str(runtime_dir.resolve()),
            "--prefix-root",
            str(config.prefix_root.resolve()),
        ]
        for arg in config.args:
            cmd.extend(["--arg", arg])
        cmd.extend(self.extra_cli_args)

        env = dict(os.environ)
        for key in (
            "UMESHU_RECORD_INPUTS",
            "UMESHU_PERF_MODE",
            "UMESHU_AUDIO_METRICS",
            "UMESHU_AUDIO_METRICS_MUTE",
            "UMESHU_GUEST32_MODE",
            "UMESHU_SHARED_DATA_MODE",
        ):
            env.pop(key, None)
        env.update(self.env_overrides)
        env["UMESHU_AUTOMATION_SESSION_ID"] = self._session_id
        if config.mock_mode and "UMESHU_MOCK_MODE" not in self.env_overrides:
            env["UMESHU_MOCK_MODE"] = config.mock_mode
        if config.client_size:
            env["UMESHU_MOCK_WIDTH"] = str(config.client_size[0])
            env["UMESHU_MOCK_HEIGHT"] = str(config.client_size[1])
        for key in ("UMESHU_RECORD_INPUTS", "UMESHU_PERF_MODE", "UMESHU_AUDIO_METRICS", "UMESHU_AUDIO_METRICS_MUTE"):
            env.pop(key, None)
        if config.record_inputs:
            cmd.extend(["--record-inputs", str(self._control_dir / "inputs.ndjson")])
        if config.perf_mode:
            env["UMESHU_PERF_MODE"] = "1"

        self._player_stdout_path = self._control_dir / "player.stdout.log"
        self._player_stderr_path = self._control_dir / "player.stderr.log"
        self._player_stdout_fh = self._player_stdout_path.open("wb")
        self._player_stderr_fh = self._player_stderr_path.open("wb")
        self._started_mono = time.monotonic()
        self._proc = subprocess.Popen(
            cmd,
            stdout=self._player_stdout_fh,
            stderr=self._player_stderr_fh,
            env=env,
        )
        self._active = True

    def is_running(self) -> bool:
        return self._proc is not None and self._proc.poll() is None

    def _tail_lines(self, path: Path, offset: int, buf: bytes) -> tuple[list[str], int, bytes]:
        if not path.is_file():
            return [], offset, buf
        with path.open("rb") as fh:
            fh.seek(offset)
            chunk = fh.read()
        if not chunk:
            return [], offset, buf
        offset += len(chunk)
        combined = buf + chunk
        lines: list[str] = []
        while b"\n" in combined:
            raw_line, combined = combined.split(b"\n", 1)
            lines.append(raw_line.decode("utf-8", errors="replace").rstrip("\r"))
        return lines, offset, combined

    def poll_observations(self) -> None:
        if self._control_dir is None:
            return
        events_path = self._control_dir / "events.ndjson"
        new_event_lines, self._events_offset, self._events_buf = self._tail_lines(
            events_path, self._events_offset, self._events_buf
        )
        for line in new_event_lines:
            stripped = line.strip()
            if not stripped:
                continue
            try:
                ev = json.loads(stripped)
            except json.JSONDecodeError as exc:
                raise DriverProtocolError(f"Malformed JSON in {events_path}: {stripped!r}") from exc
            if not isinstance(ev, dict):
                raise DriverProtocolError(f"Non-object event in {events_path}: {ev!r}")
            self._record_event(ev)
            if ev.get("event") == "preparing" and isinstance(ev.get("log_dir"), str):
                ld = Path(ev["log_dir"])
                if not ld.is_absolute():
                    ld = (self._control_dir / ld).resolve()
                self._log_dir = ld

        if self._log_dir is not None:
            out_lines, self._stdout_offset, self._stdout_buf = self._tail_lines(
                self._log_dir / "stdout.log", self._stdout_offset, self._stdout_buf
            )
            for line in out_lines:
                self._record_output_line("stdout", line)
            err_lines, self._stderr_offset, self._stderr_buf = self._tail_lines(
                self._log_dir / "stderr.log", self._stderr_offset, self._stderr_buf
            )
            for line in err_lines:
                self._record_output_line("stderr", line)

        result_path = self._control_dir / "result.json"
        if self.terminal_result is None and result_path.is_file():
            try:
                data = json.loads(result_path.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                raise DriverProtocolError(f"Corrupt result.json at {result_path}: {exc}") from exc
            if not isinstance(data, dict):
                raise DriverProtocolError(f"result.json must be a JSON object: {data!r}")
            self.terminal_result = data
        if self.terminal_result is not None or not self.is_running():
            # EOF completes a final output line even without a newline.
            for stream in ("stdout", "stderr"):
                attr = f"_{stream}_buf"
                tail = getattr(self, attr)
                if tail:
                    self._record_output_line(stream, tail.decode("utf-8", errors="replace"))
                    setattr(self, attr, b"")

    def _send_raw_command(self, request: dict[str, Any], timeout_s: float) -> dict[str, Any]:
        if self._control_dir is None:
            raise DriverProtocolError("Driver not started")
        req_path = self._control_dir / "request.json"
        resp_path = self._control_dir / "response.json"
        resp_path.unlink(missing_ok=True)
        atomic_write_json(req_path, request)

        raw = self._wait_for_response(
            lambda: resp_path.read_bytes() if resp_path.is_file() else None, max(0.1, timeout_s)
        )
        if raw is not None:
            resp_path.unlink(missing_ok=True)
            try:
                return json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                raise DriverProtocolError(f"Malformed JSON in response.json: {raw!r}") from exc
        if not self.is_running():
            rc = self._proc.returncode if self._proc is not None else None
            raise DriverProtocolError(
                f"Player exited (rc={rc}) before responding to cmd={request.get('cmd')!r} id={request.get('id')}"
            )
        req_path.unlink(missing_ok=True)
        raise DriverProtocolError(
            f"Timed out after {timeout_s:.2f}s waiting for response.json to cmd={request.get('cmd')!r} id={request.get('id')}"
        )

    def _fetch_captured_png(self, dest_png: Path) -> Path:
        if self._control_dir is None:
            raise DriverProtocolError("Driver not started")
        src = self._control_dir / "frame.png"
        if not src.is_file():
            raise DriverProtocolError(f"capture succeeded but {src} is missing")
        dest_png.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest_png)
        return dest_png

    def wait_for_exit(self, timeout_s: float) -> dict[str, Any] | None:
        deadline = time.monotonic() + max(0.1, timeout_s)
        while time.monotonic() < deadline:
            self.poll_observations()
            if self._proc is None or self._proc.poll() is not None:
                # Drain any remaining lines/result written just before exit.
                self.poll_observations()
                self._active = False
                if self.terminal_result is not None:
                    return self.terminal_result
                # Fallback to last exited event if result.json was omitted.
                for ev in reversed(self.events):
                    if ev.event == "exited":
                        self.terminal_result = ev.data
                        return self.terminal_result
                return None
            time.sleep(self.poll_interval_s)
        return None

    def collect_artifacts(self, out_dir: Path) -> dict[str, str | None]:
        out_dir.mkdir(parents=True, exist_ok=True)
        collected: dict[str, str | None] = {
            "events_ndjson": None,
            "result_json": None,
            "inputs_ndjson": None,
            "stdout_log": None,
            "stderr_log": None,
            "session_report_json": None,
        }
        if self._control_dir is None:
            return collected
        for src_name, key in (
            ("inputs.ndjson", "inputs_ndjson"),
            ("events.ndjson", "events_ndjson"),
            ("result.json", "result_json"),
        ):
            src = self._control_dir / src_name
            if key == "inputs_ndjson" and not src.exists() and self.terminal_result is not None:
                self.recording_pending = False
            if src.is_file() and not src.is_symlink() and (key != "inputs_ndjson" or self._record_inputs):
                dst = out_dir / ("host-result.json" if key == "result_json" else src_name)
                if key == "inputs_ndjson":
                    self._save_recording(dst, src.read_bytes())
                else:
                    write_host_evidence(dst, src.read_bytes())
                collected[key] = dst.name
        if self._log_dir is not None and self._log_dir.is_dir():
            for src_name, key in (
                ("stdout.log", "stdout_log"),
                ("stderr.log", "stderr_log"),
                ("session-report.json", "session_report_json"),
            ):
                src = self._log_dir / src_name
                if src.is_file() and not src.is_symlink() and (key == "session_report_json" or self._public_probe):
                    dst = out_dir / src_name
                    if key == "session_report_json":
                        write_host_evidence(dst, src.read_bytes())
                    else:
                        shutil.copy2(src, dst)
                    collected[key] = dst.name
        return collected

    def close(self) -> None:
        try:
            self.release_held_inputs()
        except Exception:  # noqa: BLE001
            pass
        if self._proc is not None and self._proc.poll() is None:
            try:
                self.stop(timeout_s=2.0)
            except Exception:  # noqa: BLE001
                pass
            try:
                self._proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                self._proc.terminate()
                try:
                    self._proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    self._proc.kill()
                    self._proc.wait(timeout=2.0)
        self._active = False
        for fh in (self._player_stdout_fh, self._player_stderr_fh):
            if fh is not None:
                try:
                    fh.close()
                except OSError:
                    pass
        self._player_stdout_fh = None
        self._player_stderr_fh = None


class MockDriver(MacOSDriver):
    """Subprocess simulator driver speaking the exact macOS umeshu-player automation contract."""

    platform_name = "mock"

    def __init__(
        self,
        *,
        mock_mode: str | None = None,
        extra_cli_args: list[str] | None = None,
        env_overrides: dict[str, str] | None = None,
        capabilities: set[str] | None = None,
    ) -> None:
        repo_root = Path(__file__).resolve().parents[2]
        env = dict(env_overrides or {})
        existing_pp = env.get("PYTHONPATH") or os.environ.get("PYTHONPATH")
        env["PYTHONPATH"] = f"{repo_root}{os.pathsep}{existing_pp}" if existing_pp else str(repo_root)
        if mock_mode:
            env["UMESHU_MOCK_MODE"] = mock_mode
        super().__init__(
            player_cmd=[sys.executable, "-m", "tools.scenarios.mock_player"],
            extra_cli_args=extra_cli_args,
            env_overrides=env,
            capabilities=capabilities,
            poll_interval_s=0.01,
        )


class AndroidDriver(AutomationDriver):
    """Android `AutomationActivity` driver using `adb` and `run-as io.umeshu.mobile`."""

    platform_name = "android"
    supported = frozenset({"capture", "input", "stats", "diagnostics", "audio"})

    def __init__(
        self,
        *,
        serial: str | None = None,
        package: str = "io.umeshu.mobile",
        activity: str = "io.umeshu.mobile/.AutomationActivity",
        adb_bin: str | Path = "adb",
        run_id: str | None = None,
        keep_remote: bool = False,
        capabilities: set[str] | None = None,
        poll_interval_s: float = 0.05,
    ) -> None:
        super().__init__(capabilities=capabilities, poll_interval_s=poll_interval_s)
        self.serial = serial
        self.package = package
        self.activity = activity
        self.adb_bin = str(adb_bin)
        self._configured_run_id = run_id
        self.keep_remote = keep_remote
        self.retained_remote_dir: str | None = None

        self._run_id: str = ""
        self._remote_dir: str = ""
        self._remote_log_dir: str | None = None
        self._events_line_count: int = 0
        self._stdout_line_count: int = 0
        self._stderr_line_count: int = 0
        self._owner: str | None = None
        self._workspace: Path | None = None
        self._relaunch = False

    def _adb_base(self) -> list[str]:
        exe = self.adb_bin
        if os.sep in exe:
            if not Path(exe).is_file():
                raise ScenarioBlockedError(f"adb binary not found: {exe}")
            cmd = [exe]
        else:
            found = shutil.which(exe)
            if not found:
                raise ScenarioBlockedError(f"adb executable not found in PATH: {exe}")
            cmd = [found]
        if self.serial:
            cmd.extend(["-s", self.serial])
        return cmd

    def _adb_run(
        self,
        args: list[str],
        *,
        stdin_bytes: bytes | Path | None = None,
        timeout_s: float = 20.0,
    ) -> subprocess.CompletedProcess[bytes]:
        cmd = [*self._adb_base(), *args]
        try:
            if isinstance(stdin_bytes, Path):
                with stdin_bytes.open("rb") as source:
                    return subprocess.run(cmd, stdin=source, capture_output=True, timeout=timeout_s)
            return subprocess.run(cmd, input=stdin_bytes, capture_output=True, timeout=timeout_s)
        except FileNotFoundError as exc:
            raise ScenarioBlockedError(f"adb executable not available: {exc}") from exc
        except subprocess.TimeoutExpired as exc:
            raise DriverProtocolError(f"adb command timed out: {' '.join(cmd)}") from exc

    def _run_as(
        self,
        sh_script: str,
        *,
        stdin_bytes: bytes | Path | None = None,
        timeout_s: float = 20.0,
    ) -> subprocess.CompletedProcess[bytes]:
        res = self._adb_run(
            # adb joins shell arguments before the device parses the command.
            ["shell", "-T", "run-as", shlex.quote(self.package), "sh", "-c", shlex.quote(sh_script)],
            stdin_bytes=stdin_bytes,
            timeout_s=timeout_s,
        )
        if res.returncode == 0:
            return res
        stderr_txt = res.stderr.decode("utf-8", errors="replace")
        stdout_txt = res.stdout.decode("utf-8", errors="replace")
        combined = f"{stdout_txt}\n{stderr_txt}".lower()
        if res.returncode != 0 and any(
            marker in combined
            for marker in (
                "not debuggable",
                "unknown package",
                "package not found",
                "device unauthorized",
                "no devices",
                "device offline",
            )
        ):
            raise ScenarioBlockedError(f"Android run-as unavailable for {self.package}: {combined.strip()}")
        return res

    def _check_device(self) -> None:
        res = self._adb_run(["get-state"], timeout_s=10.0)
        state = res.stdout.decode("utf-8", errors="replace").strip()
        if res.returncode != 0 or state != "device":
            detail = (res.stderr or res.stdout).decode("utf-8", errors="replace").strip()
            raise ScenarioBlockedError(f"No authorized Android device ready via adb: {detail or 'get-state failed'}")

    def _write_remote_atomic(self, rel_path: str, data: bytes | Path) -> None:
        clean = validate_android_rel_path(rel_path)
        parent = clean.rsplit("/", 1)[0] if "/" in clean else "."
        tmp = f"{clean}.tmp.{uuid.uuid4().hex[:8]}"
        script = f"mkdir -p {shlex.quote(parent)} && cat > {shlex.quote(tmp)} && mv {shlex.quote(tmp)} {shlex.quote(clean)}"
        size = data.stat().st_size if isinstance(data, Path) else len(data)
        res = self._run_as(script, stdin_bytes=data, timeout_s=30.0 + size / (1024 * 1024))
        if res.returncode != 0:
            err = (res.stderr or res.stdout).decode("utf-8", errors="replace").strip()
            raise DriverProtocolError(f"Failed to atomically write Android file {clean}: {err}")

    def _read_remote_bytes(self, rel_path: str) -> bytes | None:
        name = shlex.quote(validate_android_rel_path(rel_path))
        # A single non-PTY shell command preserves arbitrary bytes and the remote
        # exit status. A missing response file is normal while a request runs.
        res = self._run_as(f"test -f {name} || exit 44; cat {name}")
        if res.returncode == 44:
            return None
        if res.returncode:
            raise DriverProtocolError(f"Failed to read {rel_path}: {res.stderr.decode(errors='replace')}")
        return res.stdout

    def _remove_remote_file(self, rel_path: str) -> None:
        clean = validate_android_rel_path(rel_path)
        if self._run_as(f"rm -f {shlex.quote(clean)}", timeout_s=10.0).returncode:
            raise DriverProtocolError(f"Failed to remove stale automation file {clean}")

    def _upload_game_dir(self, local_game_dir: Path, remote_game_root: str) -> None:
        clean_root = validate_android_rel_path(remote_game_root)
        local_game_dir = local_game_dir.resolve(strict=True)
        for dirpath, dirnames, filenames in os.walk(local_game_dir):
            base = Path(dirpath)
            rel_dir = base.relative_to(local_game_dir).as_posix()
            remote = clean_root if rel_dir == "." else validate_android_rel_path(f"{clean_root}/{rel_dir}")
            if self._run_as(f"mkdir -p {shlex.quote(remote)}").returncode:
                raise DriverProtocolError(f"Could not create Android directory {remote}")
            for name in dirnames + filenames:
                if (base / name).is_symlink():
                    raise DriverProtocolError(f"Symlink in isolated game copy: {name}")
            for name in sorted(filenames):
                src = base / name
                if not src.is_file():
                    raise DriverProtocolError(f"Unexpected game file type: {name}")
                self._write_remote_atomic(f"{remote}/{name}", src)

    def _owner_check(self) -> str:
        root = self._remote_dir
        return (f"test ! -L files && test ! -L files/automation && test ! -L {root} && "
                f"test ! -L {root}/.owner && test \"$(cat {root}/.owner)\" = {self._owner}")

    def close_for_relaunch(self) -> None:
        if self.is_running() or self.terminal_result is None or self.recording_pending:
            raise DriverProtocolError("Cannot restart before session exit and recording transfer")
        self._relaunch = True

    def start(self, config: DriverLaunchConfig) -> None:
        self._check_device()
        if self._relaunch:
            if not self._owner or self._workspace != config.game_dir.resolve():
                raise DriverProtocolError("Android relaunch requires the same isolated workspace")
            if self._run_as(self._owner_check()).returncode:
                raise DriverProtocolError("Android workspace ownership changed before relaunch")
            for name in ("request.json", "response.json", "frame.png", "result.json", "events.ndjson", "inputs.ndjson"):
                self._remove_remote_file(f"{self._remote_dir}/{name}")
        else:
            if self._owner:
                raise DriverProtocolError("Android workspace still active")
            self._run_id = validate_android_run_id(self._configured_run_id or f"run_{uuid.uuid4().hex[:16]}")
            candidate = f"files/automation/{self._run_id}"
            marker = uuid.uuid4().hex
            # mkdir without -p for the session itself is an exclusive claim.
            # A previous run with the same ID belongs to its original caller.
            claim = self._run_as(
                "umask 077; test ! -L files && test ! -L files/automation && mkdir -p files/automation && "
                f"mkdir {candidate} && printf %s {marker} > {candidate}/.owner"
            )
            if claim.returncode:
                raise DriverProtocolError(f"Android workspace already exists or is unavailable: {candidate}")
            self._remote_dir = candidate
            self._owner = marker
            self.retained_remote_dir = candidate
            self._workspace = config.game_dir.resolve()
            self._upload_game_dir(config.game_dir, f"{self._remote_dir}/game")
            if config.prefix_root and config.prefix_root.is_dir():
                self._upload_game_dir(config.prefix_root, f"{self._remote_dir}/prefixes")
        self._relaunch = False
        self._remote_log_dir = None
        self._events_line_count = 0
        self._stdout_line_count = 0
        self._stderr_line_count = 0
        self.reset_observations()
        self._record_inputs = config.record_inputs
        self.recording_pending = config.record_inputs
        self._public_probe = config.public_probe
        self._session_id = config.session_id or self._run_id

        cfg_payload: dict[str, Any] = {
            "exe": config.exe,
            "args": list(config.args),
            "settings": dict(config.settings),
        }
        if config.mock_mode:
            cfg_payload["mock_mode"] = config.mock_mode
        if config.client_size:
            cfg_payload["client_size"] = [config.client_size[0], config.client_size[1]]
        cfg_payload["record_inputs"] = config.record_inputs
        cfg_payload["unattended"] = not config.record_inputs
        if config.perf_mode:
            cfg_payload["perf_mode"] = True
        self._write_remote_atomic(
            f"{self._remote_dir}/config.json",
            (json.dumps(cfg_payload, ensure_ascii=False) + "\n").encode("utf-8"),
        )

        self._started_mono = time.monotonic()
        launch = self._adb_run(
            ["shell", "am", "start", "-n", shlex.quote(self.activity), "--es", "run_id", self._run_id],
            timeout_s=20.0,
        )
        out_txt = (launch.stdout + launch.stderr).decode("utf-8", errors="replace")
        if (
            launch.returncode != 0
            or "Error:" in out_txt
            or "does not exist" in out_txt
            or "Permission Denial" in out_txt
            or "SecurityException" in out_txt
        ):
            raise ScenarioBlockedError(f"Failed to launch Android AutomationActivity: {out_txt.strip()}")
        self._active = True

    def is_running(self) -> bool:
        return self._active and self.terminal_result is None

    def _accept_remote_log_dir(self, raw_log_dir: Any) -> None:
        if not isinstance(raw_log_dir, str) or not raw_log_dir:
            return
        # Android contract: log_dir MUST be relative to app dataDir, forbidding `..`!
        remote_log = validate_android_rel_path(raw_log_dir)
        if remote_log != f"{self._remote_dir}/logs" and not remote_log.startswith(f"{self._remote_dir}/logs/"):
            raise DriverProtocolError("Preparing log directory is outside this Android run")
        self._remote_log_dir = remote_log

    def _drain_remote_logs(self) -> None:
        if self._remote_log_dir is None:
            return
        for stream, fname, attr in (
            ("stdout", "stdout.log", "_stdout_line_count"),
            ("stderr", "stderr.log", "_stderr_line_count"),
        ):
            raw = self._read_remote_bytes(f"{self._remote_log_dir}/{fname}")
            if raw is not None:
                lines = raw.decode("utf-8", errors="replace").splitlines()
                prev = getattr(self, attr)
                if len(lines) > prev:
                    for ln in lines[prev:]:
                        self._record_output_line(stream, ln)
                    setattr(self, attr, len(lines))

    def poll_observations(self) -> None:
        if not self._remote_dir:
            return
        raw_events = self._read_remote_bytes(f"{self._remote_dir}/events.ndjson")
        if raw_events is not None:
            # A writer can be between the event and its terminating newline.
            complete = raw_events.rpartition(b"\n")[0]
            lines = [ln for ln in complete.decode("utf-8", errors="replace").splitlines() if ln.strip()]
            if len(lines) > self._events_line_count:
                for ln in lines[self._events_line_count :]:
                    try:
                        ev = json.loads(ln)
                    except json.JSONDecodeError as exc:
                        raise DriverProtocolError(f"Malformed JSON in Android events.ndjson: {ln!r}") from exc
                    if not isinstance(ev, dict):
                        raise DriverProtocolError(f"Non-object event in Android events.ndjson: {ev!r}")
                    self._record_event(ev)
                    if ev.get("event") == "preparing" and isinstance(ev.get("log_dir"), str):
                        self._accept_remote_log_dir(ev["log_dir"])
                    elif (
                        self._remote_log_dir is None
                        and ev.get("event") == "exited"
                        and isinstance(ev.get("log_dir"), str)
                    ):
                        self._accept_remote_log_dir(ev["log_dir"])
                self._events_line_count = len(lines)

        self._drain_remote_logs()

        if self.terminal_result is None:
            raw_res = self._read_remote_bytes(f"{self._remote_dir}/result.json")
            if raw_res is not None:
                try:
                    data = json.loads(raw_res.decode("utf-8"))
                except json.JSONDecodeError as exc:
                    raise DriverProtocolError(f"Corrupt Android result.json: {exc}") from exc
                if not isinstance(data, dict):
                    raise DriverProtocolError(f"Android result.json must be JSON object: {data!r}")
                if self._remote_log_dir is None and isinstance(data.get("log_dir"), str):
                    self._accept_remote_log_dir(data["log_dir"])
                    self._drain_remote_logs()
                # Older Android adapters put session metadata into the nested
                # diagnostics object. Runtime values supersede inferred flags.
                diag = data.get("diagnostics")
                if isinstance(diag, dict):
                    for key in ("stopped", "handed_off", "private_server_stopped", "report_saved"):
                        if isinstance(diag.get(key), bool):
                            data[key] = diag[key]
                self.terminal_result = data
                self._active = False

    def _send_raw_command(self, request: dict[str, Any], timeout_s: float) -> dict[str, Any]:
        if not self._remote_dir:
            raise DriverProtocolError("AndroidDriver not started")
        req_rel = f"{self._remote_dir}/request.json"
        resp_rel = f"{self._remote_dir}/response.json"
        self._remove_remote_file(resp_rel)
        self._write_remote_atomic(req_rel, (json.dumps(request, ensure_ascii=False) + "\n").encode("utf-8"))

        raw = self._wait_for_response(lambda: self._read_remote_bytes(resp_rel), max(0.2, timeout_s))
        if raw is not None:
            self._remove_remote_file(resp_rel)
            try:
                return json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                raise DriverProtocolError(f"Malformed JSON in Android response.json: {raw!r}") from exc
        if self.terminal_result is not None:
            raise DriverProtocolError(
                f"Android session exited before responding to cmd={request.get('cmd')!r} id={request.get('id')}"
            )
        self._remove_remote_file(req_rel)
        raise DriverProtocolError(
            f"Timed out after {timeout_s:.2f}s waiting for Android response.json to cmd={request.get('cmd')!r}"
        )

    def _fetch_captured_png(self, dest_png: Path) -> Path:
        raw = self._read_remote_bytes(f"{self._remote_dir}/frame.png")
        if raw is None or not raw.startswith(b"\x89PNG"):
            raise DriverProtocolError("Android capture succeeded but frame.png is missing or not a valid PNG")
        dest_png.parent.mkdir(parents=True, exist_ok=True)
        dest_png.write_bytes(raw)
        return dest_png

    def wait_for_exit(self, timeout_s: float) -> dict[str, Any] | None:
        deadline = time.monotonic() + max(0.2, timeout_s)
        while time.monotonic() < deadline:
            self.poll_observations()
            if self.terminal_result is not None:
                self._active = False
                return self.terminal_result
            time.sleep(self.poll_interval_s)
        return None

    def collect_artifacts(self, out_dir: Path) -> dict[str, str | None]:
        out_dir.mkdir(parents=True, exist_ok=True)
        collected: dict[str, str | None] = {
            "events_ndjson": None,
            "result_json": None,
            "inputs_ndjson": None,
            "stdout_log": None,
            "stderr_log": None,
            "session_report_json": None,
        }
        if not self._remote_dir:
            return collected
        for fname, key in (
            ("inputs.ndjson", "inputs_ndjson"),
            ("events.ndjson", "events_ndjson"),
            ("result.json", "result_json"),
        ):
            if key == "inputs_ndjson" and not self._record_inputs:
                continue
            raw = self._read_remote_bytes(f"{self._remote_dir}/{fname}")
            if key == "inputs_ndjson" and raw is None and self.terminal_result is not None:
                self.recording_pending = False
            if raw is not None:
                dst = out_dir / ("host-result.json" if key == "result_json" else fname)
                if key == "inputs_ndjson":
                    self._save_recording(dst, raw)
                else:
                    write_host_evidence(dst, raw)
                collected[key] = dst.name
        if self._remote_log_dir is not None:
            for fname, key in (
                ("stdout.log", "stdout_log"),
                ("stderr.log", "stderr_log"),
                ("session-report.json", "session_report_json"),
            ):
                remote_path = f"{self._remote_log_dir}/{fname}"
                if key == "session_report_json":
                    remote_path = f"{self._remote_dir}/reports/game-{self._remote_log_dir.rsplit('/', 1)[1]}.json"
                elif not self._public_probe:
                    continue
                raw = self._read_remote_bytes(remote_path)
                if raw is not None:
                    if key == "session_report_json":
                        write_host_evidence(out_dir / fname, raw)
                    else:
                        (out_dir / fname).write_bytes(raw)
                    collected[key] = fname
        return collected

    def close(self) -> None:
        try:
            self.release_held_inputs()
        except Exception:  # noqa: BLE001
            pass
        if self._active and self.terminal_result is None:
            try:
                self.stop(timeout_s=2.0)
                self.wait_for_exit(timeout_s=2.0)
            except Exception:  # noqa: BLE001
                pass
        if self._active and self.terminal_result is None:
            # The game may still be saving data. Retain the workspace for inspection.
            return
        if self._owner and self._remote_dir and not self.keep_remote and not self.recording_pending:
            cleanup = self._run_as(f"{self._owner_check()} && rm -rf {self._remote_dir}", timeout_s=15.0)
            if not cleanup.returncode:
                self.retained_remote_dir = None
        self._owner = None
        self._remote_dir = ""
        self._relaunch = False
