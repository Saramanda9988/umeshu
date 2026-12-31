"""Full-fidelity subprocess automation simulator implementing the macOS umeshu-player file-RPC contract.

Supports faithful simulation of:
  - `gdi_probe`: exact 640x480 GDI probe colors/tiles/header/clicks/SPACE/ESC/exit
  - `vn_story`: visual novel title -> dialogue -> branch -> save to isolated game_dir -> exit -> relaunch -> load
  - `animated` / `never_settles` / `static_only`: dynamic motion, stability, cursor masking, audio stats
  - `missing_dll`: expected-failure structured diagnostics v1 (primary fatal + secondary cleanup error)
  - `stale_frame`, `drop_click`, `permission_blocked`, `corrupt_response`, `wrong_id_response`, `crash_on_input`
  - `launcher_handoff`, `perf_story`, `record_inputs`
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
import uuid
from pathlib import Path
from typing import Any

_TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from diff_compare import write_png_rgb  # noqa: E402

# Exact palette from tests/gdi-probe/gdi_probe.c:19-24
GDI_PALETTE: list[tuple[int, int, int]] = [
    (150, 43, 51), (154, 72, 26), (118, 88, 15), (81, 100, 23),
    (31, 104, 54), (18, 104, 85), (20, 94, 115), (35, 81, 146),
    (62, 66, 158), (97, 54, 151), (130, 49, 124), (147, 47, 89),
    (94, 65, 48), (74, 86, 69), (60, 77, 96), (83, 67, 88),
]
GDI_HEADER_BG = (15, 27, 49)
GDI_HEADER_H = 48

VK_ESCAPE = 0x1B
VK_SPACE = 0x20
VK_RETURN = 0x0D
VK_S = 0x53


def _atomic_write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.parent / f".{path.name}.tmp.{os.getpid()}.{uuid.uuid4().hex[:6]}"
    tmp.write_bytes(data)
    os.replace(tmp, path)


def _atomic_write_json(path: Path, obj: dict[str, Any]) -> None:
    _atomic_write_bytes(path, (json.dumps(obj, ensure_ascii=False) + "\n").encode("utf-8"))


def _fill_rect(buf: bytearray, w: int, h: int, rx: int, ry: int, rw: int, rh: int, rgb: tuple[int, int, int]) -> None:
    x0 = max(0, rx)
    y0 = max(0, ry)
    x1 = min(w, rx + rw)
    y1 = min(h, ry + rh)
    if x1 <= x0 or y1 <= y0:
        return
    row_pat = bytes(rgb) * (x1 - x0)
    span = (x1 - x0) * 3
    for y in range(y0, y1):
        o = (y * w + x0) * 3
        buf[o : o + span] = row_pat


class SimulatedSession:
    """Stateful simulation core usable directly by mock_player and mock Android adb."""

    def __init__(
        self,
        *,
        automation_dir: Path,
        game_dir: Path,
        exe: str,
        runtime_dir: Path,
        prefix_root: Path,
        args: list[str],
        mode: str = "gdi_probe",
        width: int = 640,
        height: int = 480,
        record_inputs: bool = False,
        relative_log_dir: str | None = None,
        session_id: str | None = None,
    ) -> None:
        self.automation_dir = automation_dir
        self.game_dir = game_dir
        self.exe = exe
        self.runtime_dir = runtime_dir
        self.prefix_root = prefix_root
        self.args = args
        self.mode = mode
        self.width = width
        self.height = height
        self.record_inputs = record_inputs
        self.session_id = session_id or f"mock-{uuid.uuid4().hex[:8]}"
        self.started_mono = time.monotonic()

        self.prefix_dir = prefix_root / "mock-prefix"
        self.prefix_dir.mkdir(parents=True, exist_ok=True)
        if relative_log_dir is not None:
            self.log_dir_event_value = relative_log_dir
            self.log_dir = (automation_dir.parent.parent.parent / relative_log_dir).resolve() if not Path(relative_log_dir).is_absolute() else Path(relative_log_dir)
        else:
            self.log_dir = self.prefix_dir / "logs" / self.session_id
            self.log_dir_event_value = str(self.log_dir)
        self.log_dir.mkdir(parents=True, exist_ok=True)

        self.events_path = automation_dir / "events.ndjson"
        self.inputs_path = automation_dir / "inputs.ndjson"
        self.stdout_path = self.log_dir / "stdout.log"
        self.stderr_path = self.log_dir / "stderr.log"

        self.frame_num = 1
        self.generation = 1
        self.presents = 1
        self.paint_count = 1
        self.click_count = 0
        self.active_tile = -1
        self.last_click_xy = (-1, -1)
        self.held_keys: set[int] = set()
        self.held_buttons: set[str] = set()
        self.audio_samples = 48000 if mode in ("animated", "perf_story", "vn_story") else 0
        self.audio_underruns = 0
        self.should_exit = False
        self.exit_code: int | None = 0
        self.abnormal = False
        self.stopped = False
        self.handed_off = False
        self.diagnostics: dict[str, Any] | None = None
        self.summary: str | None = None

        # VN story state
        self.vn_scene = 0  # 0=title, 1=scene1, 2=scene2_branch_b, 3=scene3_after_load
        self.vn_branch = ""
        self.vn_text = ""

        # Animated state
        self.anim_tick = 0
        self.cached_stale_png: bytes | None = None
        self.compile_arch = "x64" if "x64" in exe.lower() else "x86"

    def _elapsed_ms(self) -> int:
        return int(round((time.monotonic() - self.started_mono) * 1000.0))

    def _append_event(self, ev: dict[str, Any]) -> None:
        self.events_path.parent.mkdir(parents=True, exist_ok=True)
        with self.events_path.open("a", encoding="utf-8") as fh:
            fh.write(json.dumps(ev, ensure_ascii=False) + "\n")
            fh.flush()

    def _append_stdout(self, text: str) -> None:
        with self.stdout_path.open("a", encoding="utf-8") as fh:
            fh.write(text)
            fh.flush()

    def _append_stderr(self, text: str) -> None:
        with self.stderr_path.open("a", encoding="utf-8") as fh:
            fh.write(text)
            fh.flush()

    def _record_input_event(self, req: dict[str, Any]) -> None:
        if not self.record_inputs:
            return
        cmd = req.get("cmd")
        if cmd not in ("click", "move", "mouse_down", "mouse_up", "key", "key_down", "key_up", "text"):
            return
        rec = {k: v for k, v in req.items() if k != "id"}
        rec["at_ms"] = self._elapsed_ms()
        with self.inputs_path.open("a", encoding="utf-8") as fh:
            fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
            fh.flush()

    def _render_gdi_probe(self) -> bytes:
        w, h = self.width, self.height
        buf = bytearray(w * h * 3)
        header_h = min(GDI_HEADER_H, h)
        _fill_rect(buf, w, h, 0, 0, w, header_h, GDI_HEADER_BG)
        # Dynamic indicator pixels inside header (y < 48) changing on every paint/click.
        dyn_r = (self.paint_count * 37 + self.click_count * 73) & 0xFF
        dyn_g = (self.paint_count * 53 + 90) & 0xFF
        dyn_b = (self.click_count * 97 + 120) & 0xFF
        _fill_rect(buf, w, h, 8, 8, 120, min(20, max(1, header_h - 12)), (dyn_r, dyn_g, dyn_b))

        body_h = h - header_h
        for tile in range(16):
            col = tile % 4
            row = tile // 4
            x0 = (w * col) // 4
            x1 = (w * (col + 1)) // 4
            y0 = header_h + (body_h * row) // 4
            y1 = header_h + (body_h * (row + 1)) // 4
            r, g, b = GDI_PALETTE[tile]
            if tile == self.active_tile:
                r = (r + 255) // 2
                g = (g + 255) // 2
                b = (b + 255) // 2
            _fill_rect(buf, w, h, x0, y0, x1 - x0, y1 - y0, (r, g, b))
        return bytes(buf)

    def _render_vn_story(self) -> bytes:
        w, h = self.width, self.height
        buf = bytearray(w * h * 3)
        bg = {
            0: (25, 40, 85),    # Title screen
            1: (30, 110, 65),   # Scene 1
            2: (105, 45, 130),  # Scene 2 Branch B
            3: (170, 130, 35),  # Scene 3 After Load
        }.get(self.vn_scene, (40, 40, 40))
        _fill_rect(buf, w, h, 0, 0, w, h, bg)
        # Dynamic clock/watermark box top-right (can be masked via exclude_rects)
        _fill_rect(buf, w, h, w - 80, 0, 80, 32, ((self.paint_count * 41) & 0xFF, 200, 180))
        if self.vn_scene == 0:
            # Start button (240..400, 230..290)
            _fill_rect(buf, w, h, 240, 230, 160, 60, (220, 180, 40))
            # Load button (240..400, 310..370) brighter if save exists
            has_save = (self.game_dir / "saves" / "slot1.json").is_file()
            _fill_rect(buf, w, h, 240, 310, 160, 60, (80, 210, 140) if has_save else (80, 80, 90))
        elif self.vn_scene == 1:
            # Choice A and Choice B panels
            _fill_rect(buf, w, h, 140, 260, 160, 80, (60, 160, 210))
            _fill_rect(buf, w, h, 340, 260, 160, 80, (210, 90, 130))
        elif self.vn_scene == 2:
            # Save button corner + branch badge
            _fill_rect(buf, w, h, 500, 410, 120, 50, (240, 210, 70))
            _fill_rect(buf, w, h, 100, 120, 120, 120, (230, 120, 200))
        elif self.vn_scene == 3:
            _fill_rect(buf, w, h, 100, 120, 160, 120, (250, 230, 120))
        return bytes(buf)

    def _render_animated(self) -> bytes:
        w, h = self.width, self.height
        buf = bytearray(w * h * 3)
        _fill_rect(buf, w, h, 0, 0, w, h, (20, 24, 34))
        # Static HUD bottom bar (y: 420..480)
        _fill_rect(buf, w, h, 0, h - 60, w, 60, (40, 50, 70))
        # Blinking cursor box at top-right (excluded in masked checks)
        blink = 255 if (self.anim_tick % 2 == 0) else 20
        _fill_rect(buf, w, h, w - 40, 10, 24, 24, (blink, blink, 0))
        # Moving sprite in play area
        if self.mode == "static_only":
            step = 0
        elif self.mode == "never_settles":
            step = self.anim_tick % 10
        else:
            step = min(self.anim_tick, 3)  # moves for 3 steps, then stabilizes!
        sx = 60 + step * 90
        _fill_rect(buf, w, h, sx, 140, 80, 80, (220, 70, 90))
        return bytes(buf)

    def _render_current(self) -> bytes:
        if self.mode == "vn_story":
            return self._render_vn_story()
        if self.mode in ("animated", "never_settles", "static_only"):
            return self._render_animated()
        return self._render_gdi_probe()

    def startup(self) -> None:
        self._append_event(
            {
                "event": "preparing",
                "prefix_dir": str(self.prefix_dir),
                "log_dir": self.log_dir_event_value,
            }
        )
        self._append_event({"event": "launched", "pid": os.getpid()})

        if self.mode == "missing_dll":
            self._append_stderr("err:module:import_dll Library example.dll not found\n")
            self.exit_code = 1
            self.abnormal = True
            self.summary = "game.exe 启动失败，缺少必需的 example.dll"
            self.diagnostics = {
                "schema_version": 1,
                "primary_id": 8,
                "coverage": "partial",
                "dropped_count": 0,
                "events": [
                    {
                        "id": 8,
                        "elapsed_ms": 231,
                        "phase": "guest_load",
                        "source": "wine.loader",
                        "code": "dll_not_found",
                        "severity": "error",
                        "process_role": "game",
                        "guest_pid": 56,
                        "native_code": {"domain": "ntstatus", "value": "0xC0000135"},
                        "details": {"module": "example.dll", "importer": "game.exe"},
                        "evidence": "producer",
                    },
                    {
                        "id": 9,
                        "elapsed_ms": 232,
                        "phase": "guest_load",
                        "source": "wine.loader",
                        "code": "loader_init_failed",
                        "severity": "fatal",
                        "guest_pid": 56,
                        "native_code": {"domain": "ntstatus", "value": "0xC0000135"},
                        "evidence": "producer",
                    },
                    {
                        "id": 10,
                        "elapsed_ms": 407,
                        "phase": "cleanup",
                        "source": "host.disc",
                        "code": "host.disc.unmount_failed",
                        "severity": "error",
                        "evidence": "host",
                    },
                ],
            }
            self.should_exit = True
            return

        if self.mode == "launcher_handoff":
            self.handed_off = True

        if self.mode == "vn_story":
            has_save = (self.game_dir / "saves" / "slot1.json").is_file()
            self._append_stdout(f"VN_TITLE_READY has_save={int(has_save)}\n")
        elif self.mode in ("animated", "never_settles", "static_only"):
            self._append_stdout(f"ANIM_READY mode={self.mode}\n")
        else:
            self._append_stdout(
                f"UMESHU_GDI_PROBE_VERSION=1\nCOMPILE_ARCH={self.compile_arch}\n"
                f"PID={os.getpid()}\nWINDOW_SIZE={self.width}x{self.height}\nGDI_PROBE_READY\n"
            )

        if self.mode == "stale_frame":
            # Pre-bake the initial frame so later captures keep returning stale data.
            self.cached_stale_png = self._render_current()

    def _tile_at(self, x: int, y: int) -> int:
        header_h = min(GDI_HEADER_H, self.height)
        if y < header_h or x < 0 or x >= self.width or y >= self.height:
            return -1
        body_h = max(1, self.height - header_h)
        col = min(3, (x * 4) // max(1, self.width))
        row = min(3, ((y - header_h) * 4) // body_h)
        return row * 4 + col

    def _handle_click(self, x: int, y: int) -> None:
        if self.mode == "drop_click":
            return
        self.click_count += 1
        self.last_click_xy = (x, y)
        self.paint_count += 1
        self.frame_num += 1
        self.generation += 1
        self.presents += 1

        if self.mode == "vn_story":
            if self.vn_scene == 0 and 240 <= x < 400 and 230 <= y < 290:
                self.vn_scene = 1
                self._append_stdout("VN_SCENE=1\n")
            elif self.vn_scene == 0 and 240 <= x < 400 and 310 <= y < 370:
                save_file = self.game_dir / "saves" / "slot1.json"
                if save_file.is_file():
                    saved = json.loads(save_file.read_text(encoding="utf-8"))
                    self.vn_scene = int(saved.get("scene", 2))
                    self.vn_branch = str(saved.get("branch", "B"))
                    self._append_stdout(
                        f"VN_LOADED slot=1 scene={self.vn_scene} branch={self.vn_branch}\n"
                    )
                else:
                    self._append_stdout("VN_LOAD_EMPTY\n")
            elif self.vn_scene == 1 and 340 <= x < 500 and 260 <= y < 340:
                self.vn_scene = 2
                self.vn_branch = "B"
                self._append_stdout("VN_SCENE=2 BRANCH=B\n")
            elif self.vn_scene == 2 and 500 <= x < 620 and 410 <= y < 460:
                save_file = self.game_dir / "saves" / "slot1.json"
                save_file.parent.mkdir(parents=True, exist_ok=True)
                save_file.write_text(
                    json.dumps({"scene": self.vn_scene, "branch": self.vn_branch, "text": self.vn_text}) + "\n",
                    encoding="utf-8",
                )
                self._append_stdout(f"VN_SAVED slot=1 scene={self.vn_scene} branch={self.vn_branch}\n")
            return

        tile = self._tile_at(x, y)
        self.active_tile = tile
        self._append_stdout(f"GDI_PROBE_CLICK tile={tile} x={x} y={y} clicks={self.click_count}\n")

    def _handle_key(self, code: int) -> None:
        self.paint_count += 1
        self.frame_num += 1
        self.generation += 1
        self.presents += 1
        if self.mode == "vn_story":
            if code == VK_S and self.vn_scene == 2:
                save_file = self.game_dir / "saves" / "slot1.json"
                save_file.parent.mkdir(parents=True, exist_ok=True)
                save_file.write_text(
                    json.dumps({"scene": self.vn_scene, "branch": self.vn_branch, "text": self.vn_text}) + "\n",
                    encoding="utf-8",
                )
                self._append_stdout(f"VN_SAVED slot=1 scene={self.vn_scene} branch={self.vn_branch}\n")
            elif code in (VK_SPACE, VK_RETURN) and self.vn_scene == 2:
                self.vn_scene = 3
                self._append_stdout("VN_SCENE=3\n")
            elif code == VK_ESCAPE:
                self._append_stdout(f"VN_EXIT scene={self.vn_scene}\n")
                self.should_exit = True
            return

        if code == VK_SPACE:
            self.active_tile = (self.active_tile + 1) % 16
            if self.mode == "perf_story":
                self._append_stdout(f"PERF_STEP tile={self.active_tile} frame={self.frame_num}\n")
        elif code == VK_ESCAPE:
            self._append_stdout(f"UMESHU_GDI_PROBE_EXIT paints={self.paint_count} clicks={self.click_count}\n")
            self.should_exit = True

    def handle_request(self, req: dict[str, Any]) -> dict[str, Any] | None:
        req_id = req.get("id")
        cmd = req.get("cmd")
        self._record_input_event(req)

        if self.mode == "crash_on_input" and cmd in ("click", "key"):
            self.exit_code = 139
            self.abnormal = True
            self.should_exit = True
            return None

        if self.mode == "corrupt_response" and cmd == "capture":
            _atomic_write_bytes(self.automation_dir / "response.json", b"{not valid json")
            return None

        if self.mode == "wrong_id_response" and cmd == "capture":
            return {"id": (req_id + 999) if isinstance(req_id, int) else 999, "ok": True}

        if self.mode == "permission_blocked" and cmd == "capture":
            return {
                "id": req_id,
                "ok": False,
                "blocked": True,
                "error": "screen_recording_permission_denied",
            }

        if cmd == "click":
            self._handle_click(int(req.get("x", 0)), int(req.get("y", 0)))
            return {"id": req_id, "ok": True}
        if cmd == "move":
            return {"id": req_id, "ok": True}
        if cmd == "mouse_down":
            btn = str(req.get("button", "left"))
            self.held_buttons.add(btn)
            if btn == "left":
                self._handle_click(int(req.get("x", 0)), int(req.get("y", 0)))
            return {"id": req_id, "ok": True}
        if cmd == "mouse_up":
            btn = str(req.get("button", "left"))
            self.held_buttons.discard(btn)
            return {"id": req_id, "ok": True}
        if cmd == "key_down":
            code = int(req.get("code", 0))
            self.held_keys.add(code)
            self._append_stdout(f"MOCK_KEY_DOWN code={code}\n")
            return {"id": req_id, "ok": True}
        if cmd == "key_up":
            code = int(req.get("code", 0))
            self.held_keys.discard(code)
            self._append_stdout(f"MOCK_KEY_UP code={code}\n")
            return {"id": req_id, "ok": True}
        if cmd == "key":
            self._handle_key(int(req.get("code", 0)))
            return {"id": req_id, "ok": True}
        if cmd == "text":
            txt = str(req.get("text", ""))
            self.vn_text += txt
            self._append_stdout(f"MOCK_TEXT={txt}\n")
            self.frame_num += 1
            self.generation += 1
            return {"id": req_id, "ok": True}
        if cmd == "capture":
            frame_path = self.automation_dir / "frame.png"
            if self.mode == "stale_frame" and self.cached_stale_png is not None:
                write_png_rgb(frame_path, self.width, self.height, self.cached_stale_png)
                return {
                    "id": req_id,
                    "ok": True,
                    "frame": 1,
                    "width": self.width,
                    "height": self.height,
                    "generation": 1,
                    "backend": "mock_stale",
                    "colorspace": "sRGB",
                    "capture_layer": "window",
                    "window_id": 1001,
                }
            if self.mode in ("animated", "never_settles", "static_only"):
                rgb = self._render_current()
                self.anim_tick += 1
                self.frame_num += 1
                self.presents += 1
            else:
                rgb = self._render_current()
            write_png_rgb(frame_path, self.width, self.height, rgb)
            return {
                "id": req_id,
                "ok": True,
                "frame": self.frame_num,
                "width": self.width,
                "height": self.height,
                "generation": self.generation,
                "backend": "mock_gdi" if self.mode == "gdi_probe" else f"mock_{self.mode}",
                "colorspace": "sRGB",
                "capture_layer": "compositor",
                "window_id": 1001,
            }
        if cmd == "stats":
            self.audio_samples += 1024 if self.mode in ("animated", "perf_story", "vn_story") else 0
            return {
                "id": req_id,
                "ok": True,
                "frame": self.frame_num,
                "generation": self.generation,
                "presents": self.presents,
                "skipped_frames": 0,
                "wakeups": self.presents + self.click_count,
                "fps": 60.0,
                "audio_samples": self.audio_samples,
                "audio_underruns": self.audio_underruns,
                "held_keys": sorted(self.held_keys),
                "held_buttons": sorted(self.held_buttons),
                "backend": f"mock_{self.mode}",
            }
        if cmd == "stop":
            self.stopped = True
            self.should_exit = True
            return {"id": req_id, "ok": True}
        return {"id": req_id, "ok": False, "error": f"unsupported_cmd:{cmd}"}

    def finalize(self) -> None:
        (self.log_dir / "wineserver-wait.log").write_text("wineserver exited cleanly\n", encoding="utf-8")
        session_report = {
            "session_id": self.session_id,
            "handed_off": self.handed_off,
            "exit_code": self.exit_code,
            "signal": None,
            "stopped": self.stopped,
            "abnormal": self.abnormal,
            "private_server_stopped": True,
            "summary": self.summary,
            "diagnostics": self.diagnostics,
            "game_dir": str(self.game_dir),
            "prefix_dir": str(self.prefix_dir),
            "log_dir": self.log_dir_event_value,
        }
        report_path = self.log_dir / "session-report.json"
        _atomic_write_json(report_path, session_report)
        exited = {
            "event": "exited",
            "session_id": self.session_id,
            "exit_code": self.exit_code,
            "signal": None,
            "stopped": self.stopped,
            "handed_off": self.handed_off,
            "abnormal": self.abnormal,
            "private_server_stopped": True,
            "summary": self.summary,
            "diagnostics": self.diagnostics,
            "report": str(report_path),
        }
        self._append_event(exited)
        _atomic_write_json(self.automation_dir / "result.json", exited)


def run_player(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Mock umeshu-player automation simulator")
    parser.add_argument("--automation", required=True, type=Path)
    parser.add_argument("--game-dir", required=True, type=Path)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--runtime-dir", required=True, type=Path)
    parser.add_argument("--prefix-root", required=True, type=Path)
    parser.add_argument("--arg", action="append", default=[])
    parser.add_argument("--record-inputs", type=Path)
    parser.add_argument("--mock-mode", default=None)
    parser.add_argument("--width", type=int, default=None)
    parser.add_argument("--height", type=int, default=None)
    # Game options such as --width must remain arguments to the guest.
    raw = iter(sys.argv[1:] if argv is None else argv)
    args = parser.parse_args(["--arg=" + next(raw, "") if token == "--arg" else token for token in raw])

    mode = args.mock_mode or os.environ.get("UMESHU_MOCK_MODE") or "gdi_probe"
    width = args.width or int(os.environ.get("UMESHU_MOCK_WIDTH", "640"))
    height = args.height or int(os.environ.get("UMESHU_MOCK_HEIGHT", "480"))
    record_inputs = args.record_inputs is not None
    if record_inputs and args.record_inputs.resolve() != (args.automation / "inputs.ndjson").resolve():
        parser.error("--record-inputs must refer to inputs.ndjson in the run directory")
    session_id = os.environ.get("UMESHU_AUTOMATION_SESSION_ID")

    sim = SimulatedSession(
        automation_dir=args.automation.resolve(),
        game_dir=args.game_dir.resolve(),
        exe=args.exe,
        runtime_dir=args.runtime_dir.resolve(),
        prefix_root=args.prefix_root.resolve(),
        args=args.arg,
        mode=mode,
        width=width,
        height=height,
        record_inputs=record_inputs,
        session_id=session_id,
    )
    sim.startup()

    req_path = sim.automation_dir / "request.json"
    resp_path = sim.automation_dir / "response.json"
    while not sim.should_exit:
        if req_path.is_file():
            raw = req_path.read_text(encoding="utf-8")
            req_path.unlink(missing_ok=True)
            try:
                req = json.loads(raw)
            except json.JSONDecodeError:
                _atomic_write_json(resp_path, {"id": -1, "ok": False, "error": "invalid_request_json"})
                continue
            resp = sim.handle_request(req)
            if resp is not None:
                _atomic_write_json(resp_path, resp)
        else:
            time.sleep(0.005)

    sim.finalize()
    return 0 if not sim.abnormal else (sim.exit_code or 1)


if __name__ == "__main__":
    raise SystemExit(run_player())
