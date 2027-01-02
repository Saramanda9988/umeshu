"""Unit tests for tools/prebuilt_store.py (GHCR OCI prebuilt component store)."""

from __future__ import annotations

import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import os
from pathlib import Path
import re
import stat
import sys
import tarfile
import tempfile
import threading
import unittest
from unittest import mock
import urllib.parse

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import prebuilt_store


OCI_TAG_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{0,127}$")


class PrebuiltStoreResolutionTests(unittest.TestCase):
    def test_all_components_resolve_valid_oci_tags(self):
        tags = set()
        for name in prebuilt_store.COMPONENTS:
            info = prebuilt_store.resolve_component(name)
            self.assertEqual(info["component"], name)
            self.assertRegex(info["tag"], OCI_TAG_RE)
            self.assertNotIn(info["tag"], tags)
            tags.add(info["tag"])

    def test_abi_header_changes_propagate_to_exact_dependents(self):
        base = {name: prebuilt_store.resolve_component(name)["tag"] for name in prebuilt_store.COMPONENTS}

        # Changing Android NDK version invalidates Android NDK-built components only.
        ndk_changed = {
            name: prebuilt_store.resolve_component(name, android_ndk="28.0.0")["tag"]
            for name in prebuilt_store.COMPONENTS
        }
        for name in ("turnip-arm64", "zink-arm64", "dxvk-native-arm64", "wine-android-arm64"):
            self.assertNotEqual(base[name], ndk_changed[name], name)
        for name in ("macos-wine", "macos-dxmt", "macos-winemetalgl", "macos-ffmpeg", "cnc-ddraw-x86", "wine-prefix-template"):
            self.assertEqual(base[name], ndk_changed[name], name)

        # Changing llvm-mingw tag invalidates PE/Wine/FEX/DXMT targets, not Mesa/FFmpeg/WineMetalGL.
        mingw_changed = {
            name: prebuilt_store.resolve_component(name, llvm_mingw_tag="20270101")["tag"]
            for name in prebuilt_store.COMPONENTS
        }
        for name in ("dxvk-pe-arm64ec", "fex-pe-arm64", "wine-android-arm64", "wine-prefix-template",
                     "macos-fex-pe", "macos-wine", "macos-dxmt"):
            self.assertNotEqual(base[name], mingw_changed[name], name)
        for name in ("turnip-arm64", "zink-arm64", "macos-winemetalgl", "macos-ffmpeg", "cnc-ddraw-x86"):
            self.assertEqual(base[name], mingw_changed[name], name)

    def test_guest_header_and_ffmpeg_config_tracked_in_inputs(self):
        for name in ("fex-pe-arm64", "macos-fex-pe", "dxvk-native-arm64", "wine-android-arm64", "macos-wine", "macos-dxmt"):
            files = prebuilt_store.resolve_component(name)["inputs"]["files"]
            self.assertIn("crates/umeshu-guest/include/umeshu_guest.h", files, name)

        for name in ("wine-android-arm64", "macos-wine", "macos-ffmpeg"):
            files = prebuilt_store.resolve_component(name)["inputs"]["files"]
            self.assertIn("tools/ffmpeg_config.py", files, name)

    def test_expand_globs_matches_nested_files_under_double_star_across_python_versions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a/b/c").mkdir(parents=True)
            f1 = root / "a/top.h"
            f2 = root / "a/b/c/nested.patch"
            f1.write_text("1")
            f2.write_text("2")
            found = [p.relative_to(root.resolve()).as_posix() for p in prebuilt_store.expand_globs(root, ("a/**",))]
            self.assertEqual(found, ["a/b/c/nested.patch", "a/top.h"])


class PrebuiltStoreFileBackendTests(unittest.TestCase):
    def test_file_backend_round_trip_preserves_symlinks_and_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            store = root / "store"
            src = root / "src"
            out = root / "out"
            (src / "bin").mkdir(parents=True)
            exe = src / "bin/tool"
            exe.write_bytes(b"#!/bin/sh\necho ok\n")
            exe.chmod(0o755)
            (src / "bin/tool-link").symlink_to("tool")
            (src / "data.bin").write_bytes(b"payload-bytes")

            registry = f"file://{store}"
            gh_out = root / "gh_output.txt"

            rc = prebuilt_store.main([
                "--registry", registry,
                "--repo", "owner/umeshu-prebuilt",
                "resolve", "--component", "turnip-arm64", "--check",
                "--github-output", str(gh_out),
            ])
            self.assertEqual(rc, 0)
            self.assertIn("hit_turnip_arm64=false", gh_out.read_text())

            self.assertEqual(
                prebuilt_store.main([
                    "--registry", registry,
                    "--repo", "owner/umeshu-prebuilt",
                    "push", "turnip-arm64", "--src", str(src),
                ]),
                0,
            )

            gh_out.write_text("")
            self.assertEqual(
                prebuilt_store.main([
                    "--registry", registry,
                    "--repo", "owner/umeshu-prebuilt",
                    "resolve", "--component", "turnip-arm64", "--check",
                    "--github-output", str(gh_out),
                ]),
                0,
            )
            self.assertIn("hit_turnip_arm64=true", gh_out.read_text())

            self.assertEqual(
                prebuilt_store.main([
                    "--registry", registry,
                    "--repo", "owner/umeshu-prebuilt",
                    "pull", "turnip-arm64", "--out", str(out),
                ]),
                0,
            )
            self.assertEqual((out / "data.bin").read_bytes(), b"payload-bytes")
            self.assertTrue((out / "bin/tool-link").is_symlink())
            self.assertEqual(os.readlink(out / "bin/tool-link"), "tool")
            self.assertTrue((out / "bin/tool").stat().st_mode & stat.S_IXUSR)

    def test_pull_rejects_corrupted_blob_and_unsafe_tar_members(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            store = root / "store"
            src = root / "src"
            src.mkdir()
            (src / "ok.txt").write_text("good")
            registry = f"file://{store}"

            self.assertEqual(
                prebuilt_store.main([
                    "--registry", registry,
                    "--repo", "owner/umeshu-prebuilt",
                    "push", "zink-arm64", "--src", str(src),
                ]),
                0,
            )
            # Corrupt the archive blob.
            blobs = list((store / "owner/umeshu-prebuilt/blobs").iterdir())
            largest = max(blobs, key=lambda p: p.stat().st_size)
            largest.write_bytes(b"corrupted-data")

            self.assertEqual(
                prebuilt_store.main([
                    "--registry", registry,
                    "--repo", "owner/umeshu-prebuilt",
                    "pull", "zink-arm64", "--out", str(root / "out"),
                ]),
                1,
            )

            # Reject path traversal and escaping symlinks in tar validation.
            bad_tar = root / "bad.tar.gz"
            with tarfile.open(bad_tar, "w:gz") as tf:
                info = tarfile.TarInfo("../escape.txt")
                data = b"x"
                info.size = len(data)
                tf.addfile(info, io.BytesIO(data))
            with self.assertRaisesRegex(prebuilt_store.PrebuiltStoreError, "Unsafe archive member"):
                prebuilt_store._validate_tar_members(bad_tar, "gzip")

            bad_sym = root / "bad_sym.tar.gz"
            with tarfile.open(bad_sym, "w:gz") as tf:
                info = tarfile.TarInfo("sub/link")
                info.type = tarfile.SYMTYPE
                info.linkname = "../../outside"
                tf.addfile(info)
            with self.assertRaisesRegex(prebuilt_store.PrebuiltStoreError, "Escaping symlink"):
                prebuilt_store._validate_tar_members(bad_sym, "gzip")


class PrebuiltStoreMockOciServerTests(unittest.TestCase):
    def test_oci_push_chunked_and_pull_cross_host_redirect_strips_auth(self):
        # GHCR rejects chunked PATCH bodies larger than 4.00 MiB with HTTP 416.
        self.assertLessEqual(prebuilt_store.UPLOAD_CHUNK_BYTES, 4 * 1024 * 1024)
        blobs: dict[str, bytes] = {}
        manifests: dict[str, tuple[bytes, str]] = {}
        uploads: dict[str, bytearray] = {}
        cdn_saw_auth: list[str | None] = []
        patch_count = [0]

        class CdnHandler(BaseHTTPRequestHandler):
            def do_GET(self):
                cdn_saw_auth.append(self.headers.get("Authorization"))
                digest = self.path.lstrip("/")
                data = blobs.get(digest)
                if data is None:
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def log_message(self, *_args):
                pass

        cdn_server = ThreadingHTTPServer(("127.0.0.1", 0), CdnHandler)
        cdn_port = cdn_server.server_address[1]
        cdn_thread = threading.Thread(target=cdn_server.serve_forever, daemon=True)
        cdn_thread.start()

        class RegistryHandler(BaseHTTPRequestHandler):
            def _check_bearer(self) -> bool:
                return self.headers.get("Authorization") == "Bearer mock-oci-bearer"

            def do_GET(self):
                parsed = urllib.parse.urlparse(self.path)
                if parsed.path == "/token":
                    expected = "Basic " + base64.b64encode(b"x-access-token:secret-tok").decode("ascii")
                    if self.headers.get("Authorization") != expected:
                        self.send_response(401)
                        self.end_headers()
                        return
                    body = json.dumps({"token": "mock-oci-bearer"}).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return

                if not self._check_bearer():
                    self.send_response(401)
                    self.end_headers()
                    return

                if "/manifests/" in parsed.path:
                    tag = parsed.path.split("/manifests/", 1)[1]
                    if tag not in manifests:
                        self.send_response(404)
                        self.end_headers()
                        return
                    raw, digest = manifests[tag]
                    self.send_response(200)
                    self.send_header("Content-Type", prebuilt_store.OCI_MANIFEST_MEDIA_TYPE)
                    self.send_header("Docker-Content-Digest", digest)
                    self.send_header("Content-Length", str(len(raw)))
                    self.end_headers()
                    self.wfile.write(raw)
                    return

                if "/blobs/" in parsed.path:
                    digest = parsed.path.split("/blobs/", 1)[1]
                    if digest not in blobs:
                        self.send_response(404)
                        self.end_headers()
                        return
                    # Redirect to separate host:port (localhost vs 127.0.0.1) to simulate CDN.
                    self.send_response(302)
                    self.send_header("Location", f"http://localhost:{cdn_port}/{digest}")
                    self.end_headers()
                    return

                self.send_response(404)
                self.end_headers()

            def do_HEAD(self):
                if not self._check_bearer():
                    self.send_response(401)
                    self.end_headers()
                    return
                parsed = urllib.parse.urlparse(self.path)
                if "/manifests/" in parsed.path:
                    tag = parsed.path.split("/manifests/", 1)[1]
                    if tag in manifests:
                        _, digest = manifests[tag]
                        self.send_response(200)
                        self.send_header("Docker-Content-Digest", digest)
                        self.end_headers()
                        return
                elif "/blobs/" in parsed.path:
                    digest = parsed.path.split("/blobs/", 1)[1]
                    if digest in blobs:
                        self.send_response(200)
                        self.end_headers()
                        return
                self.send_response(404)
                self.end_headers()

            def do_POST(self):
                if not self._check_bearer():
                    self.send_response(401)
                    self.end_headers()
                    return
                uid = str(len(uploads) + 1)
                uploads[uid] = bytearray()
                self.send_response(202)
                self.send_header("Location", f"/v2/saramanda9988/umeshu-prebuilt/blobs/uploads/{uid}")
                self.end_headers()

            def do_PATCH(self):
                if not self._check_bearer():
                    self.send_response(401)
                    self.end_headers()
                    return
                uid = self.path.rsplit("/", 1)[1]
                length = int(self.headers.get("Content-Length", "0"))
                uploads[uid].extend(self.rfile.read(length))
                patch_count[0] += 1
                self.send_response(202)
                self.send_header("Location", f"/v2/saramanda9988/umeshu-prebuilt/blobs/uploads/{uid}")
                self.end_headers()

            def do_PUT(self):
                if not self._check_bearer():
                    self.send_response(401)
                    self.end_headers()
                    return
                parsed = urllib.parse.urlparse(self.path)
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length) if length else b""
                if "/blobs/uploads/" in parsed.path:
                    uid = parsed.path.rsplit("/", 1)[1]
                    qs = urllib.parse.parse_qs(parsed.query)
                    digest = qs["digest"][0]
                    uploads[uid].extend(body)
                    data = bytes(uploads[uid])
                    actual = "sha256:" + hashlib.sha256(data).hexdigest()
                    if actual != digest:
                        self.send_response(400)
                        self.end_headers()
                        return
                    blobs[digest] = data
                    self.send_response(201)
                    self.send_header("Docker-Content-Digest", digest)
                    self.end_headers()
                    return
                if "/manifests/" in parsed.path:
                    tag = parsed.path.split("/manifests/", 1)[1]
                    digest = "sha256:" + hashlib.sha256(body).hexdigest()
                    manifests[tag] = (body, digest)
                    self.send_response(201)
                    self.send_header("Docker-Content-Digest", digest)
                    self.end_headers()
                    return
                self.send_response(404)
                self.end_headers()

            def log_message(self, *_args):
                pass

        reg_server = ThreadingHTTPServer(("127.0.0.1", 0), RegistryHandler)
        reg_port = reg_server.server_address[1]
        reg_thread = threading.Thread(target=reg_server.serve_forever, daemon=True)
        reg_thread.start()

        try:
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                src = root / "src"
                out = root / "out"
                src.mkdir()
                # Create incompressible data larger than chunk size to exercise chunked PATCH.
                payload = os.urandom(64 * 1024)
                (src / "big.bin").write_bytes(payload)

                registry = f"http://127.0.0.1:{reg_port}"
                with mock.patch.object(prebuilt_store, "UPLOAD_CHUNK_BYTES", 16 * 1024):
                    self.assertEqual(
                        prebuilt_store.main([
                            "--registry", registry,
                            "--repo", "saramanda9988/umeshu-prebuilt",
                            "--token", "secret-tok",
                            "exists", "macos-winemetalgl",
                        ]),
                        1,
                    )
                    self.assertEqual(
                        prebuilt_store.main([
                            "--registry", registry,
                            "--repo", "saramanda9988/umeshu-prebuilt",
                            "--token", "secret-tok",
                            "push", "macos-winemetalgl", "--src", str(src),
                        ]),
                        0,
                    )
                    self.assertGreaterEqual(patch_count[0], 2)

                    self.assertEqual(
                        prebuilt_store.main([
                            "--registry", registry,
                            "--repo", "saramanda9988/umeshu-prebuilt",
                            "--token", "secret-tok",
                            "exists", "macos-winemetalgl",
                        ]),
                        0,
                    )
                    self.assertEqual(
                        prebuilt_store.main([
                            "--registry", registry,
                            "--repo", "saramanda9988/umeshu-prebuilt",
                            "--token", "secret-tok",
                            "pull", "macos-winemetalgl", "--out", str(out),
                        ]),
                        0,
                    )
                self.assertEqual((out / "big.bin").read_bytes(), payload)
                self.assertTrue(cdn_saw_auth)
                self.assertTrue(all(auth is None for auth in cdn_saw_auth), cdn_saw_auth)
                # Verify org.opencontainers.image.source annotation links package to repo.
                raw_manifest = next(iter(manifests.values()))[0]
                parsed_manifest = json.loads(raw_manifest.decode("utf-8"))
                self.assertEqual(
                    parsed_manifest["annotations"]["org.opencontainers.image.source"],
                    prebuilt_store.default_source_url(),
                )
        finally:
            reg_server.shutdown()
            reg_server.server_close()
            cdn_server.shutdown()
            cdn_server.server_close()


class PrebuiltWorkflowContractTests(unittest.TestCase):
    def test_every_component_is_pushed_and_pulled_consistently_across_workflows(self):
        wf_dir = ROOT / ".github/workflows"
        shared = (wf_dir / "prebuilt-shared.yml").read_text(encoding="utf-8")
        android = (wf_dir / "prebuilt-android.yml").read_text(encoding="utf-8")
        macos = (wf_dir / "prebuilt-macos.yml").read_text(encoding="utf-8")
        release = (wf_dir / "release.yml").read_text(encoding="utf-8")
        all_prebuilt = "\n".join((shared, android, macos))
        all_pullers = "\n".join((macos, release))

        for name, spec in prebuilt_store.COMPONENTS.items():
            ident = name.replace("-", "_")
            # Matrix-pushed dxvk-pe-* use ${{ matrix.component_name }}, others name the component directly.
            if not name.startswith("dxvk-pe-"):
                self.assertIn(f"prebuilt_store.py push {name}", all_prebuilt, name)
            else:
                self.assertIn(f"component_name: {name}", android, name)
            self.assertIn(f"prebuilt_store.py pull {name}", all_pullers, name)
            self.assertIn(f"tag_{ident}:", all_prebuilt, name)
            self.assertNotIn("handoff-", release)
            self.assertNotIn("handoff-", all_prebuilt)


if __name__ == "__main__":
    unittest.main()
