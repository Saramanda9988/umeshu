"""Exercise Wine's native address-space owner without entering Windows code."""

import argparse
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
WINE = HERE.parents[1] / "upstream" / "wine"


def build_host(build, output, *, experimental):
    # virtual.c is included by the contract. Compile its ARM64 callers with
    # the same feature flag, including for the non-experimental control.
    objects = build / "dlls" / "ntdll" / "unix"
    callers = ("loader", "signal_arm64")
    inputs = sorted(obj for obj in objects.glob("*.o") if obj.stem not in ("virtual", *callers))
    if not inputs or not (build / "include" / "config.h").is_file():
        raise SystemExit("Build Wine's dlls/ntdll/ntdll.so first")
    args = [
        "/usr/bin/clang", "-std=gnu23", "-Os", "-Wall",
        "-I", str(build / "include"), "-I", str(WINE / "include"),
        "-I", str(WINE / "dlls" / "ntdll"), "-I", str(WINE / "dlls" / "ntdll" / "unix"),
        "-D__WINESRC__", "-DFAR=", "-DZ_SOLO", "-D_NTSYSTEM_", "-D_ACRTIMP=",
        "-DWINBASEAPI=", "-DWINE_UNIX_LIB",
        # This probe has no Wine installation and never loads external DLLs.
        '-DSYSTEMDLLPATH=""', '-DBINDIR=""', '-DLIBDIR=""', '-DDATADIR=""',
    ]
    if experimental:
        args.append("-DUMESHU_GUEST_EXPERIMENTAL=1")
    args.append(HERE / "virtual_contract.c")
    args.extend(WINE / "dlls" / "ntdll" / "unix" / f"{stem}.c" for stem in callers)
    args.extend(inputs)
    for framework in ("IOKit", "CoreFoundation", "CoreServices", "AppKit",
                      "CoreAudio", "Metal", "QuartzCore"):
        args.extend(["-framework", framework])
    subprocess.run([*args, "-o", output], check=True)


def test_gdi(build, output):
    flags = [
        "/usr/bin/clang", "-std=gnu23", "-Os", "-D__WINESRC__", "-DWINE_UNIX_LIB",
        "-DUMESHU_GUEST_EXPERIMENTAL=1", "-fvisibility=hidden", "-ffunction-sections",
        "-fdata-sections", "-Wl,-dead_strip", "-I", build / "include", "-I", WINE / "include",
        "-I", WINE / "dlls/wow64win",
    ]
    subprocess.run([*flags, HERE / "gdi_contract.c", "-o", output], check=True)
    subprocess.run([output], check=True, timeout=30)


def run(host, case, mode, expected_error=None):
    env = os.environ.copy()
    env.pop("UMESHU_DIAGNOSTIC_SOCKET", None)
    env.update(UMESHU_GUEST32_MODE=mode, UMESHU_SHARED_DATA_MODE="relocated")
    result = subprocess.run([host, case], env=env, timeout=30, capture_output=True, text=True)
    expected_status = 1 if expected_error else 0
    if (result.returncode != expected_status or
            (expected_error and f"failed at {expected_error}:" not in result.stderr)):
        raise SystemExit(f"FAILED {case} ({result.returncode})\n{result.stdout}\n{result.stderr}")
    print(f"PASS rejected {expected_error}" if expected_error else result.stdout.strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wine-build", type=Path, required=True,
                        help="Configured experimental macOS ARM64 Wine build with native ntdll objects")
    parser.add_argument("--llvm-mingw", type=Path, default=os.environ.get("LLVM_MINGW"))
    parser.add_argument("--out-dir", type=Path, default=HERE.parents[1] / "target/harness/guest-wine")
    args = parser.parse_args()
    if (platform.system(), platform.machine()) != ("Darwin", "arm64"):
        raise SystemExit("This native contract test currently requires Apple Silicon macOS")
    build = args.wine_build.resolve()
    with tempfile.TemporaryDirectory(prefix="umeshu-guest-wine-") as scratch:
        host = Path(scratch) / "native"
        build_host(build, host, experimental=True)
        run(host, "native64", "identity")
        run(host, "window", "window")
        run(host, "window-laa", "window")
        run(host, "native64", "invalid", "guest_config")
        if os.sysconf("SC_PAGE_SIZE") > 4096:
            run(host, "page-policy", "window", "guest_page_protection")
        build_host(build, host, experimental=False)
        run(host, "window", "window", "guest_config")
        test_gdi(build, Path(scratch) / "gdi")
    if args.llvm_mingw:
        dll = build / "dlls/wow64win/aarch64-windows/wow64win.dll"
        if dll.is_file():
            subprocess.run([sys.executable, HERE / "check_services.py", "--llvm-readobj",
                            args.llvm_mingw / "bin/llvm-readobj", dll], check=True)
        else:
            print("SKIP service table check (build dlls/wow64win/all)")
        args.out_dir.mkdir(parents=True, exist_ok=True)
        subprocess.run([args.llvm_mingw / "bin/i686-w64-mingw32-clang", "-Wl,--no-insert-timestamp", "-Os",
                        HERE / "gdi_probe.c", "-lgdi32", "-luser32", "-o", args.out_dir / "gdi_probe.exe"],
                       check=True)
        print("PASS PE32 GDI probe compilation only")


if __name__ == "__main__":
    main()
