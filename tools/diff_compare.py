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
import ctypes.wintypes as wt
import json
import math
import os
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path
from typing import Any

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
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    width = height = bit_depth = color_type = 0
    idat = bytearray()
    while pos < len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        tag = data[pos + 4 : pos + 8]
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            width, height, bit_depth, color_type, _, _, _ = struct.unpack(">IIBBBBB", chunk)
        elif tag == b"IDAT":
            idat.extend(chunk)
        elif tag == b"IEND":
            break
    if bit_depth != 8 or color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG format ({bit_depth}-bit, color_type={color_type})")
    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(bytes(idat))
    prev = bytearray(stride)
    out = bytearray(width * height * 3)
    src = 0
    dst = 0
    for _ in range(height):
        flt = raw[src]
        src += 1
        row = bytearray(raw[src : src + stride])
        src += stride
        if flt == 1:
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
        prev = row
        if bpp == 3:
            out[dst : dst + width * 3] = row
            dst += width * 3
        else:
            for x in range(width):
                o = x * 4
                out[dst] = row[o]
                out[dst + 1] = row[o + 1]
                out[dst + 2] = row[o + 2]
                dst += 3
    return width, height, bytes(out)


def resize_nearest(w: int, h: int, rgb: bytes, dst_w: int, dst_h: int) -> bytes:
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


def compare_pngs(win_png: Path, android_png: Path, diff_out: Path) -> dict[str, Any]:
    w1, h1, rgb1 = read_png_rgb(win_png)
    w2, h2, rgb2 = read_png_rgb(android_png)
    # Normalize to a common 640px-wide comparison grid for fast, resolution-independent diffing.
    cmp_w = min(640, w1, w2)
    cmp_h = max(1, round(cmp_w * h1 / max(1, w1)))
    a = resize_nearest(w1, h1, rgb1, cmp_w, cmp_h)
    b = resize_nearest(w2, h2, rgb2, cmp_w, cmp_h)

    n = cmp_w * cmp_h
    sq_err = 0.0
    abs_err = 0.0
    hot_pixels = 0
    heat = bytearray(n * 3)
    for i in range(n):
        o = i * 3
        dr = abs(a[o] - b[o])
        dg = abs(a[o + 1] - b[o + 1])
        db = abs(a[o + 2] - b[o + 2])
        d = (dr + dg + db) / 3.0
        abs_err += d
        sq_err += (dr * dr + dg * dg + db * db) / 3.0
        if d > 20.0:
            hot_pixels += 1
        heat[o] = min(255, int(d * 3.0))
        heat[o + 1] = min(255, int(max(0.0, d - 40.0) * 2.0))
        heat[o + 2] = 40 if d <= 20.0 else 0
    write_png_rgb(diff_out, cmp_w, cmp_h, bytes(heat))
    mse = sq_err / max(1, n)
    psnr = 99.9 if mse < 1e-6 else 10.0 * math.log10((255.0 * 255.0) / mse)
    return {
        "windows_size": [w1, h1],
        "android_size": [w2, h2],
        "compare_size": [cmp_w, cmp_h],
        "mean_abs_diff": round(abs_err / max(1, n), 2),
        "psnr_db": round(psnr, 2),
        "changed_pixel_ratio": round(hot_pixels / max(1, n), 4),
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
    res = subprocess.run(cmd, capture_output=True, timeout=15)
    if res.returncode != 0 or not res.stdout.startswith(b"\x89PNG"):
        return False
    out_png.write_bytes(res.stdout)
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


def render_html_report(report_dir: Path, summary: dict[str, Any]) -> Path:
    rows = []
    for cp in summary["checkpoints"]:
        label = cp["label"]
        metrics = cp.get("metrics") or {}
        metrics_html = (
            f"PSNR: <b>{metrics.get('psnr_db', '-')} dB</b> · "
            f"Mean Diff: <b>{metrics.get('mean_abs_diff', '-')}</b> · "
            f"Changed Pixels: <b>{metrics.get('changed_pixel_ratio', 0)*100:.1f}%</b>"
            if metrics
            else "Single-side capture"
        )
        win_img = f'<img src="{cp["windows_png"]}">' if cp.get("windows_png") else "<em>N/A</em>"
        and_img = f'<img src="{cp["android_png"]}">' if cp.get("android_png") else "<em>N/A</em>"
        dif_img = f'<img src="{cp["diff_png"]}">' if cp.get("diff_png") else "<em>N/A</em>"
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
    logs_html = "\n".join(summary.get("android_logs", [])[-40:])
    html = f"""<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <title>Umeshu vs Windows Diff Report - {summary['game']}</title>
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
  <h1>Umeshu vs Windows 兼容性对齐报告：{summary['game']}</h1>
  <p>生成时间：{summary['timestamp']}</p>
  {"".join(rows)}
  <section class="card">
    <h2>Android 日志摘要</h2>
    <pre>{logs_html}</pre>
  </section>
</body>
</html>
"""
    out = report_dir / "report.html"
    out.write_text(html, encoding="utf-8")
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Side-by-side Windows vs Android Umeshu comparison tool")
    parser.add_argument("--game-dir", required=True, help="Path to the game directory on Windows.")
    parser.add_argument("--exe", default=None, help="Game-relative executable path (auto-detected if omitted).")
    parser.add_argument("--wait", type=float, default=6.0, help="Seconds to wait after launching Windows game (default: 6).")
    parser.add_argument("--serial", default=None, help="Android adb device serial.")
    parser.add_argument("--skip-windows", action="store_true", help="Only capture Android side.")
    parser.add_argument("--skip-android", action="store_true", help="Only capture Windows side.")
    parser.add_argument("--label", default="checkpoint-1", help="Checkpoint label.")
    args = parser.parse_args(argv)

    game_dir = Path(args.game_dir).resolve()
    exe_rel = args.exe
    if not exe_rel:
        from pc_game_bridge import _find_executables

        exes = _find_executables(game_dir)
        if not exes:
            print(f"No executable found in {game_dir}", file=sys.stderr)
            return 1
        exe_rel = exes[0][1]

    ts = time.strftime("%Y%m%d-%H%M%S")
    safe_name = re.sub(r"[^A-Za-z0-9._-]+", "_", game_dir.name).strip("_") or "game"
    report_dir = HARNESS_DIR / f"diff-{safe_name}-{ts}"
    report_dir.mkdir(parents=True, exist_ok=True)

    win_png = report_dir / f"{args.label}-windows.png"
    and_png = report_dir / f"{args.label}-android.png"
    diff_png = report_dir / f"{args.label}-diff.png"

    win_ok = False
    proc: subprocess.Popen[bytes] | None = None
    if not args.skip_windows and sys.platform == "win32":
        exe_path = game_dir / exe_rel
        print(f"[diff] Launching Windows native: {exe_path}")
        proc = subprocess.Popen([str(exe_path)], cwd=str(exe_path.parent))
        try:
            deadline = time.monotonic() + max(2.0, args.wait)
            hwnd = None
            while time.monotonic() < deadline:
                hwnd = _find_window_for_pid(proc.pid)
                if hwnd is not None:
                    break
                time.sleep(0.3)
            time.sleep(max(1.0, deadline - time.monotonic()))
            if hwnd is None:
                hwnd = _find_window_for_pid(proc.pid)
            if hwnd is not None:
                win_ok = capture_windows_hwnd(hwnd, win_png)
                print(f"[diff] Windows screenshot: {'OK' if win_ok else 'FAILED'} -> {win_png}")
            else:
                print("[diff] Windows game window not found before timeout.", file=sys.stderr)
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()

    and_ok = False
    if not args.skip_android:
        and_ok = capture_android_screen(and_png, serial=args.serial)
        print(f"[diff] Android screenshot: {'OK' if and_ok else 'FAILED'} -> {and_png}")

    metrics = None
    if win_ok and and_ok:
        metrics = compare_pngs(win_png, and_png, diff_png)
        print(f"[diff] Metrics: {json.dumps(metrics)}")

    summary = {
        "game": game_dir.name,
        "game_dir": str(game_dir),
        "executable": exe_rel,
        "timestamp": ts,
        "checkpoints": [
            {
                "label": args.label,
                "windows_png": win_png.name if win_ok else None,
                "android_png": and_png.name if and_ok else None,
                "diff_png": diff_png.name if metrics else None,
                "metrics": metrics,
            }
        ],
        "android_logs": [] if args.skip_android else collect_android_diagnostics(serial=args.serial),
    }
    (report_dir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    html_path = render_html_report(report_dir, summary)
    print(f"[diff] Report ready: {html_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
