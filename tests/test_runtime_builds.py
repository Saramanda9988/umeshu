"""Regression coverage for the media and PE component build entry points."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android
import build_macos
from ffmpeg_config import FFMPEG_FLAGS
import upstream


class RuntimeBuildTest(unittest.TestCase):
    def test_macos_ffmpeg_build_uses_pin_and_shared_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / "ffmpeg"
            libs = prefix / "lib"
            libs.mkdir(parents=True)
            for name in ("avformat", "avcodec", "avutil"):
                (libs / f"lib{name}.dylib").touch()

            with (
                mock.patch.object(build_macos, "apple_silicon", return_value=True),
                mock.patch.object(upstream, "prepare_tree") as prepare,
                mock.patch.object(subprocess, "run") as run,
            ):
                build_macos.ffmpeg(argparse.Namespace(out_dir=prefix))
            self.assertEqual(prepare.call_args.args[2], upstream.load_versions()["ffmpeg"]["rev"])
            configure = run.call_args_list[0].args[0]
            self.assertEqual(configure[0], "./configure")
            self.assertIn("--install-name-dir=@loader_path", configure)
            self.assertIn("--arch=aarch64", configure)
            self.assertNotIn("--enable-small", configure)
            self.assertTrue(set(FFMPEG_FLAGS).issubset(configure))

    def test_macos_wine_requires_complete_ffmpeg_prefix_by_default(self):
        self.assertIn(build_macos.WINE_FFMPEG_SETUP, build_macos.WINE_COMMANDS)
        subprocess.run(["sh", "-n"], input=build_macos.WINE_COMMANDS, text=True, check=True)
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / "ffmpeg"

            def configure(**env):
                return subprocess.run(
                    ["sh", "-eu", "-c", build_macos.WINE_FFMPEG_SETUP + 'echo "$media_flags"'],
                    env={"FFMPEG_PREFIX": str(prefix), **env}, capture_output=True, text=True,
                )

            for env in ({}, {"REQUIRE_FFMPEG": "1"}):
                result = configure(**env)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("python3 tools/build_macos.py ffmpeg", result.stderr)
            result = configure(REQUIRE_FFMPEG="0")
            self.assertEqual(result.returncode, 0)
            self.assertIn("WARNING", result.stderr)
            self.assertEqual(result.stdout.strip(), "--without-ffmpeg")

            for lib in ("avutil", "avcodec", "avformat"):
                for name in (f"lib/lib{lib}.dylib", f"lib/pkgconfig/lib{lib}.pc", f"include/lib{lib}/{lib}.h"):
                    path = prefix / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(b"fixture")
            result = configure()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), "--with-ffmpeg --without-gstreamer --with-umeshu-media")
            (prefix / "lib/pkgconfig/libavcodec.pc").write_bytes(b"")
            result = configure()
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("libavcodec.pc", result.stderr)

    def test_macos_check_env_does_not_require_staged_ffmpeg(self):
        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(build_macos, "TARGET", Path(tmp)),
            mock.patch.object(build_macos, "ROOT", Path(tmp)),
            mock.patch.object(build_macos, "apple_silicon", return_value=True),
            mock.patch.object(build_macos, "vulkan_include", return_value=tmp),
            mock.patch.object(build_macos.shutil, "which", return_value="/bin/tool"),
            mock.patch.dict(os.environ, REQUIRE_FFMPEG="1"),
            mock.patch("builtins.print"),
        ):
            wine = Path(tmp) / "upstream/wine"
            wine.mkdir(parents=True)
            (wine / "configure.ac").touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=False)), 0)
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 2)
            (wine / "configure").touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 0)

    def test_macos_bundle_checks_wine_ffmpeg_links_before_replacing_archive(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {}, clear=True):
            root = Path(tmp)
            runtime = root / "runtime"
            display = runtime / "display"
            display.mkdir(parents=True)
            for name in (build_macos.DISPLAY_LIB, build_macos.LAYER_LIB, build_macos.LAYER_JSON):
                (display / name).write_bytes(b"display")
            args = argparse.Namespace(runtime_dir=runtime, out_dir=root, backend=root / "backend",
                                      display_dir=None, version="test", framework=None, player_app=None)
            args.backend.write_bytes(b"backend")
            manifest = root / build_macos.BUNDLE / "manifest.json"
            with mock.patch.object(build_macos, "PLATFORM", root / "platform"):
                with self.assertRaisesRegex(RuntimeError, "Missing Wine runtime"):
                    build_macos.bundle(args)
                self.assertFalse(manifest.exists())
                with mock.patch.dict(os.environ, REQUIRE_FFMPEG="0"):
                    build_macos.bundle(args)
                self.assertEqual(json.loads(manifest.read_text())["components"], ["display"])

                unix = runtime / "wine/lib/wine/aarch64-unix"
                unix.mkdir(parents=True)
                with self.assertRaisesRegex(RuntimeError, "winedmo.so"):
                    build_macos.bundle(args)
                for name in ("winedmo.so", "winegstreamer.so"):
                    (unix / name).write_bytes(b"module")
                libs = ("libavutil.59.dylib", "libavcodec.61.dylib", "libavformat.61.dylib")
                links = "".join(f"\t@loader_path/{lib} (compatibility version 1.0.0)\n" for lib in libs)
                for lib in libs:
                    (unix / lib).write_bytes(b"library")
                with mock.patch.object(subprocess, "check_output", return_value=links) as otool:
                    build_macos.bundle(args)
                    self.assertEqual(json.loads(manifest.read_text())["components"], ["display", "wine"])
                    self.assertEqual([call.args[0][2].name for call in otool.call_args_list],
                                     ["winedmo.so", "winegstreamer.so"])
                    otool.return_value = links.replace("@loader_path/libavcodec", "/opt/libavcodec")
                    with self.assertRaisesRegex(RuntimeError, "relocatable link to libavcodec"):
                        build_macos.bundle(args)
                    otool.return_value = links.replace("libavformat.61", "libavformat.62")
                    with self.assertRaisesRegex(RuntimeError, "libavformat.62.dylib"):
                        build_macos.bundle(args)
                self.assertTrue((root / build_macos.BUNDLE / unix.relative_to(root) / libs[-1]).is_file())

    def test_release_requires_macos_ffmpeg_and_keys_wine_caches_by_shared_config(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        desktop = release.split("\n  desktop-backend:", 1)[1].split("\n  fex-pe-arm64:", 1)[0]
        self.assertIn('REQUIRE_FFMPEG: "1"', desktop)
        steps = ["python3 tools/build_macos.py ffmpeg", "python3 tools/build_macos.py wine-plan",
                 "sh target/macos-build/scripts/build_wine_macos.sh", "python3 tools/build_macos.py bundle"]
        positions = [desktop.index(step) for step in steps]
        self.assertEqual(positions, sorted(positions))
        self.assertRegex(release, r"WINE_BUILD_HASH: .*hashFiles\(.*'tools/ffmpeg_config.py'")
        self.assertIn('"wine_build_hash": os.environ["WINE_BUILD_HASH"]', release)
        self.assertIn("wine_build_hash: ${{ steps.meta.outputs.wine_build_hash }}", release)
        for cache in ("wine-ccache", "wine-jnilibs", "wine-pe-archive"):
            keys = re.findall(rf"^ +(?:key: )?({cache}-.*)$", release, re.MULTILINE)
            self.assertEqual(len(keys), 3, cache)
            for key in keys:
                self.assertIn("needs.prepare.outputs.wine_build_hash", key)

    def test_pe_commands_and_complete_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            parser = argparse.ArgumentParser()
            build_android.add_pe_commands(parser.add_subparsers(), stage)
            for arch in ("x32", "x64", "arm64ec"):
                args = parser.parse_args(["dxvk", "--arch", arch])
                self.assertIs(args.run, build_android.dxvk)
                dlls = args.out_dir / args.arch
                dlls.mkdir(parents=True)
                for name in ("d3d8", "d3d9", "d3d10", "d3d10_1", "d3d10core", "d3d11", "dxgi"):
                    (dlls / (name + ".dll")).write_bytes(b"PE fixture")
                build_android.verify_dxvk_pe_set(dlls)
                for name in ("d3d8.dll", "d3d10.dll", "d3d10_1.dll"):
                    dll = dlls / name
                    dll.rename(dll.with_suffix(".missing"))
                    with self.assertRaisesRegex(RuntimeError, name):
                        build_android.verify_dxvk_pe_set(dlls)
                    dll.with_suffix(".missing").rename(dll)
            args = parser.parse_args(["cnc-ddraw"])
            self.assertIs(args.run, build_android.cnc_ddraw)
            self.assertEqual(args.out_dir, stage / "cnc-ddraw")

    def test_cnc_ddraw_patch_series_is_repeatable(self):
        checkout = upstream.UPSTREAM / "src/cnc-ddraw"
        if not (checkout / ".git").is_dir():
            self.skipTest("pinned cnc-ddraw checkout unavailable")
        rev = upstream.load_versions()["cnc-ddraw"]["rev"]
        series = upstream.patches("cnc-ddraw")
        self.assertTrue(series)
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "cnc-ddraw"
            for _ in range(2):
                upstream.prepare_tree(dest, checkout, rev, series)
                self.assertIn("DDCAPS_READSCANLINE", (dest / "src/dd.c").read_text())


if __name__ == "__main__":
    unittest.main()
