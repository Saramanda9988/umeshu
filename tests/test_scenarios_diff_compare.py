"""Regression tests for tools/diff_compare.py defects documented in the diagnostics study."""

from __future__ import annotations

import json
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parent.parent / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import diff_compare  # noqa: E402


def _make_solid_png(path: Path, w: int, h: int, rgb: tuple[int, int, int]) -> None:
    diff_compare.write_png_rgb(path, w, h, bytes(rgb) * (w * h))


def _write_custom_png(path: Path, w: int, h: int, color_type: int, raw_rows: bytes, palette: bytes | None = None) -> None:
    ihdr = struct.pack(">IIBBBBB", w, h, 8, color_type, 0, 0, 0)
    out = b"\x89PNG\r\n\x1a\n" + diff_compare._png_chunk(b"IHDR", ihdr)
    if palette is not None:
        out += diff_compare._png_chunk(b"PLTE", palette)
    out += diff_compare._png_chunk(b"IDAT", zlib.compress(raw_rows, 6))
    out += diff_compare._png_chunk(b"IEND", b"")
    path.write_bytes(out)


class DiffCompareDefectsTest(unittest.TestCase):
    def test_main_re_imported_and_capture_failure_returns_nonzero(self) -> None:
        """Regresses missing `import re` NameError and silent exit-0 on failed capture."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            game_dir = root / "My Test Game!"
            game_dir.mkdir()
            (game_dir / "game.exe").write_bytes(b"MZ" + b"\x00" * 128)
            out_dir = root / "report"

            with (
                mock.patch.object(diff_compare, "capture_android_screen", return_value=False),
                mock.patch.object(diff_compare, "collect_android_diagnostics", return_value=[]),
            ):
                rc = diff_compare.main(
                    [
                        "--game-dir",
                        str(game_dir),
                        "--exe",
                        "game.exe",
                        "--skip-windows",
                        "--output-dir",
                        str(out_dir),
                    ]
                )
            self.assertNotEqual(rc, 0, "Failed capture must NOT exit 0")
            self.assertEqual(rc, 1)
            summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["status"], "failed")
            self.assertEqual(summary["checkpoints"][0]["status"], "failed")
            self.assertIsNone(summary["checkpoints"][0]["android_png"])
            self.assertTrue((out_dir / "report.html").is_file())

    def test_both_sides_skipped_returns_error(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "game.exe").write_bytes(b"MZ" + b"\x00" * 64)
            rc = diff_compare.main(["--game-dir", str(root), "--exe", "game.exe", "--skip-windows", "--skip-android"])
            self.assertEqual(rc, 2)

    def test_windows_capture_on_non_windows_reports_blocked_when_android_succeeds(self) -> None:
        if sys.platform == "win32":
            self.skipTest("Non-Windows platform check")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "game.exe").write_bytes(b"MZ" + b"\x00" * 64)
            out_dir = root / "out"

            def fake_android(out_png: Path, serial: str | None = None) -> bool:
                _make_solid_png(out_png, 16, 16, (10, 20, 30))
                return True

            with (
                mock.patch.object(diff_compare, "capture_android_screen", side_effect=fake_android),
                mock.patch.object(diff_compare, "collect_android_diagnostics", return_value=[]),
            ):
                rc = diff_compare.main(["--game-dir", str(root), "--exe", "game.exe", "--output-dir", str(out_dir)])
            self.assertEqual(rc, 2)
            summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["status"], "blocked")

    def test_odd_columns_red_vs_black_1280x4_no_aliasing(self) -> None:
        """Reproduces capture-check.json aliasing defect: 1280x4 black vs odd-columns red."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            w, h = 1280, 4
            black = bytes([0, 0, 0] * (w * h))
            odd_red = bytearray(w * h * 3)
            for y in range(h):
                for x in range(w):
                    if x % 2 == 1:
                        o = (y * w + x) * 3
                        odd_red[o] = 255
            p_black = root / "black.png"
            p_red = root / "odd_red.png"
            diff_native = root / "diff_native.png"
            diff_scaled = root / "diff_scaled.png"
            diff_compare.write_png_rgb(p_black, w, h, black)
            diff_compare.write_png_rgb(p_red, w, h, bytes(odd_red))

            # 1. Native resolution comparison: exact 50% changed pixels!
            m_native = diff_compare.compare_pngs(p_black, p_red, diff_native)
            self.assertEqual(m_native["compare_size"], [1280, 4])
            self.assertAlmostEqual(m_native["changed_pixel_ratio"], 0.5, places=4)
            self.assertAlmostEqual(m_native["mean_abs_diff"], 42.5, places=1)
            self.assertLess(m_native["psnr_db"], 10.0)

            # 2. Downscaled to 640x2 with area-averaging: MUST still detect diff (never 0.0)!
            m_scaled = diff_compare.compare_pngs(p_black, p_red, diff_scaled, max_width=640)
            self.assertEqual(m_scaled["compare_size"], [640, 2])
            self.assertGreater(m_scaled["mean_abs_diff"], 40.0)
            self.assertLess(m_scaled["psnr_db"], 15.0)
            self.assertGreater(m_scaled["changed_pixel_ratio"], 0.9)

    def test_steps_flag_executes_multiple_checkpoints(self) -> None:
        """Verifies `--steps` CLI argument parses checkpoints and captures each."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "game.exe").write_bytes(b"MZ" + b"\x00" * 64)
            steps_file = root / "steps.json"
            steps_file.write_text(
                json.dumps(
                    {
                        "checkpoints": [
                            {"label": "title", "wait": 0.0},
                            {"label": "chapter-1", "wait": 0.0},
                        ]
                    }
                ),
                encoding="utf-8",
            )
            out_dir = root / "out"
            calls: list[str] = []

            def fake_android(out_png: Path, serial: str | None = None) -> bool:
                calls.append(out_png.name)
                _make_solid_png(out_png, 32, 24, (20 * len(calls), 80, 120))
                return True

            with (
                mock.patch.object(diff_compare, "capture_android_screen", side_effect=fake_android),
                mock.patch.object(diff_compare, "collect_android_diagnostics", return_value=[]),
            ):
                rc = diff_compare.main(
                    [
                        "--game-dir",
                        str(root),
                        "--exe",
                        "game.exe",
                        "--skip-windows",
                        "--steps",
                        str(steps_file),
                        "--output-dir",
                        str(out_dir),
                    ]
                )
            self.assertEqual(rc, 0)
            self.assertEqual(calls, ["title-android.png", "chapter-1-android.png"])
            summary = json.loads((out_dir / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(summary["status"], "passed")
            self.assertEqual(len(summary["checkpoints"]), 2)
            self.assertTrue(all(cp["status"] == "passed" for cp in summary["checkpoints"]))

            # Invalid steps file must return exit 2.
            bad_steps = root / "bad.json"
            bad_steps.write_text("{}", encoding="utf-8")
            rc_bad = diff_compare.main(
                ["--game-dir", str(root), "--exe", "game.exe", "--skip-windows", "--steps", str(bad_steps)]
            )
            self.assertEqual(rc_bad, 2)

    def test_png_codec_supports_rgba_grayscale_palette_and_rejects_corrupt(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # RGBA (color_type=6)
            p_rgba = root / "rgba.png"
            _write_custom_png(p_rgba, 2, 1, 6, bytes([0, 10, 20, 30, 255, 40, 50, 60, 128]))
            w, h, rgb = diff_compare.read_png_rgb(p_rgba)
            self.assertEqual((w, h, rgb), (2, 1, bytes([10, 20, 30, 40, 50, 60])))

            # Grayscale (color_type=0)
            p_gray = root / "gray.png"
            _write_custom_png(p_gray, 2, 1, 0, bytes([0, 100, 200]))
            w, h, rgb = diff_compare.read_png_rgb(p_gray)
            self.assertEqual((w, h, rgb), (2, 1, bytes([100, 100, 100, 200, 200, 200])))

            # Indexed palette (color_type=3)
            p_pal = root / "pal.png"
            _write_custom_png(p_pal, 2, 1, 3, bytes([0, 0, 1]), palette=bytes([1, 2, 3, 9, 8, 7]))
            w, h, rgb = diff_compare.read_png_rgb(p_pal)
            self.assertEqual((w, h, rgb), (2, 1, bytes([1, 2, 3, 9, 8, 7])))

            # Corrupt CRC must raise ValueError
            corrupt = bytearray(p_rgba.read_bytes())
            corrupt[-5] ^= 0xFF
            p_bad = root / "bad.png"
            p_bad.write_bytes(bytes(corrupt))
            with self.assertRaises(ValueError):
                diff_compare.read_png_rgb(p_bad)


if __name__ == "__main__":
    unittest.main()
