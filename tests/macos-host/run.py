"""Exercise the Wine macdrv transport and the framework in separate native processes."""

import argparse
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WINE = ROOT / "upstream/wine"
DRIVER = WINE / "dlls/winemac.drv/umeshu-tests"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--framework-dir", type=Path, help="Reuse an existing framework and sibling Rust libraries")
    parser.add_argument("--skip-if-restricted", action="store_true",
                        help="Allow an explicit skip when the sandbox denies named Unix sockets")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("requires macOS")
    if not (DRIVER / "mock_windows.h").is_file():
        parser.error("initialize the upstream/wine submodule before running the macdrv test")
    if args.skip_if_restricted:
        with tempfile.TemporaryDirectory(prefix="macdrv-", dir="/tmp") as td:
            path = str(Path(td) / "probe.sock")
            try:
                with socket.socket(socket.AF_UNIX) as listener, socket.socket(socket.AF_UNIX) as client:
                    listener.bind(path)
                    listener.listen(1)
                    client.connect(path)
            except PermissionError as error:
                print(f"SKIP macdrv cross-process test: named Unix sockets denied ({error})")
                return

    output = ROOT / "target/harness"
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=output, prefix="macos-host-"))
    print(f"macOS host test evidence in {work}", flush=True)

    def run(*cmd, env=None):
        subprocess.run(cmd, cwd=work, check=True, timeout=300, env=env)

    if args.framework_dir:
        framework = args.framework_dir.resolve()
    else:
        run("make", "-C", ROOT / "platforms/macos/umeshu", "framework")
        framework = ROOT / "target/macos-platform"

    run("sh", DRIVER / "run.sh")
    (work / "config.h").touch()  # Wine is not configured for this native test.
    run("clang", "-std=gnu11", "-Os", "-Wall", "-Werror", "-fvisibility=hidden",
        "-Wl,-dead_strip", "-DWINE_UNIX_LIB", "-D__WINESRC__", "-I.", "-I", DRIVER,
        "-I", DRIVER.parent, "-I", WINE / "include", HERE / "producer.c", HERE / "cgl.c",
        DRIVER.parent / "umeshu_opengl.c", DRIVER.parent / "io_surface.c",
        "-framework", "OpenGL", "-framework", "CoreFoundation", "-framework", "IOSurface", "-o", "producer")
    run("clang++", "-std=c++17", "-fobjc-arc", "-Wall", "-Werror", "-O2", "-F", framework,
        "-framework", "UmeshuRuntime", "-framework", "QuartzCore", "-framework", "AppKit",
        "-framework", "Foundation", f"-Wl,-rpath,{framework}", HERE / "framework.mm", "-o", "host")
    # Keep the socket short regardless of the repository checkout location.
    with tempfile.TemporaryDirectory(prefix="macdrv-", dir="/tmp") as tmp:
        run(work / "host", Path(tmp) / "host.sock")
        probe = subprocess.run([work / "producer", "--probe-gl"], cwd=work, timeout=30)
        if probe.returncode == 77 and args.skip_if_restricted:
            print("SKIP CGL cross-process test: no accelerated Apple OpenGL device")
        else:
            probe.check_returncode()
            run(work / "host", Path(tmp) / "gl.sock", env={**os.environ, "UMESHU_TEST_CGL": "1"})


if __name__ == "__main__":
    main()
