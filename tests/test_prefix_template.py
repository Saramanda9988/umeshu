"""One portable Wine registry and separate native runtimes for both packages."""
import json
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_prefix_template as template


class SharedPrefixTests(unittest.TestCase):
    def test_shared_archive_and_per_platform_drivers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            header = "WINE REGISTRY Version 2\n\n#arch=win64\n\n"
            system = template.WineRegFile.parse(header)
            for path in (r"Software\Classes\CLSID\{aaa}", r"Software\Classes\Wow6432Node\CLSID\{aaa}"):
                system.set_str(path, "@", "Test")
            system.set_str(r"Software\Microsoft\Cryptography", "MachineGuid", "test-runner")
            system.set_str(r"Software\Microsoft\Windows\CurrentVersion\RunServices", "winemenubuilder", "unwanted")
            system.set_str(r"System\ControlSet001\Control\ComputerName\ComputerName", "ComputerName", "test-runner")
            system.set_str(r"System\ControlSet001\Services\Tcpip\Parameters", "Hostname", "test-runner")
            system.set_str(r"System\ControlSet001\Control\Session Manager\Environment", "PROCESSOR_ARCHITECTURE", "AMD64")
            system.set_dword(r"System\ControlSet001\Services\EventLog", "Start", 2)
            system.save(root / "system.reg")
            user = template.WineRegFile.parse(header)
            user.set_str(template.DRIVER_KEY, "Graphics", "x11")
            user.set_str(r"Environment", "TEMP", r"C:\users\test-runner\Temp")
            user.set_str(r"Software\Wine\Fonts", "Font", r"Z:\tmp\test-runner\font.ttf")
            user.save(root / "user.reg")
            (root / "userdef.reg").write_text(header)
            manifests = root / "drive_c/windows/winsxs/manifests"
            manifests.mkdir(parents=True)
            (manifests / "amd64_assembly.manifest").write_text('processorArchitecture="amd64"')
            (manifests / "host.dll").write_bytes(b"MZ")
            (manifests / "outside").symlink_to(root / "user.reg")
            archive = root / "template.tar.xz"
            template.sanitize_prefix(root, archive)
            template.verify_template(archive)
            android = template.package_files(archive, "android")
            macos = template.package_files(archive, "macos")
            self.assertEqual(set(android), set(macos))
            for key in android.keys() - {"user.reg", template.TEMPLATE_MANIFEST}:
                self.assertEqual(android[key], macos[key])
            self.assertIn(b'"Graphics"="android"', android["user.reg"])
            self.assertIn(b'"Audio"="aaudio"', android["user.reg"])
            self.assertNotIn(b'"Graphics"', macos["user.reg"])
            self.assertNotIn(b'"Audio"', macos["user.reg"])
            for data, platform in [(macos, "macos"), (android, "android")]:
                self.assertEqual(json.loads(data[template.TEMPLATE_MANIFEST])["platform"], platform)
                self.assertEqual(data["drive_c/windows/winsxs/manifests/arm64_assembly.manifest"],
                                 b'processorArchitecture="arm64"')
                self.assertIn(template.USER_TOKEN.encode(), data["user.reg"])
                self.assertFalse(any(p.endswith(("outside", ".dll")) for p in data))
                for token in (b"test-runner", b"winemenubuilder", b"AMD64"):
                    self.assertNotIn(token, b"".join(data.values()))

    def test_unsafe_names_duplicates_and_symlinks_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "bad.tar"
            for rel in ("../escape", "/absolute", r"drive_c\..\unsafe", "dosdevices/c:",
                        "drive_c/link", "drive_c/DUPLICATE"):
                with self.subTest(rel=rel), tarfile.open(archive, "w") as tar:
                    template._add_file_to_tar(tar, "drive_c/duplicate", b"data")
                    info = tarfile.TarInfo(rel)
                    if rel.endswith("link"):
                        info.type = tarfile.SYMTYPE
                        info.linkname = ".."
                    tar.addfile(info)
                with self.assertRaisesRegex(RuntimeError, "Unexpected prefix template entry"):
                    template.package_files(archive, "macos")

    def test_both_release_targets_require_the_same_archive(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        shared = (ROOT / ".github/workflows/prebuilt-shared.yml").read_text()
        for job in ("desktop-backend", "android-packages"):
            block = release.split(f"\n  {job}:", 1)[1].split("\n  publish-release:", 1)[0]
            self.assertIn("prebuilt-shared", block.split("    if:", 1)[0])
            self.assertIn("python3 tools/prebuilt_store.py pull wine-prefix-template", block)
            self.assertIn("--prefix-template target/prefix-template/prefix-template.tar.xz", block)
        caller = release.split("\n  prebuilt-shared:", 1)[1].split("\n  prebuilt-android:", 1)[0]
        self.assertIn("build_android == 'true' || needs.prepare.outputs.build_macos == 'true'", caller)
        self.assertIn("python3 tools/prebuilt_store.py push wine-prefix-template", shared)
