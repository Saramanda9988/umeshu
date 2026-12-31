"""Unit tests for static visual matching, masking, cross-backend diffing, and dynamic motion/stability."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.scenarios.vision import (  # noqa: E402
    ImageRGB,
    MotionTracker,
    StabilityTracker,
    compare_images,
    match_pixel,
    match_pixels,
    match_region_color,
)


def _solid_image(w: int, h: int, rgb: tuple[int, int, int]) -> ImageRGB:
    return ImageRGB(w, h, bytes(rgb) * (w * h))


def _draw_box(img: ImageRGB, rx: int, ry: int, rw: int, rh: int, rgb: tuple[int, int, int]) -> ImageRGB:
    buf = bytearray(img.rgb)
    for y in range(max(0, ry), min(img.height, ry + rh)):
        for x in range(max(0, rx), min(img.width, rx + rw)):
            o = (y * img.width + x) * 3
            buf[o] = rgb[0]
            buf[o + 1] = rgb[1]
            buf[o + 2] = rgb[2]
    return ImageRGB(img.width, img.height, bytes(buf))


class ScenarioVisionTest(unittest.TestCase):
    def test_pixel_and_multi_pixel_matching(self) -> None:
        img = _solid_image(64, 48, (150, 43, 51))
        img = _draw_box(img, 32, 0, 32, 48, (204, 163, 140))

        ok = match_pixel(img, 10, 10, (150, 43, 51))
        self.assertTrue(ok["matched"])
        self.assertEqual(ok["actual"], [150, 43, 51])

        bad = match_pixel(img, 10, 10, (155, 43, 51), tolerance=2)
        self.assertFalse(bad["matched"])
        self.assertEqual(bad["max_channel_diff"], 5)

        tol_ok = match_pixel(img, 10, 10, (155, 43, 51), tolerance=5)
        self.assertTrue(tol_ok["matched"])

        oob = match_pixel(img, 100, 10, (0, 0, 0))
        self.assertFalse(oob["matched"])

        multi = match_pixels(
            img,
            [
                {"xy": [10, 10], "rgb": [150, 43, 51]},
                {"xy": [40, 10], "rgb": [204, 163, 140]},
            ],
        )
        self.assertTrue(multi["matched"])

    def test_header_masking_and_region_color(self) -> None:
        base = _solid_image(640, 120, (20, 40, 60))
        changed_header = _draw_box(base, 0, 0, 640, 48, (250, 10, 10))

        # Unmasked comparison MUST FAIL when header changes
        res_unmasked = compare_images(changed_header, base)
        self.assertFalse(res_unmasked["matched"])
        self.assertGreater(res_unmasked["changed_pixel_ratio"], 0.3)

        # Masked comparison excluding top 48px MUST PASS
        res_masked = compare_images(changed_header, base, exclude_rects=[(0, 0, 640, 48)])
        self.assertTrue(res_masked["matched"])
        self.assertEqual(res_masked["mean_abs_diff"], 0.0)
        self.assertEqual(res_masked["excluded_pixels"], 640 * 48)

        # Region color check with mask
        reg = match_region_color(changed_header, (0, 0, 640, 120), (20, 40, 60), exclude_rects=[(0, 0, 640, 48)])
        self.assertTrue(reg["matched"])

    def test_cross_backend_resize_aspect_key_pixels_and_artifacts(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ref = _draw_box(_solid_image(160, 120, (30, 60, 90)), 40, 30, 80, 60, (200, 100, 50))
            actual_hi = _draw_box(_solid_image(320, 240, (32, 61, 89)), 80, 60, 160, 120, (198, 102, 51))

            # Same-backend mode rejects size mismatch
            strict = compare_images(actual_hi, ref)
            self.assertFalse(strict["matched"])
            self.assertIn("size mismatch", strict["reason"])

            # Cross-backend mode resizes via area filter, checks raw key_pixels, emits heatmap & thumbnail
            diff_png = root / "diff.png"
            thumb_png = root / "thumb.png"
            cross = compare_images(
                actual_hi,
                ref,
                cross_backend=True,
                pixel_tolerance=10.0,
                max_mean_abs_diff=5.0,
                min_psnr_db=35.0,
                max_changed_ratio=0.01,
                key_pixels=[{"xy": [100, 80], "rgb": [200, 100, 50], "tolerance": 5}],
                diff_out=diff_png,
                thumb_out=thumb_png,
            )
            self.assertTrue(cross["matched"], cross)
            self.assertTrue(cross["resampled"])
            self.assertTrue(diff_png.is_file())
            self.assertTrue(thumb_png.is_file())

            # Aspect ratio mismatch must fail even in cross_backend mode
            wrong_aspect = _solid_image(320, 100, (30, 60, 90))
            bad_ar = compare_images(wrong_aspect, ref, cross_backend=True)
            self.assertFalse(bad_ar["matched"])
            self.assertIn("aspect ratio mismatch", bad_ar["reason"])

    def test_dynamic_motion_and_stability_trackers(self) -> None:
        f0 = _draw_box(_solid_image(120, 80, (10, 10, 10)), 10, 20, 20, 20, (250, 50, 50))
        f1 = _draw_box(_solid_image(120, 80, (10, 10, 10)), 40, 20, 20, 20, (250, 50, 50))
        f2 = _draw_box(_solid_image(120, 80, (10, 10, 10)), 70, 20, 20, 20, (250, 50, 50))

        # Motion tracker requires 2 consecutive changes
        mt = MotionTracker(min_changed_ratio=0.01, min_changed_frames=2)
        self.assertFalse(mt.feed(f0)["matched"])
        self.assertFalse(mt.feed(f1)["matched"])
        res = mt.feed(f2)
        self.assertTrue(res["matched"])
        self.assertEqual(res["changed_frames"], 2)

        # Static frames must NOT satisfy motion tracker
        mt_static = MotionTracker(min_changed_ratio=0.01, min_changed_frames=1)
        self.assertFalse(mt_static.feed(f0)["matched"])
        self.assertFalse(mt_static.feed(f0)["matched"])

        # Stability tracker ignores masked blinking cursor
        f2_blink_a = _draw_box(f2, 100, 0, 20, 20, (255, 255, 0))
        f2_blink_b = _draw_box(f2, 100, 0, 20, 20, (0, 0, 0))
        st = StabilityTracker(stable_ms=100.0, exclude_rects=[(100, 0, 20, 20)])
        self.assertFalse(st.feed(f2_blink_a, 1000.0)["matched"])
        self.assertFalse(st.feed(f2_blink_b, 1050.0)["matched"])
        self.assertTrue(st.feed(f2_blink_a, 1120.0)["matched"])

        # Unmasked blinking cursor prevents stability
        st_unmasked = StabilityTracker(stable_ms=100.0)
        self.assertFalse(st_unmasked.feed(f2_blink_a, 1000.0)["matched"])
        self.assertFalse(st_unmasked.feed(f2_blink_b, 1150.0)["matched"])


if __name__ == "__main__":
    unittest.main()
