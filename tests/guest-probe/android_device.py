"""A2 and C1 headless differential test on one authorized ARM64 Android device.

The temporary package only supplies an app-private directory, a diagnostic
receiver, and executable native libraries. It does not start any activities.
Wine is invoked under run-as and cannot share an installed player's prefix.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ARM = "lib/arm64-v8a"
CASES = {
    "x86": ["basic", "exceptions", "threads17", "ipc"],
    "x86_noreloc": ["basic"],
    "x86_laa": ["basic", "threads17"],
    "mixed": ["basic", "ipc"],
    "x64": ["basic", "exceptions", "threads17", "ipc"],
    "x64_noreloc": ["basic"],
}


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def executable(arch):
    if arch == "mixed":
        return "guest_launcher_x64.exe"
    if arch.startswith("audio_"):
        return f"guest_{arch}.exe"
    return f"guest_probe_{arch}.exe"


def prepare(opts, temp, package):
    sdk = opts.sdk
    ndk = opts.ndk
    tools = sdk / "build-tools" / opts.build_tools
    android = sdk / "platforms" / opts.platform / "android.jar"
    toolchain = next((ndk / "toolchains/llvm/prebuilt").glob("*/bin/aarch64-linux-android33-clang"))
    payload = temp / "payload"
    libs = temp / ARM
    libs.mkdir(parents=True)
    payload.mkdir()
    with zipfile.ZipFile(opts.apk) as src:
        for entry in src.namelist():
            if entry.startswith(ARM + "/") and entry.endswith(".so"):
                (libs / Path(entry).name).write_bytes(src.read(entry))
        compressed = temp / "wine.zip.zst"
        compressed.write_bytes(src.read("assets/runtime/umeshu-runtime-bundle.zip.zst"))
    run("zstd", "-q", "-d", compressed, "-o", temp / "wine.zip")
    with zipfile.ZipFile(temp / "wine.zip") as src:
        for entry in src.namelist():
            if entry.startswith("wine/"):
                src.extract(entry, payload)

    # Existing APK supplies data files and modules outside the edited subset.
    build = opts.wine
    shutil.copyfile(build / "loader/wine", libs / "libwine_unix.so")
    shutil.copyfile(build / "server/wineserver", libs / "libwineserver.so")
    for module in (build / "dlls").glob("*/*.so"):
        dest = libs / ("libwine_" + module.name)
        if dest.exists():
            shutil.copyfile(module, dest)
    pe = payload / "wine/lib/wine"
    for module in (build / "dlls").glob("*/*-windows/*"):
        dest = pe / module.parent.name / module.name
        if dest.is_file() and module.is_file():
            shutil.copyfile(module, dest)
    essential = [build / "dlls/ntdll/ntdll.so"]
    for arch in ("i386", "aarch64"):
        modules = ["ntdll", "kernelbase", "kernel32", "win32u"]
        if arch == "aarch64":
            modules += ["wow64", "wow64win"]
        essential += [build / f"dlls/{dll}/{arch}-windows/{dll}.dll" for dll in modules]
    for path in essential:
        if not path.is_file():
            raise FileNotFoundError(path)

    for name, source in (("candidate", opts.fex), ("legacy", opts.legacy_fex)):
        if source:
            (payload / name).mkdir()
            for dll in ["libwow64fex.dll", "libarm64ecfex.dll"]:
                shutil.copyfile(source / dll, payload / name / dll)
    for arch in CASES:
        subdir = "mixed-x64-x86" if arch == "mixed" else arch.replace("_", "-")
        name = executable(arch)
        shutil.copyfile(opts.probes / subdir / name, payload / name)
    if opts.audio_probes:
        for bits, triple in [("x86", "i686"), ("x64", "x86_64")]:
            shutil.copyfile(opts.audio_probes / f"audio-{triple}/audio.exe", payload / executable(f"audio_{bits}"))
    shutil.copyfile(HERE / "android_run.sh", payload / "run.sh")
    run(toolchain, "-Wall", "-Wextra", "-Werror", "-Os", "-I", ROOT / "crates/umeshu-protocol/include",
        HERE / "android_diag.c", "-o", libs / "libguestdiag.so")
    manifest = temp / "AndroidManifest.xml"
    manifest.write_text(f"""<manifest xmlns:android="http://schemas.android.com/apk/res/android"
        package="{package}" android:versionCode="1" android:versionName="1">
        <uses-sdk android:minSdkVersion="33" android:targetSdkVersion="35"/>
        <application android:debuggable="true" android:hasCode="false"
        android:extractNativeLibs="true" android:label="Umeshu guest test"/>
        </manifest>""", encoding="utf-8")
    run(tools / "aapt2", "link", "-o", temp / "raw.apk", "-I", android, "--manifest", manifest)
    with zipfile.ZipFile(temp / "raw.apk", "a") as apk:
        for lib in libs.glob("*.so"):
            apk.write(lib, lib.relative_to(temp))
    run(tools / "zipalign", "-f", "4", temp / "raw.apk", temp / "aligned.apk")
    key = temp / "test.jks"
    run("keytool", "-genkeypair", "-keystore", key, "-storepass", "android", "-alias", "test",
        "-keyalg", "RSA", "-keysize", "2048", "-dname", "CN=Umeshu guest test", "-validity", "2")
    run(tools / "apksigner", "sign", "--ks", key, "--ks-pass", "pass:android",
        "--out", temp / "test.apk", temp / "aligned.apk")
    files = [*essential, *payload.glob("*.exe"), *payload.glob("*/*.dll"), opts.apk]
    return {str(f.relative_to(temp) if f.is_relative_to(temp) else
                f.relative_to(build) if f.is_relative_to(build) else f.name): sha(f) for f in files}


def cases(legacy, audio=False):
    for mode, shared in [("identity", "fixed"), ("window", "fixed"),
                         ("window", "relocated"), ("identity", "relocated")]:
        for arch, tests in CASES.items():
            if arch.startswith("x64"):
                if mode == "window":
                    continue
            elif (mode, shared) == ("identity", "relocated"):
                continue
            for suite in tests:
                yield mode, shared, "candidate", arch, suite
        if audio:
            bits = "x64" if mode == "identity" and shared == "relocated" else "x86"
            for suite in ("silent", "nonzero"):
                yield mode, shared, "candidate", f"audio_{bits}", suite
    if legacy:
        yield "window", "fixed", "legacy", "x86", "basic"
        yield "identity", "relocated", "legacy", "x64", "basic"


def valid_audio(text, pid, silent):
    # audio.c submits exactly one second of alternating stereo samples or
    # silence. The harness fixes the mix rate to the source rate. AAudio
    # measures channel samples before mute and OS/device resampling, so
    # neither an arbitrary callback-size tolerance nor 44.1 kHz applies.
    expected = 0 if silent else 48000 * 2
    last = None
    for count, underruns in re.findall(rf"^audio {pid} (\d+) (\d+)$", text, re.M):
        current = int(count)
        if int(underruns) or current > expected or (last is not None and current < last):
            return False
        last = current
    return last == expected


def evaluate(text, code, page, mode, shared, variant, arch, suite):
    if variant == "legacy":
        return (code == 89 and "GUEST_PROBE_START" not in text
                and bool(re.search(r"^unavailable \d+ c0000059 guest_fex_abi$", text, re.M)))
    audio = arch.startswith("audio_")
    expected_exit = 0 if audio else 42
    if code != expected_exit or re.search(r"^(fatal|unavailable) ", text, re.M):
        return False
    markers = {
        "basic": ["GUEST_BASIC_MEMORY_OK", "GUEST_BASIC_KUSER_OK", "GUEST_BASIC_THREAD_OK", "GUEST_BASIC_PASS"],
        "exceptions": ["GUEST_ADV_EXCEPTIONS_OK"],
        "threads17": ["GUEST_ADV_THREADS_OK count=25 distinct_tebs=25"],
        "ipc": ["GUEST_ADV_IPC_OK"],
        "silent": ["PCM_SILENT_DONE"],
        "nonzero": ["PCM_NONZERO_DONE"],
    }[suite]
    if arch == "mixed":
        markers = [f"GUEST_LAUNCHER_X64_{suite.upper()}_OK child_exit=42"]
    if not all(marker in text for marker in markers):
        return False
    # Require per-process layout evidence from the actual probe, not a helper.
    exits = re.findall(r"^exit (\d+) (\d+) (guest_\w+\.exe)$", text, re.M)
    required = {"guest_launcher_x64.exe", "guest_probe_x86.exe"} if arch == "mixed" else {executable(arch)}
    if not required.issubset({name for _, _, name in exits}):
        return False
    for pid, status, name in exits:
        if int(status) != expected_exit:
            return False
        if audio and not valid_audio(text, pid, suite == "silent"):
            return False
        bits = "x86" if "x86" in name else "x64"
        expected = f"layout {pid} {bits} {mode if bits == 'x86' else 'identity'} {shared} {page}"
        if mode != "identity" or shared != "fixed":
            if expected not in text.splitlines():
                return False
        elif any(s.startswith(f"layout {pid} ") and s != expected for s in text.splitlines()):
            return False
    return True


DENIED = re.compile(
    r"INSTALL_FAILED_(USER_RESTRICTED|ABORTED|VERIFICATION_FAILURE)|"
    r"permission denied|permission denial|not allowed|not debuggable|not authorized|"
    r"unauthorized|device offline|user cancel|securityexception|^run-as:", re.I | re.M
)


def save(out, report):
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def run_device(opts, out, report):
    adb = ["adb", "-s", opts.serial]

    def shell(*argv):
        return run(*adb, "shell", *argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                   text=True, timeout=60).stdout.strip()

    report["stage"] = "device"
    report.update(model=shell("getprop", "ro.product.model"), android=shell("getprop", "ro.build.version.release"),
                  arch=shell("uname", "-m"), page_size=int(shell("getconf", "PAGESIZE")))
    if report["arch"] != "aarch64" or report["page_size"] != 4096:
        report.update(status="blocked", reason="Window experiments require a 4 KiB ARM64 device")
        return
    package = "io.umeshu.guestqa.q" + secrets.token_hex(8)
    report["package"] = package
    with tempfile.TemporaryDirectory() as tmp:
        temp = Path(tmp)
        report["stage"] = "prepare"
        report["sha256"] = prepare(opts, temp, package)
        report["stage"] = "install"
        # Include retained data. A fresh signing key, no -r and an explicit
        # success response ensure the cleanup scope is this run's package.
        if shell("pm", "list", "packages", "-u", package):
            report.update(status="blocked", reason="Temporary package name is occupied")
            return
        result = run(*adb, "install", "--no-incremental", "-t", temp / "test.apk",
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        if "Success" not in result.stdout.splitlines():
            raise RuntimeError(f"Unconfirmed installation: {result.stdout.strip()}")
        try:
            report["stage"] = "staging"
            path = shell("pm", "path", package).removeprefix("package:")
            if not path.startswith("/") or "\n" in path:
                raise RuntimeError("Unexpected test APK location")
            native = str(Path(path).parent / "lib/arm64")
            remote = shell("mktemp", "-d", "/data/local/tmp/umeshu-guest-XXXXXXXX")
            if not re.fullmatch(r"/data/local/tmp/umeshu-guest-[a-zA-Z0-9]{8}", remote):
                raise RuntimeError("Unexpected adb staging directory")
            try:
                run(*adb, "push", "-z", "zstd", str(temp / "payload") + "/.", remote + "/",
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
                # Never extract "." over the private app root. Its mode must
                # remain 0700 for subsequent run-as invocations.
                payload = "wine candidate *.exe run.sh" + (" legacy" if opts.legacy_fex else "")
                shell(f"cd {remote} && tar cf - {payload} | run-as {package} tar xf -")
            finally:
                shell("rm", "-rf", remote)
            for case in cases(opts.legacy_fex, opts.audio_probes):
                mode, shared, variant, arch, suite = case
                name = "-".join(case)
                report["stage"] = name
                exe = executable(arch)
                command = [*adb, "shell", "run-as", package, "sh", "run.sh", native, mode, shared,
                           variant, exe, *(["--mode"] if arch == "mixed" else []), suite]
                log = out / (name + ".log")
                with log.open("wb") as output:
                    proc = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, timeout=85)
                text = log.read_text(encoding="utf-8", errors="replace")
                ok = evaluate(text, proc.returncode, report["page_size"], *case)
                denied = not ok and DENIED.search(text)
                item = dict(
                    case=name, log=log.name, exit_code=proc.returncode,
                    status="blocked" if denied else "passed" if ok else "failed",
                    events=[line for line in text.splitlines()
                            if line.startswith(("layout ", "exit ", "audio ", "unavailable ", "fatal "))],
                )
                report["results"].append(item)
                print(name, item["status"], proc.returncode, flush=True)
                if denied:
                    report.update(status="blocked", reason=text[-1024:], command_exit_code=proc.returncode)
                    return
                save(out, report)
        finally:
            cleanup = run(*adb, "uninstall", package, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, timeout=60)
            if "Success" not in cleanup.stdout.splitlines():
                raise RuntimeError(f"Unconfirmed removal: {cleanup.stdout.strip()}")
            report["removed"] = True
    report["stage"] = "completed"
    report["status"] = "passed" if all(r["status"] == "passed" for r in report["results"]) else "failed"


def run_report(opts, out):
    report = {"results": [], "status": "running"}
    try:
        run_device(opts, out, report)
    except (subprocess.SubprocessError, OSError, RuntimeError, ValueError, zipfile.BadZipFile,
            KeyError, StopIteration) as exc:
        if isinstance(exc, subprocess.CalledProcessError):
            detail = exc.stderr or exc.stdout or str(exc)
            report["command_exit_code"] = exc.returncode
        else:
            detail = str(exc) or type(exc).__name__
        report.update(status="blocked" if DENIED.search(detail) else "error", reason=detail[-1024:])
    report["passed"] = sum(case["status"] == "passed" for case in report["results"])
    report["exit_code"] = {"passed": 0, "failed": 1, "blocked": 2, "error": 3}[report["status"]]
    save(out, report)
    return report["exit_code"]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--serial", required=True)
    ap.add_argument("--apk", type=Path, required=True, help="reference APK containing an Android runtime bundle")
    ap.add_argument("--wine", type=Path, required=True, help="experimental Android Wine build tree")
    ap.add_argument("--fex", type=Path, required=True)
    ap.add_argument("--legacy-fex", type=Path)
    ap.add_argument("--audio-probes", type=Path, help="diagnostic-probe build directory for muted PCM tests")
    ap.add_argument("--probes", type=Path, required=True, help="guest-probe/build.sh output directory")
    ap.add_argument("--sdk", type=Path, default=os.getenv("ANDROID_HOME"))
    ap.add_argument("--ndk", type=Path, default=os.getenv("ANDROID_NDK_HOME"))
    ap.add_argument("--build-tools", default="34.0.0")
    ap.add_argument("--platform", default="android-35")
    opts = ap.parse_args()
    if not opts.sdk or not opts.ndk:
        ap.error("Set ANDROID_HOME and ANDROID_NDK_HOME or pass --sdk and --ndk")
    parent = ROOT / "target/harness"
    parent.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="android-guest-", dir=parent))
    print(out, flush=True)
    return run_report(opts, out)


if __name__ == "__main__":
    raise SystemExit(main())
