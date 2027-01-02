"""Regression tests for --guest-experimental Wine build options and header mirror checks."""
import argparse
import io
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android
import build_macos
import upstream
import wine_prune


def _seed_guest_headers(root: Path, *, canonical: bytes = b"#define UMESHU_GUEST_ABI_VERSION 1u\n",
                        mirror: bytes | None = None, with_configure: bool = True) -> None:
    canon_path = root / build_android.WINE_GUEST_HEADER_CANONICAL
    canon_path.parent.mkdir(parents=True, exist_ok=True)
    canon_path.write_bytes(canonical)
    wine_dir = root / "upstream/wine"
    if with_configure:
        wine_dir.mkdir(parents=True, exist_ok=True)
        (wine_dir / "configure.ac").write_text("AC_INIT([Wine])\n", encoding="utf-8")
        (wine_dir / "configure").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        (wine_dir / "configure").chmod(0o755)
    if mirror is not None:
        mirror_path = root / build_android.WINE_GUEST_HEADER_MIRROR
        mirror_path.parent.mkdir(parents=True, exist_ok=True)
        mirror_path.write_bytes(mirror)


class GuestBuildConfigTest(unittest.TestCase):
    def test_workspace_wine_guest_header_mirror_matches_canonical(self):
        canonical = ROOT / build_android.WINE_GUEST_HEADER_CANONICAL
        self.assertTrue(canonical.is_file(), f"Missing canonical header: {canonical}")
        self.assertGreater(canonical.stat().st_size, 0)
        if (ROOT / "upstream/wine/configure.ac").is_file():
            mirror = ROOT / build_android.WINE_GUEST_HEADER_MIRROR
            self.assertTrue(mirror.is_file(), f"Missing Wine mirror header: {mirror}")
            self.assertEqual(
                mirror.read_bytes(),
                canonical.read_bytes(),
                "upstream/wine/include/umeshu_guest.h differs from crates/umeshu-guest/include/umeshu_guest.h",
            )
            self.assertTrue(build_android.verify_wine_guest_header_mirror(ROOT, require_checkout=True))
        else:
            self.assertFalse(build_android.verify_wine_guest_header_mirror(ROOT, require_checkout=False))

    def test_verify_wine_guest_header_mirror_handles_missing_and_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertRaisesRegex(RuntimeError, "Missing canonical guest header"):
                build_android.verify_wine_guest_header_mirror(root)

            # Canonical header present without initialized upstream/wine checkout.
            _seed_guest_headers(root, mirror=None, with_configure=False)
            self.assertFalse(build_android.verify_wine_guest_header_mirror(root, require_checkout=False))
            with self.assertRaisesRegex(RuntimeError, "Missing initialized Wine checkout"):
                build_android.verify_wine_guest_header_mirror(root, require_checkout=True)

            # Initialized upstream/wine missing its mirror fails.
            _seed_guest_headers(root, mirror=None, with_configure=True)
            with self.assertRaisesRegex(RuntimeError, "Missing Wine guest header mirror"):
                build_android.verify_wine_guest_header_mirror(root)

            # Drifted mirror fails.
            _seed_guest_headers(
                root,
                canonical=b"#define UMESHU_GUEST_ABI_VERSION 1u\n",
                mirror=b"#define UMESHU_GUEST_ABI_VERSION 2u\n",
                with_configure=True,
            )
            with self.assertRaisesRegex(RuntimeError, "differs"):
                build_android.verify_wine_guest_header_mirror(root)

            # Byte-identical mirror passes.
            content = b"#define UMESHU_GUEST_ABI_VERSION 1u\n"
            _seed_guest_headers(root, canonical=content, mirror=content, with_configure=True)
            self.assertTrue(build_android.verify_wine_guest_header_mirror(root, require_checkout=True))

            # Shell header check snippet enforces the exact same contract.
            def run_shell_check():
                preamble = f"root={root}\nsrc={root / 'upstream/wine'}\n"
                return subprocess.run(
                    ["sh", "-eu", "-c", preamble + build_android.WINE_GUEST_HEADER_CHECK],
                    capture_output=True, text=True,
                )

            ok = run_shell_check()
            self.assertEqual(ok.returncode, 0, ok.stderr)

            (root / build_android.WINE_GUEST_HEADER_MIRROR).write_bytes(content + b"\n")
            drifted = run_shell_check()
            self.assertNotEqual(drifted.returncode, 0)
            self.assertIn("differs", drifted.stderr)

            (root / build_android.WINE_GUEST_HEADER_MIRROR).unlink()
            missing = run_shell_check()
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn("Missing Wine guest header mirror", missing.stderr)

    def test_android_wine_plan_default_and_experimental_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = b"/* header */\n"
            _seed_guest_headers(root, canonical=content, mirror=content, with_configure=True)
            fake_versions = {
                "wine": {"version": "12.0", "submodule": "upstream/wine"},
                "fex": {"version": "2603", "rev": "4f9c1f1e" * 5},
                "freetype": {"version": "2.13.3", "rev": "1" * 40},
                "ffmpeg": {"version": "7.1.6", "rev": "2" * 40},
            }
            with (
                mock.patch.object(build_android, "ROOT", root),
                mock.patch.object(build_android, "TARGET", root / "target"),
                mock.patch.object(build_android, "HARNESS", root / "target/harness"),
                mock.patch.object(wine_prune, "WINE_DIR", root / "nonexistent-wine"),
                mock.patch.object(upstream, "load_versions", return_value=fake_versions),
                mock.patch.object(upstream, "submodule_pin", return_value="a" * 40),
                mock.patch("builtins.print"),
            ):
                # Default invocation: --guest-experimental is off, writes to release scripts dir.
                with mock.patch.object(sys, "argv", ["build_android.py", "wine-fex-plan"]):
                    self.assertEqual(build_android.main(), 0)
                rel_wine = root / "target/android-build/scripts/build_wine_android.sh"
                rel_fex = root / "target/android-build/scripts/build_fex_pe.sh"
                self.assertTrue(rel_wine.is_file())
                self.assertTrue(rel_fex.is_file())
                rel_wine_text = rel_wine.read_text(encoding="utf-8")
                self.assertNotIn("UMESHU_GUEST_EXPERIMENTAL", rel_wine_text)
                self.assertNotIn("UMESHU_GUEST_EXPERIMENTAL", rel_fex.read_text(encoding="utf-8"))
                self.assertIn(build_android.WINE_GUEST_HEADER_CHECK, rel_wine_text)
                subprocess.run(["sh", "-n", str(rel_wine)], check=True)
                subprocess.run(["sh", "-n", str(rel_fex)], check=True)

                # Experimental invocation: isolated default output dir, does not touch release scripts or FEX.
                with mock.patch.object(sys, "argv", ["build_android.py", "wine-fex-plan", "--guest-experimental"]):
                    self.assertEqual(build_android.main(), 0)
                exp_dir = root / "target/harness/guest-build/android/scripts"
                exp_wine = exp_dir / "build_wine_android.sh"
                self.assertTrue(exp_wine.is_file())
                self.assertFalse((exp_dir / "build_fex_pe.sh").exists())
                exp_wine_text = exp_wine.read_text(encoding="utf-8")
                self.assertIn("wine_extra_cflags=-DUMESHU_GUEST_EXPERIMENTAL=1", exp_wine_text)
                self.assertIn("wine_extra_crosscflags=-DUMESHU_GUEST_EXPERIMENTAL=1", exp_wine_text)
                self.assertIn('wine_default_build_root="$root/target/harness/guest-build/android"', exp_wine_text)
                self.assertIn("wine_work_prefix='wine-experimental'", exp_wine_text)
                self.assertIn("wine_experimental_marker=.umeshu-guest-experimental", exp_wine_text)
                subprocess.run(["sh", "-n", str(exp_wine)], check=True)
                # Official release script remains untouched.
                self.assertEqual(rel_wine.read_text(encoding="utf-8"), rel_wine_text)

                # Experimental mode refuses to write into any official release directory.
                for forbidden in (
                    root / "target/android-build/scripts",
                    root / "target/android-build",
                    root / "target/android-artifacts/scripts",
                    root / "target/runtime-bundle",
                ):
                    with self.assertRaisesRegex(RuntimeError, "Refusing to write experimental Wine"):
                        build_android.wine_fex_plan(
                            argparse.Namespace(guest_experimental=True, out_dir=forbidden)
                        )

                # Header mirror drift fails plan generation.
                (root / build_android.WINE_GUEST_HEADER_MIRROR).write_bytes(b"/* drifted */\n")
                for exp_flag in (False, True):
                    with self.assertRaisesRegex(RuntimeError, "Wine guest header mirror differs"):
                        build_android.wine_fex_plan(
                            argparse.Namespace(guest_experimental=exp_flag, out_dir=root / "custom")
                        )

                # Default wine-fex-plan stays compatible with CI jobs without upstream/wine checked out.
                (root / "upstream/wine/configure.ac").unlink()
                (root / build_android.WINE_GUEST_HEADER_MIRROR).unlink()
                self.assertEqual(
                    build_android.wine_fex_plan(
                        argparse.Namespace(guest_experimental=False, out_dir=root / "no-submod-scripts")
                    ),
                    0,
                )
                self.assertTrue((root / "no-submod-scripts/build_fex_pe.sh").is_file())

    def test_macos_wine_plan_default_and_experimental_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = b"/* header */\n"
            _seed_guest_headers(root, canonical=content, mirror=content, with_configure=True)
            with (
                mock.patch.object(build_macos, "ROOT", root),
                mock.patch.object(build_macos, "TARGET", root / "target"),
                mock.patch.object(build_macos, "BUILD", root / "target/macos-build"),
                mock.patch.object(build_macos, "RUNTIME", root / "target/macos-runtime"),
                mock.patch.object(build_macos.upstream, "submodule_pin", return_value="b" * 40),
                mock.patch("builtins.print"),
            ):
                # Default invocation: --guest-experimental is off, writes to release scripts dir.
                with mock.patch.object(sys, "argv", ["build_macos.py", "wine-plan"]):
                    self.assertEqual(build_macos.main(), 0)
                rel_wine = root / "target/macos-build/scripts/build_wine_macos.sh"
                self.assertTrue(rel_wine.is_file())
                self.assertTrue((root / "target/macos-build/scripts/wine-entitlements.plist").is_file())
                rel_text = rel_wine.read_text(encoding="utf-8")
                self.assertIn("wine_relocated_marker=.umeshu-guest-relocated", rel_text)
                self.assertIn("wine_extra_cflags=-DUMESHU_GUEST_EXPERIMENTAL=1", rel_text)
                self.assertIn(build_android.WINE_GUEST_HEADER_CHECK, rel_text)
                subprocess.run(["sh", "-n", str(rel_wine)], check=True)

                # Experimental invocation: isolated default output dir, release script untouched.
                with mock.patch.object(sys, "argv", ["build_macos.py", "wine-plan", "--guest-experimental"]):
                    self.assertEqual(build_macos.main(), 0)
                exp_dir = root / "target/harness/guest-build/macos/scripts"
                exp_wine = exp_dir / "build_wine_macos.sh"
                self.assertTrue(exp_wine.is_file())
                self.assertTrue((exp_dir / "wine-entitlements.plist").is_file())
                exp_text = exp_wine.read_text(encoding="utf-8")
                self.assertIn("wine_extra_cflags=-DUMESHU_GUEST_EXPERIMENTAL=1", exp_text)
                self.assertIn('wine_extra_crosscflags="$wine_extra_cflags"', exp_text)
                self.assertIn('wine_default_prefix="$root/target/harness/guest-build/macos-runtime/wine"', exp_text)
                self.assertIn('wine_default_build_root="$root/target/harness/guest-build/macos-build"', exp_text)
                self.assertIn("wine_work_prefix='wine-experimental'", exp_text)
                self.assertIn("wine_experimental_marker=.umeshu-guest-experimental", exp_text)
                subprocess.run(["sh", "-n", str(exp_wine)], check=True)
                self.assertEqual(rel_wine.read_text(encoding="utf-8"), rel_text)

                # Experimental mode refuses to write into any official release directory.
                for forbidden in (
                    root / "target/macos-build/scripts",
                    root / "target/macos-build",
                    root / "target/macos-runtime/wine",
                    root / "target/macos-runtime",
                ):
                    with self.assertRaisesRegex(RuntimeError, "Refusing to write experimental Wine"):
                        build_macos.wine_plan(
                            argparse.Namespace(guest_experimental=True, out_dir=forbidden)
                        )

                # Header mirror drift fails plan generation.
                (root / build_android.WINE_GUEST_HEADER_MIRROR).write_bytes(b"/* drifted */\n")
                for exp_flag in (False, True):
                    with self.assertRaisesRegex(RuntimeError, "Wine guest header mirror differs"):
                        build_macos.wine_plan(
                            argparse.Namespace(guest_experimental=exp_flag, out_dir=root / "custom")
                        )

    def test_android_wine_script_runtime_cflags_and_release_dir_guard(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = b"/* header */\n"
            _seed_guest_headers(root, canonical=content, mirror=content, with_configure=True)
            fake_versions = {
                "wine": {"version": "12.0", "submodule": "upstream/wine"},
                "fex": {"version": "2603", "rev": "4f9c1f1e" * 5},
                "freetype": {"version": "2.13.3", "rev": "1" * 40},
                "ffmpeg": {"version": "7.1.6", "rev": "2" * 40},
            }
            with (
                mock.patch.object(build_android, "ROOT", root),
                mock.patch.object(build_android, "TARGET", root / "target"),
                mock.patch.object(wine_prune, "WINE_DIR", root / "nonexistent-wine"),
                mock.patch.object(upstream, "load_versions", return_value=fake_versions),
                mock.patch.object(upstream, "submodule_pin", return_value="a" * 40),
                mock.patch("builtins.print"),
            ):
                build_android.wine_fex_plan(
                    argparse.Namespace(guest_experimental=False, out_dir=root / "rel-scripts")
                )
                build_android.wine_fex_plan(
                    argparse.Namespace(guest_experimental=True, out_dir=root / "exp-scripts")
                )

            rel_script = (root / "rel-scripts/build_wine_android.sh").read_text(encoding="utf-8")
            exp_script = (root / "exp-scripts/build_wine_android.sh").read_text(encoding="utf-8")

            # Verify exact shell expansion of CFLAGS/CXXFLAGS/CROSSCFLAGS from generated scripts.
            def eval_android_flags(script_text: str, extra_env: dict[str, str]) -> dict[str, str]:
                header = script_text.split('root="${root:-', 1)[0]
                m = re.search(
                    r'(wine_cflags=.*?\nwine_cxxflags=.*?\nwine_crosscflags=.*?\n)',
                    script_text,
                )
                self.assertIsNotNone(m)
                probe = (
                    header
                    + m.group(1)
                    + 'printf "CFLAGS=%s\\nCXXFLAGS=%s\\nCROSSCFLAGS=%s\\n" '
                    '"$wine_cflags" "$wine_cxxflags" "$wine_crosscflags"\n'
                )
                env = {"PATH": os.environ.get("PATH", os.defpath), **extra_env}
                res = subprocess.run(["sh", "-eu", "-c", probe], env=env, capture_output=True, text=True, check=True)
                return dict(line.split("=", 1) for line in res.stdout.splitlines())

            self.assertEqual(
                eval_android_flags(rel_script, {}),
                {"CFLAGS": "-Os", "CXXFLAGS": "-Os", "CROSSCFLAGS": "-Os"},
            )
            self.assertEqual(
                eval_android_flags(rel_script, {"WINE_CFLAGS": "-O2", "WINE_CROSSCFLAGS": "-O1"}),
                {"CFLAGS": "-O2", "CXXFLAGS": "-Os", "CROSSCFLAGS": "-O1"},
            )
            self.assertEqual(
                eval_android_flags(exp_script, {}),
                {
                    "CFLAGS": "-Os -DUMESHU_GUEST_EXPERIMENTAL=1",
                    "CXXFLAGS": "-Os -DUMESHU_GUEST_EXPERIMENTAL=1",
                    "CROSSCFLAGS": "-Os -DUMESHU_GUEST_EXPERIMENTAL=1",
                },
            )
            self.assertEqual(
                eval_android_flags(exp_script, {"WINE_CFLAGS": "-O2 -g", "WINE_CROSSCFLAGS": "-O1"}),
                {
                    "CFLAGS": "-O2 -g -DUMESHU_GUEST_EXPERIMENTAL=1",
                    "CXXFLAGS": "-Os -DUMESHU_GUEST_EXPERIMENTAL=1",
                    "CROSSCFLAGS": "-O1 -DUMESHU_GUEST_EXPERIMENTAL=1",
                },
            )

            # Execute generated experimental WINE_SETUP with stubbed git/llvm-mingw to verify runtime isolation.
            fake_bin = root / "fake-bin"
            fake_bin.mkdir()
            git_stub = fake_bin / "git"
            git_stub.write_text("#!/bin/sh\necho " + "a" * 40 + "\n", encoding="utf-8")
            git_stub.chmod(0o755)
            mingw_dir = root / "llvm-mingw"
            (mingw_dir / "bin").mkdir(parents=True)

            setup_only = exp_script.split(': "${ANDROID_NDK_HOME:?', 1)[0] + 'printf "WORK=%s\\n" "$work"\n'
            base_env = {
                "PATH": f"{fake_bin}:{os.environ.get('PATH', os.defpath)}",
                "LLVM_MINGW": str(mingw_dir),
            }

            # Default isolated build_root succeeds under target/harness/guest-build/android.
            ok = subprocess.run(["sh", "-eu", "-c", setup_only], env=base_env, capture_output=True, text=True)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            work_line = [line for line in ok.stdout.splitlines() if line.startswith("WORK=")][0]
            work_path = Path(work_line.split("=", 1)[1])
            self.assertTrue(work_path.resolve().is_relative_to((root / "target/harness/guest-build/android").resolve()))
            self.assertTrue(work_path.name.startswith("wine-experimental."))

            # Overriding ANDROID_WINE_BUILD_DIR to official target/android-build is rejected.
            blocked = subprocess.run(
                ["sh", "-eu", "-c", setup_only],
                env={**base_env, "ANDROID_WINE_BUILD_DIR": str(root / "target/android-build")},
                capture_output=True, text=True,
            )
            self.assertNotEqual(blocked.returncode, 0)
            self.assertIn("Refusing to build experimental Wine inside release directory", blocked.stderr)

    def test_macos_wine_script_runtime_configure_cflags_and_release_dir_guard(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = b"/* header */\n"
            _seed_guest_headers(root, canonical=content, mirror=content, with_configure=True)
            (root / "tools").mkdir(parents=True, exist_ok=True)
            (root / "tools/wine_prune.py").write_text(
                "import sys\nif 'flags' in sys.argv: print('--disable-win16')\n",
                encoding="utf-8",
            )

            (root / "tools/build_macos.py").write_text(
                "import sys\nassert sys.argv[1:3] == ['freetype', '--out-dir']\n", encoding="utf-8",
            )
            # Stub configure captures CFLAGS/CROSSCFLAGS/prefix/pwd and stops before real make.
            capture = root / "configure-env.txt"
            configure = root / "upstream/wine/configure"
            configure.write_text(
                "#!/bin/sh\n"
                f"printf 'CFLAGS=%s\\nCROSSCFLAGS=%s\\nPWD=%s\\nARGS=%s\\n' "
                f'"$CFLAGS" "$CROSSCFLAGS" "$PWD" "$*" > {capture}\n'
                "exit 99\n",
                encoding="utf-8",
            )
            configure.chmod(0o755)

            fake_bin = root / "fake-bin"
            fake_bin.mkdir()
            for name, body in (
                ("uname", '#!/bin/sh\nif [ "$1" = -s ]; then echo Darwin; else echo arm64; fi\n'),
                ("git", "#!/bin/sh\necho " + "b" * 40 + "\n"),
                ("bison", "#!/bin/sh\necho 'bison (GNU Bison) 3.8.2'\n"),
            ):
                stub = fake_bin / name
                stub.write_text(body, encoding="utf-8")
                stub.chmod(0o755)

            with (
                mock.patch.object(build_macos, "ROOT", root),
                mock.patch.object(build_macos, "TARGET", root / "target"),
                mock.patch.object(build_macos, "BUILD", root / "target/macos-build"),
                mock.patch.object(build_macos, "RUNTIME", root / "target/macos-runtime"),
                mock.patch.object(build_macos.upstream, "submodule_pin", return_value="b" * 40),
                mock.patch("builtins.print"),
            ):
                build_macos.wine_plan(argparse.Namespace(guest_experimental=False, out_dir=None))
                build_macos.wine_plan(argparse.Namespace(guest_experimental=True, out_dir=None))

            rel_script = root / "target/macos-build/scripts/build_wine_macos.sh"
            exp_script = root / "target/harness/guest-build/macos/scripts/build_wine_macos.sh"

            base_env = {
                "PATH": f"{fake_bin}:{os.environ.get('PATH', os.defpath)}",
                "REQUIRE_FFMPEG": "0",
            }

            # 1. Unprovisioned releases build both halves of the relocated layout.
            res = subprocess.run(["sh", str(rel_script)], env=base_env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 1)  # configure exits 99 -> script exits 1 after tail config.log
            captured = dict(line.split("=", 1) for line in capture.read_text(encoding="utf-8").splitlines())
            self.assertEqual(captured["CFLAGS"], "-Os -DUMESHU_GUEST_EXPERIMENTAL=1")
            self.assertEqual(captured["CROSSCFLAGS"], "-Os -DUMESHU_GUEST_EXPERIMENTAL=1")
            self.assertIn(f"--prefix={root}/target/macos-runtime/wine", captured["ARGS"])
            self.assertTrue(Path(captured["PWD"]).resolve().is_relative_to((root / "target/macos-build").resolve()))

            # A provisioned release retains Wine's fixed-address build.
            capture.unlink()
            profile = root / "developer profile"
            profile.touch()
            res = subprocess.run(
                ["sh", str(rel_script)],
                env={**base_env, "CODESIGN_IDENTITY": "Developer ID", "PROVISIONING_PROFILE": str(profile)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 1)
            captured = dict(line.split("=", 1) for line in capture.read_text(encoding="utf-8").splitlines())
            self.assertEqual(captured["CFLAGS"], "-Os")
            self.assertEqual(captured["CROSSCFLAGS"], "-Os")

            # 2. Experimental script runs configure with -DUMESHU_GUEST_EXPERIMENTAL=1 and isolated paths.
            capture.unlink()
            res = subprocess.run(
                ["sh", str(exp_script)],
                env={**base_env, "WINE_CFLAGS": "-O2", "WINE_CROSSCFLAGS": "-O1"},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 1)
            captured = dict(line.split("=", 1) for line in capture.read_text(encoding="utf-8").splitlines())
            self.assertEqual(captured["CFLAGS"], "-O2 -DUMESHU_GUEST_EXPERIMENTAL=1")
            self.assertEqual(captured["CROSSCFLAGS"], "-O1 -DUMESHU_GUEST_EXPERIMENTAL=1")
            self.assertIn(f"--prefix={root}/target/harness/guest-build/macos-runtime/wine", captured["ARGS"])
            self.assertTrue(
                Path(captured["PWD"]).resolve().is_relative_to(
                    (root / "target/harness/guest-build/macos-build").resolve()
                )
            )
            self.assertTrue(Path(captured["PWD"]).name.startswith("wine-experimental."))

            # 3. Experimental script refuses official release prefix and build_root overrides.
            bad_prefix = subprocess.run(
                ["sh", str(exp_script)],
                env={**base_env, "WINE_INSTALL_PREFIX": str(root / "target/macos-runtime/wine")},
                capture_output=True, text=True,
            )
            self.assertNotEqual(bad_prefix.returncode, 0)
            self.assertIn("Refusing to install experimental Wine into release runtime directory", bad_prefix.stderr)

            bad_build = subprocess.run(
                ["sh", str(exp_script)],
                env={**base_env, "MACOS_BUILD_DIR": str(root / "target/macos-build")},
                capture_output=True, text=True,
            )
            self.assertNotEqual(bad_build.returncode, 0)
            self.assertIn("Refusing to build experimental Wine inside release build directory", bad_build.stderr)

            # 4. Experimental script fails fast on Wine header mirror drift before touching configure.
            capture.unlink()
            (root / build_android.WINE_GUEST_HEADER_MIRROR).write_bytes(b"/* drifted */\n")
            drifted = subprocess.run(["sh", str(exp_script)], env=base_env, capture_output=True, text=True)
            self.assertNotEqual(drifted.returncode, 0)
            self.assertIn("Wine guest header mirror differs", drifted.stderr)
            self.assertFalse(capture.exists())

    def test_macos_wine_target_applies_to_optional_dylibs_too(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {}, clear=True):
            root = Path(tmp)
            library = root / "libfreetype.6.dylib"
            library.write_bytes(b"\xcf\xfa\xed\xfe")
            (root / "wine.inf").write_bytes(b"text")
            with mock.patch.object(subprocess, "check_output", return_value="    minos 26.4\n") as otool:
                self.assertEqual(build_macos.verify_macos_minimum(root), "26.4")
                otool.assert_called_once_with(["otool", "-arch", "arm64", "-l", library], text=True)
                for output in ("    minos 26.4.1\n", "    minos 27.0\n", "missing"):
                    otool.return_value = output
                    with self.assertRaisesRegex(RuntimeError, "libfreetype"):
                        build_macos.verify_macos_minimum(root)
                with mock.patch.dict(os.environ, MACOSX_DEPLOYMENT_TARGET="26.3"):
                    with self.assertRaisesRegex(RuntimeError, "requires macOS 26.4"):
                        build_macos.verify_macos_minimum(root)

    def test_packaged_macos_loader_requires_the_matching_guest_layout(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {}, clear=True):
            root = Path(tmp)
            app = root / "lib/wine/aarch64-unix/wine.app/Contents"
            loader = app / "MacOS/wine"
            loader.parent.mkdir(parents=True)
            loader.write_bytes(b"loader")
            marker = root / build_macos.WINE_RELOCATED_MARKER
            profile = app / "embedded.provisionprofile"
            with self.assertRaisesRegex(RuntimeError, "Expected exactly one"):
                build_macos.verify_wine_layout(root)
            marker.write_bytes(b"relocated\n")
            with self.assertRaisesRegex(RuntimeError, "libfreetype"):
                build_macos.verify_wine_layout(root)
            (root / "lib/libfreetype.6.dylib").write_bytes(b"font library")
            nls = root / "share/wine/nls"
            nls.mkdir(parents=True)
            for name in build_macos.wine_prune.KEEP_NLS_FILES:
                if name != "c_10001.nls":
                    (nls / name).write_bytes(b"codepage")
            with self.assertRaisesRegex(RuntimeError, "c_10001.nls"):
                build_macos.verify_wine_layout(root)
            (nls / "c_10001.nls").write_bytes(b"codepage")
            with mock.patch.object(subprocess, "run") as run:
                self.assertEqual(build_macos.verify_wine_layout(root), "relocated")
                self.assertEqual(run.call_args.kwargs["env"]["PROVISIONING_PROFILE"], "")
                self.assertIn(build_macos.WINE_VERIFY_LOADER_LAYOUT, run.call_args.args[0])
                profile.write_bytes(b"profile")
                with self.assertRaisesRegex(RuntimeError, "Expected exactly one"):
                    build_macos.verify_wine_layout(root)
                marker.unlink()
                with self.assertRaisesRegex(RuntimeError, "formal"):
                    build_macos.verify_wine_layout(root)
                with mock.patch.dict(os.environ, CODESIGN_IDENTITY="Developer ID"):
                    self.assertEqual(build_macos.verify_wine_layout(root), "fixed")
                self.assertEqual(run.call_args.kwargs["env"]["PROVISIONING_PROFILE"], str(profile))

    def test_release_bundlers_reject_experimental_wine_markers(self):
        # macOS bundle() refuses a Wine runtime marked as experimental.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = root / "runtime"
            display = runtime / "display"
            display.mkdir(parents=True)
            for name in (build_macos.DISPLAY_LIB, build_macos.LAYER_LIB, build_macos.LAYER_JSON):
                (display / name).write_bytes(b"display")
            wine = runtime / "wine"
            wine.mkdir(parents=True)
            marker = wine / build_android.WINE_GUEST_EXPERIMENTAL_MARKER
            marker.write_text("experimental_flags=-DUMESHU_GUEST_EXPERIMENTAL=1\n", encoding="utf-8")
            backend = root / "umeshu-backend"
            backend.write_bytes(b"backend")
            args = argparse.Namespace(
                runtime_dir=runtime, out_dir=root / "out", backend=backend,
                display_dir=None, fex_dir=None, version="test", framework=None, player_app=None,
            )
            with (
                mock.patch.dict(os.environ, {"REQUIRE_FFMPEG": "0", "REQUIRE_FEX": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0"}, clear=True),
                mock.patch.object(build_macos, "PLATFORM", root / "platform"),
                mock.patch("builtins.print"),
            ):
                with self.assertRaisesRegex(RuntimeError, "Refusing to package experimental guest Wine runtime"):
                    build_macos.bundle(args)
                self.assertFalse((root / "out" / build_macos.BUNDLE).exists())

                # Removing the marker allows packaging a normal development bundle.
                marker.unlink()
                build_macos.bundle(args)
                self.assertTrue((root / "out" / build_macos.BUNDLE / "manifest.json").is_file())

        # Android runtime_bundle() refuses a Wine archive carrying the experimental marker.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            wine_tar = root / "wine-experimental.tar"
            with tarfile.open(wine_tar, "w") as tf:
                for arcname, payload in (
                    ("./lib/wine/aarch64-windows/ntdll.dll", b"PE"),
                    (f"./{build_android.WINE_GUEST_EXPERIMENTAL_MARKER}", b"experimental_flags=-DUMESHU_GUEST_EXPERIMENTAL=1\n"),
                ):
                    info = tarfile.TarInfo(arcname)
                    info.size = len(payload)
                    tf.addfile(info, io.BytesIO(payload))
            out_dir = root / "bundle-out"
            args = argparse.Namespace(
                version="test",
                wine_tar=wine_tar,
                prefix_template=None,
                fex_dir=None,
                dxvk_dir=None,
                ddraw_dir=None,
                midi_dir=None,
                out_dir=out_dir,
            )
            with self.assertRaisesRegex(RuntimeError, "Refusing to package experimental guest Wine archive"):
                build_android.runtime_bundle(args)
            self.assertFalse((out_dir / "umeshu-runtime-bundle.zip.zst").exists())

    def test_release_workflow_uses_platform_defaults_and_no_experimental_artifacts(self):
        release = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text(encoding="utf-8")
        prebuilt_android = (ROOT / ".github/workflows/prebuilt-android.yml").read_text(encoding="utf-8")
        prebuilt_shared = (ROOT / ".github/workflows/prebuilt-shared.yml").read_text(encoding="utf-8")
        all_wf = "\n".join((release, prebuilt_macos, prebuilt_android, prebuilt_shared))

        self.assertIn("python3 tools/build_macos.py wine-plan\n", prebuilt_macos)
        self.assertIn("python3 tools/build_android.py wine-fex-plan\n", prebuilt_android)
        # Only the probe step may mention these variables, to clear inherited overrides.
        defaults = "unset UMESHU_GUEST32_MODE UMESHU_SHARED_DATA_MODE"
        self.assertEqual(all_wf.count(defaults), 1)
        for forbidden in (
            "--guest-experimental",
            "UMESHU_GUEST_EXPERIMENTAL",
            "UMESHU_GUEST32_MODE",
            "UMESHU_SHARED_DATA_MODE",
        ):
            self.assertNotIn(forbidden, all_wf.replace(defaults, ""), f"Workflow overrides defaults: {forbidden}")
        import prebuilt_store
        self.assertIn("tools/build_macos.py", prebuilt_store.COMPONENTS["macos-wine"].globs)
        wine_android = prebuilt_android.split("\n  wine-android-arm64:", 1)[1]
        self.assertNotIn("--guest-experimental", wine_android)
        self.assertIn("sh target/android-build/scripts/build_wine_android.sh", wine_android)


if __name__ == "__main__":
    unittest.main()
