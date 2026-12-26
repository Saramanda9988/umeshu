"""Regression coverage for the media and PE component build entry points."""
import argparse
from pathlib import Path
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
