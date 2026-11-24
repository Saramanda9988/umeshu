"""Check the Stage 0 toolchain, build probes and Android libraries, or collect device evidence."""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib

from verify import check_pe

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "target"
HARNESS = TARGET / "harness"
ANDROID_TARGET = "aarch64-linux-android"
NDK_CC = "aarch64-linux-android33-clang"
PROBES = {"x86": ("i686", 0x014c), "x64": ("x86_64", 0x8664)}
ASSETS = ROOT / "android/stage0-app/src/main/assets/stage0"
REPORTS = "/sdcard/Android/data/io.umeshu.stage0/files/stage0-reports"


def sdk_path():
    for key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        value = os.environ.get(key)
        if value and Path(value).is_dir():
            return Path(value).resolve()
    return None


def ndk_version(path):
    properties = path / "source.properties"
    if properties.is_file():
        match = re.search(r"^Pkg\.Revision\s*=\s*([\d.]+)", properties.read_text(), re.MULTILINE)
        if match:
            return tuple(map(int, match[1].split(".")))
    return ()


def ndk_path():
    if os.environ.get("ANDROID_NDK_HOME"):
        return Path(os.environ["ANDROID_NDK_HOME"]).resolve()
    sdk = sdk_path()
    if sdk:
        return max((sdk / "ndk").glob("*"), key=ndk_version, default=None)
    return None


def ndk_linker(ndk):
    if ndk:
        host = platform.system().lower()
        for arch in (platform.machine(), "x86_64"):
            binary = ndk / "toolchains/llvm/prebuilt" / f"{host}-{arch}" / "bin" / NDK_CC
            if binary.is_file() and os.access(binary, os.X_OK):
                return binary
    return None


def mingw(cpu, override=None, gcc=True):
    if override and os.environ.get(override):
        return shutil.which(os.environ[override])
    path = os.environ.get("PATH", os.defpath)
    if os.environ.get("LLVM_MINGW"):
        path = str(Path(os.environ["LLVM_MINGW"]) / "bin") + os.pathsep + path
    for compiler in ("clang", "gcc") if gcc else ("clang",):
        found = shutil.which(f"{cpu}-w64-mingw32-{compiler}", path=path)
        if found:
            return found
    return None


def adb_path():
    sdk = sdk_path()
    return shutil.which("adb") or (sdk and shutil.which(str(sdk / "platform-tools/adb")))


def check_env(args):
    checks = []

    def record(name, available, detail):
        checks.append(dict(name=name, available=bool(available), detail=str(detail)))

    def executable(name, flag, path=None, minimum=()):
        path = path or shutil.which(name)
        if not path:
            record(name, False, "executable missing")
            return
        try:
            proc = subprocess.run([path, flag], capture_output=True, text=True, errors="replace", timeout=30)
            lines = (proc.stdout + proc.stderr).strip().splitlines()
            detail = next((line for line in lines if line.strip()), f"exit {proc.returncode}")
            usable = proc.returncode == 0
            if minimum:
                match = re.search(r"\b\d+(?:\.\d+)+", detail)
                usable = usable and match and tuple(map(int, match[0].split("."))) >= minimum
                detail += ", requires " + ".".join(map(str, minimum)) + "+"
            record(name, usable, f"{path} ({detail})")
        except (OSError, subprocess.TimeoutExpired) as exc:
            record(name, False, exc)

    for name in ("rustc", "cargo", "rustup", "git", "make"):
        executable(name, "--version")
    executable("cc", "--version")
    executable("flex", "--version", minimum=(2, 5, 33))
    executable("bison", "--version", minimum=(3, 0))
    try:
        result = subprocess.run(["rustup", "target", "list", "--installed"], capture_output=True,
                                text=True, timeout=30)
        installed = result.returncode == 0 and ANDROID_TARGET in result.stdout.splitlines()
        record(ANDROID_TARGET, installed, "installed" if installed else "rustup target add " + ANDROID_TARGET)
    except (OSError, subprocess.TimeoutExpired) as exc:
        record(ANDROID_TARGET, False, exc)

    sdk, ndk = sdk_path(), ndk_path()
    record("Android SDK", sdk, sdk or "set ANDROID_HOME or ANDROID_SDK_ROOT")
    version = ndk_version(ndk) if ndk else ()
    revision = ".".join(map(str, version)) or "unknown revision"
    record("Android NDK r26+", version >= (26,), f"{ndk} ({revision})" if ndk else "set ANDROID_NDK_HOME or install SDK ndk")
    linker = ndk_linker(ndk)
    record(NDK_CC, linker, linker or "NDK host prebuilt missing")
    for name in ("cmake", "ninja"):
        executable(name, "--version")
    executable("java", "-version")
    wrapper = ROOT / "android/gradlew"
    if shutil.which("gradle") or not (wrapper.is_file() and (wrapper.parent / "gradle/wrapper/gradle-wrapper.jar").is_file()):
        executable("gradle", "--version")
    else:
        record("gradle", os.access(wrapper, os.X_OK), f"{wrapper} (project wrapper)")
    executable("adb", "version", adb_path())
    for arch, (cpu, _) in PROBES.items():
        compiler = mingw(cpu, "CC_" + arch.upper())
        record(f"{arch} PE compiler", compiler, compiler or f"{cpu}-w64-mingw32-clang or gcc")
    for cpu in ("aarch64", "arm64ec"):
        compiler = mingw(cpu, gcc=False)
        record(f"{cpu} PE compiler", compiler, compiler or f"{cpu}-w64-mingw32-clang")

    print(f"{'CHECK':32}  {'STATE':7}  DETAILS")
    for row in checks:
        state = "ok" if row["available"] else "missing"
        print(f"{row['name']:32}  {state:7}  {row['detail']}")
    report = HARNESS / "stage0-env.json"
    report.parent.mkdir(parents=True, exist_ok=True)
    ready = all(row["available"] for row in checks)
    report.write_text(json.dumps(dict(host=platform.platform(), ready=ready, checks=checks), indent=2) + "\n")
    print(report)
    return 2 if args.strict and not ready else 0


def stage_file(source, destination):
    if destination.resolve().is_relative_to((ROOT / "upstream/src").resolve()):
        raise RuntimeError(f"Cannot stage build output in an upstream checkout: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as scratch:
        staged = Path(scratch) / destination.name
        shutil.copy2(source, staged)
        staged.replace(destination)
    print(destination)


def pe_probes(args):
    destination = args.out_dir or (ASSETS if ASSETS.is_dir() else TARGET / "stage0-pe")
    env = os.environ.copy()
    for arch, (cpu, _) in PROBES.items():
        key = "CC_" + arch.upper()
        compiler = mingw(cpu, key)
        if not compiler:
            raise RuntimeError(f"Missing {arch} PE compiler. Set {key} or install {cpu}-w64-mingw32-clang/gcc")
        env[key] = compiler
    with tempfile.TemporaryDirectory(prefix="stage0-pe-") as scratch:
        subprocess.run(["make", "-C", ROOT / "tests/stage0-pe", f"OUT_DIR={scratch}"], env=env, check=True)
        images = []
        for arch, (_, machine) in PROBES.items():
            image = Path(scratch) / f"stage0_probe_{arch}.exe"
            check_pe(image, machine)
            images.append(image)
        for image in images:
            stage_file(image, destination / image.name)
    return 0


def rust_android(args):
    ndk = ndk_path()
    linker = ndk_linker(ndk)
    if not linker or ndk_version(ndk) < (26,):
        raise RuntimeError(f"NDK r26+ with {NDK_CC} required. See check-env")
    env = dict(os.environ, CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=str(linker))
    subprocess.run(["cargo", "build", "--locked", "--release", "-p", "umeshu-host", "--target", ANDROID_TARGET,
                    "--target-dir", TARGET], cwd=ROOT, env=env, check=True)
    library = "libumeshu_host.so"
    stage_file(TARGET / ANDROID_TARGET / "release" / library,
               ROOT / "android/umeshu/src/main/jniLibs/arm64-v8a" / library)
    return 0


# The scripts run against private snapshots so configure, Git submodules and
# repository patches can only write inside the individual build directory.
PLAN_SETUP = r'''
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd -P)
checkout="$root/upstream/src/$component"
: "${LLVM_MINGW:?Set LLVM_MINGW to the llvm-mingw installation directory}"
mingw=$(CDPATH= cd -- "$LLVM_MINGW/bin" && pwd -P)
export LC_ALL=C
work=$(mktemp -d "$root/target/stage0-build/$component.XXXXXX")
printf 'Build directory: %s\n' "$work"
src="$work/src"
git init -q "$src"
git -C "$src" fetch --quiet --no-tags --depth 1 "$checkout" "$revision"
git -C "$src" checkout --quiet --detach FETCH_HEAD
test "$(git -C "$src" rev-parse HEAD)" = "$revision"
for patch in "$root/upstream/$component/patches/"*.patch; do
    [ -f "$patch" ] || continue
    git -C "$src" apply --check "$patch"
    git -C "$src" apply "$patch"
done
'''

WINE_COMMANDS = r'''
: "${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to the NDK installation directory}"
case $(uname -s) in
    Darwin) os=darwin ;;
    Linux) os=linux ;;
    *) printf 'Unsupported NDK host\n' >&2; exit 1 ;;
esac
for host in "$os-$(uname -m)" "$os-x86_64"; do
    ndk_bin="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$host/bin"
    if [ -x "$ndk_bin/aarch64-linux-android33-clang" ]; then break; fi
done
ndk_bin=$(CDPATH= cd -- "$ndk_bin" && pwd -P)
test -x "$ndk_bin/aarch64-linux-android33-clang"
mkdir "$work/host" "$work/android"
cd "$work/host"
"$src/configure" --enable-archs=none --disable-tests --without-x --without-freetype
make -j"${JOBS:-2}" __tooldeps__

cd "$work/android"
if [ "${USE_CCACHE:-1}" != "0" ] && command -v ccache >/dev/null 2>&1; then
    ccache_bin="$work/ccache-bin"
    mkdir -p "$ccache_bin"
    ccache_exe=$(command -v ccache)
    ln -sf "$ccache_exe" "$ccache_bin/clang"
    ln -sf "$ccache_exe" "$ccache_bin/aarch64-linux-android33-clang"
    ln -sf "$ccache_exe" "$ccache_bin/aarch64-linux-android33-clang++"
    export PATH="$ccache_bin:$mingw:$ndk_bin:$PATH"
    export CCACHE_BASEDIR="$work"
    export CCACHE_NOHASHDIR=1
    export CCACHE_COMPILERCHECK=content
    cc="aarch64-linux-android33-clang"
    cxx="aarch64-linux-android33-clang++"
else
    export PATH="$mingw:$PATH"
    cc="$ndk_bin/aarch64-linux-android33-clang"
    cxx="$ndk_bin/aarch64-linux-android33-clang++"
fi
CC="$cc" CXX="$cxx" \
    CFLAGS="${WINE_CFLAGS:--O2}" CXXFLAGS="${WINE_CXXFLAGS:--O2}" CROSSCFLAGS="${WINE_CROSSCFLAGS:--O2}" \
    LD="$ndk_bin/ld.lld" STRIP="$ndk_bin/llvm-strip" READELF="$ndk_bin/llvm-readelf" \
    "$src/configure" --build="$(sh "$src/tools/config.guess")" --host=aarch64-linux-android \
    --with-wine-tools="$work/host" --with-mingw=clang \
    --enable-archs="${WINE_ARCHS:-i386,aarch64,arm64ec}" --disable-tests --without-x --without-freetype \
    --prefix="$work/install" --exec-prefix="$work/install"
make -s -j"${JOBS:-2}" loader/wine server/wineserver
make -s -j"${JOBS:-2}" all
'''

FEX_COMMANDS = r'''
# Initialize the MinGW build dependencies at the gitlinks in the pinned tree.
git -C "$src" submodule update --init --depth 1 -- \
    External/fmt External/range-v3 External/rpmalloc External/unordered_dense \
    External/xxhash Source/Common/cpp-optparse
export PATH="$mingw:$PATH"
for dll in wow64fex arm64ecfex; do
    case "$dll" in
        wow64fex) triple=aarch64-w64-mingw32 ;;
        arm64ecfex) triple=arm64ec-w64-mingw32 ;;
    esac
    build="$work/$dll"
    cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$src/Data/CMake/toolchain_mingw.cmake" \
        -DMINGW_TRIPLE="$triple" -DCMAKE_TRY_COMPILE_PLATFORM_VARIABLES=MINGW_TRIPLE \
        -DOVERRIDE_VERSION="$version" -DOVERRIDE_HASH="$revision" \
        -DENABLE_LTO=OFF -DENABLE_ASSERTIONS=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF \
        -DBUILD_TESTING=OFF -DTUNE_ARCH=generic -DTUNE_CPU=none -DRANGES_NATIVE=OFF
    cmake --build "$build" --target "$dll" --parallel "${JOBS:-2}"
    test -s "$build/Bin/lib$dll.dll"
    printf 'Built %s\n' "$build/Bin/lib$dll.dll"
done
'''


def wine_fex_plan(args):
    import shlex

    with (ROOT / "upstream" / "versions.toml").open("rb") as source:
        versions = tomllib.load(source)
    directory = ROOT / "target" / "stage0-build" / "scripts"
    for component, filename, commands in (
        ("wine", "build_wine_android.sh", WINE_COMMANDS),
        ("fex", "build_fex_pe.sh", FEX_COMMANDS),
    ):
        pin = versions.get(component, {})
        if not pin.get("version") or not pin.get("rev"):
            raise RuntimeError(f"Missing version or revision for {component}")
        script = ("#!/bin/sh\nset -eu\n" + f"component={component}\n"
                  + f"version={shlex.quote(pin['version'])}\nrevision={shlex.quote(pin['rev'])}\n"
                  + PLAN_SETUP + commands)
        path = directory / filename
        if path.resolve().is_relative_to((ROOT / "upstream" / "src").resolve()):
            raise RuntimeError(f"Script output resolves into an upstream checkout: {path}")
        directory.mkdir(parents=True, exist_ok=True)
        path.write_text(script, encoding="utf-8")
        path.chmod(0o755)
        print(f"{path}\n{script}")
    return 0


def summarize_report(report, directory):
    host, renderer = report.get("hostPid"), report.get("rendererPid")
    relation = "unreported" if not host or not renderer else ("same" if host == renderer else "distinct")
    print(f"  host PID {host or 'unreported'}, renderer PID {renderer or 'unreported'} ({relation})")
    execution = report.get("execution") or {}
    for arch in PROBES:
        probe = execution.get(arch) or {}
        print(f"  PE {arch}: {probe.get('outcome', 'unreported')}")

    # Each report includes capture history across producer switches and surface generations.
    captures = {capture['producer']: capture for capture in report.get('screenshots', [])}
    for name in ("CPU", "VULKAN"):
        capture = captures.get(name)
        status = "unreported"
        if capture:
            path = Path(capture.get("path", "")).name
            if capture.get("error"):
                image = capture["error"]
            elif path and (directory / path).is_file():
                image = path
            else:
                image = "screenshot missing"
            status = (f"generation {capture.get('generation')}, frame {capture.get('lastObservedFrame')}, "
                      f"renderer PID {capture.get('rendererPid')}, {image}")
        if name == report.get("producer"):
            status += f" (active, frame {report.get('latestFrame')}, delivery {report.get('deliveryMode') or 'unreported'})"
        print(f"  {name} producer: {status}")


def collect_evidence(args):
    adb = adb_path()
    if not adb:
        raise RuntimeError("Missing adb. Install SDK platform-tools or add adb to PATH")
    command = [adb] + (["-s", args.serial] if args.serial else [])
    directory = HARNESS / datetime.now(timezone.utc).strftime("stage0-%Y%m%dT%H%M%S.%fZ")
    directory.mkdir(parents=True)
    print(f"Collecting evidence in {directory}", flush=True)
    subprocess.run([*command, "pull", REPORTS + "/.", directory], check=True)
    reports = sorted(directory.rglob("*.json"))
    screenshots = [p for p in directory.rglob("*") if p.suffix.lower() in (".png", ".jpg", ".jpeg", ".webp")]
    print(f"{len(reports)} JSON report(s), {len(screenshots)} screenshot(s)")
    if not reports:
        raise RuntimeError(f"No Stage 0 JSON reports in {directory}")
    malformed = False
    for path in reports:
        print(path.relative_to(directory))
        try:
            report = json.loads(path.read_text(encoding="utf-8"))
            if not isinstance(report, dict):
                raise ValueError("expected a JSON object")
            summarize_report(report, path.parent)
        except (ValueError, OSError, TypeError, KeyError, AttributeError) as exc:
            print(f"  Cannot read report: {exc}", file=sys.stderr)
            malformed = True
    return int(malformed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    env = commands.add_parser("check-env", help="report Stage 0 prerequisites")
    env.add_argument("--strict", action="store_true", help="exit 2 if a prerequisite is missing")
    env.set_defaults(run=check_env)
    probes = commands.add_parser("pe-probes", help="build and validate both console executables")
    probes.add_argument("--out-dir", type=Path, help="destination (default: existing app assets/stage0 or target/stage0-pe)")
    probes.set_defaults(run=pe_probes)
    commands.add_parser("rust-android", help="build and stage the Android host library").set_defaults(run=rust_android)
    commands.add_parser("wine-fex-plan", help="write pinned out-of-tree build scripts").set_defaults(run=wine_fex_plan)
    evidence = commands.add_parser("collect-evidence", help="pull device reports and screenshots via adb")
    evidence.add_argument("--serial", help="adb device serial")
    evidence.set_defaults(run=collect_evidence)
    args = parser.parse_args()
    try:
        return args.run(args)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
