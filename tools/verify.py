"""Run host checks or a desktop Wine baseline. Reports live under target/harness."""
import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


class MissingTool(Exception):
    pass


class Run:
    def __init__(self, suite):
        output = ROOT / "target" / "harness"
        output.mkdir(parents=True, exist_ok=True)
        self.directory = Path(tempfile.mkdtemp(prefix=suite + "-", dir=output))
        self.report = {
            "suite": suite, "host": platform.platform(), "arch": platform.machine(),
            "checks": [],
        }

    def command(self, name, args, *, env=None, expected=None, timeout=300, expected_code=0):
        print(name, flush=True)
        stdout = self.directory / (name + ".stdout")
        stderr = self.directory / (name + ".stderr")
        entry = {"name": name, "command": args, "stdout": stdout.name, "stderr": stderr.name}
        self.report["checks"].append(entry)
        with stdout.open("wb") as out, stderr.open("wb") as err:
            proc = subprocess.run(args, cwd=ROOT, env=env, stdout=out, stderr=err, timeout=timeout)
        entry["exit_code"] = proc.returncode
        if expected_code:
            entry["expected_exit_code"] = expected_code
        if proc.returncode != expected_code:
            for label, path in (("stdout", stdout), ("stderr", stderr)):
                lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
                if lines:
                    print(f"--- {name}.{label} (last {min(len(lines), 80)} lines) ---", file=sys.stderr)
                    print("\n".join(lines[-80:]), file=sys.stderr)
            raise RuntimeError(f"{name} exited with {proc.returncode}. See {stderr} and {stdout}")
        if expected is not None:
            entry["expected_stdout"] = expected
            actual = stdout.read_bytes().strip()
            if actual != expected.encode("ascii"):
                raise RuntimeError(f"{name} output differs from {expected!r}. See {stdout}")


def require(*names):
    missing = [name for name in names if shutil.which(name) is None]
    if missing:
        raise MissingTool("Missing executables: " + ", ".join(missing))


def host(run):
    require("cargo", "rustc", "cc", "c++", "clang", "make", "mktemp")
    py_sources = [
        "tools/archive_macos.py", "tools/build_android.py", "tools/build_macos.py", "tools/compile_display_shaders.py",
        "tools/diff_compare.py", "tools/dxmt_airconv.py", "tools/eval_dxmt_parity.py", "tools/prebuilt_store.py",
        "tools/upstream.py", "tools/wine_prune.py", "tools/verify.py",
        "tests/test_android_bundle.py", "tests/test_archive_macos.py", "tests/test_prebuilt_store.py",
        "tests/test_wine_prune.py",
        "tests/test_ffmpeg_codecs.py", "tests/test_display_shaders.py",
        "tests/test_zink_android.py", "tests/test_runtime_builds.py",
        "crates/umeshu-dxvk/pe/stamp_wine_builtin.py",
        "crates/umeshu-dxmt/pe/stamp_wine_builtin.py",
    ]
    for extra in sorted((ROOT / "tools" / "scenarios").glob("*.py")):
        py_sources.append(extra.relative_to(ROOT).as_posix())
    for extra in sorted((ROOT / "tests").glob("test_scenarios*.py")):
        py_sources.append(extra.relative_to(ROOT).as_posix())
    run.command("python-syntax", [sys.executable, "-m", "py_compile", *py_sources])
    run.command(
        "wine-prune-unittest",
        [sys.executable, "-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py", "-v"],
    )
    if (ROOT / "upstream/wine/configure.ac").is_file():
        run.command("wine-prune-verify", [sys.executable, "tools/wine_prune.py", "verify"])
        run.command("wine-prune-macos", [sys.executable, "tools/wine_prune.py", "--platform", "macos", "verify"])
    if (ROOT / "crates/umeshu-display/cpp/Makefile").is_file():
        run.command("umeshu-display-vk-layer", ["make", "-C", "crates/umeshu-display/cpp", "host-test"])
        run.command("umeshu-display-build", ["cargo", "build", "--locked", "-p", "umeshu-display"])
        run.command("umeshu-display-vk-layer-rust", ["make", "-C", "crates/umeshu-display/cpp", "host-test-rust"])
    if sys.platform == "darwin" and (ROOT / "platforms/macos/umeshu/Makefile").is_file():
        run.command("macos-host-compositor", ["make", "-C", "platforms/macos/umeshu", "host-test"])
    if (ROOT / "crates/umeshu-dxvk/Makefile").is_file():
        run.command("dxvk-native-host", ["make", "-C", "crates/umeshu-dxvk", "host-test"])
        run.command(
            "dxvk-native-stamp",
            [
                sys.executable, "-c",
                "import struct, tempfile; from pathlib import Path; "
                "import sys; sys.path.insert(0, 'crates/umeshu-dxvk/pe'); "
                "import stamp_wine_builtin as s; "
                "img = bytearray(0x80); img[0:2] = b'MZ'; struct.pack_into('<I', img, 0x3c, 0x60); "
                "img[0x60:0x66] = b'PE\\x00\\x00' + struct.pack('<H', 0x014c); "
                "td = tempfile.TemporaryDirectory(); p = Path(td.name) / 'dxvk_native.dll'; "
                "p.write_bytes(img); s.stamp_pe(p, 0x014c); "
                "out = p.read_bytes(); assert out[0x40:0x60] == s.BUILTIN_SIG; td.cleanup()",
            ],
        )
    if (ROOT / "crates/umeshu-dxmt/Makefile").is_file():
        run.command("dxmt-native-host", ["make", "-C", "crates/umeshu-dxmt", "host-test"])
        run.command(
            "dxmt-native-stamp",
            [
                sys.executable, "-c",
                "import struct, tempfile; from pathlib import Path; "
                "import sys; sys.path.insert(0, 'crates/umeshu-dxmt/pe'); "
                "import stamp_wine_builtin as s; "
                "img = bytearray(0x80); img[0:2] = b'MZ'; struct.pack_into('<I', img, 0x3c, 0x60); "
                "img[0x60:0x66] = b'PE\\x00\\x00' + struct.pack('<H', 0x014c); "
                "td = tempfile.TemporaryDirectory(); p = Path(td.name) / 'dxmt_native.dll'; "
                "p.write_bytes(img); s.stamp_pe(p, 0x014c); "
                "out = p.read_bytes(); assert out[0x40:0x60] == s.BUILTIN_SIG; td.cleanup()",
            ],
        )
        if sys.platform == "darwin":
            run.command("dxmt-native-unix-dylib", ["make", "-C", "crates/umeshu-dxmt", "unix-dylib"])
        if (ROOT / "tools/eval_dxmt_parity.py").is_file() and (ROOT / "crates/umeshu-dxvk/Makefile").is_file():
            run.command(
                "dxmt-dxvk-parity",
                [sys.executable, "tools/eval_dxmt_parity.py", "--skip-rebuild", "--skip-rust"],
            )
    if (ROOT / "upstream/src/dxvk/.git").exists():
        run.command(
            "dxvk-patch-check",
            [
                sys.executable, "-c",
                "import tempfile, sys\n"
                "from pathlib import Path\n"
                "sys.path.insert(0, 'tools')\n"
                "import upstream\n"
                "rev = upstream.load_versions()['dxvk']['rev']\n"
                "with tempfile.TemporaryDirectory() as d:\n"
                "    upstream.prepare_tree(Path(d) / 'dxvk', upstream.UPSTREAM / 'src' / 'dxvk', rev, upstream.patches('dxvk'))\n",
            ],
        )
    run.command("rust-version", ["rustc", "-Vv"])
    run.command("check", ["cargo", "check", "--workspace", "--locked"])
    run.command("clippy", ["cargo", "clippy", "--workspace", "--all-targets", "--locked"])
    run.command("test", ["cargo", "test", "--workspace", "--locked"])


def check_pe(path, machine):
    with path.open("rb") as image:
        if image.read(2) != b"MZ":
            raise RuntimeError(f"Missing DOS header in {path.name}")
        image.seek(0x3C)
        offset = int.from_bytes(image.read(4), "little")
        image.seek(offset)
        if image.read(6) != b"PE\0\0" + struct.pack("<H", machine):
            raise RuntimeError(f"Expected PE machine {machine:#06x} in {path}")


def runtime_wine(run, runtime, probes, wx_probe=None):
    """Exercise the bundled ARM64 Wine and FEX pair using real Intel PE images."""
    runtime = runtime.resolve()
    if (runtime / "runtime" / "wine").is_dir():
        runtime = runtime / "runtime"
    probes = probes.resolve()
    loader = runtime / "wine/bin/wine"
    server = runtime / "wine/bin/wineserver"
    emulators = {"libwow64fex.dll": "xtajit.dll", "libarm64ecfex.dll": "xtajit64.dll"}
    cases = [
        ("pe64", "x64/guest_probe_x64.exe", 0x8664, "arch=x64 ptr_size=8", "GUEST_BASIC_PASS"),
        ("pe32", "x86/guest_probe_x86.exe", 0x014C, "arch=x86 ptr_size=4", "GUEST_BASIC_PASS"),
        ("pe64-spawns-pe32", "mixed-x64-x86/guest_launcher_x64.exe", 0x8664,
         "GUEST_LAUNCHER_X64_START", "GUEST_LAUNCHER_X64_BASIC_OK child_exit=42"),
    ]
    if wx_probe:
        wx_probe = wx_probe.resolve()
        if not wx_probe.is_file():
            raise MissingTool(f"Missing ARM64 W^X probe: {wx_probe}")
        check_pe(wx_probe, 0xAA64)
        run.report.setdefault("pe_machines", {})["wx"] = hex(0xAA64)
    sibling = probes / "mixed-x64-x86/guest_probe_x86.exe"
    for path in (loader, server, *(runtime / "fex" / key for key in emulators), sibling,
                 *(probes / case[1] for case in cases)):
        if not path.is_file():
            raise MissingTool(f"Missing bundled Wine runtime or guest probe file: {path}")
    check_pe(sibling, 0x014C)
    for label, relative, machine, _, _ in cases:
        check_pe(probes / relative, machine)
        run.report.setdefault("pe_machines", {})[label] = hex(machine)

    run.report.update(runtime_dir=str(runtime), guest_probe_dir=str(probes))
    with tempfile.TemporaryDirectory(prefix="umeshu-wine-") as scratch:
        prefix = Path(scratch) / "prefix"
        system = prefix / "drive_c/windows/system32"
        system.mkdir(parents=True)

        def stage_translators():
            for source, alias in emulators.items():
                dest = system / alias
                dest.unlink(missing_ok=True)
                shutil.copy2(runtime / "fex" / source, dest)

        stage_translators()

        env = dict(os.environ, WINEPREFIX=str(prefix), WINESERVER=str(server),
                   WINEDLLOVERRIDES="mscoree,mshtml=", WINEDEBUG="-all,err+all")
        for key in ("WINEARCH", "WINELOADER", "WINEDLLPATH", "UMESHU_HOST_SOCKET", "UMESHU_DIAGNOSTIC_SOCKET"):
            env.pop(key, None)
        env.setdefault("UMESHU_GUEST32_MODE", "window")
        env.setdefault("UMESHU_SHARED_DATA_MODE", "relocated")
        run.report["guest_modes"] = {k: env[k] for k in ("UMESHU_GUEST32_MODE", "UMESHU_SHARED_DATA_MODE")}
        run.command("wine-version", [str(loader), "--version"], env=env)
        try:
            run.command("prefix", [str(loader), "wineboot", "-i"], env=env, timeout=120)
            # wineboot may install Wine's xtajit64 stub. Match the host's
            # launch-time staging before entering a translated PE image.
            stage_translators()
            # An incomplete 32-bit registration can still yield exit code zero.
            for name in ("ntdll", "kernel32", "kernelbase"):
                check_pe(system.parent / "syswow64" / (name + ".dll"), 0x014C)
            for label, relative, _, begin, end in cases:
                run.command(label, [str(loader), str(probes / relative)], env=env,
                            expected_code=42, timeout=60)
                lines = (run.directory / (label + ".stdout")).read_bytes().splitlines()
                if not any(begin.encode() in line for line in lines) or end.encode() not in lines:
                    raise RuntimeError(f"{label} did not emit its architecture and success markers")
                if label == "pe64-spawns-pe32" and not (
                    any(b"arch=x86 ptr_size=4" in line for line in lines) and b"GUEST_BASIC_PASS" in lines
                ):
                    raise RuntimeError("The x86 child did not report success")
            if wx_probe:
                run.command("wx", [str(loader), str(wx_probe)], env=env, timeout=60)
                if b"PASS guest_wx" not in (run.directory / "wx.stdout").read_bytes().splitlines():
                    raise RuntimeError("ARM64 W^X probe did not report success")
        finally:
            run.command("stop-private-server", [str(server), "-k"], env=env, timeout=30)
            run.command("wait-private-server", [str(server), "-w"], env=env, timeout=30)


def wine(run):
    require("wine", "wineserver")
    run.command("wine-version", ["wine", "--version"])
    with tempfile.TemporaryDirectory(prefix="umeshu-wine-") as scratch:
        env = dict(os.environ, WINEPREFIX=str(Path(scratch) / "prefix"),
                   WINEDLLOVERRIDES="mscoree,mshtml=", WINEDEBUG="-all")
        env.pop("WINEARCH", None)
        try:
            run.command("prefix", ["wine", "wineboot", "-i"], env=env)
            guests = [("pe64", "system32", "AMD64", 0x8664), ("pe32", "syswow64", "x86", 0x014C)]
            for label, folder, arch, machine in guests:
                image = Path(env["WINEPREFIX"]) / "drive_c" / "windows" / folder / "cmd.exe"
                check_pe(image, machine)
                run.report.setdefault("pe_machines", {})[label] = hex(machine)
                cmd = rf"C:\windows\{folder}\cmd.exe"
                run.command(label, ["wine", cmd, "/d", "/c", "echo Umeshu-%PROCESSOR_ARCHITECTURE%"],
                            env=env, expected="Umeshu-" + arch, timeout=60)
            # Mixed-architecture launcher handoff checks: entry exits before child finishes.
            handoffs = [
                ("pe64-spawns-pe32", r"C:\windows\system32\cmd.exe", r"C:\windows\syswow64\cmd.exe", "Umeshu-x86"),
                ("pe32-spawns-pe64", r"C:\windows\syswow64\cmd.exe", r"C:\windows\sysnative\cmd.exe", "Umeshu-AMD64"),
            ]
            for label, parent_cmd, child_cmd, expected_marker in handoffs:
                marker = Path(scratch) / f"{label}.txt"
                win_marker = "Z:" + str(marker).replace("/", "\\")
                child_script = (
                    f'start "" /b {child_cmd} /d /c '
                    f'"ping -n 2 127.0.0.1 >nul && echo Umeshu-%PROCESSOR_ARCHITECTURE%> {win_marker}"'
                )
                run.command(label, ["wine", parent_cmd, "/d", "/c", child_script], env=env, timeout=60)
                run.command(f"{label}-wait-session", ["wineserver", "-w"], env=env, timeout=60)
                actual_marker = marker.read_text(encoding="ascii", errors="replace").strip() if marker.is_file() else ""
                if actual_marker != expected_marker:
                    raise RuntimeError(
                        f"{label} child marker mismatch: expected {expected_marker!r}, got {actual_marker!r}"
                    )
        finally:
            if Path(env["WINEPREFIX"]).exists():
                run.command("stop-private-server", ["wineserver", "-k"], env=env, timeout=30)
                run.command("wait-private-server", ["wineserver", "-w"], env=env, timeout=30)


def scenario(run, args):
    if str(ROOT) not in sys.path:
        sys.path.insert(0, str(ROOT))
    from tools.scenarios import VERDICT_EXIT_CODES
    from tools.scenarios.cli import build_driver
    from tools.scenarios.matrix import run_matrix
    from tools.scenarios.perf import run_perf_benchmark
    from tools.scenarios.runner import ScenarioRunner
    from tools.scenarios.schema import load_manifest

    manifest = load_manifest(args.manifest)
    out_dir = run.directory / "scenario-run"
    if args.scenario is not None:
        if args.perf and (args.repeats or 1) > 1:
            res = run_perf_benchmark(
                args.scenario,
                lambda: build_driver(args),
                repeats=args.repeats,
                manifest=manifest,
                output_dir=out_dir,
                runtime_dir=args.runtime_dir,
                seed_dir=args.seed_dir,
            )
            status = "passed" if res.get("all_passed") else "failed"
            run.report["scenario_result"] = res
            return status, VERDICT_EXIT_CODES[status]
        drv = build_driver(args)
        runner = ScenarioRunner(
            drv,
            manifest=manifest,
            output_dir=out_dir,
            runtime_dir=args.runtime_dir,
            seed_dir=args.seed_dir,
            perf_mode=args.perf,
        )
        res = runner.run(args.scenario)
        run.report["scenario_result"] = {
            "scenario_id": res.get("scenario_id"),
            "status": res.get("status"),
            "reason": (res.get("verdict") or {}).get("reason"),
            "result_json": res.get("result_json_path"),
            "report_html": res.get("report_html_path"),
            "host_outcome": json.loads(Path(res["result_json_path"]).read_text(encoding="utf-8"))["host_outcome"],
        }
        if (res.get("verdict") or {}).get("reason"):
            run.report["reason"] = res["verdict"]["reason"]
        st = res.get("status", "error")
        return st, VERDICT_EXIT_CODES.get(st, 3)

    matrix_path = args.matrix or (ROOT / "tests" / "scenarios" / "matrix_example.json")
    if not matrix_path.is_file():
        raise MissingTool(f"Default scenario matrix not found: {matrix_path}")
    res = run_matrix(
        matrix_path,
        lambda entry: build_driver(args, mock_mode_override=entry.get("mock_mode")),
        manifest=manifest,
        repeats=args.repeats,
        output_dir=out_dir,
        runtime_dir=args.runtime_dir,
        perf_mode=args.perf,
    )
    run.report["matrix_result"] = {
        "matrix_id": res.get("matrix_id"),
        "status": res.get("status"),
        "coverage": res.get("coverage"),
        "matrix_result_json": res.get("matrix_result_json"),
        "matrix_report_html": res.get("matrix_report_html"),
    }
    st = res.get("status", "error")
    if st != "passed":
        run.report["reason"] = f"matrix {res.get('matrix_id')} ended with status={st}"
    return st, VERDICT_EXIT_CODES.get(st, 3)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", choices=("host", "wine", "scenario"))
    parser.add_argument("--scenario", type=Path, default=None, help="[scenario] Single scenario JSON path.")
    parser.add_argument("--matrix", type=Path, default=None, help="[scenario] Batch matrix JSON path.")
    parser.add_argument("--driver", choices=("mock", "macos", "android"), default="mock", help="[scenario] Driver backend.")
    parser.add_argument("--manifest", type=Path, default=None, help="[scenario] Private game manifest JSON.")
    parser.add_argument("--runtime-dir", type=Path, default=None, help="[scenario, wine] macOS runtime directory.")
    parser.add_argument("--wx-probe", type=Path, default=None,
                        help="[wine] Optional ARM64 tests/guest-wine/wx_probe.exe for --runtime-dir.")
    parser.add_argument("--guest-probe-dir", type=Path, default=None,
                        help="[wine] Built tests/guest-probe directory, requires --runtime-dir.")
    parser.add_argument("--player-bin", default="umeshu-player", help="[scenario] macOS umeshu-player executable.")
    parser.add_argument("--serial", default=None, help="[scenario] Android adb serial.")
    parser.add_argument("--adb-bin", default="adb", help="[scenario] Path to adb executable.")
    parser.add_argument("--android-package", default="io.umeshu.mobile")
    parser.add_argument("--android-activity", default="io.umeshu.mobile/.AutomationActivity")
    parser.add_argument("--run-id", default=None, help="[scenario] Android run_id.")
    parser.add_argument("--keep-remote", action="store_true")
    parser.add_argument("--mock-mode", default=None, help="[scenario] Mock simulator mode override.")
    parser.add_argument("--seed-dir", type=Path, default=None, help="[scenario] Save seed directory.")
    parser.add_argument("--repeats", type=int, default=None, help="[scenario] Repeat count.")
    parser.add_argument("--perf", action="store_true", help="[scenario] Performance mode (disables screenshots).")
    args = parser.parse_args(argv)
    suite = args.suite
    run = Run(suite)
    try:
        require("git")
        run.command("revision", ["git", "rev-parse", "HEAD"])
        run.command("working-tree", ["git", "status", "--short"])
        if suite == "scenario":
            status, code = scenario(run, args)
        elif suite == "wine" and args.runtime_dir:
            runtime_wine(run, args.runtime_dir, args.guest_probe_dir or ROOT / "target/harness/guest-pe", args.wx_probe)
            status, code = "passed", 0
        elif suite == "wine" and (args.guest_probe_dir or args.wx_probe):
            raise MissingTool("--guest-probe-dir and --wx-probe require --runtime-dir")
        else:
            {"host": host, "wine": wine}[suite](run)
            status, code = "passed", 0
    except MissingTool as exc:
        status, code = "blocked", 2
        run.report["reason"] = str(exc)
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as exc:
        status, code = "failed", 1
        run.report["reason"] = str(exc)
    run.report["status"] = status
    report = run.directory / "result.json"
    report.write_text(json.dumps(run.report, indent=2) + "\n", encoding="utf-8")
    print(f"{status}: {report}")
    if "reason" in run.report:
        print(run.report["reason"], file=sys.stderr)
    return code


if __name__ == "__main__":
    sys.exit(main())
