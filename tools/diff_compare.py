#!/usr/bin/env python3
"""Differential Windows vs Android Umeshu visual & behavioral comparison harness.

Launches a game natively on Windows and/or captures checkpoints on a connected
Android phone running LunaBox/Umeshu, replays optional normalized input steps,
computes per-checkpoint visual similarity (PSNR / mean abs diff / diff heatmap),
and emits a standalone side-by-side HTML report under `target/harness/`.

Usage:
    python tools/diff_compare.py --game-dir "D:\\Games\\MyVN" --exe "game.exe" --wait 8
    python tools/diff_compare.py --game-dir "D:\\Games\\MyVN" --steps script.json --serial e6cd69db
"""

from __future__ import annotations

import argparse
import ctypes
import html
import json
import math
import os
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path
from typing import Any

if sys.platform == "win32":
    import ctypes.wintypes as wt
else:
    wt = None  # type: ignore[assignment]

REPO_ROOT = Path(__file__).resolve().parent.parent
HARNESS_DIR = REPO_ROOT / "target" / "harness"


# ---------------------------------------------------------------------------
# Pure-stdlib PNG encoder/decoder (RGB 24-bit) so zero pip packages are needed
# ---------------------------------------------------------------------------

def _png_chunk(tag: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(tag + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)


def write_png_rgb(path: Path, width: int, height: int, rgb: bytes) -> None:
    stride = width * 3
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        rows.extend(rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    raw = b"\x89PNG\r\n\x1a\n"
    raw += _png_chunk(b"IHDR", ihdr)
    raw += _png_chunk(b"IDAT", zlib.compress(bytes(rows), 6))
    raw += _png_chunk(b"IEND", b"")
    path.write_bytes(raw)


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_rgb(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    width = height = bit_depth = color_type = 0
    seen_ihdr = False
    seen_iend = False
    palette: bytes | None = None
    idat = bytearray()
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        tag = data[pos + 4 : pos + 8]
        chunk_end = pos + 8 + length
        if chunk_end + 4 > len(data):
            raise ValueError(f"Truncated PNG chunk {tag!r} in {path}")
        chunk = data[pos + 8 : chunk_end]
        expected_crc = struct.unpack(">I", data[chunk_end : chunk_end + 4])[0]
        actual_crc = zlib.crc32(tag + chunk) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            raise ValueError(f"PNG CRC mismatch in chunk {tag!r} of {path}")
        pos = chunk_end + 4
        if tag == b"IHDR":
            if length != 13:
                raise ValueError(f"Invalid IHDR length {length} in {path}")
            width, height, bit_depth, color_type, comp, flt_m, interlace = struct.unpack(">IIBBBBB", chunk)
            if comp != 0 or flt_m != 0 or interlace != 0:
                raise ValueError(f"Unsupported PNG encoding (comp={comp}, filter={flt_m}, interlace={interlace})")
            seen_ihdr = True
        elif tag == b"PLTE":
            palette = chunk
        elif tag == b"IDAT":
            idat.extend(chunk)
        elif tag == b"IEND":
            seen_iend = True
            break
    if not seen_ihdr or not seen_iend or width <= 0 or height <= 0:
        raise ValueError(f"Incomplete or empty PNG file: {path}")
    if bit_depth != 8 or color_type not in (0, 2, 3, 4, 6):
        raise ValueError(f"Unsupported PNG format ({bit_depth}-bit, color_type={color_type})")
    if color_type == 3 and (palette is None or len(palette) < 3 or len(palette) % 3 != 0):
        raise ValueError(f"Missing or invalid PLTE chunk in indexed PNG: {path}")
    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
    stride = width * bpp
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error as exc:
        raise ValueError(f"Corrupt PNG IDAT stream in {path}: {exc}") from exc
    expected_len = height * (1 + stride)
    if len(raw) < expected_len:
        raise ValueError(f"Truncated PNG image data in {path}: got {len(raw)}, expected {expected_len}")
    prev = bytearray(stride)
    out = bytearray(width * height * 3)
    src = 0
    dst = 0
    for _ in range(height):
        flt = raw[src]
        src += 1
        row = bytearray(raw[src : src + stride])
        src += stride
        if flt == 0:
            pass
        elif flt == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif flt == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif flt == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(a, b, c)) & 0xFF
        else:
            raise ValueError(f"Unsupported PNG filter byte {flt} in {path}")
        prev = row
        if color_type == 2:
            out[dst : dst + width * 3] = row
            dst += width * 3
        elif color_type == 6:
            for x in range(width):
                o = x * 4
                out[dst] = row[o]
                out[dst + 1] = row[o + 1]
                out[dst + 2] = row[o + 2]
                dst += 3
        elif color_type == 0:
            for x in range(width):
                v = row[x]
                out[dst] = v
                out[dst + 1] = v
                out[dst + 2] = v
                dst += 3
        elif color_type == 4:
            for x in range(width):
                v = row[x * 2]
                out[dst] = v
                out[dst + 1] = v
                out[dst + 2] = v
                dst += 3
        else:  # color_type == 3 (indexed)
            assert palette is not None
            max_idx = len(palette) // 3 - 1
            for x in range(width):
                idx = row[x]
                if idx > max_idx:
                    raise ValueError(f"Palette index {idx} out of bounds in {path}")
                po = idx * 3
                out[dst] = palette[po]
                out[dst + 1] = palette[po + 1]
                out[dst + 2] = palette[po + 2]
                dst += 3
    return width, height, bytes(out)


def resize_nearest(w: int, h: int, rgb: bytes, dst_w: int, dst_h: int) -> bytes:
    if dst_w <= 0 or dst_h <= 0:
        raise ValueError(f"Invalid target dimensions: {dst_w}x{dst_h}")
    if w == dst_w and h == dst_h:
        return rgb
    out = bytearray(dst_w * dst_h * 3)
    for dy in range(dst_h):
        sy = min(h - 1, (dy * h) // dst_h)
        srow = sy * w * 3
        drow = dy * dst_w * 3
        for dx in range(dst_w):
            sx = min(w - 1, (dx * w) // dst_w)
            so = srow + sx * 3
            do = drow + dx * 3
            out[do] = rgb[so]
            out[do + 1] = rgb[so + 1]
            out[do + 2] = rgb[so + 2]
    return bytes(out)


def _resample_weights_1d(src_len: int, dst_len: int) -> list[list[tuple[int, float]]]:
    """Build normalized 1D resampling weights (area-average for downscale, bilinear for upscale)."""
    if dst_len <= 0 or src_len <= 0:
        raise ValueError(f"Invalid resampling length: {src_len} -> {dst_len}")
    if dst_len == src_len:
        return [[(i, 1.0)] for i in range(dst_len)]
    table: list[list[tuple[int, float]]] = []
    if dst_len < src_len:
        scale = src_len / dst_len
        for d in range(dst_len):
            start = d * scale
            end = (d + 1) * scale
            i0 = int(math.floor(start))
            i1 = min(src_len, int(math.ceil(end)))
            entries: list[tuple[int, float]] = []
            total = 0.0
            for s in range(i0, i1):
                ov = min(end, s + 1.0) - max(start, float(s))
                if ov > 1e-12:
                    entries.append((s, ov))
                    total += ov
            inv = 1.0 / total if total > 0.0 else 1.0
            table.append([(s, w * inv) for s, w in entries])
    else:
        for d in range(dst_len):
            center = ((d + 0.5) * src_len / dst_len) - 0.5
            i0 = max(0, min(src_len - 1, int(math.floor(center))))
            i1 = min(src_len - 1, i0 + 1)
            frac = max(0.0, min(1.0, center - i0))
            if i0 == i1 or frac <= 1e-12:
                table.append([(i0, 1.0)])
            else:
                table.append([(i0, 1.0 - frac), (i1, frac)])
    return table


def resize_area(w: int, h: int, rgb: bytes, dst_w: int, dst_h: int) -> bytes:
    """Separable area-averaging (downscale) / bilinear (upscale) RGB resampler."""
    if dst_w <= 0 or dst_h <= 0:
        raise ValueError(f"Invalid target dimensions: {dst_w}x{dst_h}")
    if w == dst_w and h == dst_h:
        return rgb
    x_weights = _resample_weights_1d(w, dst_w)
    y_weights = _resample_weights_1d(h, dst_h)

    # Horizontal pass into float buffer (dst_w * h * 3) to avoid rounding drift between axes.
    horiz = [0.0] * (dst_w * h * 3)
    for sy in range(h):
        srow = sy * w * 3
        hrow = sy * dst_w * 3
        for dx, entries in enumerate(x_weights):
            r = g = b = 0.0
            for sx, wt_x in entries:
                so = srow + sx * 3
                r += rgb[so] * wt_x
                g += rgb[so + 1] * wt_x
                b += rgb[so + 2] * wt_x
            ho = hrow + dx * 3
            horiz[ho] = r
            horiz[ho + 1] = g
            horiz[ho + 2] = b

    out = bytearray(dst_w * dst_h * 3)
    for dy, entries in enumerate(y_weights):
        drow = dy * dst_w * 3
        for dx in range(dst_w):
            r = g = b = 0.0
            dx3 = dx * 3
            for sy, wt_y in entries:
                ho = sy * dst_w * 3 + dx3
                r += horiz[ho] * wt_y
                g += horiz[ho + 1] * wt_y
                b += horiz[ho + 2] * wt_y
            do = drow + dx3
            out[do] = max(0, min(255, int(round(r))))
            out[do + 1] = max(0, min(255, int(round(g))))
            out[do + 2] = max(0, min(255, int(round(b))))
    return bytes(out)


def _pixel_excluded(x: int, y: int, rects: list[tuple[int, int, int, int]]) -> bool:
    for rx, ry, rw, rh in rects:
        if rx <= x < rx + rw and ry <= y < ry + rh:
            return True
    return False


def compare_pngs(
    win_png: Path,
    android_png: Path,
    diff_out: Path | None,
    *,
    max_width: int | None = None,
    exclude_rects: list[tuple[int, int, int, int]] | None = None,
    pixel_threshold: float = 20.0,
    resample: str = "area",
) -> dict[str, Any]:
    w1, h1, rgb1 = read_png_rgb(win_png)
    w2, h2, rgb2 = read_png_rgb(android_png)
    same_res = (w1 == w2) and (h1 == h2)

    if same_res and max_width is None:
        cmp_w, cmp_h = w1, h1
        a, b = rgb1, rgb2
    else:
        cap_w = max_width if max_width is not None else min(w1, w2)
        cmp_w = max(1, min(cap_w, w1, w2))
        cmp_h = max(1, round(cmp_w * h1 / max(1, w1)))
        resampler = resize_area if resample != "nearest" else resize_nearest
        a = resampler(w1, h1, rgb1, cmp_w, cmp_h)
        b = resampler(w2, h2, rgb2, cmp_w, cmp_h)

    rects = exclude_rects or []
    total_pixels = cmp_w * cmp_h
    compared = 0
    excluded = 0
    sq_err = 0.0
    abs_err = 0.0
    max_abs = 0.0
    hot_pixels = 0
    heat = bytearray(total_pixels * 3) if diff_out is not None else None

    for y in range(cmp_h):
        row_base = y * cmp_w
        for x in range(cmp_w):
            i = row_base + x
            o = i * 3
            if rects and _pixel_excluded(x, y, rects):
                excluded += 1
                if heat is not None:
                    heat[o] = 32
                    heat[o + 1] = 44
                    heat[o + 2] = 64
                continue
            compared += 1
            dr = abs(a[o] - b[o])
            dg = abs(a[o + 1] - b[o + 1])
            db = abs(a[o + 2] - b[o + 2])
            d = (dr + dg + db) / 3.0
            if d > max_abs:
                max_abs = d
            abs_err += d
            sq_err += (dr * dr + dg * dg + db * db) / 3.0
            if d > pixel_threshold:
                hot_pixels += 1
            if heat is not None:
                heat[o] = min(255, int(d * 3.0))
                heat[o + 1] = min(255, int(max(0.0, d - 40.0) * 2.0))
                heat[o + 2] = 40 if d <= pixel_threshold else 0

    if diff_out is not None and heat is not None:
        diff_out.parent.mkdir(parents=True, exist_ok=True)
        write_png_rgb(diff_out, cmp_w, cmp_h, bytes(heat))

    denom = max(1, compared)
    mse = sq_err / denom
    psnr = 99.9 if mse < 1e-6 else 10.0 * math.log10((255.0 * 255.0) / mse)
    return {
        "windows_size": [w1, h1],
        "android_size": [w2, h2],
        "compare_size": [cmp_w, cmp_h],
        "same_resolution": same_res,
        "resample": "none" if (same_res and max_width is None) else resample,
        "compared_pixels": compared,
        "excluded_pixels": excluded,
        "mean_abs_diff": round(abs_err / denom, 2),
        "max_abs_diff": round(max_abs, 2),
        "psnr_db": round(psnr, 2),
        "changed_pixel_ratio": round(hot_pixels / denom, 4),
    }


# ---------------------------------------------------------------------------
# Windows native window capture (ctypes Win32 GDI)
# ---------------------------------------------------------------------------

def _find_window_for_pid(pid: int) -> int | None:
    if sys.platform != "win32":
        return None
    user32 = ctypes.windll.user32
    found: list[tuple[int, int]] = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def enum_cb(hwnd: int, _lparam: int) -> bool:
        if not user32.IsWindowVisible(hwnd):
            return True
        wpid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value != pid:
            return True
        rect = wt.RECT()
        if user32.GetClientRect(hwnd, ctypes.byref(rect)):
            area = (rect.right - rect.left) * (rect.bottom - rect.top)
            if area >= 64 * 64:
                found.append((area, hwnd))
        return True

    user32.EnumWindows(enum_cb, 0)
    if not found:
        return None
    found.sort(reverse=True)
    return found[0][1]


def capture_windows_hwnd(hwnd: int, out_png: Path) -> bool:
    if sys.platform != "win32":
        return False
    user32 = ctypes.windll.user32
    gdi32 = ctypes.windll.gdi32
    rect = wt.RECT()
    if not user32.GetClientRect(hwnd, ctypes.byref(rect)):
        return False
    w = rect.right - rect.left
    h = rect.bottom - rect.top
    if w <= 0 or h <= 0:
        return False

    hdc_win = user32.GetDC(hwnd)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_win)
    hbmp = gdi32.CreateCompatibleBitmap(hdc_win, w, h)
    old = gdi32.SelectObject(hdc_mem, hbmp)
    # PW_CLIENTONLY (1) | PW_RENDERFULLCONTENT (2) captures D3D/DXGI/OpenGL surfaces on Win10/11.
    ok = user32.PrintWindow(hwnd, hdc_mem, 3)
    if not ok:
        gdi32.BitBlt(hdc_mem, 0, 0, w, h, hdc_win, 0, 0, 0x00CC0020)

    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [
            ("biSize", wt.DWORD),
            ("biWidth", wt.LONG),
            ("biHeight", wt.LONG),
            ("biPlanes", wt.WORD),
            ("biBitCount", wt.WORD),
            ("biCompression", wt.DWORD),
            ("biSizeImage", wt.DWORD),
            ("biXPelsPerMeter", wt.LONG),
            ("biYPelsPerMeter", wt.LONG),
            ("biClrUsed", wt.DWORD),
            ("biClrImportant", wt.DWORD),
        ]

    bmi = BITMAPINFOHEADER()
    bmi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bmi.biWidth = w
    bmi.biHeight = -h  # top-down
    bmi.biPlanes = 1
    bmi.biBitCount = 24
    bmi.biCompression = 0  # BI_RGB

    row_stride = ((w * 3 + 3) // 4) * 4
    buf = ctypes.create_string_buffer(row_stride * h)
    gdi32.GetDIBits(hdc_mem, hbmp, 0, h, buf, ctypes.byref(bmi), 0)

    gdi32.SelectObject(hdc_mem, old)
    gdi32.DeleteObject(hbmp)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(hwnd, hdc_win)

    raw = buf.raw
    rgb = bytearray(w * h * 3)
    for y in range(h):
        srow = y * row_stride
        drow = y * w * 3
        for x in range(w):
            so = srow + x * 3
            do = drow + x * 3
            rgb[do] = raw[so + 2]      # R
            rgb[do + 1] = raw[so + 1]  # G
            rgb[do + 2] = raw[so]      # B
    write_png_rgb(out_png, w, h, bytes(rgb))
    return True


def capture_android_screen(out_png: Path, serial: str | None = None) -> bool:
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(["exec-out", "screencap", "-p"])
    try:
        res = subprocess.run(cmd, capture_output=True, timeout=15)
    except (OSError, subprocess.SubprocessError):
        return False
    if res.returncode != 0 or not res.stdout.startswith(b"\x89PNG"):
        return False
    out_png.write_bytes(res.stdout)
    try:
        read_png_rgb(out_png)
    except ValueError:
        out_png.unlink(missing_ok=True)
        return False
    return True


def collect_android_diagnostics(serial: str | None = None) -> list[str]:
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(["shell", "logcat -d -t 500 | grep -iE 'umeshu|lunabox|avc:.*denied|missingRuntime|err:' | tail -n 60"])
    try:
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
        return [line for line in res.stdout.splitlines() if line.strip()]
    except (OSError, subprocess.SubprocessError):
        return []


def _sanitize_label(label: str, fallback: str) -> str:
    safe = re.sub(r"[^A-Za-z0-9._-]+", "_", label).strip("_")
    return safe or fallback


def load_steps_file(path: Path, default_wait: float) -> list[dict[str, Any]]:
    """Parse a JSON checkpoint/steps file for `--steps`."""
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Failed to load steps file {path}: {exc}") from exc
    if isinstance(raw, dict):
        items = raw.get("checkpoints")
        if items is None:
            items = raw.get("steps")
    elif isinstance(raw, list):
        items = raw
    else:
        items = None
    if not isinstance(items, list) or not items:
        raise ValueError(f"Steps file {path} must contain a non-empty list of checkpoints/steps")
    checkpoints: list[dict[str, Any]] = []
    for idx, item in enumerate(items, start=1):
        if not isinstance(item, dict):
            raise ValueError(f"Step #{idx} in {path} must be a JSON object")
        label = str(item.get("label") or item.get("name") or f"checkpoint-{idx}")
        wait_val = item.get("wait", item.get("wait_s", default_wait if idx == 1 else 0.5))
        if not isinstance(wait_val, (int, float)) or wait_val < 0:
            raise ValueError(f"Step #{idx} ({label}) has invalid wait value: {wait_val!r}")
        exclude_raw = item.get("exclude_rects") or []
        exclude_rects: list[tuple[int, int, int, int]] = []
        for rect in exclude_raw:
            if not (isinstance(rect, list) and len(rect) == 4 and all(isinstance(v, int) for v in rect)):
                raise ValueError(f"Step #{idx} ({label}) has invalid exclude_rect: {rect!r}")
            exclude_rects.append((rect[0], rect[1], rect[2], rect[3]))
        checkpoints.append(
            {
                "label": label,
                "safe_label": _sanitize_label(label, f"checkpoint-{idx}"),
                "wait": float(wait_val),
                "exclude_rects": exclude_rects,
                "actions": item.get("actions") if isinstance(item.get("actions"), list) else [],
            }
        )
    return checkpoints


def render_html_report(report_dir: Path, summary: dict[str, Any]) -> Path:
    rows = []
    for cp in summary["checkpoints"]:
        label = html.escape(str(cp["label"]))
        cp_status = html.escape(str(cp.get("status", "unknown")))
        metrics = cp.get("metrics") or {}
        metrics_html = (
            f"Status: <b>{cp_status}</b> · "
            f"PSNR: <b>{metrics.get('psnr_db', '-')} dB</b> · "
            f"Mean Diff: <b>{metrics.get('mean_abs_diff', '-')}</b> · "
            f"Changed Pixels: <b>{metrics.get('changed_pixel_ratio', 0)*100:.1f}%</b>"
            if metrics
            else f"Status: <b>{cp_status}</b> · Single-side or incomplete capture"
        )
        win_img = f'<img src="{html.escape(cp["windows_png"])}">' if cp.get("windows_png") else "<em>N/A</em>"
        and_img = f'<img src="{html.escape(cp["android_png"])}">' if cp.get("android_png") else "<em>N/A</em>"
        dif_img = f'<img src="{html.escape(cp["diff_png"])}">' if cp.get("diff_png") else "<em>N/A</em>"
        rows.append(
            f"""
            <section class="card">
              <h2>{label}</h2>
              <p class="metrics">{metrics_html}</p>
              <div class="grid">
                <div><h3>Windows Native</h3>{win_img}</div>
                <div><h3>Android Umeshu</h3>{and_img}</div>
                <div><h3>Diff Heatmap</h3>{dif_img}</div>
              </div>
            </section>
            """
        )
    logs_html = html.escape("\n".join(summary.get("android_logs", [])[-40:]))
    game_escaped = html.escape(str(summary["game"]))
    status_escaped = html.escape(str(summary.get("status", "unknown")))
    ts_escaped = html.escape(str(summary["timestamp"]))
    doc = f"""<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <title>Umeshu vs Windows Diff Report - {game_escaped}</title>
  <style>
    body {{ font-family: system-ui, sans-serif; background: #0d1016; color: #e5e7eb; margin: 24px; }}
    .card {{ background: #161b24; border: 1px solid #262e3d; border-radius: 12px; padding: 16px; margin-bottom: 18px; }}
    .grid {{ display: grid; grid-template-columns: repeat(3, 1fr); gap: 12px; }}
    img {{ width: 100%; border-radius: 8px; border: 1px solid #2c3445; background: #000; }}
    .metrics {{ color: #93c5fd; font-size: 14px; }}
    pre {{ background: #0a0c10; padding: 12px; border-radius: 8px; overflow-x: auto; font-size: 12px; }}
  </style>
</head>
<body>
  <h1>Umeshu vs Windows 兼容性对齐报告：{game_escaped}</h1>
  <p>状态：<b>{status_escaped}</b> · 生成时间：{ts_escaped}</p>
  {"".join(rows)}
  <section class="card">
    <h2>Android 日志摘要</h2>
    <pre>{logs_html}</pre>
  </section>
</body>
</html>
"""
    out = report_dir / "report.html"
    out.write_text(doc, encoding="utf-8")
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Side-by-side Windows vs Android Umeshu comparison tool")
    parser.add_argument("--game-dir", required=True, help="Path to the game directory on Windows.")
    parser.add_argument("--exe", default=None, help="Game-relative executable path (auto-detected if omitted).")
    parser.add_argument("--wait", type=float, default=6.0, help="Seconds to wait after launching Windows game (default: 6).")
    parser.add_argument("--steps", type=Path, default=None, help="Optional JSON steps/checkpoints script.")
    parser.add_argument("--serial", default=None, help="Android adb device serial.")
    parser.add_argument("--skip-windows", action="store_true", help="Only capture Android side.")
    parser.add_argument("--skip-android", action="store_true", help="Only capture Windows side.")
    parser.add_argument("--label", default="checkpoint-1", help="Checkpoint label (used when --steps is omitted).")
    parser.add_argument("--max-width", type=int, default=None, help="Optional max comparison width (uses area resampling).")
    parser.add_argument("--output-dir", type=Path, default=None, help="Optional explicit report output directory.")
    args = parser.parse_args(argv)

    if args.skip_windows and args.skip_android:
        print("Cannot specify both --skip-windows and --skip-android.", file=sys.stderr)
        return 2

    game_dir = Path(args.game_dir).resolve()
    exe_rel = args.exe
    if not exe_rel:
        from pc_game_bridge import _find_executables

        exes = _find_executables(game_dir)
        if not exes:
            print(f"No executable found in {game_dir}", file=sys.stderr)
            return 1
        exe_rel = exes[0][1]

    if args.steps is not None:
        try:
            step_defs = load_steps_file(args.steps, args.wait)
        except ValueError as exc:
            print(str(exc), file=sys.stderr)
            return 2
    else:
        step_defs = [
            {
                "label": args.label,
                "safe_label": _sanitize_label(args.label, "checkpoint-1"),
                "wait": float(args.wait),
                "exclude_rects": [],
                "actions": [],
            }
        ]

    ts = time.strftime("%Y%m%d-%H%M%S")
    safe_name = re.sub(r"[^A-Za-z0-9._-]+", "_", game_dir.name).strip("_") or "game"
    report_dir = args.output_dir.resolve() if args.output_dir else (HARNESS_DIR / f"diff-{safe_name}-{ts}")
    report_dir.mkdir(parents=True, exist_ok=True)

    proc: subprocess.Popen[bytes] | None = None
    hwnd: int | None = None
    errors: list[str] = []
    blocked_reasons: list[str] = []
    checkpoints_out: list[dict[str, Any]] = []

    if not args.skip_windows and sys.platform != "win32":
        msg = f"Windows capture requested on non-Windows host ({sys.platform})"
        blocked_reasons.append(msg)
        print(f"[diff] {msg}", file=sys.stderr)

    try:
        if not args.skip_windows and sys.platform == "win32":
            exe_path = game_dir / exe_rel
            print(f"[diff] Launching Windows native: {exe_path}")
            proc = subprocess.Popen([str(exe_path)], cwd=str(exe_path.parent))

        for idx, step in enumerate(step_defs):
            label = step["label"]
            safe_label = step["safe_label"]
            wait_s = step["wait"]
            win_png = report_dir / f"{safe_label}-windows.png"
            and_png = report_dir / f"{safe_label}-android.png"
            diff_png = report_dir / f"{safe_label}-diff.png"

            win_ok = False
            if not args.skip_windows and sys.platform == "win32" and proc is not None:
                deadline = time.monotonic() + max(0.0, wait_s)
                while hwnd is None and time.monotonic() < deadline:
                    hwnd = _find_window_for_pid(proc.pid)
                    if hwnd is not None:
                        break
                    time.sleep(0.2)
                remaining = deadline - time.monotonic()
                if remaining > 0:
                    time.sleep(remaining)
                if hwnd is None:
                    hwnd = _find_window_for_pid(proc.pid)
                if hwnd is not None:
                    win_ok = capture_windows_hwnd(hwnd, win_png)
                    print(f"[diff] [{label}] Windows screenshot: {'OK' if win_ok else 'FAILED'} -> {win_png}")
                else:
                    print(f"[diff] [{label}] Windows game window not found before timeout.", file=sys.stderr)
                if not win_ok:
                    errors.append(f"{label}: windows capture failed")
            elif args.skip_windows and wait_s > 0 and idx > 0:
                time.sleep(wait_s)

            and_ok = False
            if not args.skip_android:
                and_ok = capture_android_screen(and_png, serial=args.serial)
                print(f"[diff] [{label}] Android screenshot: {'OK' if and_ok else 'FAILED'} -> {and_png}")
                if not and_ok:
                    errors.append(f"{label}: android capture failed")

            metrics = None
            if win_ok and and_ok:
                metrics = compare_pngs(
                    win_png,
                    and_png,
                    diff_png,
                    max_width=args.max_width,
                    exclude_rects=step["exclude_rects"] or None,
                )
                print(f"[diff] [{label}] Metrics: {json.dumps(metrics)}")

            win_missing = (not args.skip_windows) and (not win_ok)
            and_missing = (not args.skip_android) and (not and_ok)
            if not win_missing and not and_missing:
                cp_status = "passed"
            elif win_missing and not and_missing and sys.platform != "win32":
                cp_status = "blocked"
            else:
                cp_status = "failed"

            checkpoints_out.append(
                {
                    "label": label,
                    "status": cp_status,
                    "windows_png": win_png.name if win_ok else None,
                    "android_png": and_png.name if and_ok else None,
                    "diff_png": diff_png.name if metrics else None,
                    "metrics": metrics,
                }
            )
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()

    if errors:
        overall_status = "failed"
        exit_code = 1
    elif blocked_reasons:
        overall_status = "blocked"
        exit_code = 2
    else:
        overall_status = "passed"
        exit_code = 0

    summary = {
        "status": overall_status,
        "game": game_dir.name,
        "game_dir": str(game_dir),
        "executable": exe_rel,
        "steps_file": str(args.steps) if args.steps else None,
        "timestamp": ts,
        "errors": errors,
        "blocked_reasons": blocked_reasons,
        "checkpoints": checkpoints_out,
        "android_logs": [] if args.skip_android else collect_android_diagnostics(serial=args.serial),
    }
    (report_dir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    html_path = render_html_report(report_dir, summary)
    print(f"[diff] Report ready ({overall_status}): {html_path}")
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
