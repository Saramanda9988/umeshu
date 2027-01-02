"""Android runtime layout, reproducibility and decoder memory contract."""

import argparse
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from zipfile import ZIP_STORED, ZipFile


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android


def make_tar(path, entries):
    with tarfile.open(path, "w:xz") as archive:
        for name, payload in entries:
            item = tarfile.TarInfo(name)
            item.size = len(payload)
            archive.addfile(item, io.BytesIO(payload))


class AndroidBundleTests(unittest.TestCase):
    def test_related_modules_and_deterministic_ties(self):
        samples = {"a": {1, 3, 4}, "b": {6, 7}, "c": {1, 3}, "d": set(), "e": set()}
        expected = list(build_android._related_pe_order(samples))
        self.assertEqual(expected[:2], ["a", "c"])
        self.assertEqual(sorted(expected), sorted(samples))
        self.assertEqual(expected, list(build_android._related_pe_order(dict(reversed(samples.items())))))

    def test_sample_count_is_bounded(self):
        blob = b"".join(f"{n:010d}".encode() + b"\x01\x04\0\0" for n in range(9000))
        self.assertEqual(len(build_android._pe_samples(blob)), 8192)

    def test_compressed_tar_roundtrip_and_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "wine.tar.xz"
            shared = b"MZ" + b"shared PE test\0\0" * 50
            entries = {
                "lib/wine/i386-windows/same.dll": shared,
                "lib/wine/i386-windows/twin.dll": shared,
                "lib/wine/aarch64-windows/same.dll": b"MZ" + b"other PE test!\0\0" * 50,
                "share/wine/nls/test.nls": b"nls",
                "share/wine/empty": b"",
            }
            make_tar(archive, entries.items())
            first = list(build_android._wine_bundle_files(archive, tmp))
            make_tar(archive, reversed(entries.items()))
            self.assertEqual(first, list(build_android._wine_bundle_files(archive, tmp)))
            self.assertEqual([name for name, _ in first[:2]], [
                "lib/wine/i386-windows/twin.dll", "lib/wine/i386-windows/same.dll",
            ])
            self.assertEqual(len(first), len(entries))
            self.assertEqual(dict(first), entries)

    def test_duplicate_members_fail_instead_of_overwriting(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "wine.tar.xz"
            make_tar(archive, [("./file", b"one"), ("file", b"two")])
            with self.assertRaisesRegex(RuntimeError, "Duplicate Wine"):
                list(build_android._wine_bundle_files(archive, tmp))

    @unittest.skipUnless(shutil.which("zstd"), "zstd command is required to exercise compression")
    def test_android_window_and_streamable_zip(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            archive = out / "wine.tar.xz"
            member = "lib/wine/i386-windows/test.dll"
            payload = b"MZ" + bytes(9 * 1024 * 1024)
            make_tar(archive, [(member, payload)])
            build_android.runtime_bundle(argparse.Namespace(
                out_dir=out, wine_tar=archive, version="test", prefix_template=None,
                fex_dir=None, dxvk_dir=None, ddraw_dir=None, midi_dir=None,
            ))
            manifest = json.loads((out / "umeshu-runtime-bundle.json").read_bytes())
            frame = out / "umeshu-runtime-bundle.zip.zst"
            self.assertEqual(manifest["size_bytes"], frame.stat().st_size)
            self.assertEqual(manifest["sha256"], hashlib.sha256(frame.read_bytes()).hexdigest())
            decoded = subprocess.check_output(["zstd", "-qdc", "--memory=8MB", frame])
            with ZipFile(io.BytesIO(decoded)) as zf:
                name = "wine/" + member
                self.assertEqual(zf.namelist(), [name])
                self.assertEqual(zf.getinfo(name).compress_type, ZIP_STORED)
                self.assertFalse(zf.getinfo(name).flag_bits & 8)  # no data descriptor
                self.assertEqual(zf.read(name), payload)
