"""Check the actual macOS Wine thread capability probe under two ordinary signatures."""

import argparse
from pathlib import Path
import platform
import re
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent


def run(build: Path) -> int:
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        print("BLOCKED Apple Silicon macOS required")
        return 2
    obj = build / "dlls/ntdll/unix/signal_arm64.o"
    if not obj.is_file() or "-DUMESHU_GUEST_EXPERIMENTAL=1" not in (build / "Makefile").read_text():
        print("BLOCKED supply an experimental Wine build with the Unix ntdll objects")
        return 2
    with tempfile.TemporaryDirectory(prefix="umeshu-wine-abi-") as scratch:
        for legacy in (False, True):
            path = Path(scratch) / ("legacy" if legacy else "baseline")
            args = ["/usr/bin/clang", "-arch", "arm64", "-O2", "-Wl,-dead_strip",
                    "-mmacosx-version-min=26.4", HERE / "darwin_abi.c", obj, "-o", path]
            if legacy:
                args.append("-Wl,-platform_version,macos,26.4,12.0")
            subprocess.run(args, check=True)
            subprocess.run(["codesign", "--force", "--sign", "-", path], check=True)
            subprocess.run(["codesign", "--verify", "--strict", path], check=True)
            info = subprocess.check_output(["otool", "-l", path], text=True)
            version = re.search(r"LC_BUILD_VERSION.*?\bsdk (\S+)", info, re.S)
            if not version or (legacy and version[1] != "12.0"):
                raise RuntimeError("Unexpected loader build version")
            print(f"{path.name} sdk={version[1]}", flush=True)
            result = subprocess.run([path, str(int(legacy))], timeout=20)
            if result.returncode:
                return 2 if result.returncode == 2 else 1
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wine-build", type=Path, required=True)
    raise SystemExit(run(parser.parse_args().wine_build.resolve()))
