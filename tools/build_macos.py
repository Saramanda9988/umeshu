"""Build and stage the Apple Silicon desktop runtime with Python 3.11+."""
import argparse
import json
import os
from pathlib import Path
import platform
import plistlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

from build_android import add_pe_commands, verify_dxvk_pe_set
from ffmpeg_config import FFMPEG_FLAGS
import upstream

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "target"
BUILD = TARGET / "macos-build"
RUNTIME = TARGET / "macos-runtime"
PLATFORM = TARGET / "macos-platform"
FRAMEWORK = "UmeshuRuntime.framework"
PLAYER_APP = "UmeshuPlayer.app"
MACOS_TARGET = "arm64-apple-darwin"
BUNDLE = "umeshu-desktop-macos-arm64"
CPP = ROOT / "crates/umeshu-display/cpp"
DISPLAY_LIB = "libumeshu_display.dylib"
MIDI_LIB = "libumeshu_midi.dylib"
SOUNDFONT = "TimGM6mb.sf2"
LAYER_LIB = "libumeshu_display_vk_layer.dylib"
LAYER_JSON = "umeshu_display_layer.json"
COMPONENTS = ("wine", "fex", "dxvk", "cnc-ddraw", "moltenvk", "midi")
FFMPEG_LIBRARIES = ("avutil", "avcodec", "avformat")


def vulkan_include():
    candidates = []
    if os.environ.get("VULKAN_SDK"):
        candidates.append(Path(os.environ["VULKAN_SDK"]) / "include")
    candidates.extend([Path("/opt/homebrew/include"), Path("/usr/local/include")])
    if shutil.which("brew"):
        proc = subprocess.run(["brew", "--prefix", "vulkan-headers"], capture_output=True, text=True)
        if proc.returncode == 0:
            candidates.append(Path(proc.stdout.strip()) / "include")
    for directory in candidates:
        if all((directory / "vulkan" / name).is_file() for name in ("vulkan.h", "vk_layer.h")):
            return directory.resolve()
    return None


def apple_silicon():
    return platform.system() == "Darwin" and platform.machine() == "arm64"


def check_env(args):
    checks = []

    def record(name, available, detail, *, optional=False):
        checks.append(dict(name=name, available=bool(available), detail=str(detail), optional=optional))

    record(MACOS_TARGET, apple_silicon(), platform.platform())
    for name in ("clang", "clang++", "cargo", "make", "codesign", "install_name_tool"):
        path = shutil.which(name)
        record(name, path, path or "executable missing")
    include = vulkan_include()
    record("vulkan-headers", include, include or "brew install vulkan-headers or set VULKAN_SDK")
    wine = ROOT / "upstream/wine"
    initialized = all((wine / name).is_file() for name in ("configure", "configure.ac"))
    record("upstream/wine", initialized, wine if initialized else "git submodule update --init upstream/wine")
    search = os.environ.get("PATH", os.defpath)
    if os.environ.get("LLVM_MINGW"):
        search = str(Path(os.environ["LLVM_MINGW"]) / "bin") + os.pathsep + search
    for cpu in ("arm64ec", "aarch64", "i686", "x86_64"):
        compiler = shutil.which(f"{cpu}-w64-mingw32-clang", path=search)
        record(f"llvm-mingw {cpu}", compiler, compiler or "optional PE compiler", optional=True)

    print(f"{'CHECK':32}  {'STATE':7}  DETAILS")
    for row in checks:
        state = "ok" if row["available"] else "missing"
        print(f"{row['name']:32}  {state:7}  {row['detail']}")
    ready = all(row["available"] or row["optional"] for row in checks)
    report = TARGET / "harness/macos-env.json"
    report.parent.mkdir(parents=True, exist_ok=True)
    report.write_text(json.dumps(dict(host=platform.platform(), ready=ready, checks=checks), indent=2) + "\n")
    print(report)
    return 2 if args.strict and not ready else 0


def output_dir(path):
    path = path.resolve()
    for protected in (ROOT / "upstream/src", ROOT / "upstream/wine"):
        if path.is_relative_to(protected.resolve()):
            raise RuntimeError(f"Cannot stage build output in an upstream checkout: {path}")
    path.mkdir(parents=True, exist_ok=True)
    return path


def stage_rust_dylib(package, library, stage):
    subprocess.run(["cargo", "build", "--release", "-p", package, "--locked"], cwd=ROOT, check=True)
    release = ROOT / os.environ.get("CARGO_TARGET_DIR", "target") / "release"
    # Set a relocatable install name on a copy, leaving Cargo's cached dylib intact.
    dylib = stage / library
    shutil.copy2(release / library, dylib)
    subprocess.run(["install_name_tool", "-id", f"@loader_path/{library}", dylib], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", dylib], check=True)


def midi(args):
    if not apple_silicon():
        raise RuntimeError(f"Building native MIDI requires a native {MACOS_TARGET} host")
    out = output_dir(args.out_dir)
    bank = args.soundfont or ROOT / "upstream/src/timgm6mb" / SOUNDFONT
    with tempfile.TemporaryDirectory(dir=out) as scratch:
        stage = Path(scratch)
        stage_rust_dylib("umeshu-midi", MIDI_LIB, stage)
        if bank.is_file():
            shutil.copy2(bank, stage / SOUNDFONT)
            notice = bank.with_name("COPYING.txt")
            if notice.is_file():
                shutil.copy2(notice, stage / notice.name)
        else:
            print(f"WARNING: SoundFont not found at {bank}. Staging only {MIDI_LIB}. "
                  "Run python3 tools/upstream.py fetch --component timgm6mb "
                  "or pass --soundfont /path/to/bank.sf2 when rebuilding MIDI.", file=sys.stderr)
        for item in sorted(stage.iterdir()):
            item.replace(out / item.name)
            print(out / item.name)
    return 0


def display_layer(args):
    if not apple_silicon():
        raise RuntimeError(f"Building the display layer requires a native {MACOS_TARGET} host")
    for source in (CPP / "Makefile", CPP / LAYER_JSON):
        if not source.is_file():
            raise RuntimeError(f"Missing display layer build input: {source}")
    include = vulkan_include()
    if not include:
        raise RuntimeError("Missing Vulkan headers. Run brew install vulkan-headers or set VULKAN_SDK")
    out = output_dir(args.out_dir)
    TARGET.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=TARGET) as scratch:
        stage = Path(scratch)
        stage_rust_dylib("umeshu-display", DISPLAY_LIB, stage)
        relative = os.path.relpath(stage, CPP)
        subprocess.run([
            "make", "-C", "crates/umeshu-display/cpp", "macos-layer",
            "USE_RUST_DISPLAY=1", f"RUST_LIB_DIR={relative}", f"OUT={relative}", f"INCLUDE={include}",
        ], cwd=ROOT, check=True)
        for name in (DISPLAY_LIB, LAYER_LIB, LAYER_JSON):
            shutil.copy2(stage / name, out / name)
            print(out / name)
    return 0


def ffmpeg(args):
    if not apple_silicon():
        raise RuntimeError(f"Building FFmpeg requires a native {MACOS_TARGET} host")
    pin = upstream.load_versions()["ffmpeg"]
    checkout = upstream.UPSTREAM / "src/ffmpeg"
    prefix = args.out_dir.resolve()
    with tempfile.TemporaryDirectory(prefix="ffmpeg-") as scratch:
        src = Path(scratch) / "ffmpeg"
        upstream.prepare_tree(src, checkout if checkout.is_dir() else pin["url"],
                              pin["rev"], upstream.patches("ffmpeg"))
        subprocess.run([
            "./configure", "--target-os=darwin", "--arch=aarch64", "--cc=clang",
            "--install-name-dir=@loader_path", f"--prefix={prefix}", *FFMPEG_FLAGS,
        ], cwd=src, check=True)
        subprocess.run(["make", "-j" + os.environ.get("JOBS", str(os.cpu_count() or 2))], cwd=src, check=True)
        output_dir(prefix)
        subprocess.run(["make", "install"], cwd=src, check=True)
    for lib in FFMPEG_LIBRARIES:
        dylib = prefix / "lib" / f"lib{lib}.dylib"
        subprocess.run(["lipo", "-verify_arch", "arm64", dylib], check=True)
        subprocess.run(["codesign", "--force", "--sign", os.environ.get("CODESIGN_IDENTITY", "-"),
                        dylib.resolve(strict=True)], check=True)
    print(prefix)
    return 0


WINE_FFMPEG_SETUP = r'''
ff_prefix="${FFMPEG_PREFIX:-$root/target/macos-runtime/ffmpeg}"
ff_libs="@FFMPEG_LIBRARIES@"
ff_hint="Run python3 tools/build_macos.py ffmpeg or set FFMPEG_PREFIX."
if [ -d "$ff_prefix" ]; then
    for lib in $ff_libs; do
        for file in "lib/lib$lib.dylib" "lib/pkgconfig/lib$lib.pc" "include/lib$lib/$lib.h"; do
            if [ ! -f "$ff_prefix/$file" ] || [ ! -s "$ff_prefix/$file" ]; then
                echo "ERROR: Missing or empty FFmpeg input: $ff_prefix/$file. $ff_hint" >&2
                exit 1
            fi
        done
    done
    export PKG_CONFIG_PATH="$ff_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    export FFMPEG_CFLAGS="-I$ff_prefix/include"
    export FFMPEG_LIBS="-L$ff_prefix/lib -lavformat -lavcodec -lavutil"
    media_flags="--with-ffmpeg --without-gstreamer --with-umeshu-media"
elif [ "${REQUIRE_FFMPEG:-1}" = 0 ]; then
    media_flags="--without-ffmpeg"
    echo "WARNING: Missing $ff_prefix. Building development Wine without FFmpeg video support. $ff_hint" >&2
    ff_prefix=""
else
    echo "ERROR: FFmpeg required at $ff_prefix. $ff_hint Use REQUIRE_FFMPEG=0 only for development." >&2
    exit 1
fi
'''.replace("@FFMPEG_LIBRARIES@", shlex.join(FFMPEG_LIBRARIES))


WINE_COMMANDS = r'''
scripts=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
src="$root/upstream/wine"
prefix="$root/target/macos-runtime/wine"
export LC_ALL=C
test "$(uname -s)-$(uname -m)" = Darwin-arm64 || { echo "Requires Apple Silicon macOS" >&2; exit 1; }
test -f "$src/configure" || { echo "Run git submodule update --init upstream/wine" >&2; exit 1; }
test "$(git -C "$src" rev-parse HEAD)" = "$revision" || { echo "Unexpected Wine revision" >&2; exit 1; }
if [ -n "${LLVM_MINGW:-}" ]; then
    export PATH="$PATH:$LLVM_MINGW/bin"
fi
mkdir -p "$root/target/macos-build"
work=$(mktemp -d "$root/target/macos-build/wine.XXXXXX")
printf 'Build directory: %s\n' "$work"
cd "$work"
python3 "$root/tools/wine_prune.py" --platform macos verify
# Includes --disable-win16 --disable-po --without-x --without-wayland and --with-coreaudio.
flags=$(python3 "$root/tools/wine_prune.py" --platform macos flags)
''' + WINE_FFMPEG_SETUP + r'''
# win32u.so opens Vulkan from wine/lib/wine/aarch64-unix. Prefer the Vulkan
# loader for layer support and keep its name relative when the bundle moves.
for lib in libvulkan.1.dylib libvulkan.dylib libMoltenVK.dylib; do
    if [ -f "$root/target/macos-runtime/moltenvk/$lib" ]; then
        export ac_cv_lib_soname_vulkan="@loader_path/../../../../moltenvk/$lib"
        break
    fi
done
# Keep framework options on the Unix side, separate from the PE toolchain.
frameworks="-framework AppKit -framework CoreAudio -framework Metal -framework QuartzCore"
CC="$(xcrun --find clang)" CXX="$(xcrun --find clang++)" \
    CFLAGS="${WINE_CFLAGS:--Os}" CROSSCFLAGS="${WINE_CROSSCFLAGS:--Os}" \
    LDFLAGS="${LDFLAGS:-} $frameworks" \
    "$src/configure" --build="$target" --prefix="$prefix" --enable-archs=arm64ec,aarch64,i386 \
    --disable-tests --with-vulkan $media_flags $flags
if [ -n "$ff_prefix" ] && ! grep -q '^#define HAVE_FFMPEG 1$' include/config.h; then
    echo "ERROR: Wine configure did not enable FFmpeg. Check $work/config.log and FFMPEG_PREFIX=$ff_prefix." >&2
    exit 1
fi
make -j"${JOBS:-$(sysctl -n hw.ncpu)}" all
make install-lib
if [ -n "$ff_prefix" ]; then
    # The codecs refer to one another by @loader_path. Keep one copy beside
    # both Wine consumers so these names also resolve after bundle relocation.
    unix_dir="$prefix/lib/wine/aarch64-unix"
    for lib in $ff_libs; do
        dylib="$ff_prefix/lib/lib$lib.dylib"
        id=$(otool -D "$dylib" | tail -n 1)
        case "$id" in
            @loader_path/lib"$lib".*.dylib) ;;
            *) echo "ERROR: Unexpected FFmpeg install name for $dylib: $id. $ff_hint" >&2; exit 1 ;;
        esac
        cp -L "$dylib" "$unix_dir/${id#@loader_path/}"
    done
    for module in winedmo winegstreamer; do
        image="$unix_dir/$module.so"
        if ! otool -L "$image" | grep -Fq '@loader_path/libavcodec.'; then
            echo "ERROR: Missing $image or missing FFmpeg linkage. Check $work/config.log and rebuild Wine." >&2
            exit 1
        fi
        codesign --force --sign "${CODESIGN_IDENTITY:--}" "$image"
    done
fi
python3 "$root/tools/wine_prune.py" --platform macos prune-nls "$prefix"
# Wine 12 installs the ARM64 macOS loader inside wine.app.
arm64_loader="$prefix/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine"
for executable in "$prefix/bin/wineserver" "$arm64_loader"; do
    test -x "$executable" || { echo "ERROR: Missing Wine executable: $executable. Check make install-lib in $work." >&2; exit 1; }
done
entitlements="$scripts/wine-entitlements.plist"
if [ -n "${PROVISIONING_PROFILE:-}" ] && [ -f "$src/loader/wine_arm64_entitlements.plist" ]; then
    entitlements="$work/wine-merged-entitlements.plist"
    python3 -c '
import plistlib, sys
merged = {}
for path in sys.argv[1:-1]:
    with open(path, "rb") as fh:
        merged.update(plistlib.load(fh))
with open(sys.argv[-1], "wb") as fh:
    plistlib.dump(merged, fh)
' "$src/loader/wine_arm64_entitlements.plist" "$scripts/wine-entitlements.plist" "$entitlements"
fi
for loader in "$prefix/bin/wine" "$arm64_loader"; do
    if [ -f "$loader" ] && [ ! -L "$loader" ]; then
        codesign --force --sign "${CODESIGN_IDENTITY:--}" --options runtime \
            --entitlements "$entitlements" "$loader"
    fi
done
'''


def wine_plan(args):
    revision = upstream.submodule_pin("upstream/wine")
    if not revision:
        raise RuntimeError("Missing Wine submodule pin")
    directory = output_dir(args.out_dir)
    plist = directory / "wine-entitlements.plist"
    plist.write_bytes(plistlib.dumps({
        "com.apple.security.cs.allow-jit": True,
        "com.apple.security.cs.allow-unsigned-executable-memory": True,
    }))
    script = directory / "build_wine_macos.sh"
    script.write_text(
        "#!/bin/sh\nset -eu\n"
        f"root={shlex.quote(str(ROOT))}\nrevision={revision}\ntarget={MACOS_TARGET}\n" + WINE_COMMANDS,
        encoding="utf-8",
    )
    script.chmod(0o755)
    print(plist)
    print(script)
    return 0


def copy_product(source, destination):
    shutil.copytree(source, destination, symlinks=True)
    if destination.name == FRAMEWORK:
        # The framework resolves its Rust libraries via @loader_path/../../..
        for name in ("libumeshu_host.dylib", DISPLAY_LIB):
            library = source.parent / name
            if library.is_file():
                shutil.copy2(library, destination.parent / name)


def platform_product(args):
    out = output_dir(args.out_dir)
    subprocess.run(["make", "-C", "platforms/macos/umeshu", "RELEASE=1", args.target], cwd=ROOT, check=True)
    source = PLATFORM / args.product
    destination = out / args.product
    if not source.is_dir():
        raise RuntimeError(f"Missing build output: {source}")
    if source != destination:
        # Replace the entire product so stale files and framework links cannot survive a rebuild.
        with tempfile.TemporaryDirectory(dir=out) as scratch:
            stage = Path(scratch) / "stage"
            copy_product(source, stage / args.product)
            if destination.exists():
                destination.rename(Path(scratch) / "previous")
            for item in stage.iterdir():
                item.replace(out / item.name)
    print(destination)
    return 0


def verify_wine_media(wine):
    """Check the actual Mach-O dependencies in the relocatable Wine tree."""
    unix = wine / "lib/wine/aarch64-unix"
    hint = ("Run python3 tools/build_macos.py ffmpeg, python3 tools/build_macos.py wine-plan "
            "and sh target/macos-build/scripts/build_wine_macos.sh.")
    for module in ("winedmo.so", "winegstreamer.so"):
        image = unix / module
        if not image.is_file() or not image.stat().st_size or not image.resolve().is_relative_to(unix):
            raise RuntimeError(f"Missing, empty or external Wine FFmpeg module: {image}. {hint}")
        try:
            links = subprocess.check_output(["otool", "-L", image], text=True)
        except subprocess.CalledProcessError as exc:
            raise RuntimeError(f"Cannot inspect FFmpeg dependencies of {image}. {hint}") from exc
        for lib in FFMPEG_LIBRARIES:
            match = re.search(rf"^\s+@loader_path/(lib{lib}\.\d+\.dylib)\s", links, re.MULTILINE)
            if not match:
                raise RuntimeError(f"{image} lacks a relocatable link to lib{lib}. {hint}")
            dylib = unix / match[1]
            if not dylib.is_file() or not dylib.stat().st_size or not dylib.resolve().is_relative_to(unix):
                raise RuntimeError(f"Missing, empty or external FFmpeg library: {dylib} required by {image}. {hint}")


def bundle(args):
    out = output_dir(args.out_dir)
    destination = out / BUNDLE
    runtime = args.runtime_dir.resolve()
    display = args.display_dir or runtime / "display"
    for source in (args.backend, display / DISPLAY_LIB, display / LAYER_LIB, display / LAYER_JSON):
        if not source.is_file() or not source.stat().st_size:
            raise RuntimeError(f"Missing or empty bundle input: {source}")
    if destination.exists() and not (destination / "manifest.json").is_file():
        raise RuntimeError(f"Refusing to replace an unrecognized directory: {destination}")
    require_ffmpeg = os.environ.get("REQUIRE_FFMPEG") != "0"
    if require_ffmpeg and not (runtime / "wine").is_dir():
        raise RuntimeError(f"Missing Wine runtime at {runtime / 'wine'}. Stage Wine with FFmpeg or use "
                           "REQUIRE_FFMPEG=0 for a development bundle.")

    with tempfile.TemporaryDirectory(dir=out) as scratch:
        stage = Path(scratch) / BUNDLE
        (stage / "bin").mkdir(parents=True)
        shutil.copy2(args.backend, stage / "bin/umeshu-backend")
        (stage / "runtime/display").mkdir(parents=True)
        for name in (DISPLAY_LIB, LAYER_LIB, LAYER_JSON):
            shutil.copy2(display / name, stage / "runtime/display" / name)
        components = ["display"]
        for name in COMPONENTS:
            source = runtime / name
            if source.is_dir():
                if name == "dxvk":
                    for arch in ("x32", "x64", "arm64ec"):
                        if (source / arch).is_dir():
                            verify_dxvk_pe_set(source / arch)
                shutil.copytree(source, stage / "runtime" / name, symlinks=True)
                components.append(name)
        if require_ffmpeg:
            verify_wine_media(stage / "runtime/wine")
        manifest = dict(version=args.version, target=MACOS_TARGET, backend="bin/umeshu-backend",
                        runtime="runtime", components=components)
        for key, override, relative in (
            ("framework", args.framework, Path("frameworks") / FRAMEWORK),
            ("player_app", args.player_app, Path(PLAYER_APP)),
        ):
            source = override or PLATFORM / relative.name
            if override is None and not source.exists():
                continue
            if not source.is_dir():
                raise RuntimeError(f"Missing bundle directory: {source}")
            copy_product(source, stage / relative)
            manifest[key] = str(relative)
        (stage / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        if destination.exists():
            destination.rename(Path(scratch) / "previous")
        stage.rename(destination)
    print(destination)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    add_pe_commands(commands, RUNTIME)
    synth = commands.add_parser("midi", help="build the native DirectMusic synthesizer and stage a SoundFont")
    synth.add_argument("--out-dir", type=Path, default=RUNTIME / "midi")
    synth.add_argument("--soundfont", type=Path, help=f"override upstream/src/timgm6mb/{SOUNDFONT}")
    synth.set_defaults(run=midi)
    media = commands.add_parser("ffmpeg", help="build pinned ARM64 shared codecs for wine-plan")
    media.add_argument("--out-dir", type=Path, default=RUNTIME / "ffmpeg")
    media.set_defaults(run=ffmpeg)
    env = commands.add_parser("check-env", help="report macOS build prerequisites")
    env.add_argument("--strict", action="store_true", help="exit 2 for missing required tools or sources")
    env.set_defaults(run=check_env)
    display = commands.add_parser("display-layer", help="build and stage the Rust display library and Vulkan layer")
    display.add_argument("--out-dir", type=Path, default=RUNTIME / "display")
    display.set_defaults(run=display_layer)
    for target, product in (("framework", FRAMEWORK), ("player-app", PLAYER_APP)):
        build = commands.add_parser(target, help=f"build and stage {product}")
        build.add_argument("--out-dir", type=Path, default=RUNTIME,
                           help="staging directory (default: target/macos-runtime)")
        build.set_defaults(run=platform_product, target=target, product=product)
    plan = commands.add_parser("wine-plan", help="generate a pinned out-of-tree Wine build and JIT entitlements")
    plan.add_argument("--out-dir", type=Path, default=BUILD / "scripts")
    plan.set_defaults(run=wine_plan)
    package = commands.add_parser("bundle", help=f"assemble {BUNDLE} from staged files",
                                  description="Require Wine with FFmpeg unless REQUIRE_FFMPEG=0 for development.")
    package.add_argument("--version", default="0.1.0")
    package.add_argument("--backend", type=Path, default=TARGET / "release/umeshu-backend")
    package.add_argument("--runtime-dir", type=Path, default=RUNTIME,
                         help="staging root with display, Wine and optional " + ", ".join(COMPONENTS[1:]))
    package.add_argument("--display-dir", type=Path, help="override the staged display directory")
    package.add_argument("--framework", type=Path, help=f"include {FRAMEWORK} (auto-detect in target/macos-platform)")
    package.add_argument("--player-app", type=Path, help=f"include {PLAYER_APP} (auto-detect in target/macos-platform)")
    package.add_argument("--out-dir", type=Path, default=BUILD, help="parent directory of the desktop bundle")
    package.set_defaults(run=bundle)
    args = parser.parse_args()
    try:
        return args.run(args)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
