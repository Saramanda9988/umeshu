#!/usr/bin/env python3
"""PC-side read-only game library & HTTP Range block streaming server for LunaBox + Umeshu.

Exposes one or more Windows game directories over USB (`adb reverse tcp:17321 tcp:17321`)
or LAN Wi-Fi so an unrooted Android phone can run 10 GB+ games with <200 MB of local
sparse-file cache, without copying games onto the phone.

Usage:
    python tools/pc_game_bridge.py --root "D:\\Games" --adb-reverse
    python tools/pc_game_bridge.py --root "D:\\Games\\Fate" --port 17321
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import socket
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any
from urllib.parse import unquote, urlparse

DEFAULT_PORT = 17321
SMALL_FILE_THRESHOLD = 8 * 1024 * 1024  # 8 MiB: eager download vs sparse on-demand

_SKIP_EXE_TOKENS = (
    "unins",
    "uninst",
    "setup",
    "install",
    "redist",
    "vcredist",
    "dxsetup",
    "directx",
    "crash",
    "reporter",
    "updater",
    "update",
    "config",
    "setting",
    "設定",
    "设置",
    "autorun",
    "7za",
    "createdump",
    "launcher_helper",
    "unitycrashhandler",
    "ue4prereq",
)

_IMAGE_EXTS = (".jpg", ".jpeg", ".png", ".webp")
_EAGER_ALWAYS_EXTS = (
    ".exe",
    ".dll",
    ".so",
    ".sys",
    ".ocx",
    ".drv",
    ".ax",
    ".asi",
    ".flt",
    ".ini",
    ".cfg",
    ".json",
    ".xml",
    ".ttf",
    ".otf",
    ".ttc",
)
_RANGE_RE = re.compile(r"^bytes=(\d*)-(\d*)$")


def _should_be_sparse(path: Path, size: int, small_threshold: int) -> bool:
    if size <= small_threshold:
        return False
    return path.suffix.lower() not in _EAGER_ALWAYS_EXTS


@dataclass
class GameEntry:
    id: str
    name: str
    root_dir: Path
    primary_executable: str
    total_bytes: int
    small_bytes: int
    file_count: int
    sparse_count: int
    cover_path: Path | None = None

    def to_summary(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "name": self.name,
            "primary_executable": self.primary_executable,
            "total_bytes": self.total_bytes,
            "small_bytes": self.small_bytes,
            "file_count": self.file_count,
            "sparse_count": self.sparse_count,
            "has_cover": self.cover_path is not None,
            "pc_path": str(self.root_dir),
        }


def _score_exe(rel_posix: str, size: int) -> int:
    name = rel_posix.rsplit("/", 1)[-1].lower()
    depth = rel_posix.count("/")
    score = 100 - depth * 25
    if any(tok in name for tok in _SKIP_EXE_TOKENS):
        score -= 120
    if size >= 256 * 1024:
        score += 20
    if name in ("game.exe", "start.exe", "main.exe", "bgi.exe", "siglusengine.exe"):
        score += 30
    return score


def _find_executables(game_dir: Path, max_depth: int = 2) -> list[tuple[int, str]]:
    candidates: list[tuple[int, str]] = []
    base_parts = len(game_dir.parts)
    for dirpath, dirnames, filenames in os.walk(game_dir):
        cur = Path(dirpath)
        depth = len(cur.parts) - base_parts
        if depth >= max_depth:
            dirnames[:] = []
        else:
            dirnames[:] = [
                d for d in dirnames if not d.startswith(".") and d.lower() not in ("__pycache__", "$recycle.bin")
            ]
        for fn in filenames:
            if fn.lower().endswith(".exe"):
                full = cur / fn
                try:
                    size = full.stat().st_size
                except OSError:
                    continue
                rel = full.relative_to(game_dir).as_posix()
                candidates.append((_score_exe(rel, size), rel))
    candidates.sort(key=lambda item: (-item[0], item[1].lower()))
    return candidates


def _find_cover(game_dir: Path) -> Path | None:
    preferred = ("cover", "folder", "poster", "icon", "banner")
    try:
        entries = list(game_dir.iterdir())
    except OSError:
        return None
    for stem in preferred:
        for p in entries:
            if p.is_file() and p.stem.lower() == stem and p.suffix.lower() in _IMAGE_EXTS:
                return p
    return None


def _scan_game_dir(game_dir: Path, small_threshold: int) -> GameEntry | None:
    exes = _find_executables(game_dir)
    if not exes:
        return None
    primary = exes[0][1]
    total_bytes = 0
    small_bytes = 0
    file_count = 0
    sparse_count = 0
    for dirpath, dirnames, filenames in os.walk(game_dir):
        dirnames[:] = [d for d in dirnames if not d.startswith(".")]
        for fn in filenames:
            if fn.startswith("."):
                continue
            p = Path(dirpath) / fn
            try:
                st = p.stat()
            except OSError:
                continue
            if not p.is_file():
                continue
            file_count += 1
            total_bytes += st.st_size
            if _should_be_sparse(p, st.st_size, small_threshold):
                sparse_count += 1
            else:
                small_bytes += st.st_size

    resolved = game_dir.resolve()
    game_id = hashlib.sha1(str(resolved).lower().encode("utf-8")).hexdigest()[:16]
    return GameEntry(
        id=game_id,
        name=resolved.name,
        root_dir=resolved,
        primary_executable=primary,
        total_bytes=total_bytes,
        small_bytes=small_bytes,
        file_count=file_count,
        sparse_count=sparse_count,
        cover_path=_find_cover(resolved),
    )


class GameLibraryIndex:
    def __init__(self, roots: list[Path], small_threshold: int = SMALL_FILE_THRESHOLD) -> None:
        self.roots = [r.resolve() for r in roots]
        self.small_threshold = small_threshold
        self._lock = threading.RLock()
        self._games: dict[str, GameEntry] = {}
        self.stats = {"range_requests": 0, "full_requests": 0, "bytes_sent": 0}
        self.refresh()

    def refresh(self) -> list[GameEntry]:
        found: dict[str, GameEntry] = {}
        for root in self.roots:
            if not root.is_dir():
                continue
            # If root itself directly contains a top-level .exe, treat it as a single game.
            direct_exes = [
                p for p in root.iterdir() if p.is_file() and p.suffix.lower() == ".exe"
            ]
            if direct_exes:
                entry = _scan_game_dir(root, self.small_threshold)
                if entry:
                    found[entry.id] = entry
                continue
            # Otherwise scan immediate child directories as individual games.
            for child in sorted(root.iterdir(), key=lambda p: p.name.lower()):
                if not child.is_dir() or child.name.startswith("."):
                    continue
                entry = _scan_game_dir(child, self.small_threshold)
                if entry:
                    found[entry.id] = entry
        with self._lock:
            self._games = found
            return list(self._games.values())

    def list_games(self) -> list[GameEntry]:
        with self._lock:
            return sorted(self._games.values(), key=lambda g: g.name.lower())

    def get(self, game_id: str) -> GameEntry | None:
        with self._lock:
            return self._games.get(game_id)

    def build_manifest(self, entry: GameEntry) -> dict[str, Any]:
        dirs: list[str] = []
        files: list[dict[str, Any]] = []
        root = entry.root_dir
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = sorted(d for d in dirnames if not d.startswith("."))
            cur = Path(dirpath)
            if cur != root:
                dirs.append(cur.relative_to(root).as_posix())
            for fn in sorted(filenames):
                if fn.startswith("."):
                    continue
                full = cur / fn
                try:
                    st = full.stat()
                except OSError:
                    continue
                if not full.is_file():
                    continue
                files.append(
                    {
                        "path": full.relative_to(root).as_posix(),
                        "size": st.st_size,
                        "mtime_ns": st.st_mtime_ns,
                        "sparse": _should_be_sparse(full, st.st_size, self.small_threshold),
                    }
                )
        return {
            "schema_version": 1,
            "game": entry.to_summary(),
            "small_file_threshold": self.small_threshold,
            "dirs": dirs,
            "files": files,
        }

    def resolve_file(self, entry: GameEntry, rel_path: str) -> Path | None:
        cleaned = rel_path.replace("\\", "/").lstrip("/")
        if not cleaned or "\x00" in cleaned:
            return None
        parts = cleaned.split("/")
        if any(part in ("", ".", "..") for part in parts):
            return None
        candidate = (entry.root_dir / Path(*parts)).resolve()
        try:
            candidate.relative_to(entry.root_dir)
        except ValueError:
            return None
        if not candidate.is_file():
            return None
        return candidate

    def record_transfer(self, *, is_range: bool, nbytes: int) -> None:
        with self._lock:
            if is_range:
                self.stats["range_requests"] += 1
            else:
                self.stats["full_requests"] += 1
            self.stats["bytes_sent"] += nbytes


def _detect_lan_ips() -> list[str]:
    ips: list[str] = []
    try:
        # Non-routed UDP connect reveals the preferred outbound LAN IP.
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("10.255.255.255", 1))
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127."):
                ips.append(ip)
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip and not ip.startswith("127.") and ip not in ips:
                ips.append(ip)
    except OSError:
        pass
    return ips


def _make_handler(index: GameLibraryIndex, port: int) -> type[BaseHTTPRequestHandler]:
    class BridgeHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, format: str, *args: Any) -> None:
            # Keep Range chunk chatter quiet unless verbose; log control requests.
            path = getattr(self, "path", "")
            if "/file/" in path:
                return
            sys.stderr.write(f"[pc-bridge] {self.address_string()} - {format % args}\n")

        def _send_json(self, payload: dict[str, Any], status: int = HTTPStatus.OK) -> None:
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_HEAD(self) -> None:
            self._handle()

        def do_GET(self) -> None:
            self._handle()

        def do_POST(self) -> None:
            parsed = urlparse(self.path)
            if parsed.path == "/api/v1/refresh":
                games = index.refresh()
                self._send_json({"ok": True, "count": len(games)})
                return
            self._send_json({"error": "not_found"}, HTTPStatus.NOT_FOUND)

        def _handle(self) -> None:
            parsed = urlparse(self.path)
            path = parsed.path

            if path == "/api/v1/health":
                with index._lock:
                    stats = dict(index.stats)
                self._send_json(
                    {
                        "ok": True,
                        "server": "umeshu-pc-bridge",
                        "version": 1,
                        "host": socket.gethostname(),
                        "port": port,
                        "lan_ips": _detect_lan_ips(),
                        "roots": [str(r) for r in index.roots],
                        "game_count": len(index.list_games()),
                        "stats": stats,
                    }
                )
                return

            if path == "/api/v1/games":
                self._send_json(
                    {
                        "schema_version": 1,
                        "games": [g.to_summary() for g in index.list_games()],
                    }
                )
                return

            if path.startswith("/api/v1/games/"):
                rest = path[len("/api/v1/games/") :]
                parts = rest.split("/", 1)
                game_id = parts[0]
                sub = parts[1] if len(parts) > 1 else ""
                entry = index.get(game_id)
                if entry is None:
                    self._send_json({"error": "game_not_found"}, HTTPStatus.NOT_FOUND)
                    return

                if sub == "manifest":
                    self._send_json(index.build_manifest(entry))
                    return

                if sub == "cover":
                    if entry.cover_path is None or not entry.cover_path.is_file():
                        self._send_json({"error": "no_cover"}, HTTPStatus.NOT_FOUND)
                        return
                    self._serve_file(entry.cover_path)
                    return

                if sub.startswith("file/"):
                    rel_raw = unquote(sub[len("file/") :])
                    target = index.resolve_file(entry, rel_raw)
                    if target is None:
                        self._send_json({"error": "file_not_found"}, HTTPStatus.NOT_FOUND)
                        return
                    self._serve_file(target)
                    return

            self._send_json({"error": "not_found"}, HTTPStatus.NOT_FOUND)

        def _serve_file(self, target: Path) -> None:
            try:
                file_size = target.stat().st_size
            except OSError:
                self._send_json({"error": "stat_failed"}, HTTPStatus.NOT_FOUND)
                return

            range_hdr = self.headers.get("Range")
            if range_hdr:
                match = _RANGE_RE.match(range_hdr.strip())
                if not match:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", f"bytes */{file_size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                start_s, end_s = match.group(1), match.group(2)
                if file_size == 0:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", "bytes */0")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if start_s == "" and end_s != "":
                    suffix = int(end_s)
                    start = max(0, file_size - suffix)
                    end = file_size - 1
                else:
                    start = int(start_s) if start_s else 0
                    end = int(end_s) if end_s else file_size - 1
                if start >= file_size or end < start:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", f"bytes */{file_size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                end = min(end, file_size - 1)
                length = end - start + 1
                self.send_response(HTTPStatus.PARTIAL_CONTENT)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
                self.send_header("Content-Length", str(length))
                self.end_headers()
                if self.command != "HEAD":
                    self._stream_range(target, start, length, is_range=True)
                return

            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(file_size))
            self.end_headers()
            if self.command != "HEAD":
                self._stream_range(target, 0, file_size, is_range=False)

        def _stream_range(self, target: Path, offset: int, length: int, *, is_range: bool) -> None:
            remaining = length
            sent = 0
            try:
                with target.open("rb") as fh:
                    if offset:
                        fh.seek(offset)
                    while remaining > 0:
                        chunk = fh.read(min(262144, remaining))
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                        remaining -= len(chunk)
                        sent += len(chunk)
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                pass
            finally:
                if sent:
                    index.record_transfer(is_range=is_range, nbytes=sent)

    return BridgeHandler


def setup_adb_reverse(port: int, serial: str | None = None) -> bool:
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(["reverse", f"tcp:{port}", f"tcp:{port}"])
    try:
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=10)
        if res.returncode == 0:
            return True
        sys.stderr.write(f"[pc-bridge] adb reverse warning: {res.stderr.strip() or res.stdout.strip()}\n")
        return False
    except (OSError, subprocess.SubprocessError) as exc:
        sys.stderr.write(f"[pc-bridge] adb reverse skipped: {exc}\n")
        return False


def create_server(
    roots: list[Path],
    host: str = "0.0.0.0",
    port: int = DEFAULT_PORT,
    small_threshold: int = SMALL_FILE_THRESHOLD,
) -> tuple[ThreadingHTTPServer, GameLibraryIndex]:
    index = GameLibraryIndex(roots, small_threshold=small_threshold)
    handler = _make_handler(index, port)
    server = ThreadingHTTPServer((host, port), handler)
    server.daemon_threads = True
    return server, index


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Umeshu PC Game Bridge (USB adb reverse + LAN HTTP Range)")
    parser.add_argument(
        "--root",
        action="append",
        required=True,
        help="Game folder or parent folder containing multiple games (repeatable).",
    )
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0).")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"Listen port (default: {DEFAULT_PORT}).")
    parser.add_argument(
        "--small-threshold-mb",
        type=int,
        default=8,
        help="Files <= this size (MiB) are downloaded eagerly; larger files use sparse block streaming (default: 8).",
    )
    parser.add_argument(
        "--adb-reverse",
        action="store_true",
        help="Automatically run `adb reverse tcp:<port> tcp:<port>` for Type-C direct connection.",
    )
    parser.add_argument("--serial", default=None, help="Optional adb device serial.")
    args = parser.parse_args(argv)

    roots = [Path(r) for r in args.root]
    server, index = create_server(
        roots,
        host=args.host,
        port=args.port,
        small_threshold=max(1, args.small_threshold_mb) * 1024 * 1024,
    )
    actual_port = server.server_address[1]
    if args.adb_reverse:
        ok = setup_adb_reverse(actual_port, serial=args.serial)
        print(f"ADB reverse (Type-C): {'OK -> http://127.0.0.1:' + str(actual_port) if ok else 'not connected (retry when phone is plugged in)'}")

    lan_ips = _detect_lan_ips()
    print(f"Umeshu PC Game Bridge listening on {args.host}:{actual_port}")
    for ip in lan_ips:
        print(f"  LAN URL:    http://{ip}:{actual_port}")
    print(f"  USB URL:    http://127.0.0.1:{actual_port}  (requires `adb reverse tcp:{actual_port} tcp:{actual_port}`)")
    games = index.list_games()
    print(f"Indexed {len(games)} game(s):")
    for g in games:
        print(
            f"  - [{g.id}] {g.name} ({g.primary_executable}, "
            f"total={g.total_bytes / 1e6:.1f} MB, small={g.small_bytes / 1e6:.1f} MB, sparse={g.sparse_count})"
        )
    print("Press Ctrl+C to stop.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping PC Game Bridge...")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
