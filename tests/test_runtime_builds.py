"""Regression coverage for the media and PE component build entry points."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android
import build_macos
import dxmt_airconv
from ffmpeg_config import FFMPEG_FLAGS
import upstream


def mock_airconv(build, image):
    output = image.with_name(dxmt_airconv.LIBRARY)
    output.write_bytes(b"ARM64")
    return output


def make_pe_fixture(machine, *, wine_builtin=True):
    """Build a minimal PE image with optional Wine builtin DLL signature."""
    data = bytearray(0x100)
    data[0:2] = b"MZ"
    data[0x3C:0x40] = (0x80).to_bytes(4, "little")
    if wine_builtin:
        data[0x40:0x60] = build_android.WINE_BUILTIN_SIG
    data[0x80:0x84] = b"PE\x00\x00"
    data[0x84:0x86] = machine.to_bytes(2, "little")
    return bytes(data)


class RuntimeBuildTest(unittest.TestCase):
    def test_winemetalgl_core_uses_a_clean_fork_and_includes_license_and_source(self):
        with (
            tempfile.TemporaryDirectory() as temp,
            mock.patch.object(build_macos, "ROOT", Path(temp)),
            mock.patch.object(build_macos, "apple_silicon", return_value=True),
            mock.patch.object(upstream, "inspect", return_value={"matches_pin": True, "dirty": False}) as inspect,
            mock.patch.object(upstream, "submodule_pin", return_value="a" * 40),
            mock.patch.object(subprocess, "run") as run,
            mock.patch.object(subprocess, "check_output", return_value="winemetalgl:\n  @rpath/libwinemetalgl.dylib\n") as links,
            mock.patch("builtins.print"),
        ):
            root = Path(temp)
            fork = root / "upstream/winemetalgl"
            (fork / "LICENSES").mkdir(parents=True)
            for name in ("LICENSE", "LICENSES/GPL-3.0.txt", "LICENSES/glslang.txt"):
                (fork / name).write_text(name)
            out = root / "runtime/winemetalgl"
            args = argparse.Namespace(out_dir=out)

            def build(cmd, **kwargs):
                if cmd[:2] == ["cmake", "--build"]:
                    Path(cmd[2]).mkdir()
                    (Path(cmd[2]) / build_macos.WMGL_LIB).write_bytes(b"core")
            run.side_effect = build
            self.assertEqual(build_macos.winemetalgl(args), 0)
            component = inspect.call_args.args[1]
            self.assertEqual(component["url"], "https://github.com/Saramanda9988/WineMetalGL.git")
            configure, compile_core, sign, verify_arch, verify_abi = [call.args[0] for call in run.call_args_list]
            self.assertIn("-DWMGL_HOST_ONLY=ON", configure)
            self.assertIn("-DCMAKE_OSX_ARCHITECTURES=arm64", configure)
            self.assertIn(fork, configure)
            self.assertIn("winemetalgl_core", compile_core)
            self.assertEqual(sign[0], "codesign")
            self.assertEqual(verify_arch[-1], "arm64")
            self.assertIn("wmgl_surface_present_bytes", verify_abi)
            self.assertIn("wmgl_set_buffer_memory", verify_abi)
            self.assertEqual(run.call_args.kwargs["env"]["WINEMETALGL_CRASH_HANDLER"], "0")
            self.assertIn("a" * 40, (out / "SOURCE.txt").read_text())
            self.assertEqual((out / "LICENSES/glslang.txt").read_text(), "LICENSES/glslang.txt")
            self.assertEqual(list(out.rglob("*.dll")), [])
            self.assertEqual(list(build_macos._runtime_libraries(out.parent)), [out / build_macos.WMGL_LIB])
            links.return_value = "core:\n    /System/Library/Frameworks/OpenGL.framework/OpenGL\n"
            with self.assertRaisesRegex(RuntimeError, "dependency"):
                build_macos.verify_winemetalgl_runtime(out)
            (out / "opengl32.dll").touch()
            with self.assertRaisesRegex(RuntimeError, "Unexpected WineMetalGL runtime entry"):
                build_macos.verify_winemetalgl_runtime(out)
            (out / "opengl32.dll").unlink()
            (out / "SOURCE.txt").write_text("wrong gitlink")
            with self.assertRaisesRegex(RuntimeError, "revision"):
                build_macos.verify_winemetalgl_runtime(out)
            (out / "LICENSE").unlink()
            with self.assertRaisesRegex(RuntimeError, "LICENSE"):
                build_macos.verify_winemetalgl_runtime(out)
            inspect.return_value["dirty"] = True
            with self.assertRaisesRegex(RuntimeError, "clean pinned"):
                build_macos.winemetalgl(args)
            with self.assertRaisesRegex(RuntimeError, "upstream checkout"):
                build_macos.output_dir(fork / "out")

    def test_release_stages_winemetalgl_and_checks_both_guest_architectures(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text()
        wmgl_job = prebuilt_macos.split("\n  macos-winemetalgl:", 1)[1].split("\n  macos-ffmpeg:", 1)[0]
        self.assertLess(
            wmgl_job.index("git submodule update --init --depth 1 upstream/winemetalgl"),
            wmgl_job.index("python3 tools/build_macos.py winemetalgl"),
        )
        self.assertIn("python3 tools/prebuilt_store.py push macos-winemetalgl", wmgl_job)

        desktop = release.split("\n  desktop-backend:", 1)[1].split("\n  android-packages:", 1)[0]
        steps = [
            "python3 tools/prebuilt_store.py pull macos-winemetalgl",
            "python3 tools/build_macos.py bundle",
            "runtime/winemetalgl/libwinemetalgl.dylib",
            "sh tests/wgl-probe/build.sh",
            "wmgl_groups=(wgl wmgl)",
            "python3 -m tools.scenarios matrix",
        ]
        positions = [desktop.index(step) for step in steps]
        self.assertEqual(positions, sorted(positions))
        self.assertIn('REQUIRE_WINEMETALGL: "1"', desktop)
        self.assertIn("MTLCreateSystemDefaultDevice", desktop)
        self.assertIn("WineMetalGL GPU tests were not run", desktop)
        self.assertIn('"${wmgl_groups[@]}"', desktop)
        import prebuilt_store
        self.assertIn("upstream/winemetalgl", prebuilt_store.COMPONENTS["macos-winemetalgl"].submodules)
        self.assertIn("upstream/winemetalgl", prebuilt_store.COMPONENTS["macos-wine"].submodules)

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
            mock.patch.dict(os.environ, REQUIRE_FFMPEG="1", REQUIRE_DXMT="1"),
            mock.patch.object(build_macos, "dxmt_tools", return_value={
                "meson": "meson", "ninja": "ninja", "xcrun metal": None,
            }) as dxmt_tools,
            mock.patch("builtins.print"),
        ):
            wine = Path(tmp) / "upstream/wine"
            wine.mkdir(parents=True)
            (wine / "configure.ac").touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=False)), 0)
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 2)
            (wine / "configure").touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 2)
            dxmt = Path(tmp) / "upstream/dxmt"
            dxmt.mkdir()
            (dxmt / "meson.build").touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 2)
            dxmt_tools.return_value["xcrun metal"] = "metal"
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 2)
            header = Path(tmp) / "upstream/winemetalgl/include/winemetalgl/driver.h"
            header.parent.mkdir(parents=True)
            header.touch()
            self.assertEqual(build_macos.check_env(argparse.Namespace(strict=True)), 0)
            report = json.loads((Path(tmp) / "harness/macos-env.json").read_text())
            checks = {row["name"]: row for row in report["checks"]}
            self.assertFalse(checks["cmake"]["optional"])
            for name in ("meson", "ninja", "xcrun metal"):
                self.assertFalse(checks[name]["optional"])

    def test_macos_bundle_checks_wine_ffmpeg_links_before_replacing_archive(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"REQUIRE_FEX": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0"}, clear=True):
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
                with mock.patch.dict(os.environ, REQUIRE_FFMPEG="0", REQUIRE_DXMT="1"):
                    with self.assertRaisesRegex(RuntimeError, "Missing or invalid DXMT"):
                        build_macos.bundle(args)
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
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text()
        prebuilt_android = (ROOT / ".github/workflows/prebuilt-android.yml").read_text()
        desktop = release.split("\n  desktop-backend:", 1)[1].split("\n  android-packages:", 1)[0]
        self.assertIn('REQUIRE_FFMPEG: "1"', desktop)
        self.assertIn("python3 tools/build_macos.py ffmpeg", prebuilt_macos)
        self.assertIn("python3 tools/prebuilt_store.py push macos-ffmpeg", prebuilt_macos)
        wine_job = prebuilt_macos.split("\n  macos-wine:", 1)[1].split("\n  macos-dxmt:", 1)[0]
        wine_steps = [
            "python3 tools/prebuilt_store.py pull macos-ffmpeg",
            "python3 tools/build_macos.py wine-plan",
            "sh target/macos-build/scripts/build_wine_macos.sh",
            "python3 tools/prebuilt_store.py push macos-wine",
        ]
        self.assertEqual([wine_job.index(s) for s in wine_steps], sorted(wine_job.index(s) for s in wine_steps))
        self.assertIn("python3 tools/prebuilt_store.py pull macos-wine", desktop)
        self.assertIn("python3 tools/build_macos.py bundle", desktop)

        import prebuilt_store
        for comp in ("wine-android-arm64", "macos-wine", "macos-ffmpeg"):
            self.assertIn("tools/ffmpeg_config.py", prebuilt_store.COMPONENTS[comp].globs, comp)
        self.assertRegex(prebuilt_android, r"WINE_BUILD_HASH: .*hashFiles\(.*'tools/ffmpeg_config.py'")
        keys = re.findall(r"^ +(?:key: )?(wine-ccache-.*)$", prebuilt_android, re.MULTILINE)
        self.assertTrue(keys)
        for key in keys:
            self.assertIn("env.ANDROID_NDK_VERSION", key)

    def test_release_selects_complete_wine_on_publish_and_reuses_paired_cache(self):
        prebuilt_android = (ROOT / ".github/workflows/prebuilt-android.yml").read_text()
        resolve_job = prebuilt_android.split("\n  resolve:", 1)[1].split("\n  cnc-ddraw-x86:", 1)[0]
        script = textwrap.dedent(resolve_job.split("id: wine-mode", 1)[1].split("run: |\n", 1)[1])
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "output"

            def mode(*, hit=False, force=False, allow_omit=False):
                output.write_text("")
                env = dict(
                    os.environ,
                    HIT=str(hit).lower(),
                    FORCE_BUILD=str(force).lower(),
                    ALLOW_OMIT=str(allow_omit).lower(),
                    GITHUB_OUTPUT=str(output),
                )
                subprocess.run(["bash", "-eu", "-c", script], env=env, check=True, capture_output=True)
                return output.read_text().strip()

            self.assertEqual(mode(hit=False, allow_omit=True), "mode=omit")
            self.assertEqual(mode(hit=False, allow_omit=False), "mode=build")
            self.assertEqual(mode(hit=True, allow_omit=False), "mode=cache")
            self.assertEqual(mode(hit=True, allow_omit=True), "mode=cache")
            self.assertEqual(mode(hit=True, force=True), "mode=build")

    def test_release_fex_policy_for_tags_and_manual_builds(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        script = textwrap.dedent(release.split("python3 - <<'PY'\n", 1)[1].split("\n          PY", 1)[0])
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "output"
            for event, publish, android, macos, expected in (
                ("push", "false", "false", "false", "true"),
                ("workflow_dispatch", "true", "true", "false", "true"),
                ("workflow_dispatch", "true", "false", "true", "true"),
                ("workflow_dispatch", "false", "true", "true", "false"),
            ):
                output.write_text("")
                env = dict(os.environ, EVENT_NAME=event, REF_NAME="v0.1.0-beta.1", INPUT_CHANNEL="beta",
                           INPUT_VERSION="0.1.0-beta.1", INPUT_BUILD_ANDROID=android, INPUT_BUILD_MACOS=macos,
                           INPUT_BUILD_FEX="false", INPUT_BUILD_WINE="false", INPUT_PUBLISH_RELEASE=publish,
                           INPUT_LLVM_MINGW_TAG="", WINE_BUILD_HASH="test", GITHUB_OUTPUT=str(output))
                subprocess.run([sys.executable, "-c", script], env=env, cwd=ROOT, check=True, capture_output=True)
                values = dict(line.split("=", 1) for line in output.read_text().splitlines())
                self.assertEqual(values["build_fex"], expected)
                self.assertEqual(values["publish_release"], "true" if event == "push" else publish)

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

    def test_android_dxvk_cache_requires_complete_arm64ec_code(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(subprocess, "check_output") as readobj:
            parser = argparse.ArgumentParser()
            build_android.add_pe_commands(parser.add_subparsers(), Path(tmp))
            args = parser.parse_args(["dxvk", "--verify-only"])
            for arch, machine in (("x32", 0x014C), ("x64", 0x8664), ("arm64ec", 0xAA64)):
                folder = args.out_dir / arch
                folder.mkdir(parents=True)
                for name in build_android.DXVK_PE_DLLS:
                    (folder / name).write_bytes(make_pe_fixture(machine, wine_builtin=False))
            readobj.return_value = "CHPEMetadata [\n  0x2000 - 0x3000 ARM64EC\n]"
            self.assertEqual(build_android.dxvk(args), 0)
            self.assertEqual(readobj.call_count, len(build_android.DXVK_PE_DLLS))
            readobj.return_value = "CHPEMetadata [\n  0x2000 - 0x3000 ARM64\n]"
            with self.assertRaisesRegex(RuntimeError, "Missing ARM64EC code range"):
                build_android.dxvk(args)
            (args.out_dir / "arm64ec/dxgi.dll").write_bytes(make_pe_fixture(0x014C))
            with self.assertRaisesRegex(RuntimeError, "Expected PE machine"):
                build_android.dxvk(args)

    def test_macos_dxmt_split_compiler_retains_target_objects_and_abi(self):
        with (tempfile.TemporaryDirectory() as tmp,
              mock.patch.object(subprocess, "run") as run,
              mock.patch.object(subprocess, "check_output", return_value="\n".join(dxmt_airconv.EXPORTS)) as nm):
            build = Path(tmp) / "build with spaces"
            (build / "meson-info").mkdir(parents=True)
            for name in ("winemetal.dylib", "winemetal.so"):
                image = build / name
                obj = build / (name + ".p") / "cache.o"
                obj.parent.mkdir()
                obj.touch()
                args = ["-framework", "Metal", "-L/llvm/lib", "-lLLVMCore", "libairconv.a", "libzstd.a"]
                targets = [{"filename": [str(image)], "target_sources": [
                    {"sources": [str(build / "cache.c")]}, {"linker": ["clang++"], "parameters": args},
                ]}]
                (build / "meson-info/intro-targets.json").write_text(json.dumps(targets))
                commands = [{"directory": str(build), "file": "cache.c", "output": str(out)}
                            for out in ("other.p/cache.o", obj.relative_to(build))]
                (build / "compile_commands.json").write_text(json.dumps(commands))
                run.reset_mock()
                lib = dxmt_airconv.relink(build, image)
                compiler, bridge = [call.args[0] for call in run.call_args_list]
                self.assertIn(dxmt_airconv.INSTALL_NAME, compiler)
                self.assertEqual(bridge[-3:], ["-reexport_library", "-Xlinker", lib])
                self.assertIn(obj.resolve(), bridge)
                self.assertIn("Metal", bridge)
                self.assertEqual("-Wl,-rpath," + dxmt_airconv.WINE_RPATH in bridge, name == "winemetal.so")
                for arg in args[2:]:
                    self.assertIn(arg, compiler)
                    self.assertNotIn(arg, bridge)
                obj.unlink()
                with self.assertRaisesRegex(RuntimeError, "Incomplete Meson object list"):
                    dxmt_airconv.relink(build, image)
            nm.return_value = "_LLVMPrivate"
            with self.assertRaisesRegex(RuntimeError, "Unexpected DXMT shader compiler ABI"):
                dxmt_airconv.verify_exports(lib)

    def test_macos_dxmt_pe_build_and_verification(self):
        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(build_macos, "apple_silicon", return_value=True),
            mock.patch.object(build_macos, "dxmt_tools", return_value={"meson": "meson"}),
            mock.patch.object(build_macos, "mingw", return_value="clang"),
            mock.patch.object(build_macos, "dxmt_wine_sdk", return_value="-Dwine_build_path=/sdk"),
            mock.patch.object(build_macos, "link_winemetal", side_effect=mock_airconv),
            mock.patch.object(build_macos, "check_wine_builtin_stamp"),
            mock.patch.object(build_macos, "check_pe_any"),
            mock.patch.object(build_macos, "ROOT", Path(tmp)),
            mock.patch("builtins.print"),
        ):
            src = Path(tmp) / "upstream/dxmt"
            (src / "include/native/directx").mkdir(parents=True)
            (src / "include/native/directx/d3d11.h").touch()
            (src / "meson.build").touch()
            out = Path(tmp) / "dxmt"
            def run(cmd, **kwargs):
                if cmd[0] == "ninja":
                    for name in cmd[3:]:
                        dest = cmd[2] / name.removesuffix(".postproc")
                        dest.parent.mkdir(parents=True, exist_ok=True)
                        dest.write_bytes(b"image")
                elif cmd[0] == "clang":
                    cmd[-1].write_bytes(b"frontend")

            with (mock.patch.object(subprocess, "run", side_effect=run) as runner,
                  mock.patch.object(sys, "argv", ["build_macos.py", "dxmt", "--out-dir", str(out)])):
                self.assertEqual(build_macos.main(), 0)
            setups = [call.args[0] for call in runner.call_args_list if call.args[0][0] == "meson"]
            self.assertEqual([cmd[cmd.index("--cross-file") + 1].name for cmd in setups],
                             ["build-win32.txt", "build-win64.txt", "build-arm64ec.txt"])
            stamps = [call.args[0] for call in runner.call_args_list
                      if call.args[0][0] == "ninja" and call.args[0][-1].endswith(".postproc")]
            self.assertEqual(len(stamps), 3)
            self.assertTrue(all(cmd[3:] == ["src/winemetal/winemetal.dll.postproc"] for cmd in stamps))
            self.assertTrue(any(call.args[0][0] == "install_name_tool"
                                and "@executable_path/../../.." in call.args[0] for call in runner.call_args_list))
            self.assertTrue((out / "winemetal.so").is_file())
            self.assertEqual((out / dxmt_airconv.LIBRARY).read_bytes(), b"ARM64")
            self.assertEqual((out / "LICENSE.zstd").read_bytes(), build_macos.DXMT_ZSTD_LICENSE.read_bytes())
            for arch in ("x32", "x64", "arm64ec"):
                directory = out / arch
                build_macos.verify_dxmt_pe_set(directory)
                self.assertTrue((directory / "winemetal.dll").is_file())
                for dll in ("d3d8", "d3d9", "d3d10", "d3d10_1", "d3d10core", "d3d11", "dxgi"):
                    image = directory / f"{dll}.dll"
                    original = image.read_bytes()
                    image.write_bytes(b"")
                    with self.assertRaisesRegex(RuntimeError, image.name):
                        build_macos.verify_dxmt_pe_set(directory)
                    image.write_bytes(original)

    def test_macos_dxmt_native_build_modes_and_proxy_bundle(self):
        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(build_macos, "apple_silicon", return_value=True),
            mock.patch.object(build_macos, "dxmt_tools", return_value={"meson": None}) as tools,
            mock.patch.object(build_macos, "mingw", return_value=None) as cc,
            mock.patch.object(build_macos, "check_pe_any"),
            mock.patch.object(build_macos, "check_wine_builtin_stamp"),
            mock.patch.object(build_macos, "PLATFORM", Path(tmp) / "platform"),
            mock.patch.dict(os.environ, REQUIRE_FFMPEG="0", REQUIRE_FEX="0", REQUIRE_DXMT="0", REQUIRE_WINEMETALGL="0"),
            mock.patch("builtins.print"),
        ):
            root = Path(tmp)
            runtime = root / "runtime"
            out = runtime / "dxmt"

            def run(cmd, **kwargs):
                if cmd[0] == "make":
                    directory = Path(cmd[3].split("=", 1)[1])
                    directory.mkdir(exist_ok=True)
                    if cmd[4] == "unix-dylib":
                        (directory / "libwine_dxmt_native.dylib").write_bytes(b"ARM64")
                        (directory / "dxmt_native.so").write_bytes(b"ARM64")
                    elif cmd[4] == "pe-x86":
                        for name in (*build_macos.DXMT_PE_DLLS, "dxmt_native.dll"):
                            (directory / name).write_bytes(b"PE")

            def meson(build):
                build.mkdir()
                for name in ("winemetal", "dxgi", "d3d11", "d3d10core", "d3d9", "d3d8"):
                    (build / f"{name}.dylib").write_bytes(b"Metal")

            with (mock.patch.object(subprocess, "run", side_effect=run),
                  mock.patch.object(build_macos, "link_winemetal", side_effect=mock_airconv),
                  mock.patch.object(build_macos, "dxmt_meson", side_effect=meson)):
                argv = ["build_macos.py", "dxmt-native", "--out-dir", str(out)]
                with mock.patch.object(sys, "argv", argv + ["--unix-only"]):
                    self.assertEqual(build_macos.main(), 0)
                tools.assert_not_called()
                with self.assertRaisesRegex(RuntimeError, "i686-w64-mingw32-clang"):
                    build_macos.dxmt_native(argparse.Namespace(out_dir=out, unix_only=False, strict=False))
                self.assertTrue((out / "dxmt_native.so").is_file())
                args = argparse.Namespace(out_dir=out, unix_only=False, strict=True)
                with self.assertRaisesRegex(RuntimeError, "meson"):
                    build_macos.dxmt_native(args)
                tools.return_value = {"meson": "meson", "ninja": "ninja", "xcrun metal": "metal"}
                cc.return_value = "i686-w64-mingw32-clang"
                self.assertEqual(build_macos.dxmt_native(args), 0)
            display = runtime / "display"
            display.mkdir()
            for name in (build_macos.DISPLAY_LIB, build_macos.LAYER_LIB, build_macos.LAYER_JSON):
                (display / name).write_bytes(b"display")
            args = argparse.Namespace(runtime_dir=runtime, out_dir=root, backend=root / "backend",
                                      display_dir=None, version="test", framework=None, player_app=None)
            args.backend.write_bytes(b"backend")
            build_macos.bundle(args)
            bundle = root / build_macos.BUNDLE
            self.assertIn("dxmt", json.loads((bundle / "manifest.json").read_text())["components"])
            self.assertIn("dxmt-airconv", json.loads((bundle / "manifest.json").read_text())["components"])
            for name in (dxmt_airconv.LIBRARY, "LICENSE.zstd", "libwine_dxmt_native.dylib", "dxmt_native.so", "x32-native/dxmt_native.dll",
                         "x32-native/d3d9.dll", "d3d8.dylib"):
                self.assertTrue((bundle / "runtime/dxmt" / name).is_file())
                source = out / name
                content = source.read_bytes()
                source.write_bytes(b"")
                with self.assertRaisesRegex(RuntimeError, name):
                    build_macos.bundle(args)
                source.write_bytes(content)
                self.assertEqual((bundle / "runtime/dxmt" / name).read_bytes(), content)
            (out / "arm64ec").mkdir()
            with self.assertRaisesRegex(RuntimeError, "arm64ec"):
                build_macos.bundle(args)

    def test_macos_dxmt_requires_native_libraries_and_all_four_pe_sets(self):
        with (tempfile.TemporaryDirectory() as tmp,
              mock.patch.object(subprocess, "run") as run,
              mock.patch.object(subprocess, "check_output") as output):
            root = Path(tmp)
            def query(cmd, **kwargs):
                if cmd[:2] == ["otool", "-l"]:
                    return ("path @executable_path/../../.. (offset 12)\n"
                            "path @loader_path (offset 12)\n"
                            f"path {dxmt_airconv.WINE_RPATH} (offset 12)\n"
                            f"Load command 6\ncmd LC_REEXPORT_DYLIB\nname {dxmt_airconv.INSTALL_NAME} (offset 24)")
                if cmd[0] == "nm":
                    return "\n".join(dxmt_airconv.EXPORTS)
                if cmd[0] == "otool":
                    return "test:\n\t@rpath/winemetal.dylib (compatibility version 0.0.0)\n"
                return "CHPEMetadata [\n    0x1000 - 0x2000  ARM64EC\n]"
            output.side_effect = query
            with self.assertRaisesRegex(RuntimeError, "Missing or invalid DXMT"):
                build_macos.verify_dxmt_runtime(root / "missing")
            for name in (build_macos.DXMT_BRIDGE, "dxmt_native.so", "winemetal.so"):
                (root / name).write_bytes(b"ARM64")
            for arch, machine in (("x32-native", 0x14C), ("x32", 0x14C), ("arm64ec", 0xAA64), ("x64", 0x8664)):
                (root / arch).mkdir()
                bridge = "dxmt_native.dll" if arch == "x32-native" else "winemetal.dll"
                for name in (*build_macos.DXMT_PE_DLLS, bridge):
                    (root / arch / name).write_bytes(make_pe_fixture(machine))
            with self.assertRaisesRegex(RuntimeError, dxmt_airconv.LIBRARY):
                build_macos.verify_dxmt_runtime(root)
            (root / dxmt_airconv.LIBRARY).write_bytes(b"ARM64")
            (root / "LICENSE.zstd").write_bytes(build_macos.DXMT_ZSTD_LICENSE.read_bytes())
            with self.assertRaisesRegex(RuntimeError, "winemetal.dylib"):
                build_macos.verify_dxmt_runtime(root)
            for name in build_macos.DXMT_NATIVE_LIBS:
                (root / f"{name}.dylib").write_bytes(b"ARM64")
            build_macos.verify_dxmt_runtime(root)
            self.assertEqual(run.call_count, len(build_macos.DXMT_NATIVE_LIBS) + 4)
            output.side_effect = lambda cmd, **kw: query(cmd).replace("LC_REEXPORT_DYLIB", "LC_LOAD_DYLIB")
            with self.assertRaisesRegex(RuntimeError, "must re-export"):
                build_macos.verify_dxmt_runtime(root)
            output.side_effect = lambda cmd, **kw: query(cmd).replace("_DXSOCompile", "_LLVMUnexpected")
            with self.assertRaisesRegex(RuntimeError, "Unexpected DXMT shader compiler ABI"):
                build_macos.verify_dxmt_runtime(root)
            output.side_effect = None
            output.return_value = "Format: COFF-ARM64"
            with self.assertRaisesRegex(RuntimeError, "CHPE metadata"):
                build_macos.verify_dxmt_runtime(root)
            output.side_effect = lambda cmd, **kw: (
                "test:\n\t/opt/homebrew/lib/foo.dylib" if cmd[0] == "otool" else query(cmd))
            with self.assertRaisesRegex(RuntimeError, "Non-relocatable"):
                build_macos.verify_dxmt_runtime(root)
            output.side_effect = lambda cmd, **kw: (
                "path @loader_path/../../ (offset 12)" if cmd[:2] == ["otool", "-l"] else query(cmd))
            with self.assertRaisesRegex(RuntimeError, "isolated prefix"):
                build_macos.verify_dxmt_runtime(root)
            output.side_effect = query
            for arch in ("x32-native", "x32", "arm64ec", "x64"):
                (root / arch).rename(root / "missing")
                with self.assertRaisesRegex(RuntimeError, arch):
                    build_macos.verify_dxmt_runtime(root)
                (root / "missing").rename(root / arch)
            dll = root / "arm64ec/winemetal.dll"
            dll.write_bytes(make_pe_fixture(0x8664))
            with self.assertRaisesRegex(RuntimeError, "Expected PE machine"):
                build_macos.verify_dxmt_runtime(root)
            dll.write_bytes(make_pe_fixture(0xAA64, wine_builtin=False))
            with self.assertRaisesRegex(RuntimeError, "Wine builtin DLL"):
                build_macos.verify_dxmt_runtime(root)

    def test_macos_dxmt_builds_wine_imports_without_packaging_the_sdk(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(subprocess, "run") as run:
            root = Path(tmp)
            unix = root / "wine/lib/wine/aarch64-unix"
            unix.mkdir(parents=True)
            build = root / "sdk"
            with mock.patch.object(build_macos, "RUNTIME", root):
                with self.assertRaisesRegex(RuntimeError, "ntdll.so"):
                    build_macos.dxmt_wine_sdk(build, ["x64"])
                for name in ("ntdll.so", "winemac.so"):
                    (unix / name).touch()

                def command(cmd, **kwargs):
                    if cmd[0] == "make":
                        for module in ("ntdll", "winemac.drv"):
                            (build / "dlls" / module).mkdir(parents=True)
                run.side_effect = command
                self.assertEqual(build_macos.dxmt_wine_sdk(build, ["x64"]), f"-Dwine_build_path={build}")
                self.assertIn("--without-freetype", run.call_args_list[0].args[0])
                targets = run.call_args.args[0]
                for cpu in ("aarch64", "x86_64"):
                    self.assertIn(f"libs/winecrt0/{cpu}-windows/libwinecrt0.a", targets)
                    self.assertIn(f"dlls/ntdll/{cpu}-windows/libntdll.a", targets)
                    self.assertIn(f"dlls/dbghelp/{cpu}-windows/libdbghelp.a", targets)
                self.assertEqual((build / "dlls/winemac.drv/winemac.so").resolve(), (unix / "winemac.so").resolve())

    def test_release_builds_dxmt_before_desktop_bundle(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text()
        dxmt_job = prebuilt_macos.split("\n  macos-dxmt:", 1)[1]
        self.assertIn("needs: [resolve, macos-wine]", dxmt_job)
        self.assertLess(dxmt_job.index("upstream/dxmt"), dxmt_job.index("python3 tools/build_macos.py dxmt-native"))
        self.assertLess(
            dxmt_job.index("python3 tools/prebuilt_store.py pull macos-wine"),
            dxmt_job.index("python3 tools/build_macos.py dxmt --arch all"),
        )
        self.assertIn("xcodebuild -downloadComponent MetalToolchain", dxmt_job)
        self.assertIn("DXMT_LLVM_PATH=", dxmt_job)
        self.assertIn("python3 tools/prebuilt_store.py push macos-dxmt", dxmt_job)

        desktop = release.split("\n  desktop-backend:", 1)[1].split("\n  android-packages:", 1)[0]
        self.assertIn("prebuilt-macos", desktop.split("    if:", 1)[0])
        self.assertIn("runtime/dxmt/libwine_dxmt_native.dylib", desktop)
        self.assertIn("runtime/dxmt/x32-native/d3d11.dll", desktop)
        self.assertIn('REQUIRE_DXMT: "1"', desktop)
        self.assertLess(
            desktop.index("python3 tools/prebuilt_store.py pull macos-dxmt"),
            desktop.index("python3 tools/build_macos.py bundle"),
        )
        self.assertLess(
            desktop.index("python3 tools/build_macos.py bundle"),
            desktop.index("make -C crates/umeshu-dxmt native-test"),
        )

    def test_release_supports_selecting_android_and_macos_platforms(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        prebuilt_android = (ROOT / ".github/workflows/prebuilt-android.yml").read_text()
        for token in (
            "build_android:",
            "build_macos:",
            "needs.prepare.outputs.build_android == 'true'",
            "needs.prepare.outputs.build_macos == 'true'",
            "At least one platform (build_android or build_macos) must be enabled",
            "(needs.prepare.outputs.build_android != 'true' || needs.android-packages.result == 'success')",
            "(needs.prepare.outputs.build_macos != 'true' || needs.desktop-backend.result == 'success')",
        ):
            self.assertIn(token, release)
        self.assertNotIn("handoff-", release)
        self.assertIn("uses: ./.github/workflows/prebuilt-shared.yml", release)
        self.assertIn("uses: ./.github/workflows/prebuilt-android.yml", release)
        self.assertIn("uses: ./.github/workflows/prebuilt-macos.yml", release)
        try:
            import yaml
        except ImportError:
            yaml = None
        if yaml is not None:
            data = yaml.safe_load(release)
            inputs = data[True]["workflow_dispatch"]["inputs"]
            self.assertTrue(inputs["build_android"]["default"])
            self.assertTrue(inputs["build_macos"]["default"])
            jobs = data["jobs"]
            for android_job in ("prebuilt-android", "pe-probes", "rust-host-arm64", "android-packages"):
                self.assertIn("build_android == 'true'", str(jobs[android_job].get("if", "")), android_job)
            for macos_job in ("prebuilt-macos", "desktop-backend"):
                self.assertIn("build_macos == 'true'", str(jobs[macos_job].get("if", "")), macos_job)
            self.assertIn("always()", str(jobs["publish-release"].get("if", "")))
            self.assertEqual(data["permissions"]["actions"], "write")
            self.assertEqual(data["permissions"]["packages"], "write")
            self.assertTrue(jobs["desktop-backend"]["strategy"]["fail-fast"])
            for build_job in ("pe-probes", "rust-host-arm64", "desktop-backend", "android-packages"):
                abort_steps = [s for s in jobs[build_job]["steps"] if s.get("name") == "Abort release run on failure"]
                self.assertEqual(len(abort_steps), 1, build_job)
                self.assertEqual(abort_steps[0].get("if"), "failure()")
                self.assertIn("gh run cancel", abort_steps[0].get("run", ""))
            self.assertIn("contains(needs.*.result, 'failure')", str(jobs["release-status"].get("if", "")))
            pa_jobs = yaml.safe_load(prebuilt_android)["jobs"]
            self.assertTrue(pa_jobs["dxvk-pe"]["strategy"]["fail-fast"])
            archs = pa_jobs["dxvk-pe"]["strategy"]["matrix"]["include"]
            self.assertEqual({a["arch"] for a in archs}, {"x32", "x64", "arm64ec"})
            self.assertIn("target/dxvk/arm64ec", str(jobs["android-packages"]))
            self.assertIn("dxvk-arm64ec", str(jobs["android-packages"]))

    def test_macos_wine_script_uses_apple_clang_shim_and_llvm_mingw(self):
        self.assertIn('CC="/usr/bin/clang" CXX="/usr/bin/clang++"', build_macos.WINE_COMMANDS)
        self.assertNotIn("xcrun --find clang", build_macos.WINE_COMMANDS)
        self.assertIn('--with-mingw=$LLVM_MINGW/bin/clang', build_macos.WINE_COMMANDS)
        self.assertLess(build_macos.WINE_COMMANDS.index(build_macos.WINE_CODESIGN_ENV),
                        build_macos.WINE_COMMANDS.index('"$src/configure" --build='))
        self.assertGreater(build_macos.WINE_COMMANDS.index(build_macos.WINE_SIGN_INSTALLED),
                           build_macos.WINE_COMMANDS.index('make install-lib'))
        subprocess.run(["sh", "-n"], input=build_macos.WINE_CODESIGN_SETUP, text=True, check=True)

    def test_macos_wine_loader_reserves_guest_layout_only_when_provisioned(self):
        check = build_macos.WINE_VERIFY_LOADER_LAYOUT
        commands = build_macos.WINE_COMMANDS
        self.assertLess(commands.index("make install-lib"), commands.index(check))
        self.assertLess(commands.index(check), commands.index(build_macos.WINE_SIGN_INSTALLED))
        self.assertLess(commands.index(check), commands.index('"$arm64_loader" --version'))
        script = r'''
set -eu
arm64_loader="wine.app/Contents/MacOS/wine"
otool() {
    test "$1" = -l && test "$2" = "$arm64_loader" && test "${OTOOL_FAIL:-0}" = 0 || return 1
    printf '  segname __PAGEZERO\n   vmaddr 0x0000000000000000\n   vmsize %s\n' "$SIZE"
    printf '  segname __TEXT\n   vmsize 0x0000000000004000\n'
    printf '%s' "${EXTRA_CMDS:-}"
}
''' + build_macos.WINE_CODESIGN_ENV + 'sh -c \'printf "%s\\n" "${WINE_MACOS_LEGACY_X18-<unset>}"\'\n' + check

        def build_ver(sdk):
            return ("Load command 8\n      cmd LC_BUILD_VERSION\n    minos 26.4\n"
                    + (f"      sdk {sdk}\n" if sdk else "") + "   ntools 1\n")

        min_12 = "Load command 7\n      cmd LC_VERSION_MIN_MACOSX\n      sdk 12.0\n"

        def run_check(experimental, identity, profile, size, extra_cmds="", leak_x18=None, otool_fail=False):
            env = {k: v for k, v in os.environ.items() if k not in ("CODESIGN_IDENTITY", "WINE_MACOS_LEGACY_X18")}
            env.update(PROVISIONING_PROFILE=profile, SIZE=size, EXTRA_CMDS=extra_cmds, OTOOL_FAIL=str(int(otool_fail)),
                       wine_experimental_marker=build_android.WINE_GUEST_EXPERIMENTAL_MARKER if experimental else "",
                       **({} if identity is None else {"CODESIGN_IDENTITY": identity}),
                       **({} if leak_x18 is None else {"WINE_MACOS_LEGACY_X18": leak_x18}))
            return subprocess.run(["sh", "-c", script], env=env, capture_output=True, text=True)

        bad_sdks = (
            ("", "missing"), (build_ver("26.4"), "26.4"), (build_ver("12.1"), "12.1"), (build_ver("n/a"), "n/a"),
            (min_12 + build_ver("26.4"), "26.4"), (build_ver(None) + min_12, "missing"),
        )
        cases = (
            (None, "", False), (" - ", "", False), ("-", "", False), ("-", "ignored.provisionprofile", False),
            ("Developer ID", "", False), ("Developer ID", "wine.provisionprofile", True),
        )
        for experimental, (identity, profile, provisioned) in ((e, c) for e in (False, True) for c in cases):
            expect_x18 = not provisioned
            expected = "0x0000000200000000" if provisioned else "0x0000000100000000"
            valid_cmds = build_ver("12.0") if expect_x18 else ""
            for size in ("0x0000000100000000", "0x0000000200000000", ""):
                with self.subTest(experimental=experimental, identity=identity, profile=profile, size=size):
                    proc = run_check(experimental, identity, profile, size, valid_cmds, None if expect_x18 else "1")
                    self.assertEqual(proc.stdout.strip(), "1" if expect_x18 else "<unset>")
                    if (identity or "-").strip() in ("", "-") and profile:
                        self.assertIn("Ignoring PROVISIONING_PROFILE", proc.stderr)
                    if size == expected:
                        self.assertEqual(proc.returncode, 0, proc.stderr)
                    else:
                        self.assertNotEqual(proc.returncode, 0, proc.stderr)
                        self.assertIn("Unexpected __PAGEZERO", proc.stderr)
            if expect_x18:
                for extra_cmds, seen in bad_sdks:
                    with self.subTest(identity=identity, profile=profile, bad_sdk=seen, spoof=min_12 in extra_cmds):
                        proc = run_check(experimental, identity, profile, expected, extra_cmds, "0")
                        self.assertEqual(proc.stdout.strip(), "1")
                        self.assertNotEqual(proc.returncode, 0)
                        self.assertRegex(proc.stderr, rf"Unexpected LC_BUILD_VERSION sdk .*: {re.escape(seen)}, expected 12\.0")
            else:
                proc = run_check(experimental, identity, profile, expected, build_ver("26.4"), "1")
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(proc.stdout.strip(), "<unset>")
        self.assertNotEqual(run_check(True, "-", "", "0x100000000", build_ver("12.0"), otool_fail=True).returncode, 0)

    def test_macos_codesign_distinguishes_adhoc_and_formal_signing(self):
        import plistlib

        with mock.patch.dict(os.environ, {}, clear=True):
            self.assertEqual(build_macos.codesign_identity(), "-")
            self.assertFalse(build_macos.is_formal_codesign_identity())
            cmd = build_macos.codesign_command("/tmp/wine", hardened_runtime=True, entitlements="/tmp/e.plist")
            self.assertNotIn("--options", cmd)
            self.assertEqual(cmd, ["codesign", "--force", "--sign", "-", "--entitlements", "/tmp/e.plist", "/tmp/wine"])
        for blank in ("", "   ", "-"):
            with mock.patch.dict(os.environ, {"CODESIGN_IDENTITY": blank}, clear=True):
                self.assertEqual(build_macos.codesign_identity(), "-")
                self.assertFalse(build_macos.is_formal_codesign_identity())
                self.assertNotIn(
                    "--options",
                    build_macos.codesign_command("/tmp/wine", hardened_runtime=True),
                )
        formal = "Developer ID Application: Umeshu Test (TEAM123456)"
        with mock.patch.dict(os.environ, {"CODESIGN_IDENTITY": f"  {formal}  "}, clear=True):
            self.assertEqual(build_macos.codesign_identity(), formal)
            self.assertTrue(build_macos.is_formal_codesign_identity())
            self.assertEqual(
                build_macos.codesign_command("/tmp/wine", hardened_runtime=True, entitlements="/tmp/e.plist"),
                ["codesign", "--force", "--sign", formal, "--options", "runtime",
                 "--entitlements", "/tmp/e.plist", "/tmp/wine"],
            )
            self.assertEqual(
                build_macos.codesign_command("/tmp/lib.dylib", hardened_runtime=False),
                ["codesign", "--force", "--sign", formal, "/tmp/lib.dylib"],
            )

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            scripts = root / "scripts"
            with mock.patch.object(build_macos.upstream, "submodule_pin", return_value="a" * 40), mock.patch("builtins.print"):
                build_macos.wine_plan(argparse.Namespace(out_dir=scripts))
                build_macos.wine_plan(argparse.Namespace(guest_experimental=True, out_dir=root / "exp-scripts"))
            for path, marker in ((scripts, ""), (root / "exp-scripts", build_android.WINE_GUEST_EXPERIMENTAL_MARKER)):
                plan_text = (path / "build_wine_macos.sh").read_text(encoding="utf-8")
                self.assertLess(plan_text.index(f"\nwine_experimental_marker={marker}\n"),
                                plan_text.index(build_macos.WINE_CODESIGN_ENV))
            ent = plistlib.loads((scripts / "wine-entitlements.plist").read_bytes())
            self.assertTrue(ent["com.apple.security.cs.allow-jit"])
            self.assertTrue(ent["com.apple.security.cs.allow-unsigned-executable-memory"])
            self.assertNotIn("com.apple.security.cs.disable-library-validation", ent)

            # Exercise WINE_CODESIGN_SETUP with a recording fake codesign executable.
            fake_bin = root / "fake-bin"
            fake_bin.mkdir()
            log_file = root / "codesign.log"
            fake_cs = fake_bin / "codesign"
            fake_cs.write_text(
                "#!/bin/sh\n"
                'printf "%s\\n" "$*" >> "$CODESIGN_LOG"\n',
                encoding="utf-8",
            )
            fake_cs.chmod(0o755)

            prefix = root / "wine"
            unix = prefix / "lib/wine/aarch64-unix"
            app_bin = unix / "wine.app/Contents/MacOS"
            (prefix / "bin").mkdir(parents=True)
            app_bin.mkdir(parents=True)
            (app_bin.parent / "Info.plist").write_text("<plist/>", encoding="utf-8")
            profile = root / "developer profile.provisionprofile"
            profile.write_bytes(b"formal-profile")
            embedded = app_bin.parent / "embedded.provisionprofile"
            embedded.write_bytes(b"stale-profile")
            for rel in (
                "bin/wine",
                "bin/wineserver",
                "lib/wine/aarch64-unix/ntdll.so",
                "lib/wine/aarch64-unix/win32u.so",
                "lib/wine/aarch64-unix/libavcodec.61.dylib",
                "lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
            ):
                p = prefix / rel
                p.write_bytes(b"macho")
                p.chmod(0o755)
            src = root / "src"
            (src / "loader").mkdir(parents=True)
            (src / "loader/wine_arm64_entitlements.plist").write_bytes(
                plistlib.dumps({"com.apple.developer.cross-architecture-support": True})
            )
            work = root / "work"
            work.mkdir()

            def run_sign(extra_env, *, experimental=False):
                if log_file.exists():
                    log_file.unlink()
                env = {
                    "PATH": f"{fake_bin}:{os.environ.get('PATH', os.defpath)}",
                    "CODESIGN_LOG": str(log_file),
                    **extra_env,
                }
                preamble = (
                    f"prefix={prefix}\n"
                    f"scripts={scripts}\n"
                    f"src={src}\n"
                    f"work={work}\n"
                    f"wine_experimental_marker={build_android.WINE_GUEST_EXPERIMENTAL_MARKER if experimental else ''}\n"
                )
                return subprocess.run(
                    ["sh", "-eu", "-c", preamble + build_macos.WINE_CODESIGN_SETUP],
                    env=env, capture_output=True, text=True, check=True,
                ), log_file.read_text(encoding="utf-8").splitlines()

            # Ad-hoc (unset / blank / "-") never passes --options runtime and keeps JIT entitlements.
            for extra in ({}, {"CODESIGN_IDENTITY": ""}, {"CODESIGN_IDENTITY": " - "}):
                res, calls = run_sign(extra)
                self.assertIn("relocated guest memory", res.stderr)
                self.assertTrue(calls)
                self.assertFalse(any("--options runtime" in line for line in calls), calls)
                loader_calls = [line for line in calls if line.endswith("/bin/wine") or line.endswith("/wine.app")]
                self.assertEqual(len(loader_calls), 2, calls)
                for line in loader_calls:
                    self.assertIn("--sign -", line)
                    self.assertIn("--entitlements", line)
                server_calls = [line for line in calls if line.endswith("/bin/wineserver")]
                self.assertEqual(len(server_calls), 1, calls)
                self.assertNotIn("--entitlements", server_calls[0])
                self.assertTrue(any(line.endswith("/ntdll.so") for line in calls), calls)
                self.assertTrue(any(line.endswith("/libavcodec.61.dylib") for line in calls), calls)

            # Ad-hoc ignores PROVISIONING_PROFILE so restricted entitlements do not cause AMFI SIGKILL.
            res, calls = run_sign({"PROVISIONING_PROFILE": "/tmp/dev.provisionprofile"})
            self.assertIn("Ignoring PROVISIONING_PROFILE", res.stderr)
            self.assertFalse(embedded.exists())
            self.assertFalse(any("wine-merged-entitlements.plist" in line for line in calls))

            # Formal identity preserves Hardened Runtime on executables and signs all Unix libs with same identity.
            res, calls = run_sign({"CODESIGN_IDENTITY": formal, "PROVISIONING_PROFILE": str(profile)})
            self.assertEqual(res.stderr, "")
            loader_calls = [line for line in calls if line.endswith("/bin/wine") or line.endswith("/wine.app")]
            self.assertEqual(len(loader_calls), 2, calls)
            for line in loader_calls:
                self.assertIn(f"--sign {formal}", line)
                self.assertIn("--options runtime", line)
                if line.endswith("/wine.app"):
                    self.assertIn("wine-merged-entitlements.plist", line)
                else:
                    self.assertIn("wine-entitlements.plist", line)
            self.assertEqual(embedded.read_bytes(), profile.read_bytes())
            merged = plistlib.loads((work / "wine-merged-entitlements.plist").read_bytes())
            self.assertTrue(merged["com.apple.security.cs.allow-jit"])
            self.assertTrue(merged["com.apple.security.cs.allow-unsigned-executable-memory"])
            self.assertTrue(merged["com.apple.developer.cross-architecture-support"])
            self.assertNotIn("com.apple.security.cs.disable-library-validation", merged)
            server_calls = [line for line in calls if line.endswith("/bin/wineserver")]
            self.assertEqual(len(server_calls), 1, calls)
            self.assertIn("--options runtime", server_calls[0])
            self.assertNotIn("--entitlements", server_calls[0])
            for lib_suffix in ("/ntdll.so", "/win32u.so", "/libavcodec.61.dylib"):
                lib_calls = [line for line in calls if line.endswith(lib_suffix)]
                self.assertEqual(len(lib_calls), 1, calls)
                self.assertIn(f"--sign {formal}", lib_calls[0])
                self.assertNotIn("--options runtime", lib_calls[0])

            # Reusing the installation with no profile must clear old authorization.
            res, calls = run_sign({"CODESIGN_IDENTITY": formal})
            self.assertIn("relocated guest memory", res.stderr)
            self.assertFalse(embedded.exists())
            self.assertFalse(any("wine-merged-entitlements.plist" in line for line in calls))

            # Experimental unprovisioned signing uses the legacy 12.0 SDK x18 warning unless formally provisioned.
            exp_warn = ("Experimental development build without a Wine provisioning profile; "
                        "using legacy macOS 12.0 SDK x18 loader ABI (isolated from release builds).")
            for extra, expect_runtime in (({}, False), ({"CODESIGN_IDENTITY": "-", "PROVISIONING_PROFILE": str(profile)}, False),
                                          ({"CODESIGN_IDENTITY": formal}, True)):
                with self.subTest(experimental=True, extra=extra):
                    embedded.write_bytes(b"stale-profile")
                    res, calls = run_sign(extra, experimental=True)
                    self.assertNotIn("cross-architecture-support", res.stderr)
                    self.assertIn(exp_warn, res.stderr)
                    self.assertFalse(embedded.exists())
                    self.assertFalse(any("wine-merged-entitlements.plist" in line for line in calls))
                    self.assertEqual(any("--options runtime" in line for line in calls), expect_runtime)
                    if extra.get("PROVISIONING_PROFILE"):
                        self.assertIn("Ignoring PROVISIONING_PROFILE", res.stderr)
            res, calls = run_sign({"CODESIGN_IDENTITY": formal, "PROVISIONING_PROFILE": str(profile)}, experimental=True)
            self.assertEqual(res.stderr, "")
            self.assertEqual(embedded.read_bytes(), profile.read_bytes())
            self.assertTrue(any("wine-merged-entitlements.plist" in line for line in calls))

    def test_macos_verify_wine_codesign_rejects_adhoc_runtime_and_team_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            wine = Path(tmp) / "wine"
            unix = wine / "lib/wine/aarch64-unix"
            (wine / "bin").mkdir(parents=True)
            (unix / "wine.app/Contents/MacOS").mkdir(parents=True)
            (wine / "bin/wine").write_bytes(b"loader")
            (unix / "wine.app/Contents/MacOS/wine").write_bytes(b"loader")
            (unix / "ntdll.so").write_bytes(b"ntdll")

            def fake_proc(stderr):
                return subprocess.CompletedProcess(["codesign"], 0, stdout="", stderr=stderr)

            adhoc_runtime = (
                "CodeDirectory v=20500 size=462 flags=0x10002(adhoc,runtime) hashes=3+7\n"
                "Signature=adhoc\n"
                "TeamIdentifier=not set\n"
            )
            adhoc_ok = (
                "CodeDirectory v=20400 size=454 flags=0x2(adhoc) hashes=3+7\n"
                "Signature=adhoc\n"
                "TeamIdentifier=not set\n"
            )
            formal_team_a = (
                "CodeDirectory v=20500 size=462 flags=0x10000(runtime) hashes=3+7\n"
                "Authority=Developer ID Application: Umeshu (TEAMAAAAA1)\n"
                "TeamIdentifier=TEAMAAAAA1\n"
            )
            formal_lib_a = (
                "CodeDirectory v=20400 size=462 flags=0x0(none) hashes=3+7\n"
                "Authority=Developer ID Application: Umeshu (TEAMAAAAA1)\n"
                "TeamIdentifier=TEAMAAAAA1\n"
            )

            with mock.patch.object(build_macos.shutil, "which", return_value="/usr/bin/codesign"):
                with mock.patch.object(subprocess, "run", side_effect=lambda cmd, **kw: fake_proc(
                    adhoc_ok if cmd[-1].endswith("ntdll.so") else adhoc_runtime
                )):
                    with self.assertRaisesRegex(RuntimeError, "Hardened Runtime"):
                        build_macos.verify_wine_codesign(wine)

                with mock.patch.object(subprocess, "run", side_effect=lambda cmd, **kw: fake_proc(adhoc_ok)):
                    build_macos.verify_wine_codesign(wine)

                with mock.patch.object(subprocess, "run", side_effect=lambda cmd, **kw: fake_proc(
                    formal_lib_a if cmd[-1].endswith("ntdll.so") else formal_team_a
                )):
                    build_macos.verify_wine_codesign(wine)

                with mock.patch.object(subprocess, "run", side_effect=lambda cmd, **kw: fake_proc(
                    adhoc_ok if cmd[-1].endswith("ntdll.so") else formal_team_a
                )):
                    with self.assertRaisesRegex(RuntimeError, "TeamIdentifier=TEAMAAAAA1"):
                        build_macos.verify_wine_codesign(wine)

    def test_macos_platform_makefile_respects_codesign_identity(self):
        import plistlib

        ent = plistlib.loads((ROOT / "platforms/macos/umeshu/entitlements.plist").read_bytes())
        self.assertTrue(ent["com.apple.security.cs.allow-jit"])
        self.assertTrue(ent["com.apple.security.cs.allow-unsigned-executable-memory"])
        self.assertNotIn("com.apple.security.cs.disable-library-validation", ent)

        def dry_run(extra_env):
            env = {k: v for k, v in os.environ.items() if k != "CODESIGN_IDENTITY"}
            env.update(extra_env)
            proc = subprocess.run(
                ["make", "-C", str(ROOT / "platforms/macos/umeshu"), "-n", "player-app"],
                env=env, capture_output=True, text=True, check=True,
            )
            return [line.strip() for line in proc.stdout.splitlines() if "codesign" in line]

        for extra in ({}, {"CODESIGN_IDENTITY": ""}, {"CODESIGN_IDENTITY": " - "}):
            lines = dry_run(extra)
            self.assertTrue(lines)
            self.assertTrue(all('--sign "-"' in line for line in lines), lines)
            self.assertFalse(any("--options runtime" in line for line in lines), lines)

        # Include a standalone hyphen inside the identity to confirm full-string equality (not word filter).
        formal = "Developer ID Application: Umeshu - Test (TEAM123456)"
        lines = dry_run({"CODESIGN_IDENTITY": f"  {formal}  "})
        self.assertTrue(lines)
        self.assertTrue(all(f'--sign "{formal}"' in line for line in lines), lines)
        self.assertFalse(any('--sign "-"' in line for line in lines), lines)
        runtime_lines = [line for line in lines if "--options runtime" in line]
        self.assertEqual(len(runtime_lines), 2, lines)
        self.assertTrue(any("umeshu-backend" in line for line in runtime_lines), runtime_lines)
        self.assertTrue(
            any("--entitlements entitlements.plist" in line and "UmeshuPlayer.app" in line for line in runtime_lines),
            runtime_lines,
        )

    def test_macos_bundle_formal_signing_consistency_and_rejections(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = root / "runtime"
            display = runtime / "display"
            display.mkdir(parents=True)
            for name in (build_macos.DISPLAY_LIB, build_macos.LAYER_LIB, build_macos.LAYER_JSON):
                (display / name).write_bytes(b"display")

            moltenvk = runtime / "moltenvk"
            moltenvk.mkdir()
            vk_real = moltenvk / "libvulkan.1.4.363.dylib"
            vk_real.write_bytes(b"vulkan-loader")
            vk_real.chmod(0o444)
            (moltenvk / "libvulkan.1.dylib").symlink_to("libvulkan.1.4.363.dylib")
            (moltenvk / "libMoltenVK.dylib").write_bytes(b"moltenvk")
            (moltenvk / "MoltenVK_icd.json").write_text("{}", encoding="utf-8")

            dxmt = runtime / "dxmt"
            (dxmt / "x32-native").mkdir(parents=True)
            for name in ("libwine_dxmt_native.dylib", "dxmt_native.so"):
                (dxmt / name).write_bytes(b"dxmt-unix")
            for name in (*build_macos.DXMT_PE_DLLS, "dxmt_native.dll"):
                (dxmt / "x32-native" / name).write_bytes(b"PE")

            midi = runtime / "midi"
            midi.mkdir()
            (midi / build_macos.MIDI_LIB).write_bytes(b"midi")
            (midi / build_macos.SOUNDFONT).write_bytes(b"sf2")
            wmgl = runtime / "winemetalgl"
            wmgl.mkdir()
            (wmgl / build_macos.WMGL_LIB).write_bytes(b"core")

            wine = runtime / "wine"
            unix = wine / "lib/wine/aarch64-unix"
            wine_app = unix / "wine.app"
            (wine / "bin").mkdir(parents=True)
            (wine_app / "Contents/MacOS").mkdir(parents=True)
            (wine_app / "Contents/Info.plist").write_text("<plist/>", encoding="utf-8")
            (wine / "bin/wine").write_bytes(b"wine-loader")
            (wine / "bin/wineserver").write_bytes(b"wineserver")
            (wine_app / "Contents/MacOS/wine").write_bytes(b"wine-app-loader")
            (unix / "ntdll.so").write_bytes(b"ntdll")

            platform_dir = root / "platform"
            fw = platform_dir / build_macos.FRAMEWORK
            (fw / "Versions/A/Resources").mkdir(parents=True)
            (fw / "Versions/A/Resources/Info.plist").write_text("<plist/>", encoding="utf-8")
            (fw / "Versions/A/UmeshuRuntime").write_bytes(b"fw-bin")
            (platform_dir / "libumeshu_host.dylib").write_bytes(b"host-lib")
            (platform_dir / build_macos.DISPLAY_LIB).write_bytes(b"display-lib")

            app = platform_dir / build_macos.PLAYER_APP
            (app / "Contents/MacOS").mkdir(parents=True)
            (app / "Contents/Frameworks" / build_macos.FRAMEWORK / "Versions/A/Resources").mkdir(parents=True)
            (app / "Contents/Frameworks" / build_macos.FRAMEWORK / "Versions/A/Resources/Info.plist").write_text(
                "<plist/>", encoding="utf-8"
            )
            (app / "Contents/Frameworks" / build_macos.FRAMEWORK / "Versions/A/UmeshuRuntime").write_bytes(b"fw-bin")
            (app / "Contents/Frameworks/libumeshu_host.dylib").write_bytes(b"host-lib")
            (app / "Contents/Frameworks" / build_macos.DISPLAY_LIB).write_bytes(b"display-lib")
            (app / "Contents/Resources/runtime/display").mkdir(parents=True)
            (app / "Contents/Resources/runtime/display" / build_macos.LAYER_LIB).write_bytes(b"layer-lib")
            (app / "Contents/Info.plist").write_text("<plist/>", encoding="utf-8")
            (app / "Contents/MacOS/umeshu-player").write_bytes(b"player")
            (app / "Contents/MacOS/umeshu-backend").write_bytes(b"backend")

            backend = root / "umeshu-backend"
            backend.write_bytes(b"backend")
            out = root / "out"
            formal_id = "Developer ID Application: Umeshu Test (TEAMAAAAA1)"

            def sig_output(team, *, hardened=False):
                if team is None:
                    flags = "0x10002(adhoc,runtime)" if hardened else "0x2(adhoc)"
                    return f"CodeDirectory v=20400 flags={flags}\nSignature=adhoc\nTeamIdentifier=not set\n"
                flags = "0x10000(runtime)" if hardened else "0x0(none)"
                return f"CodeDirectory v=20500 flags={flags}\nAuthority={formal_id}\nTeamIdentifier={team}\n"

            signed_state = {}
            sign_calls = []
            verify_failures = set()

            def fake_codesign(cmd, **kwargs):
                self.assertEqual(cmd[0], "codesign")
                target = Path(cmd[-1])
                # Key state by bundle-relative path so staged copies match logical component paths.
                rel = str(target)
                marker = f"/{build_macos.BUNDLE}/"
                if marker in rel:
                    rel = rel.split(marker, 1)[1]
                if "--sign" in cmd:
                    ident = cmd[cmd.index("--sign") + 1]
                    hardened = "--options" in cmd and "runtime" in cmd
                    ent = cmd[cmd.index("--entitlements") + 1] if "--entitlements" in cmd else None
                    team = None if ident == "-" else "TEAMAAAAA1"
                    signed_state[rel] = (team, hardened)
                    sign_calls.append((rel, ident, hardened, ent))
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if "--verify" in cmd:
                    if rel in verify_failures:
                        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="invalid Info.plist")
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if "-dvv" in cmd:
                    team, hardened = signed_state.get(rel, (None, False))
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr=sig_output(team, hardened=hardened))
                raise AssertionError(f"Unexpected codesign command: {cmd}")

            args = argparse.Namespace(
                runtime_dir=runtime, out_dir=out, backend=backend,
                display_dir=None, fex_dir=None, version="test",
                framework=fw, player_app=app,
            )

            # Seed Wine as formally signed (as produced by WINE_CODESIGN_SETUP).
            wine_formal_state = {
                "runtime/wine/bin/wine": ("TEAMAAAAA1", True),
                "runtime/wine/bin/wineserver": ("TEAMAAAAA1", True),
                "runtime/wine/lib/wine/aarch64-unix/wine.app": ("TEAMAAAAA1", True),
                "runtime/wine/lib/wine/aarch64-unix/ntdll.so": ("TEAMAAAAA1", False),
            }

            with (
                mock.patch.object(build_macos.shutil, "which", return_value="/usr/bin/codesign"),
                mock.patch.object(subprocess, "run", side_effect=fake_codesign),
                mock.patch.object(build_macos, "verify_winemetalgl_runtime"),
                mock.patch("builtins.print"),
            ):
                # Positive: formal bundle() signs moltenvk/display/dxmt/midi/backend/framework/player_app consistently.
                signed_state.clear()
                signed_state.update(wine_formal_state)
                sign_calls.clear()
                with mock.patch.dict(os.environ, {
                    "REQUIRE_FFMPEG": "0", "REQUIRE_FEX": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0", "CODESIGN_IDENTITY": formal_id,
                }, clear=True):
                    build_macos.bundle(args)
                signed_rels = [row[0] for row in sign_calls]
                for expected in (
                    "bin/umeshu-backend",
                    "runtime/moltenvk/libvulkan.1.4.363.dylib",
                    "runtime/moltenvk/libMoltenVK.dylib",
                    "runtime/display/libumeshu_display.dylib",
                    "runtime/display/libumeshu_display_vk_layer.dylib",
                    "runtime/dxmt/libwine_dxmt_native.dylib",
                    "runtime/dxmt/dxmt_native.so",
                    "runtime/winemetalgl/libwinemetalgl.dylib",
                    "runtime/midi/libumeshu_midi.dylib",
                    f"frameworks/{build_macos.FRAMEWORK}",
                    build_macos.PLAYER_APP,
                ):
                    self.assertIn(expected, signed_rels)
                # Must not attempt to codesign symlinks, JSON, SoundFont, or Windows PE DLLs.
                self.assertFalse(any(r.endswith((".dll", ".json", ".sf2", "libvulkan.1.dylib")) for r in signed_rels))
                # Source read-only moltenvk dylib remains untouched (0444); staged copy became writable.
                self.assertEqual(vk_real.stat().st_mode & 0o777, 0o444)
                staged_vk = out / build_macos.BUNDLE / "runtime/moltenvk/libvulkan.1.4.363.dylib"
                self.assertTrue(staged_vk.stat().st_mode & 0o200)
                # UmeshuPlayer.app signed last inside-out with Hardened Runtime + entitlements.plist.
                app_call = [row for row in sign_calls if row[0] == build_macos.PLAYER_APP][0]
                self.assertTrue(app_call[2])
                self.assertTrue(app_call[3] and app_call[3].endswith("entitlements.plist"))
                self.assertLess(
                    signed_rels.index(f"{build_macos.PLAYER_APP}/Contents/MacOS/umeshu-backend"),
                    signed_rels.index(build_macos.PLAYER_APP),
                )

                # Negative 1: formal Wine + ad-hoc moltenvk when CODESIGN_IDENTITY is unset fails verification.
                signed_state.clear()
                signed_state.update(wine_formal_state)
                with mock.patch.dict(os.environ, {"REQUIRE_FFMPEG": "0", "REQUIRE_FEX": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0"}, clear=True):
                    with self.assertRaisesRegex(RuntimeError, "libMoltenVK.dylib|libvulkan.1.4.363.dylib"):
                        build_macos.bundle(args)

                # Negative 2: foreign Team ID on any runtime library (moltenvk/display/dxmt/midi) is rejected.
                all_formal = {
                    **wine_formal_state,
                    "runtime/moltenvk/libvulkan.1.4.363.dylib": ("TEAMAAAAA1", False),
                    "runtime/moltenvk/libMoltenVK.dylib": ("TEAMAAAAA1", False),
                    "runtime/display/libumeshu_display.dylib": ("TEAMAAAAA1", False),
                    "runtime/display/libumeshu_display_vk_layer.dylib": ("TEAMAAAAA1", False),
                    "runtime/dxmt/libwine_dxmt_native.dylib": ("TEAMAAAAA1", False),
                    "runtime/dxmt/dxmt_native.so": ("TEAMAAAAA1", False),
                    "runtime/winemetalgl/libwinemetalgl.dylib": ("TEAMAAAAA1", False),
                    "runtime/midi/libumeshu_midi.dylib": ("TEAMAAAAA1", False),
                }
                for bad_rel in (
                    "runtime/moltenvk/libvulkan.1.4.363.dylib",
                    "runtime/display/libumeshu_display_vk_layer.dylib",
                    "runtime/dxmt/dxmt_native.so",
                    "runtime/winemetalgl/libwinemetalgl.dylib",
                    "runtime/midi/libumeshu_midi.dylib",
                ):
                    signed_state.clear()
                    signed_state.update(all_formal)
                    signed_state[bad_rel] = ("TEAMOTHER9", False)
                    with self.assertRaisesRegex(RuntimeError, "TEAMOTHER9"):
                        build_macos.verify_wine_codesign(
                            out / build_macos.BUNDLE / "runtime/wine",
                            runtime_dir=out / build_macos.BUNDLE / "runtime",
                        )

                # Negative 3: tampered wine.app bundle fails codesign --verify --deep --strict.
                signed_state.clear()
                signed_state.update(all_formal)
                verify_failures.add("runtime/wine/lib/wine/aarch64-unix/wine.app")
                try:
                    with self.assertRaisesRegex(RuntimeError, "verification failed.*wine.app"):
                        build_macos.verify_wine_codesign(
                            out / build_macos.BUNDLE / "runtime/wine",
                            runtime_dir=out / build_macos.BUNDLE / "runtime",
                        )
                finally:
                    verify_failures.clear()

                # Negative 4: formal CODESIGN_IDENTITY rejects ad-hoc Wine (never weakens formal requirement).
                signed_state.clear()
                with mock.patch.dict(os.environ, {
                    "REQUIRE_FFMPEG": "0", "REQUIRE_FEX": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0", "CODESIGN_IDENTITY": formal_id,
                }, clear=True):
                    with self.assertRaisesRegex(RuntimeError, "ad-hoc signed.*formal CODESIGN_IDENTITY"):
                        build_macos.bundle(args)

                # Negative 5: ad-hoc UmeshuPlayer.app with Hardened Runtime is rejected.
                signed_state.clear()
                signed_state[build_macos.PLAYER_APP] = (None, True)
                with self.assertRaisesRegex(RuntimeError, "ad-hoc signed with Hardened Runtime"):
                    build_macos.verify_bundle_codesign(out / build_macos.BUNDLE, expected_formal=False)

    def test_macos_fex_build_reuses_android_script_and_patches(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "fex"
            mingw_bin = root / "llvm-mingw/bin"
            mingw_bin.mkdir(parents=True)
            for tool in ("aarch64-w64-mingw32-clang", "arm64ec-w64-mingw32-clang", "llvm-strip"):
                p = mingw_bin / tool
                p.write_text("#!/bin/sh\n", encoding="utf-8")
                p.chmod(0o755)

            seen_scripts = []

            def fake_run(cmd, **kwargs):
                if cmd[:3] == ["sh", "-eu", "-c"]:
                    script = cmd[3]
                    seen_scripts.append(script)
                    work_match = re.search(r"^work=(.+)$", script, re.MULTILINE)
                    self.assertIsNotNone(work_match)
                    work = Path(work_match.group(1).strip("'\""))
                    (work / "wow64fex/Bin").mkdir(parents=True, exist_ok=True)
                    (work / "arm64ecfex/Bin").mkdir(parents=True, exist_ok=True)
                    (work / "wow64fex/Bin/libwow64fex.dll").write_bytes(make_pe_fixture(0xAA64))
                    (work / "arm64ecfex/Bin/libarm64ecfex.dll").write_bytes(make_pe_fixture(0x8664))
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

            with (
                mock.patch.dict(os.environ, {"LLVM_MINGW": str(root / "llvm-mingw")}, clear=False),
                mock.patch.object(build_macos.shutil, "which", side_effect=lambda name, **kw: f"/usr/bin/{name}"),
                mock.patch.object(upstream, "prepare_tree") as prepare,
                mock.patch.object(build_macos, "_seed_local_fex_submodules"),
                mock.patch.object(subprocess, "run", side_effect=fake_run),
                mock.patch("builtins.print"),
                mock.patch.object(sys, "argv", ["build_macos.py", "fex", "--out-dir", str(out)]),
            ):
                self.assertEqual(build_macos.main(), 0)

            self.assertEqual(prepare.call_args.args[2], upstream.load_versions()["fex"]["rev"])
            self.assertEqual(prepare.call_args.args[3], upstream.patches("fex"))
            self.assertEqual(len(seen_scripts), 1)
            self.assertIn(build_android.FEX_COMMANDS, seen_scripts[0])
            build_macos.verify_fex_pe_set(out, check_headers=True)

            # Missing cmake/ninja produces an actionable error.
            with mock.patch.object(build_macos.shutil, "which", return_value=None):
                with self.assertRaisesRegex(RuntimeError, "Missing FEX build tools: cmake, ninja"):
                    build_macos.fex(argparse.Namespace(out_dir=out))

    def test_macos_bundle_requires_and_verifies_fex_pe_set(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"REQUIRE_FFMPEG": "0", "REQUIRE_DXMT": "0", "REQUIRE_WINEMETALGL": "0"}, clear=True):
            root = Path(tmp)
            runtime = root / "runtime"
            display = runtime / "display"
            display.mkdir(parents=True)
            for name in (build_macos.DISPLAY_LIB, build_macos.LAYER_LIB, build_macos.LAYER_JSON):
                (display / name).write_bytes(b"display")
            backend = root / "backend"
            backend.write_bytes(b"backend")
            args = argparse.Namespace(
                runtime_dir=runtime, out_dir=root, backend=backend,
                display_dir=None, fex_dir=None, version="test", framework=None, player_app=None,
            )
            with mock.patch.object(build_macos, "PLATFORM", root / "platform"):
                with self.assertRaisesRegex(RuntimeError, "Missing FEX translators"):
                    build_macos.bundle(args)

                fex_dir = runtime / "fex"
                fex_dir.mkdir()
                (fex_dir / "libwow64fex.dll").write_bytes(make_pe_fixture(0xAA64))
                with self.assertRaisesRegex(RuntimeError, "libarm64ecfex.dll"):
                    build_macos.bundle(args)

                # Reject missing Wine builtin stamp or wrong machine.
                (fex_dir / "libarm64ecfex.dll").write_bytes(make_pe_fixture(0x8664, wine_builtin=False))
                with self.assertRaisesRegex(RuntimeError, "Wine builtin DLL"):
                    build_macos.bundle(args)

                (fex_dir / "libarm64ecfex.dll").write_bytes(make_pe_fixture(0x014C))
                with self.assertRaisesRegex(RuntimeError, "Expected PE machine"):
                    build_macos.bundle(args)

                (fex_dir / "libarm64ecfex.dll").write_bytes(make_pe_fixture(0x8664))
                build_macos.bundle(args)
                bundle = root / build_macos.BUNDLE
                manifest = json.loads((bundle / "manifest.json").read_text())
                self.assertIn("fex", manifest["components"])
                build_macos.verify_fex_pe_set(bundle / "runtime/fex", check_headers=True)

                # Support explicit --fex-dir override.
                alt_fex = root / "alt-fex"
                alt_fex.mkdir()
                (alt_fex / "libwow64fex.dll").write_bytes(make_pe_fixture(0xAA64))
                (alt_fex / "libarm64ecfex.dll").write_bytes(make_pe_fixture(0xAA64))
                args.fex_dir = alt_fex
                build_macos.bundle(args)
                self.assertEqual(
                    (bundle / "runtime/fex/libarm64ecfex.dll").read_bytes(),
                    (alt_fex / "libarm64ecfex.dll").read_bytes(),
                )

    def test_release_builds_macos_fex_and_verifies_wine_executability(self):
        release = (ROOT / ".github/workflows/release.yml").read_text()
        prebuilt_macos = (ROOT / ".github/workflows/prebuilt-macos.yml").read_text()
        prebuilt_android = (ROOT / ".github/workflows/prebuilt-android.yml").read_text()

        fex_macos = prebuilt_macos.split("\n  macos-fex-pe:", 1)[1].split("\n  macos-wine:", 1)[0]
        self.assertIn("xcodebuild -version 2>/dev/null || /usr/bin/clang --version", fex_macos)
        self.assertIn("cmake ninja", fex_macos)
        self.assertIn("python3 tools/upstream.py fetch --component fex", fex_macos)
        self.assertIn("python3 tools/build_macos.py fex", fex_macos)
        self.assertIn("python3 tools/prebuilt_store.py push macos-fex-pe", fex_macos)

        desktop = release.split("\n  desktop-backend:", 1)[1].split("\n  android-packages:", 1)[0]
        self.assertIn("REQUIRE_FEX:", desktop)
        self.assertLess(
            desktop.index("python3 tools/prebuilt_store.py pull macos-fex-pe"),
            desktop.index("python3 tools/build_macos.py bundle"),
        )
        self.assertIn('runtime/fex/libwow64fex.dll', desktop)
        self.assertIn('runtime/fex/libarm64ecfex.dll', desktop)
        self.assertIn('runtime/wine/bin/wine" --version', desktop)
        self.assertIn('wine.app/Contents/MacOS/wine" --version', desktop)
        self.assertIn('MACOSX_DEPLOYMENT_TARGET: "26.4"', desktop)
        steps = ("python3 tools/build_macos.py bundle", "sh tests/guest-probe/build.sh",
                 "make -C tests/gdi-probe", "macos_matrix.py --defaults --groups basic mixed gdi",
                 "python3 -m tools.scenarios matrix", "python3 tools/archive_macos.py")
        positions = [desktop.index(step) for step in steps]
        self.assertEqual(positions, sorted(positions))

        # Ensure Android FEX job remains in prebuilt-android.yml and gated by build_fex.
        fex_android = prebuilt_android.split("\n  fex-pe-arm64:", 1)[1].split("\n  wine-android-arm64:", 1)[0]
        self.assertIn("runs-on: ubuntu-24.04", fex_android)
        self.assertIn("inputs.build_fex", fex_android)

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
