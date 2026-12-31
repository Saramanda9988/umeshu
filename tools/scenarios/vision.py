"""Pure-stdlib image representation, static matching, cross-backend diffing, and dynamic motion tracking."""

from __future__ import annotations

import hashlib
import math
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

_TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from diff_compare import read_png_rgb, resize_area, write_png_rgb  # noqa: E402

Rect = tuple[int, int, int, int]  # (x, y, w, h)
RGB = tuple[int, int, int]


@dataclass(frozen=True)
class ImageRGB:
    """In-memory 24-bit RGB image."""

    width: int
    height: int
    rgb: bytes

    def __post_init__(self) -> None:
        if self.width <= 0 or self.height <= 0:
            raise ValueError(f"Invalid image size {self.width}x{self.height}")
        if len(self.rgb) != self.width * self.height * 3:
            raise ValueError(
                f"RGB buffer size mismatch: got {len(self.rgb)}, expected {self.width * self.height * 3}"
            )

    @classmethod
    def from_png(cls, path: Path) -> ImageRGB:
        w, h, rgb = read_png_rgb(path)
        return cls(width=w, height=h, rgb=rgb)

    def save_png(self, path: Path) -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        write_png_rgb(path, self.width, self.height, self.rgb)
        return path

    def sha256(self) -> str:
        return hashlib.sha256(self.rgb).hexdigest()

    def pixel(self, x: int, y: int) -> RGB:
        if not (0 <= x < self.width and 0 <= y < self.height):
            raise IndexError(f"Pixel ({x}, {y}) out of bounds for {self.width}x{self.height}")
        o = (y * self.width + x) * 3
        return (self.rgb[o], self.rgb[o + 1], self.rgb[o + 2])

    def crop(self, rect: Rect) -> ImageRGB:
        rx, ry, rw, rh = rect
        if rx < 0 or ry < 0 or rw <= 0 or rh <= 0 or rx + rw > self.width or ry + rh > self.height:
            raise ValueError(f"Crop rect {rect} out of bounds for {self.width}x{self.height}")
        out = bytearray(rw * rh * 3)
        row_bytes = rw * 3
        for y in range(rh):
            src_o = ((ry + y) * self.width + rx) * 3
            dst_o = y * row_bytes
            out[dst_o : dst_o + row_bytes] = self.rgb[src_o : src_o + row_bytes]
        return ImageRGB(width=rw, height=rh, rgb=bytes(out))

    def resize(self, dst_w: int, dst_h: int) -> ImageRGB:
        if dst_w == self.width and dst_h == self.height:
            return self
        return ImageRGB(width=dst_w, height=dst_h, rgb=resize_area(self.width, self.height, self.rgb, dst_w, dst_h))

    def thumbnail(self, max_width: int = 320) -> ImageRGB:
        if self.width <= max_width:
            return self
        dst_h = max(1, round(self.height * max_width / self.width))
        return self.resize(max_width, dst_h)


def _excluded(x: int, y: int, rects: list[Rect]) -> bool:
    for rx, ry, rw, rh in rects:
        if rx <= x < rx + rw and ry <= y < ry + rh:
            return True
    return False


def _translate_excludes(exclude_rects: list[Rect] | None, crop_rect: Rect | None) -> list[Rect]:
    if not exclude_rects:
        return []
    if crop_rect is None:
        return list(exclude_rects)
    cx, cy, cw, ch = crop_rect
    translated: list[Rect] = []
    for rx, ry, rw, rh in exclude_rects:
        x0 = max(cx, rx)
        y0 = max(cy, ry)
        x1 = min(cx + cw, rx + rw)
        y1 = min(cy + ch, ry + rh)
        if x1 > x0 and y1 > y0:
            translated.append((x0 - cx, y0 - cy, x1 - x0, y1 - y0))
    return translated


def _scale_excludes(exclude_rects: list[Rect], src_w: int, src_h: int, dst_w: int, dst_h: int) -> list[Rect]:
    if not exclude_rects or (src_w == dst_w and src_h == dst_h):
        return list(exclude_rects)
    sx = dst_w / src_w
    sy = dst_h / src_h
    scaled: list[Rect] = []
    for rx, ry, rw, rh in exclude_rects:
        x0 = max(0, int(math.floor(rx * sx)))
        y0 = max(0, int(math.floor(ry * sy)))
        x1 = min(dst_w, int(math.ceil((rx + rw) * sx)))
        y1 = min(dst_h, int(math.ceil((ry + rh) * sy)))
        if x1 > x0 and y1 > y0:
            scaled.append((x0, y0, x1 - x0, y1 - y0))
    return scaled


def match_pixel(img: ImageRGB, x: int, y: int, expected: RGB, tolerance: float = 0.0) -> dict[str, Any]:
    if not (0 <= x < img.width and 0 <= y < img.height):
        return {
            "matched": False,
            "xy": [x, y],
            "expected": list(expected),
            "actual": None,
            "error": f"pixel ({x}, {y}) out of bounds for {img.width}x{img.height}",
        }
    actual = img.pixel(x, y)
    diffs = [abs(actual[i] - expected[i]) for i in range(3)]
    max_channel_diff = max(diffs)
    return {
        "matched": max_channel_diff <= tolerance,
        "xy": [x, y],
        "expected": list(expected),
        "actual": list(actual),
        "channel_diffs": diffs,
        "max_channel_diff": max_channel_diff,
        "tolerance": tolerance,
    }


def match_pixels(img: ImageRGB, checks: list[dict[str, Any]], default_tolerance: float = 0.0) -> dict[str, Any]:
    results = []
    all_ok = True
    for item in checks:
        x, y = item["xy"]
        exp = tuple(item["rgb"])
        tol = float(item.get("tolerance", default_tolerance))
        res = match_pixel(img, x, y, exp, tolerance=tol)  # type: ignore[arg-type]
        results.append(res)
        if not res["matched"]:
            all_ok = False
    return {"matched": all_ok, "checks": results}


def match_region_color(
    img: ImageRGB,
    rect: Rect,
    expected: RGB,
    *,
    tolerance: float = 0.0,
    exclude_rects: list[Rect] | None = None,
    max_outlier_ratio: float = 0.0,
) -> dict[str, Any]:
    sub = img.crop(rect)
    excl = _translate_excludes(exclude_rects, rect)
    sum_r = sum_g = sum_b = 0
    compared = 0
    excluded = 0
    outliers = 0
    max_ch_diff = 0
    for y in range(sub.height):
        for x in range(sub.width):
            if excl and _excluded(x, y, excl):
                excluded += 1
                continue
            r, g, b = sub.pixel(x, y)
            sum_r += r
            sum_g += g
            sum_b += b
            compared += 1
            md = max(abs(r - expected[0]), abs(g - expected[1]), abs(b - expected[2]))
            if md > max_ch_diff:
                max_ch_diff = md
            if md > tolerance:
                outliers += 1
    if compared == 0:
        return {"matched": False, "error": "entire region was excluded by mask"}
    mean_rgb = [round(sum_r / compared, 2), round(sum_g / compared, 2), round(sum_b / compared, 2)]
    mean_err = max(abs(mean_rgb[i] - expected[i]) for i in range(3))
    outlier_ratio = outliers / compared
    matched = (mean_err <= tolerance) and (outlier_ratio <= max_outlier_ratio)
    return {
        "matched": matched,
        "rect": list(rect),
        "expected": list(expected),
        "actual_mean_rgb": mean_rgb,
        "max_channel_diff": max_ch_diff,
        "outlier_ratio": round(outlier_ratio, 4),
        "compared_pixels": compared,
        "excluded_pixels": excluded,
        "tolerance": tolerance,
    }


def compare_images(
    actual: ImageRGB,
    reference: ImageRGB,
    *,
    rect: Rect | None = None,
    exclude_rects: list[Rect] | None = None,
    allow_resize: bool = False,
    cross_backend: bool = False,
    max_aspect_diff: float = 0.02,
    pixel_tolerance: float = 20.0,
    max_mean_abs_diff: float = 0.0,
    min_psnr_db: float | None = None,
    max_changed_ratio: float = 0.0,
    key_pixels: list[dict[str, Any]] | None = None,
    diff_out: Path | None = None,
    thumb_out: Path | None = None,
) -> dict[str, Any]:
    """Compare an actual captured frame against a reference image with masking, heatmaps, and thumbnails."""
    src_a = actual.crop(rect) if rect is not None else actual
    src_r = reference.crop(rect) if (rect is not None and reference.width >= rect[0] + rect[2] and reference.height >= rect[1] + rect[3]) else reference
    excl = _translate_excludes(exclude_rects, rect)

    same_size = (src_a.width == src_r.width) and (src_a.height == src_r.height)
    aspect_a = src_a.width / max(1, src_a.height)
    aspect_r = src_r.width / max(1, src_r.height)
    aspect_diff = abs(aspect_a - aspect_r) / max(1e-6, aspect_r)

    if not same_size:
        if not (allow_resize or cross_backend):
            return {
                "matched": False,
                "reason": (
                    f"size mismatch: actual={src_a.width}x{src_a.height} vs "
                    f"reference={src_r.width}x{src_r.height} (resize disallowed for same-backend match)"
                ),
                "actual_size": [src_a.width, src_a.height],
                "reference_size": [src_r.width, src_r.height],
            }
        if aspect_diff > max_aspect_diff:
            return {
                "matched": False,
                "reason": (
                    f"aspect ratio mismatch: actual={aspect_a:.4f} vs reference={aspect_r:.4f} "
                    f"(diff={aspect_diff:.4f} > {max_aspect_diff})"
                ),
                "actual_size": [src_a.width, src_a.height],
                "reference_size": [src_r.width, src_r.height],
                "aspect_diff": round(aspect_diff, 4),
            }
        cmp_w = min(src_a.width, src_r.width)
        cmp_h = min(src_a.height, src_r.height)
        excl = _scale_excludes(excl, src_a.width, src_a.height, cmp_w, cmp_h)
        cmp_a = src_a.resize(cmp_w, cmp_h)
        cmp_r = src_r.resize(cmp_w, cmp_h)
        resampled = True
    else:
        cmp_w, cmp_h = src_a.width, src_a.height
        cmp_a, cmp_r = src_a, src_r
        resampled = False

    compared = 0
    excluded = 0
    abs_err = 0.0
    sq_err = 0.0
    max_abs = 0.0
    hot = 0
    heat = bytearray(cmp_w * cmp_h * 3) if diff_out is not None else None

    for y in range(cmp_h):
        row_o = y * cmp_w
        for x in range(cmp_w):
            o = (row_o + x) * 3
            if excl and _excluded(x, y, excl):
                excluded += 1
                if heat is not None:
                    heat[o] = 32
                    heat[o + 1] = 44
                    heat[o + 2] = 64
                continue
            compared += 1
            dr = abs(cmp_a.rgb[o] - cmp_r.rgb[o])
            dg = abs(cmp_a.rgb[o + 1] - cmp_r.rgb[o + 1])
            db = abs(cmp_a.rgb[o + 2] - cmp_r.rgb[o + 2])
            d = (dr + dg + db) / 3.0
            if d > max_abs:
                max_abs = d
            abs_err += d
            sq_err += (dr * dr + dg * dg + db * db) / 3.0
            if d > pixel_tolerance:
                hot += 1
            if heat is not None:
                heat[o] = min(255, int(d * 3.0))
                heat[o + 1] = min(255, int(max(0.0, d - 40.0) * 2.0))
                heat[o + 2] = 40 if d <= pixel_tolerance else 0

    if compared == 0:
        return {"matched": False, "reason": "no unmasked pixels remaining to compare"}

    mean_abs = abs_err / compared
    mse = sq_err / compared
    psnr = 99.9 if mse < 1e-6 else 10.0 * math.log10((255.0 * 255.0) / mse)
    changed_ratio = hot / compared

    if diff_out is not None and heat is not None:
        ImageRGB(cmp_w, cmp_h, bytes(heat)).save_png(diff_out)
    if thumb_out is not None:
        actual.thumbnail(320).save_png(thumb_out)

    # Key pixels are checked against raw (unscaled) actual image!
    key_pixel_result = None
    key_pixels_ok = True
    if key_pixels:
        key_pixel_result = match_pixels(actual, key_pixels, default_tolerance=pixel_tolerance if cross_backend else 0.0)
        key_pixels_ok = bool(key_pixel_result["matched"])

    reasons: list[str] = []
    if mean_abs > max_mean_abs_diff + 1e-9:
        reasons.append(f"mean_abs_diff {mean_abs:.2f} > {max_mean_abs_diff}")
    if changed_ratio > max_changed_ratio + 1e-9:
        reasons.append(f"changed_pixel_ratio {changed_ratio:.4f} > {max_changed_ratio}")
    if min_psnr_db is not None and psnr + 1e-9 < min_psnr_db:
        reasons.append(f"psnr_db {psnr:.2f} < {min_psnr_db}")
    if not key_pixels_ok:
        reasons.append("key_pixels mismatch")

    return {
        "matched": len(reasons) == 0,
        "reason": "; ".join(reasons) if reasons else None,
        "actual_size": [src_a.width, src_a.height],
        "reference_size": [src_r.width, src_r.height],
        "compare_size": [cmp_w, cmp_h],
        "resampled": resampled,
        "aspect_diff": round(aspect_diff, 4),
        "compared_pixels": compared,
        "excluded_pixels": excluded,
        "mean_abs_diff": round(mean_abs, 3),
        "max_abs_diff": round(max_abs, 3),
        "psnr_db": round(psnr, 2),
        "changed_pixel_ratio": round(changed_ratio, 4),
        "key_pixels": key_pixel_result,
        "diff_png": str(diff_out) if diff_out is not None else None,
        "thumb_png": str(thumb_out) if thumb_out is not None else None,
    }


def measure_frame_diff(
    frame_a: ImageRGB,
    frame_b: ImageRGB,
    *,
    rect: Rect | None = None,
    exclude_rects: list[Rect] | None = None,
    pixel_tolerance: float = 12.0,
) -> dict[str, Any]:
    """Measure pixel delta between two consecutive or baseline frames in an ROI."""
    sub_a = frame_a.crop(rect) if rect is not None else frame_a
    sub_b = frame_b.crop(rect) if rect is not None else frame_b
    excl = _translate_excludes(exclude_rects, rect)
    if sub_a.width != sub_b.width or sub_a.height != sub_b.height:
        cmp_w = min(sub_a.width, sub_b.width)
        cmp_h = min(sub_a.height, sub_b.height)
        excl = _scale_excludes(excl, sub_a.width, sub_a.height, cmp_w, cmp_h)
        sub_a = sub_a.resize(cmp_w, cmp_h)
        sub_b = sub_b.resize(cmp_w, cmp_h)
    compared = 0
    changed = 0
    abs_err = 0.0
    max_diff = 0.0
    for y in range(sub_a.height):
        row = y * sub_a.width
        for x in range(sub_a.width):
            if excl and _excluded(x, y, excl):
                continue
            o = (row + x) * 3
            d = (
                abs(sub_a.rgb[o] - sub_b.rgb[o])
                + abs(sub_a.rgb[o + 1] - sub_b.rgb[o + 1])
                + abs(sub_a.rgb[o + 2] - sub_b.rgb[o + 2])
            ) / 3.0
            compared += 1
            abs_err += d
            if d > max_diff:
                max_diff = d
            if d > pixel_tolerance:
                changed += 1
    denom = max(1, compared)
    return {
        "compared_pixels": compared,
        "changed_pixels": changed,
        "changed_pixel_ratio": round(changed / denom, 4),
        "mean_abs_diff": round(abs_err / denom, 3),
        "max_abs_diff": round(max_diff, 3),
    }


@dataclass
class MotionTracker:
    """Tracks dynamic visual change across one or more frames against baseline / consecutive frames."""

    rect: Rect | None = None
    exclude_rects: list[Rect] = field(default_factory=list)
    min_changed_ratio: float = 0.005
    min_mean_abs_diff: float = 0.5
    pixel_tolerance: float = 12.0
    min_changed_frames: int = 1
    baseline: ImageRGB | None = None
    previous: ImageRGB | None = None
    changed_frames: int = 0
    history: list[dict[str, Any]] = field(default_factory=list)

    def feed(self, img: ImageRGB) -> dict[str, Any]:
        if self.baseline is None:
            self.baseline = img
            self.previous = img
            return {"matched": False, "changed_frames": 0, "reason": "captured baseline"}
        ref = self.previous if self.min_changed_frames > 1 and self.previous is not None else self.baseline
        metrics = measure_frame_diff(
            ref,
            img,
            rect=self.rect,
            exclude_rects=self.exclude_rects,
            pixel_tolerance=self.pixel_tolerance,
        )
        self.previous = img
        is_changed = (
            metrics["changed_pixel_ratio"] >= self.min_changed_ratio
            and metrics["mean_abs_diff"] >= self.min_mean_abs_diff
        )
        if is_changed:
            self.changed_frames += 1
        entry = {**metrics, "is_changed": is_changed, "changed_frames": self.changed_frames}
        self.history.append(entry)
        return {
            "matched": self.changed_frames >= self.min_changed_frames,
            "changed_frames": self.changed_frames,
            "last": entry,
        }


@dataclass
class StabilityTracker:
    """Waits until consecutive frames stay within stability bounds for at least `stable_ms`."""

    stable_ms: float
    rect: Rect | None = None
    exclude_rects: list[Rect] = field(default_factory=list)
    max_changed_ratio: float = 0.001
    max_mean_abs_diff: float = 1.0
    pixel_tolerance: float = 10.0
    previous: ImageRGB | None = None
    stable_since_ms: float | None = None
    stable_samples: int = 0
    last_metrics: dict[str, Any] | None = None

    def feed(self, img: ImageRGB, now_ms: float) -> dict[str, Any]:
        if self.previous is None:
            self.previous = img
            self.stable_since_ms = now_ms
            self.stable_samples = 1
            return {"matched": False, "stable_elapsed_ms": 0.0, "stable_samples": 1}
        metrics = measure_frame_diff(
            self.previous,
            img,
            rect=self.rect,
            exclude_rects=self.exclude_rects,
            pixel_tolerance=self.pixel_tolerance,
        )
        self.previous = img
        self.last_metrics = metrics
        is_stable = (
            metrics["changed_pixel_ratio"] <= self.max_changed_ratio
            and metrics["mean_abs_diff"] <= self.max_mean_abs_diff
        )
        if is_stable:
            if self.stable_since_ms is None:
                self.stable_since_ms = now_ms
            self.stable_samples += 1
        else:
            self.stable_since_ms = now_ms
            self.stable_samples = 1
        elapsed = now_ms - (self.stable_since_ms if self.stable_since_ms is not None else now_ms)
        return {
            "matched": is_stable and self.stable_samples >= 2 and elapsed >= self.stable_ms,
            "stable_elapsed_ms": round(elapsed, 2),
            "stable_samples": self.stable_samples,
            "last": metrics,
        }
