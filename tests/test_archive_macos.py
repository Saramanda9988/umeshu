"""Desktop archive compression, executable/link integrity and release handoff."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import archive_macos as archive
from build_macos import BUNDLE


class DesktopArchiveTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.bundle = self.root / BUNDLE
        target = self.bundle / "frameworks/UmeshuRuntime.framework/Versions/A"
        target.mkdir(parents=True)
        (target.parent / "Current").symlink_to("A")
        self.executable = target / "UmeshuRuntime"
        self.executable.write_bytes(b"framework")
        self.executable.chmod(0o755)
        (self.bundle / "manifest.json").write_text('{"target":"arm64-apple-darwin"}')
        self.out = self.root / "desktop.tar.xz"

    def check_format(self, fmt, magic):
        output = self.out.with_suffix("." + fmt)
        with mock.patch.object(archive.build_macos, "verify_bundle_codesign") as check:
            archive.pack(self.bundle, output, fmt)
            check.assert_called_once()
            self.assertNotEqual(check.call_args.args[0], self.bundle)
        self.assertTrue(output.read_bytes().startswith(magic))
        if fmt == "zst":
            subprocess.run(["zstd", "-q", "-d", output, "-o", self.root / "plain.tar"], check=True)
            output = self.root / "plain.tar"
        with tarfile.open(output) as tar:
            self.assertEqual(tar.getnames()[0], BUNDLE)
            base = f"{BUNDLE}/frameworks/UmeshuRuntime.framework/Versions"
            self.assertEqual(tar.getmember(f"{base}/Current").linkname, "A")
            self.assertEqual(tar.getmember(f"{base}/A/UmeshuRuntime").mode, 0o755)

    def test_finder_default_and_legacy_gzip(self):
        self.check_format("xz", b"\xfd7zXZ\x00")
        self.check_format("gz", b"\x1f\x8b")

    @unittest.skipUnless(shutil.which("zstd"), "zstd binary unavailable")
    def test_zstandard(self):
        self.check_format("zst", b"\x28\xb5\x2f\xfd")

    def test_external_link_and_nested_destination(self):
        with self.assertRaises(ValueError):
            archive.pack(self.bundle, self.bundle / "bad.tar.xz", "xz")
        with self.assertRaises(ValueError):
            archive.pack(self.bundle, self.out, "gz")
        (self.bundle / "link").symlink_to("..")
        with self.assertRaisesRegex(ValueError, "External bundle link"):
            archive.pack(self.bundle, self.out, "xz")
        self.assertFalse(self.out.exists())

    def test_reject_changed_bytes_and_permissions_before_signing(self):
        entries = archive.inventory(self.bundle)
        for failure in ("file", "mode"):
            with tempfile.TemporaryDirectory(dir=self.root) as tmp:
                work = Path(tmp)
                bad = work / "bad.tar.gz"
                if failure == "file":
                    self.executable.write_bytes(b"framEwork")
                else:
                    self.executable.write_bytes(b"framework")
                    self.executable.chmod(0o644)
                with tarfile.open(bad, "w:gz") as tar:
                    tar.add(self.bundle, arcname=BUNDLE)
                with self.assertRaisesRegex(RuntimeError, "Desktop archive changed"):
                    archive.verify(bad, "gz", entries, work)

    def test_failed_signature_verification_preserves_previous_archive(self):
        self.out.write_bytes(b"prior")
        with mock.patch.object(archive.build_macos, "verify_bundle_codesign", side_effect=RuntimeError("bad signature")):
            with self.assertRaisesRegex(RuntimeError, "bad signature"):
                archive.pack(self.bundle, self.out, "xz")
        self.assertEqual(self.out.read_bytes(), b"prior")

    @unittest.skipUnless(sys.platform == "darwin", "requires macOS codesign")
    def test_reject_corrupt_loose_image(self):
        (self.bundle / "loose.dylib").write_bytes(b"\xcf\xfa\xed\xfe" + bytes(128))
        with mock.patch.object(archive.build_macos, "verify_bundle_codesign"):
            with self.assertRaises(subprocess.CalledProcessError) as failed:
                archive.pack(self.bundle, self.out, "xz")
        self.assertEqual(failed.exception.cmd[-1].name, "loose.dylib")
        self.assertFalse(self.out.exists())

    def test_publish_verifies_only_the_selected_desktop_asset(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        self.assertIn("MACOS_ARCHIVE: ${{ inputs.macos_archive || 'xz' }}", release)
        self.assertIn("DESKTOP_SHA256: ${{ needs.desktop-backend.outputs.archive_sha256 }}", release)
        self.assertIn("python3 tools/archive_macos.py", release)
        script = release.split("      - name: Assemble all-in-one release assets", 1)[1]
        script = textwrap.dedent(script.split("python3 - <<'PY'\n", 1)[1].split("\n          PY\n", 1)[0])
        upstream = self.root / "upstream"
        upstream.mkdir()
        shutil.copyfile(ROOT / "upstream/versions.toml", upstream / "versions.toml")
        tag = "v0.1.0-beta.48"
        env = dict(os.environ, BUILD_ANDROID="false", BUILD_MACOS="true", VERSION=tag[1:], TAG=tag,
                   CHANNEL="beta", CODENAME="Sea", RELEASE_TITLE="test")
        for fmt in archive.FORMATS:
            root = self.root / fmt
            root.mkdir()
            (root / "upstream").symlink_to(upstream, target_is_directory=True)
            inputs = root / "target/release-inputs/desktop/macos-arm64"
            inputs.mkdir(parents=True)
            name = f"{BUNDLE}-{tag}.tar.{fmt}"
            (inputs / "stale.tar.gz").write_bytes(b"prior")
            (inputs / name).write_bytes(b"new")
            digest = hashlib.sha256(b"new").hexdigest()
            def assemble(expected):
                return subprocess.run([sys.executable, "-c", script], cwd=root,
                                      env=dict(env, MACOS_ARCHIVE=fmt, DESKTOP_SHA256=expected),
                                      capture_output=True, text=True)
            self.assertNotEqual(assemble("stale").returncode, 0)
            proc = assemble(digest)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            assets = root / "target/release-assets"
            self.assertEqual({f.name for f in assets.iterdir()}, {"SHA256SUMS.txt", name})
            self.assertEqual((assets / "SHA256SUMS.txt").read_text(), f"{digest}  {name}\n")
            self.assertIn(name, (root / "target/release-notes.md").read_text())
