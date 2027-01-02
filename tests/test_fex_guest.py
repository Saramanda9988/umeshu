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
import prebuilt_store


class FexGuestTests(unittest.TestCase):
    def test_guest_header_and_emitter_are_build_inputs(self):
        commands = build_android.FEX_COMMANDS
        self.assertIn('cp "$root/crates/umeshu-guest/include/umeshu_guest.h"', commands)
        self.assertIn("__wine_umeshu_fex_guest_abi", commands)
        for name in ("fex-pe-arm64", "macos-fex-pe"):
            spec = prebuilt_store.COMPONENTS[name]
            for dep in ("upstream/fex/patches/**", "crates/umeshu-guest/include/**", "tools/build_android.py"):
                self.assertIn(dep, spec.globs, name)
        self.assertIn("crates/umeshu-guest/include/**", prebuilt_store.COMPONENTS["dxvk-native-arm64"].globs)
        self.assertIn("crates/umeshu-guest/include/umeshu_guest.h", prebuilt_store.COMPONENTS["wine-android-arm64"].globs)
        self.assertIn("crates/umeshu-guest/include/umeshu_guest.h", prebuilt_store.COMPONENTS["macos-wine"].globs)
        macos_spec = prebuilt_store.COMPONENTS["macos-fex-pe"]
        self.assertIn("tests/fex-guest/**", macos_spec.globs)
        self.assertIn("crates/umeshu-guest/tests/vectors/**", macos_spec.globs)
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text()
        self.assertIn("python3 tests/fex-guest/run.py --fetch-fmt", prebuilt_macos)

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
