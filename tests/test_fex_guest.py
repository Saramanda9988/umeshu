"""FEX guest layout build and isolated native instruction checks."""

from argparse import Namespace
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android


class FexGuestTests(unittest.TestCase):
    def test_guest_header_and_emitter_are_build_inputs(self):
        commands = build_android.FEX_COMMANDS
        self.assertIn('cp "$root/crates/umeshu-guest/include/umeshu_guest.h"', commands)
        self.assertIn("__wine_umeshu_fex_guest_abi", commands)
        release = (ROOT / ".github/workflows/release.yml").read_text()
        keys = [line for line in release.splitlines()
                if "key:" in line and "needs.prepare.outputs.fex_rev" in line]
        self.assertEqual(len(keys), 2)
        for key in keys:
            for dep in ("upstream/fex/patches/**", "crates/umeshu-guest/include/**", "tools/build_android.py"):
                self.assertIn(dep, key)
        dxvk = next(line for line in release.splitlines() if "key: dxvk-native-" in line)
        self.assertIn("crates/umeshu-guest/include/**", dxvk)
        wine = next(line for line in release.splitlines() if "WINE_BUILD_HASH:" in line)
        self.assertIn("crates/umeshu-guest/include/umeshu_guest.h", wine)
        macos = next(key for key in keys if "macos-fex" in key)
        self.assertIn("tests/fex-guest/**", macos)
        self.assertIn("crates/umeshu-guest/tests/vectors/**", macos)
        self.assertIn("python3 tests/fex-guest/run.py --fetch-fmt", release)

    def test_plan_copies_guest_header_from_checkout_with_custom_script_directory(self):
        with tempfile.TemporaryDirectory(prefix="FEX with spaces ") as tmp:
            root = Path(tmp)
            src = root / "scratch"
            dest = src / "FEXCore/include/FEXCore/Core/umeshu_guest.h"
            dest.parent.mkdir(parents=True)
            header = root / build_android.WINE_GUEST_HEADER_CANONICAL
            header.parent.mkdir(parents=True)
            header.write_text("#define UMESHU_GUEST_ABI_VERSION 1u\n")
            scripts = root / "custom"
            with (mock.patch.object(build_android, "ROOT", root),
                  mock.patch.object(build_android.wine_prune, "WINE_DIR", root / "upstream/wine"),
                  mock.patch.object(build_android.upstream, "submodule_pin", return_value="a" * 40),
                  mock.patch("builtins.print")):
                build_android.wine_fex_plan(Namespace(guest_experimental=False, out_dir=scripts))
            script = (scripts / "build_fex_pe.sh").read_text()
            # Exercise the generated shell quoting without fetching dependencies.
            preamble = script.split(build_android.PLAN_SETUP, 1)[0]
            copy_header = build_android.FEX_COMMANDS.split("git -C", 1)[0]
            subprocess.run(["sh", "-eu", "-c", preamble + 'src="$1"\n' + copy_header,
                            "build_fex_pe.sh", src], check=True)
            self.assertEqual(dest.read_bytes(), header.read_bytes())

    def test_native_arm64_emitter(self):
        if platform.machine().lower() not in ("arm64", "aarch64"):
            self.skipTest("requires an ARM64 host")
        if not (ROOT / "upstream/src/fex/External/fmt/include/fmt/format.h").exists():
            self.skipTest("requires a local FEX checkout with its fmt submodule")
        subprocess.run([sys.executable, ROOT / "tests/fex-guest/run.py"], check=True)


if __name__ == "__main__":
    unittest.main()
