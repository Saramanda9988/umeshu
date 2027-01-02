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
import stat
import subprocess
import sys
import tempfile

from build_android import (
    DXVK_PE_DLLS, FEX_COMMANDS, WINE_GUEST_EXPERIMENTAL_FLAG, WINE_GUEST_EXPERIMENTAL_MARKER,
    WINE_GUEST_HEADER_CHECK, add_pe_commands, build_d3d10_frontend, check_pe_any,
    check_wine_builtin_stamp, mingw, stage_file, verify_arm64ec_image, verify_dxvk_pe_set,
    verify_wine_guest_header_mirror,
)
from ffmpeg_config import FFMPEG_FLAGS
import build_prefix_template
import dxmt_airconv
import upstream
import wine_prune

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "target"
BUILD = TARGET / "macos-build"
RUNTIME = TARGET / "macos-runtime"
PLATFORM = TARGET / "macos-platform"
FRAMEWORK = "UmeshuRuntime.framework"
PLAYER_APP = "UmeshuPlayer.app"
MACOS_TARGET = "arm64-apple-darwin"
MACOS_WINE_MINIMUM = "26.4"
BUNDLE = "umeshu-desktop-macos-arm64"
CPP = ROOT / "crates/umeshu-display/cpp"
DISPLAY_LIB = "libumeshu_display.dylib"
MIDI_LIB = "libumeshu_midi.dylib"
SOUNDFONT = "TimGM6mb.sf2"
LAYER_LIB = "libumeshu_display_vk_layer.dylib"
LAYER_JSON = "umeshu_display_layer.json"
COMPONENTS = ("wine", "fex", "dxvk", "dxmt", "winemetalgl", "cnc-ddraw", "moltenvk", "midi")
RUNTIME_MACHO_COMPONENTS = ("moltenvk", "display", "dxmt", "winemetalgl", "midi")
WMGL_LIB = "libwinemetalgl.dylib"
WMGL_ABI = 1
WMGL_SYMBOLS = (
    "wmgl_initialize", "wmgl_get_pixel_formats", "wmgl_surface_create_pbuffer",
    "wmgl_surface_create_window", "wmgl_surface_destroy", "wmgl_surface_flush",
    "wmgl_surface_present_bytes", "wmgl_context_create", "wmgl_context_destroy",
    "wmgl_make_current", "wmgl_get_proc_address", "wmgl_set_buffer_memory",
)

MACHO_MAGICS = (
    b"\xfe\xed\xfa\xce",
    b"\xce\xfa\xed\xfe",
    b"\xfe\xed\xfa\xcf",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
    b"\xca\xfe\xba\xbf",
    b"\xbf\xba\xfe\xca",
)
FEX_PE_DLLS = ("libwow64fex.dll", "libarm64ecfex.dll")
WINE_RELOCATED_MARKER = ".umeshu-guest-relocated"
FEX_PE_MACHINES = {
    "libwow64fex.dll": (0xAA64,),
    "libarm64ecfex.dll": (0x8664, 0xAA64, 0xA641),
}
FEX_SUBMODULES = (
    "External/fmt",
    "External/range-v3",
    "External/rpmalloc",
    "External/unordered_dense",
    "External/xxhash",
    "Source/Common/cpp-optparse",
)
DXMT_ARCHES = {"x32": "build-win32.txt", "x64": "build-win64.txt", "arm64ec": "build-arm64ec.txt"}
DXMT_PE_MACHINES = {"x32": (0x14C,), "x32-native": (0x14C,), "x64": (0x8664,),
                    "arm64ec": (0xAA64, 0xA641)}
DXMT_PE_DLLS = DXVK_PE_DLLS
DXMT_BRIDGE = "libwine_dxmt_native.dylib"
DXMT_ZSTD_LICENSE = ROOT / "upstream/zstd/LICENSE"
DXMT_NATIVE_LIBS = ("winemetal", "dxgi", "d3d11", "d3d10core", "d3d9", "d3d8")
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


def codesign_identity(identity=None):
    """Return a normalized codesign identity, falling back to ad-hoc ('-')."""
    raw = os.environ.get("CODESIGN_IDENTITY", "-") if identity is None else identity
    value = str(raw or "").strip()
    return value or "-"


def is_formal_codesign_identity(identity=None):
    """True when signing with a real signing identity rather than ad-hoc ('-')."""
    return codesign_identity(identity) != "-"


def codesign_command(path, *, identity=None, hardened_runtime=False, entitlements=None):
    """Build a codesign command that enables Hardened Runtime only for formal signing."""
    ident = codesign_identity(identity)
    cmd = ["codesign", "--force", "--sign", ident]
    if hardened_runtime and is_formal_codesign_identity(ident):
        cmd.extend(["--options", "runtime"])
    if entitlements is not None:
        cmd.extend(["--entitlements", str(entitlements)])
    cmd.append(str(path))
    return cmd


def check_env(args):
    checks = []

    def record(name, available, detail, *, optional=False):
        checks.append(dict(name=name, available=bool(available), detail=str(detail), optional=optional))

    record(MACOS_TARGET, apple_silicon(), platform.platform())
    for name in ("clang", "clang++", "cargo", "make", "codesign", "install_name_tool", "otool", "lipo"):
        path = shutil.which(name)
        record(name, path, path or "executable missing")
    include = vulkan_include()
    record("vulkan-headers", include, include or "brew install vulkan-headers or set VULKAN_SDK")
    wine = ROOT / "upstream/wine"
    initialized = all((wine / name).is_file() for name in ("configure", "configure.ac"))
    record("upstream/wine", initialized, wine if initialized else "git submodule update --init upstream/wine")
    dxmt_src = ROOT / "upstream/dxmt"
    initialized = (dxmt_src / "meson.build").is_file()
    record("upstream/dxmt", initialized,
           dxmt_src if initialized else "git submodule update --init --recursive upstream/dxmt")
    wmgl = ROOT / "upstream/winemetalgl"
    require_wmgl = os.environ.get("REQUIRE_WINEMETALGL") != "0"
    record("upstream/winemetalgl", (wmgl / "include/winemetalgl/driver.h").is_file(),
           "git submodule update --init upstream/winemetalgl", optional=not require_wmgl)
    cmake = shutil.which("cmake")
    record("cmake", cmake, cmake or "required for FreeType, FEX and WineMetalGL")
    require_dxmt = os.environ.get("REQUIRE_DXMT") != "0"
    for name, available in dxmt_tools().items():
        record(name, available, available or "required for DXMT", optional=not (require_dxmt or (name == "ninja" and require_wmgl)))
    search = os.environ.get("PATH", os.defpath)
    if os.environ.get("LLVM_MINGW"):
        search = str(Path(os.environ["LLVM_MINGW"]) / "bin") + os.pathsep + search
    for cpu in ("arm64ec", "aarch64", "i686", "x86_64"):
        compiler = shutil.which(f"{cpu}-w64-mingw32-clang", path=search)
        required = require_dxmt and cpu != "aarch64"
        record(f"llvm-mingw {cpu}", compiler, compiler or "missing PE compiler", optional=not required)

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
    for protected in (ROOT / "upstream/src", ROOT / "upstream/wine", ROOT / "upstream/dxmt", ROOT / "upstream/winemetalgl"):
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
    subprocess.run(codesign_command(dylib), check=True)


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


def _wmgl_source_info():
    component = upstream.load_versions()["winemetalgl"]
    pin = upstream.submodule_pin(component["submodule"])
    if not pin:
        raise RuntimeError("Missing WineMetalGL gitlink in the Umeshu checkout")
    url = component["url"].removesuffix(".git")
    return f"WineMetalGL {component['version']} ({component['license']})\nSource: {url}/tree/{pin}\n"


def verify_winemetalgl_runtime(directory):
    """Check the staged core, including its ABI on machines without a Metal device."""
    if directory.is_symlink() or not directory.is_dir():
        raise RuntimeError(f"Missing WineMetalGL runtime: {directory}. Run python3 tools/build_macos.py winemetalgl")
    source = ROOT / "upstream/winemetalgl"
    if not (source / "LICENSES/GPL-3.0.txt").is_file():
        raise RuntimeError("Run git submodule update --init upstream/winemetalgl")
    notices = [Path("LICENSE"), *(p.relative_to(source) for p in (source / "LICENSES").glob("*.txt"))]
    required = {Path(WMGL_LIB), Path("SOURCE.txt"), *notices}
    for path in directory.rglob("*"):
        if path.is_symlink() or (not path.is_dir() and path.relative_to(directory) not in required):
            raise RuntimeError(f"Unexpected WineMetalGL runtime entry: {path}")
    for rel in required:
        path = directory / rel
        if not path.is_file() or not path.stat().st_size:
            raise RuntimeError(f"Missing WineMetalGL runtime file: {path}")
    if (directory / "SOURCE.txt").read_text(encoding="utf-8") != _wmgl_source_info():
        raise RuntimeError("WineMetalGL source revision mismatch. Rebuild the staged core.")
    for rel in notices:
        if (source / rel).read_bytes() != (directory / rel).read_bytes():
            raise RuntimeError(f"WineMetalGL license mismatch: {rel}")
    core = directory / WMGL_LIB
    subprocess.run(["lipo", core, "-verify_arch", "arm64"], check=True)
    links = subprocess.check_output(["otool", "-L", core], text=True)
    for line in links.splitlines()[1:]:
        dep = line.strip().split(" (compatibility version", 1)[0]
        if not dep.startswith(("/usr/lib/", "/System/Library/", "@rpath/" + WMGL_LIB)) or "OpenGL.framework/" in dep:
            raise RuntimeError(f"Unexpected WineMetalGL dependency: {dep}")
    # Use an isolated helper: an in-process dlopen would retain the first build
    # and keep its driver globals alive across packaging attempts.
    subprocess.run([sys.executable, "-I", "-c", """
import ctypes
import sys
core = ctypes.CDLL(sys.argv[1])
for symbol in sys.argv[3:]:
    getattr(core, symbol)
if core.wmgl_initialize(int(sys.argv[2])) != 0:
    raise SystemExit("WineMetalGL rejected the driver ABI")
onscreen = ctypes.c_uint()
formats = core.wmgl_get_pixel_formats(None, 0, ctypes.byref(onscreen))
if not 0 < onscreen.value <= formats:
    raise SystemExit("WineMetalGL provided no usable window pixel formats")
""", core, str(WMGL_ABI), *WMGL_SYMBOLS],
                   env={**os.environ, "WINEMETALGL_CRASH_HANDLER": "0"}, check=True)


def winemetalgl(args):
    """Compile the native Metal core only. Wine owns both PE frontends and WoW64."""
    if not apple_silicon():
        raise RuntimeError("WineMetalGL requires an Apple Silicon macOS host")
    source = ROOT / "upstream/winemetalgl"
    pin = upstream.inspect("winemetalgl", upstream.load_versions()["winemetalgl"])
    if not pin["matches_pin"] or pin["dirty"]:
        raise RuntimeError("Expected a clean pinned WineMetalGL checkout. Run git submodule update --init upstream/winemetalgl")
    out = output_dir(args.out_dir)
    with tempfile.TemporaryDirectory(prefix="wmgl-") as scratch:
        build = Path(scratch) / "build"
        stage = Path(scratch) / "stage"
        stage.mkdir()
        subprocess.run(["cmake", "-S", source, "-B", build, "-G", "Ninja", "-DWMGL_HOST_ONLY=ON",
                        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_OSX_ARCHITECTURES=arm64",
                        "-DCMAKE_BUILD_WITH_INSTALL_NAME_DIR=ON"], check=True)
        subprocess.run(["cmake", "--build", build, "--target", "winemetalgl_core",
                        "--parallel", os.environ.get("JOBS", "4")], check=True)
        core = stage / WMGL_LIB
        shutil.copy2(build / WMGL_LIB, core)
        subprocess.run(codesign_command(core), check=True)
        shutil.copy2(source / "LICENSE", stage / "LICENSE")
        shutil.copytree(source / "LICENSES", stage / "LICENSES")
        (stage / "SOURCE.txt").write_text(_wmgl_source_info(), encoding="utf-8")
        verify_winemetalgl_runtime(stage)
        for file in stage.rglob("*"):
            if file.is_file():
                stage_file(file, out / file.relative_to(stage))
    print(out)
    return 0


def dxmt_tools():
    metal = None
    xcrun = shutil.which("xcrun")
    if xcrun:
        try:
            result = subprocess.run([xcrun, "--sdk", "macosx", "--find", "metal"],
                                    text=True, capture_output=True)
            if result.returncode == 0:
                metal = result.stdout.strip()
        except OSError:
            metal = None
    llvm = dxmt_llvm_path()
    return {"meson": shutil.which("meson"), "ninja": shutil.which("ninja"), "xcrun metal": metal,
            "LLVM 15 (DXMT_LLVM_PATH)": str(llvm) if (llvm / "lib/libLLVMCore.a").is_file() else None}


def dxmt_llvm_path():
    return Path(os.environ.get("DXMT_LLVM_PATH", "/opt/homebrew/opt/llvm@15")).absolute()


def require_dxmt_files(directory, names):
    for name in names:
        image = directory / name
        if not image.is_file() or not image.stat().st_size or not image.resolve().is_relative_to(directory.resolve()):
            raise RuntimeError(f"Incomplete DXMT component: missing, empty or external {image}")


def verify_dxmt_pe_set(directory):
    """Require all seven D3D/DXGI frontends in a distributed PE set."""
    require_dxmt_files(directory, DXMT_PE_DLLS)


def verify_dxmt_runtime(directory, *, complete=True):
    """Release bundles need native x86 and all three WineMetal PE implementations."""
    if not directory.is_dir() or directory.is_symlink():
        raise RuntimeError(f"Missing or invalid DXMT runtime: {directory}")
    native = (DXMT_BRIDGE, "dxmt_native.so")
    libraries = tuple(f"{lib}.dylib" for lib in DXMT_NATIVE_LIBS)
    for arch, machines in DXMT_PE_MACHINES.items():
        group = directory / arch
        if not complete and not group.exists():
            continue
        if group.is_symlink():
            raise RuntimeError(f"Unexpected DXMT directory link: {group}")
        bridge = "dxmt_native.dll" if arch == "x32-native" else "winemetal.dll"
        require_dxmt_files(group, (*DXMT_PE_DLLS, bridge))
        require_dxmt_files(directory, native if arch == "x32-native" else ("winemetal.so",))
        if complete:
            for name in (*DXMT_PE_DLLS, bridge):
                check_pe_any(group / name, machines)
                if arch == "arm64ec":
                    verify_arm64ec_image(group / name)
            check_wine_builtin_stamp(group / bridge)
    if complete or any((directory / name).exists() for name in ("winemetal.so", "winemetal.dylib")):
        require_dxmt_files(directory, (dxmt_airconv.LIBRARY, "LICENSE.zstd"))
        if (directory / "LICENSE.zstd").read_bytes() != DXMT_ZSTD_LICENSE.read_bytes():
            raise RuntimeError("Invalid DXMT Zstandard license")
    if not complete:
        for group in (native, libraries):
            if any((directory / name).exists() for name in group):
                require_dxmt_files(directory, group)
        return
    require_dxmt_files(directory, libraries)
    for name in (*native, "winemetal.so", *libraries, dxmt_airconv.LIBRARY):
        subprocess.run(["lipo", directory / name, "-verify_arch", "arm64"], check=True)
        dependencies = subprocess.check_output(["otool", "-L", directory / name], text=True)
        for line in dependencies.splitlines()[1:]:
            dep = line.strip().split(" (compatibility version", 1)[0]
            if not dep.startswith(("@rpath/", "@loader_path/", "/usr/lib/", "/System/Library/")):
                raise RuntimeError(f"Non-relocatable DXMT dependency in {name}: {dep}")
    for entry in ("winemetal.so", "winemetal.dylib"):
        dxmt_airconv.verify_entry(directory / entry)
    dxmt_airconv.verify_exports(directory / dxmt_airconv.LIBRARY)


def link_winemetal(build, image):
    library = dxmt_airconv.relink(build, image)
    subprocess.run(["lipo", library, "-verify_arch", "arm64"], check=True)
    subprocess.run(codesign_command(library), check=True)
    return library


def dxmt_wine_sdk(build, arches):
    """Build only the import libraries omitted by Wine's runtime-only install-lib target."""
    unix = RUNTIME / "wine/lib/wine/aarch64-unix"
    for name in ("ntdll.so", "winemac.so"):
        if not (unix / name).is_file():
            raise RuntimeError(f"DXMT needs {unix / name}. Build the macOS Wine runtime first.")
    build.mkdir()
    env = os.environ.copy()
    # Import libraries use no font tools. Only the full Wine build compiles FreeType.
    options = ["--build=arm64-apple-darwin", "--enable-archs=x86_64,arm64ec,aarch64,i386",
               "--without-x", "--without-freetype", "--disable-tests", "--disable-win16", "--disable-po"]
    if env.get("LLVM_MINGW"):
        tools = Path(env["LLVM_MINGW"]).resolve() / "bin"
        options.append(f"--with-mingw={tools / 'clang'}")
        env["PATH"] = env.get("PATH", os.defpath) + os.pathsep + str(tools)
    subprocess.run([ROOT / "upstream/wine/configure", *options], cwd=build, env=env, check=True)
    targets = ["tools/winebuild/winebuild"]
    for arch in dict.fromkeys([*arches, "arm64ec"]):
        cpu = {"x32": "i386", "x64": "x86_64", "arm64ec": "aarch64"}[arch]
        for path in ("libs/winecrt0", "dlls/ntdll", "dlls/dbghelp"):
            targets.append(f"{path}/{cpu}-windows/lib{Path(path).name}.a")
    subprocess.run(["make", "-j", str(os.cpu_count() or 4), *targets], cwd=build, env=env, check=True)
    # Link the Unix module against the exact binaries we distribute.
    for module, name in (("ntdll", "ntdll.so"), ("winemac.drv", "winemac.so")):
        (build / "dlls" / module / name).symlink_to(unix / name)
    return f"-Dwine_build_path={build}"


def dxmt_meson(build, arch=None, *, wine=None, unix_only=False):
    src = ROOT / "upstream/dxmt"
    if not (src / "meson.build").is_file() or not (src / "include/native/directx/d3d11.h").is_file():
        raise RuntimeError("Run git submodule update --init --recursive upstream/dxmt")
    env = os.environ.copy()
    if env.get("LLVM_MINGW"):
        env["PATH"] = str(Path(env["LLVM_MINGW"]).resolve() / "bin") + os.pathsep + env.get("PATH", os.defpath)
    llvm = dxmt_llvm_path()
    options = ["--buildtype=release", "-Denable_d3d8=true", "-Denable_d3d9=true",
               f"-Dnative_llvm_path={llvm}"]
    # The Homebrew LLVM 15 bottle uses static zstd. Upstream only discovers
    # that dependency for an LLVM installation in Homebrew's standard prefix.
    zstd = env.get("DXMT_ZSTD_STATIC")
    native_ld = [str(Path(zstd).resolve())] if zstd else []
    targets = []
    if arch:
        options.extend(["--cross-file", src / DXMT_ARCHES[arch], "-Dwine_builtin_dll=false", wine])
        if native_ld:
            options.append(f"-Dbuild.cpp_link_args={shlex.join(native_ld)}")
        # Only the ARM64EC cross file targets ARM64 for the WineMetal Unix module.
        if arch == "arm64ec":
            # ObjC registers classes process-wide. Keep the Unix module's private
            # classes distinct when both bridges load. C++ also has unrelated
            # CacheReader/CacheWriter types, so rename those in C only.
            options.extend([
                "-Dbuild.c_args=-DCacheReader=UmeshuWineCacheReader -DCacheWriter=UmeshuWineCacheWriter",
                "-Dbuild.cpp_args=-DUmeshuOffscreenMetalDrawable=UmeshuWineOffscreenMetalDrawable "
                "-DUmeshuOffscreenMetalLayer=UmeshuWineOffscreenMetalLayer",
            ])
            targets.append("src/winemetal/unix/winemetal.so")
        if not unix_only:
            targets.extend(["src/dxgi/dxgi.dll",
                            "src/d3d11/d3d11.dll", "src/d3d10/d3d10core.dll",
                            "src/d3d9/d3d9.dll", "src/d3d8/d3d8.dll"])
    else:
        # The bundled native libraries are siblings even though Meson builds them separately.
        native_ld.insert(0, "-Wl,-rpath,@loader_path")
        options.extend([f"-Dcpp_link_args={shlex.join(native_ld)}", "-Dc_link_args=-Wl,-rpath,@loader_path"])
        modules = {"winemetal": "nativemetal", "d3d10core": "d3d10"}
        targets.extend(f"src/{modules.get(lib, lib)}/{lib}.dylib" for lib in DXMT_NATIVE_LIBS)
    subprocess.run(["meson", "setup", build, src, *options], env=env, check=True)
    subprocess.run(["ninja", "-C", build, *targets], env=env, check=True)
    if arch and not unix_only:
        # winebuild --builtin modifies the DLL in place. Wait for Meson's
        # symbol scanner and all consumers of the import library to finish.
        subprocess.run(["ninja", "-C", build, "src/winemetal/winemetal.dll.postproc"], env=env, check=True)


def dxmt_image(build, name):
    image = next((p for p in build.rglob(name) if p.is_file() and p.stat().st_size), None)
    if not image:
        raise RuntimeError(f"DXMT build did not produce {name} in {build}")
    return image


def dxmt(args):
    if not apple_silicon():
        raise RuntimeError(f"Building DXMT requires a native {MACOS_TARGET} host")
    missing = [name for name, path in dxmt_tools().items() if not path]
    if missing:
        raise RuntimeError("Missing DXMT tools: " + ", ".join(missing))
    out = output_dir(args.out_dir)
    arches = tuple(DXMT_ARCHES) if args.arch == "all" else (args.arch,)
    with tempfile.TemporaryDirectory(prefix="dxmt-") as scratch:
        if args.wine_build_path:
            wine = f"-Dwine_build_path={args.wine_build_path.resolve()}"
        elif args.wine_install_path:
            wine = f"-Dwine_install_path={args.wine_install_path.resolve()}"
        else:
            wine = dxmt_wine_sdk(Path(scratch) / "wine-sdk", arches)
        images = []
        for arch in dict.fromkeys([*arches, "arm64ec"]):
            build = Path(scratch) / arch
            dxmt_meson(build, arch, wine=wine, unix_only=arch not in arches)
            if arch == "arm64ec":
                unix = dxmt_image(build, "winemetal.so")
                compiler = link_winemetal(build, unix)
                images.extend([(compiler, out / compiler.name), (DXMT_ZSTD_LICENSE, out / "LICENSE.zstd")])
                subprocess.run(["lipo", unix, "-verify_arch", "arm64"], check=True)
                # Wine loads this from a per-prefix override directory. Its
                # ntdll and winemac siblings live three levels above the app's
                # Contents/MacOS/wine, independent of the prefix location.
                subprocess.run(["install_name_tool", "-rpath", "@loader_path/../../",
                                "@executable_path/../../..", unix], check=True)
                subprocess.run(codesign_command(unix), check=True)
                images.append((unix, out / unix.name))
            if arch not in arches:
                continue
            for name in (*DXMT_PE_DLLS, "winemetal.dll"):
                if name in ("d3d10.dll", "d3d10_1.dll") and not any(build.rglob(name)):
                    cpu = {"x32": "i686", "x64": "x86_64", "arm64ec": "arm64ec"}[arch]
                    cc = mingw(cpu)
                    if not cc:
                        raise RuntimeError(f"Missing {cpu} MinGW compiler. Set LLVM_MINGW.")
                    # The same D3D10CoreCreateDevice ABI is used by both backends.
                    build_d3d10_frontend(cc, arch, build / name)
                dll = dxmt_image(build, name)
                check_pe_any(dll, DXMT_PE_MACHINES[arch])
                if name == "winemetal.dll":
                    check_wine_builtin_stamp(dll)
                images.append((dll, out / arch / name))
        for image, destination in images:
            stage_file(image, destination)
    for arch in arches:
        verify_dxmt_pe_set(out / arch)
    return 0


def dxmt_native(args):
    if not apple_silicon():
        raise RuntimeError(f"Building native DXMT requires a native {MACOS_TARGET} host")
    out = output_dir(args.out_dir)
    with tempfile.TemporaryDirectory(prefix="dxmt-native-") as scratch:
        build = Path(scratch) / "bridge"
        make = ["make", "-C", ROOT / "crates/umeshu-dxmt", f"OUT_DIR={build}"]
        subprocess.run([*make, "unix-dylib"], check=True)
        require_dxmt_files(build, (DXMT_BRIDGE, "dxmt_native.so"))
        subprocess.run(["lipo", build / DXMT_BRIDGE, "-verify_arch", "arm64"], check=True)
        for name in (DXMT_BRIDGE, "dxmt_native.so"):
            subprocess.run(codesign_command(build / name), check=True)
        if args.unix_only:
            for name in (DXMT_BRIDGE, "dxmt_native.so"):
                stage_file(build / name, out / name)
            return 0

        cc = mingw("i686", gcc=False)
        missing = [name for name, path in dxmt_tools().items() if not path]
        if not cc:
            missing.append("i686-w64-mingw32-clang (LLVM_MINGW)")
        if missing:
            raise RuntimeError("Missing DXMT prerequisites: " + ", ".join(missing))
        subprocess.run([*make, "pe-x86", f"CC_X86={cc}"], check=True)
        verify_dxmt_pe_set(build)
        check_wine_builtin_stamp(build / "dxmt_native.dll")
        for name in (*DXMT_PE_DLLS, "dxmt_native.dll"):
            check_pe_any(build / name, DXMT_PE_MACHINES["x32-native"])
        native = Path(scratch) / "native"
        dxmt_meson(native)
        libraries = [dxmt_image(native, f"{lib}.dylib") for lib in DXMT_NATIVE_LIBS]
        compiler = link_winemetal(native, dxmt_image(native, "winemetal.dylib"))
        for library in libraries:
            subprocess.run(["lipo", library, "-verify_arch", "arm64"], check=True)
            subprocess.run(codesign_command(library), check=True)
        for name in (DXMT_BRIDGE, "dxmt_native.so"):
            stage_file(build / name, out / name)
        for name in (*DXMT_PE_DLLS, "dxmt_native.dll"):
            stage_file(build / name, out / "x32-native" / name)
        for library in [*libraries, compiler]:
            stage_file(library, out / library.name)
        stage_file(DXMT_ZSTD_LICENSE, out / "LICENSE.zstd")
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
        subprocess.run(codesign_command(stage / LAYER_LIB), check=True)
        for name in (DISPLAY_LIB, LAYER_LIB, LAYER_JSON):
            shutil.copy2(stage / name, out / name)
            print(out / name)
    return 0


def freetype(args):
    """Build the same pinned FreeType as Android, independent of brew at runtime."""
    if not apple_silicon():
        raise RuntimeError(f"Building FreeType requires a native {MACOS_TARGET} host")
    pin = upstream.load_versions()["freetype"]
    checkout = upstream.UPSTREAM / "src/freetype"
    prefix = output_dir(args.out_dir)
    with tempfile.TemporaryDirectory(prefix="freetype-") as scratch:
        src, build = Path(scratch) / "src", Path(scratch) / "build"
        upstream.prepare_tree(src, checkout if checkout.is_dir() else pin["url"],
                              pin["rev"], upstream.patches("freetype"))
        subprocess.run([
            "cmake", "-S", src, "-B", build, "-DCMAKE_BUILD_TYPE=MinSizeRel",
            "-DCMAKE_C_COMPILER=/usr/bin/clang", "-DCMAKE_OSX_ARCHITECTURES=arm64",
            "-DBUILD_SHARED_LIBS=ON", "-DCMAKE_INSTALL_LIBDIR=lib", f"-DCMAKE_INSTALL_PREFIX={prefix}",
            *(f"-DFT_DISABLE_{dep}=TRUE" for dep in ("ZLIB", "BZIP2", "PNG", "HARFBUZZ", "BROTLI")),
        ], check=True)
        subprocess.run(["cmake", "--build", build, "--parallel", os.environ.get("JOBS", "4")], check=True)
        subprocess.run(["cmake", "--install", build], check=True)
        shutil.copy2(src / "docs/FTL.TXT", prefix / "FTL.TXT")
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
            "./configure", "--target-os=darwin", "--arch=aarch64", "--cc=/usr/bin/clang",
            "--install-name-dir=@loader_path", f"--prefix={prefix}", *FFMPEG_FLAGS,
        ], cwd=src, check=True)
        subprocess.run(["make", "-j" + os.environ.get("JOBS", str(os.cpu_count() or 2))], cwd=src, check=True)
        output_dir(prefix)
        subprocess.run(["make", "install"], cwd=src, check=True)
    for lib in FFMPEG_LIBRARIES:
        dylib = prefix / "lib" / f"lib{lib}.dylib"
        subprocess.run(["lipo", dylib, "-verify_arch", "arm64"], check=True)
        subprocess.run(codesign_command(dylib.resolve(strict=True)), check=True)
    print(prefix)
    return 0


def verify_fex_pe_set(directory, *, check_headers=False):
    """Require both FEX WoW64 and ARM64EC PE translators in a staged fex directory."""
    root = directory.resolve()
    for name in FEX_PE_DLLS:
        dll = directory / name
        if not dll.is_file() or not dll.stat().st_size or not dll.resolve().is_relative_to(root):
            raise RuntimeError(
                f"Incomplete FEX component: missing, empty or external {dll}. "
                "Run python3 tools/build_macos.py fex."
            )
        if check_headers:
            check_pe_any(dll, FEX_PE_MACHINES[name])
            check_wine_builtin_stamp(dll)


def find_fex_mingw_bin():
    """Locate the llvm-mingw bin directory with aarch64/arm64ec clang and llvm-strip."""
    candidates = []
    if os.environ.get("LLVM_MINGW"):
        candidates.append(Path(os.environ["LLVM_MINGW"]).expanduser().resolve() / "bin")
    for cpu in ("aarch64", "arm64ec"):
        compiler = mingw(cpu, gcc=False)
        if compiler:
            candidates.append(Path(compiler).resolve().parent)
    required = ("aarch64-w64-mingw32-clang", "arm64ec-w64-mingw32-clang", "llvm-strip")
    seen = set()
    for directory in candidates:
        if directory in seen:
            continue
        seen.add(directory)
        if all((directory / tool).is_file() and os.access(directory / tool, os.X_OK) for tool in required):
            return directory
    raise RuntimeError(
        "Missing llvm-mingw tools required for FEX (" + ", ".join(required) + "). "
        "Set LLVM_MINGW to an llvm-mingw installation directory or add its bin/ to PATH."
    )


def _seed_local_fex_submodules(src, checkout):
    """Reuse already-fetched FEX submodules from the local checkout when commits match."""
    gitmodules = src / ".gitmodules"
    if not (checkout / ".git").exists() or not gitmodules.is_file():
        return
    proc = subprocess.run(
        ["git", "--no-optional-locks", "config", "--file", str(gitmodules),
         "--get-regexp", r"^submodule\..*\.path$"],
        capture_output=True, text=True, check=False,
    )
    if proc.returncode != 0:
        return
    names_by_path = {}
    for line in proc.stdout.splitlines():
        parts = line.split(None, 1)
        if len(parts) == 2 and parts[0].startswith("submodule.") and parts[0].endswith(".path"):
            names_by_path[parts[1].strip()] = parts[0][len("submodule."):-len(".path")]
    for rel_path in FEX_SUBMODULES:
        local_sub = checkout / rel_path
        sub_name = names_by_path.get(rel_path)
        if not sub_name or not (local_sub / ".git").exists():
            continue
        ls_tree = subprocess.run(
            ["git", "--no-optional-locks", "-C", str(src), "ls-tree", "HEAD", rel_path],
            capture_output=True, text=True, check=False,
        )
        parts = ls_tree.stdout.split()
        if len(parts) < 3 or parts[1] != "commit":
            continue
        has_commit = subprocess.run(
            ["git", "--no-optional-locks", "-C", str(local_sub), "cat-file", "-e", f"{parts[2]}^{{commit}}"],
            capture_output=True, check=False,
        )
        if has_commit.returncode != 0:
            continue
        subprocess.run(
            ["git", "--no-optional-locks", "-C", str(src), "submodule", "init", "--", rel_path],
            check=True,
        )
        subprocess.run(
            ["git", "--no-optional-locks", "-C", str(src), "config",
             f"submodule.{sub_name}.url", str(local_sub.resolve())],
            check=True,
        )
        subprocess.run(
            ["git", "--no-optional-locks", "-c", "protocol.file.allow=always", "-C", str(src),
             "submodule", "update", "--depth", "1", "--", rel_path],
            check=False,
        )
        if not (src / rel_path / ".git").exists():
            subprocess.run(
                ["git", "--no-optional-locks", "-c", "protocol.file.allow=always", "-C", str(src),
                 "submodule", "update", "--", rel_path],
                check=True,
            )


def fex(args):
    """Build pinned FEX WoW64 and ARM64EC PE DLLs by reusing build_android.FEX_COMMANDS."""
    missing = [tool for tool in ("cmake", "ninja") if not shutil.which(tool)]
    if missing:
        raise RuntimeError(
            "Missing FEX build tools: " + ", ".join(missing)
            + ". Install cmake and ninja (e.g. brew install cmake ninja)."
        )
    mingw_bin = find_fex_mingw_bin()
    pin = upstream.load_versions().get("fex", {})
    version = pin.get("version")
    revision = pin.get("rev")
    if not version or not revision:
        raise RuntimeError("Missing version or revision for fex in upstream/versions.toml")
    checkout = upstream.UPSTREAM / "src/fex"
    out = output_dir(args.out_dir)
    with tempfile.TemporaryDirectory(prefix="fex-") as scratch:
        work = Path(scratch)
        src = work / "src"
        upstream.prepare_tree(
            src,
            checkout if (checkout / ".git").exists() else pin["url"],
            revision,
            upstream.patches("fex"),
        )
        _seed_local_fex_submodules(src, checkout)
        script = (
            "set -eu\n"
            f"root={shlex.quote(str(ROOT))}\n"
            f"src={shlex.quote(str(src))}\n"
            f"work={shlex.quote(str(work))}\n"
            f"mingw={shlex.quote(str(mingw_bin))}\n"
            f"version={shlex.quote(version)}\n"
            f"revision={shlex.quote(revision)}\n"
            + FEX_COMMANDS
        )
        env = dict(os.environ, LC_ALL="C", JOBS=os.environ.get("JOBS", str(os.cpu_count() or 2)))
        subprocess.run(["sh", "-eu", "-c", script], env=env, check=True)
        built = [
            (work / "wow64fex/Bin/libwow64fex.dll", "libwow64fex.dll"),
            (work / "arm64ecfex/Bin/libarm64ecfex.dll", "libarm64ecfex.dll"),
        ]
        for dll, name in built:
            if not dll.is_file() or not dll.stat().st_size:
                raise RuntimeError(f"FEX build did not produce {name}: {dll}")
            check_pe_any(dll, FEX_PE_MACHINES[name])
            check_wine_builtin_stamp(dll)
        for dll, name in built:
            stage_file(dll, out / name)
    verify_fex_pe_set(out, check_headers=True)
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


WINE_CODESIGN_ENV = r'''
codesign_identity=$(printf '%s' "${CODESIGN_IDENTITY:-}" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')
export CODESIGN_IDENTITY="${codesign_identity:--}"
if [ "$CODESIGN_IDENTITY" = "-" ] && [ -n "${PROVISIONING_PROFILE:-}" ]; then
    echo "WARNING: Ignoring PROVISIONING_PROFILE with ad-hoc signing; set CODESIGN_IDENTITY for formal signing." >&2
    unset PROVISIONING_PROFILE
fi
if [ -z "${PROVISIONING_PROFILE:-}" ]; then
    export WINE_MACOS_LEGACY_X18=1
else
    unset WINE_MACOS_LEGACY_X18
fi
# Wine's feature macro controls the Unix memory manager and the PE side.
wine_extra_cflags=
if [ -z "${PROVISIONING_PROFILE:-}" ] || [ -n "${wine_experimental_marker:-}" ]; then
    wine_extra_cflags=@GUEST_FLAG@
fi
wine_extra_crosscflags="$wine_extra_cflags"
'''.replace("@GUEST_FLAG@", shlex.quote(WINE_GUEST_EXPERIMENTAL_FLAG))

WINE_SIGN_INSTALLED = r'''
unix_dir="$prefix/lib/wine/aarch64-unix"
wine_app="$unix_dir/wine.app"
arm64_loader="$wine_app/Contents/MacOS/wine"
jit="$scripts/wine-entitlements.plist"
entitlements="$jit"
profile="$wine_app/Contents/embedded.provisionprofile"
if [ -n "${PROVISIONING_PROFILE:-}" ]; then
    test -f "$wine_app/Contents/Info.plist" || { echo "ERROR: Missing Wine application bundle." >&2; exit 1; }
    cp "$PROVISIONING_PROFILE" "$profile"
    entitlements="$work/wine-merged-entitlements.plist"
    python3 -c '
import plistlib, sys
merged = {}
for path in sys.argv[1:-1]:
    with open(path, "rb") as fh:
        merged.update(plistlib.load(fh))
with open(sys.argv[-1], "wb") as fh:
    plistlib.dump(merged, fh)
' "$src/loader/wine_arm64_entitlements.plist" "$jit" "$entitlements"
else
    rm -f "$profile"
    if [ -n "${wine_experimental_marker:-}" ]; then
        echo "WARNING: Experimental development build without a Wine provisioning profile; using legacy macOS 12.0 SDK x18 loader ABI (isolated from release builds)." >&2
    else
        echo "Wine without a provisioning profile uses relocated guest memory and the legacy macOS 12.0 SDK x18 loader ABI." >&2
    fi
fi

# Sign libraries before loaders. Library validation requires matching teams.
for image in "$unix_dir"/*.so "$unix_dir"/*.dylib "$prefix/lib"/*.dylib; do
    if [ -f "$image" ] && [ ! -L "$image" ]; then
        codesign --force --sign "$CODESIGN_IDENTITY" "$image"
    fi
done

sign_wine_program() {
    if [ "$CODESIGN_IDENTITY" = "-" ]; then
        codesign --force --sign - "$@"
    else
        codesign --force --sign "$CODESIGN_IDENTITY" --options runtime "$@"
    fi
}
if [ -f "$prefix/bin/wineserver" ] && [ ! -L "$prefix/bin/wineserver" ]; then
    sign_wine_program "$prefix/bin/wineserver"
fi
# bin/wine is a separate bootstrap executable. Only wine.app embeds the
# profile authorizing com.apple.developer.cross-architecture-support.
if [ -f "$prefix/bin/wine" ] && [ ! -L "$prefix/bin/wine" ]; then
    sign_wine_program --entitlements "$jit" "$prefix/bin/wine"
fi
if [ -f "$arm64_loader" ] && [ ! -L "$arm64_loader" ]; then
    if [ -f "$wine_app/Contents/Info.plist" ]; then
        sign_wine_program --entitlements "$entitlements" "$wine_app"
    else
        sign_wine_program --entitlements "$jit" "$arm64_loader"
    fi
fi
'''

WINE_CODESIGN_SETUP = WINE_CODESIGN_ENV + WINE_SIGN_INSTALLED

# The ARM64 dyld shared region starts at 6 GiB. An 8 GiB __PAGEZERO is
# appropriate only for Wine's provisioned cross-architecture layout.
# Unprovisioned builds also link wine.app with
# LC_BUILD_VERSION sdk=12.0 to opt into Darwin's legacy x18 ABI.
WINE_VERIFY_LOADER_LAYOUT = r'''
expected_pagezero=100000000
expected_sdk=""
if [ "${CODESIGN_IDENTITY:--}" != "-" ] && [ -n "${PROVISIONING_PROFILE:-}" ]; then
    expected_pagezero=200000000
else
    expected_sdk=12.0
fi
loader_cmds=$(otool -l "$arm64_loader")
pagezero=$(printf '%s\n' "$loader_cmds" | awk '
    $1 == "segname" { zero = ($2 == "__PAGEZERO") }
    zero && $1 == "vmsize" { sub(/^0x0*/, "", $2); print $2; exit }
')
if [ "$pagezero" != "$expected_pagezero" ]; then
    echo "ERROR: Unexpected __PAGEZERO in $arm64_loader: 0x$pagezero, expected 0x$expected_pagezero. Check the Wine revision and provisioning profile." >&2
    exit 1
fi
if [ -n "$expected_sdk" ]; then
    build_sdk=$(printf '%s\n' "$loader_cmds" | awk '
        /^Load command / { build_ver = 0 }
        $1 == "cmd" { build_ver = ($2 == "LC_BUILD_VERSION") }
        build_ver && $1 == "sdk" { print $2; exit }
    ')
    if [ "$build_sdk" != "$expected_sdk" ]; then
        echo "ERROR: Unexpected LC_BUILD_VERSION sdk in $arm64_loader: ${build_sdk:-missing}, expected $expected_sdk. Check WINE_MACOS_LEGACY_X18 and the Wine revision." >&2
        exit 1
    fi
fi
'''


WINE_COMMANDS = r'''
scripts=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
src="$root/upstream/wine"
prefix="${WINE_INSTALL_PREFIX:-${wine_default_prefix:-$root/target/macos-runtime/wine}}"
build_root="${MACOS_BUILD_DIR:-${wine_default_build_root:-$root/target/macos-build}}"
export LC_ALL=C
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-@MACOS_WINE_MINIMUM@}"
test "$(uname -s)-$(uname -m)" = Darwin-arm64 || { echo "Requires Apple Silicon macOS" >&2; exit 1; }
test -f "$src/configure" || { echo "Run git submodule update --init upstream/wine" >&2; exit 1; }
if [ "${WINE_ALLOW_UNPINNED:-0}" != "1" ] && [ "$(git -C "$src" rev-parse HEAD)" != "$revision" ]; then
    echo "Unexpected Wine revision (set WINE_ALLOW_UNPINNED=1 for local development)" >&2
    exit 1
fi
''' + WINE_GUEST_HEADER_CHECK + r'''
if [ -n "${wine_experimental_marker:-}" ]; then
    canon_prefix=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$prefix")
    canon_build=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$build_root")
    canon_release_runtime=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$root/target/macos-runtime")
    canon_release_build=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$root/target/macos-build")
    case "$canon_prefix" in
        "$canon_release_runtime"|"$canon_release_runtime"/*)
            echo "ERROR: Refusing to install experimental Wine into release runtime directory: $prefix" >&2
            exit 1
            ;;
    esac
    case "$canon_build" in
        "$canon_release_build"|"$canon_release_build"/*)
            echo "ERROR: Refusing to build experimental Wine inside release build directory: $build_root" >&2
            exit 1
            ;;
    esac
fi
''' + WINE_CODESIGN_ENV + r'''
if ! command -v bison >/dev/null 2>&1 \
    || ! bison --version 2>/dev/null | awk 'NR==1 { split($NF, v, "."); exit !(v[1] + 0 >= 3) }'; then
    for bison_dir in /opt/homebrew/opt/bison/bin /usr/local/opt/bison/bin; do
        if [ -x "$bison_dir/bison" ]; then
            export PATH="$bison_dir:$PATH"
            break
        fi
    done
fi
mingw_flag=""
if [ -n "${LLVM_MINGW:-}" ]; then
    export PATH="$PATH:$LLVM_MINGW/bin"
    if [ -x "$LLVM_MINGW/bin/clang" ]; then
        mingw_flag="--with-mingw=$LLVM_MINGW/bin/clang"
    fi
fi
mkdir -p "$build_root"
work=$(mktemp -d "$build_root/${wine_work_prefix:-wine}.XXXXXX")
printf 'Build directory: %s\n' "$work"
# Resolve input before changing directory. Wine make rules use an unquoted
# file name for the embedded profile, so stage a relative name without spaces.
if [ -n "${PROVISIONING_PROFILE:-}" ]; then
    cp "$PROVISIONING_PROFILE" "$work/wine.provisionprofile"
    export PROVISIONING_PROFILE=wine.provisionprofile
fi
cd "$work"
python3 "$root/tools/wine_prune.py" --platform macos verify
# Includes --disable-win16 --disable-po --without-x --without-wayland and --with-coreaudio.
flags=$(python3 "$root/tools/wine_prune.py" --platform macos flags)
''' + WINE_FFMPEG_SETUP + r'''
ft_prefix="$work/freetype"
python3 "$root/tools/build_macos.py" freetype --out-dir "$ft_prefix"
export FREETYPE_CFLAGS="-I$ft_prefix/include/freetype2"
# sfnt2fon links FreeType in the build tree. Wine itself opens the installed
# library beside lib/wine via the relocatable SONAME below.
export FREETYPE_LIBS="-L$ft_prefix/lib -lfreetype -Wl,-rpath,@loader_path/../../freetype/lib"
export ac_cv_lib_soname_freetype="@loader_path/../../libfreetype.6.dylib"
# win32u.so opens Vulkan from wine/lib/wine/aarch64-unix. Prefer the Vulkan
# loader for layer support and keep its name relative when the bundle moves.
for lib in libvulkan.1.dylib libvulkan.dylib libMoltenVK.dylib; do
    if [ -f "$root/target/macos-runtime/moltenvk/$lib" ]; then
        export ac_cv_lib_soname_vulkan="@loader_path/../../../../moltenvk/$lib"
        break
    fi
done
# Use Apple's /usr/bin/clang shim so the active CommandLineTools or Xcode SDK
# sysroot is injected automatically even when Homebrew LLVM or llvm-mingw is in PATH.
frameworks="-framework AppKit -framework CoreAudio -framework Metal -framework QuartzCore"
wine_cflags="${WINE_CFLAGS:--Os}${wine_extra_cflags:+ $wine_extra_cflags}"
wine_crosscflags="${WINE_CROSSCFLAGS:--Os}${wine_extra_crosscflags:+ $wine_extra_crosscflags}"
CC="/usr/bin/clang" CXX="/usr/bin/clang++" \
    CFLAGS="$wine_cflags" CROSSCFLAGS="$wine_crosscflags" \
    LDFLAGS="${LDFLAGS:-} $frameworks" \
    "$src/configure" --build="$target" --prefix="$prefix" --enable-archs=arm64ec,aarch64,i386 \
    --disable-tests --with-vulkan --with-freetype ${mingw_flag:+"$mingw_flag"} $media_flags $flags \
    || { tail -n 80 config.log >&2; exit 1; }
if [ -n "$ff_prefix" ] && ! grep -q '^#define HAVE_FFMPEG 1$' include/config.h; then
    echo "ERROR: Wine configure did not enable FFmpeg. Check $work/config.log and FFMPEG_PREFIX=$ff_prefix." >&2
    exit 1
fi
grep -Fq '#define SONAME_LIBFREETYPE "@loader_path/../../libfreetype.6.dylib"' include/config.h
make -j"${JOBS:-$(sysctl -n hw.ncpu)}" all
make install-lib
cp -L "$ft_prefix/lib/libfreetype.6.dylib" "$prefix/lib/libfreetype.6.dylib"
mkdir -p "$prefix/share/licenses/freetype"
cp "$ft_prefix/FTL.TXT" "$prefix/share/licenses/freetype/"
printf '%s\n' 'Portions of this software are copyright © 1996-2024 The FreeType Project (www.freetype.org). All rights reserved.' > "$prefix/share/licenses/freetype/NOTICE"
if [ -n "${wine_experimental_marker:-}" ]; then
    mkdir -p "$prefix"
    printf 'experimental_flags=%s\n' "${wine_extra_cflags:-}" > "$prefix/$wine_experimental_marker"
fi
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
    done
fi
python3 "$root/tools/wine_prune.py" --platform macos prune-nls "$prefix"
# Wine 12 installs the ARM64 macOS loader inside wine.app.
arm64_loader="$prefix/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine"
for executable in "$prefix/bin/wineserver" "$arm64_loader"; do
    test -x "$executable" || { echo "ERROR: Missing Wine executable: $executable. Check make install-lib in $work." >&2; exit 1; }
done
''' + WINE_VERIFY_LOADER_LAYOUT + WINE_SIGN_INSTALLED + r'''
"$prefix/bin/wine" --version
"$arm64_loader" --version
"$prefix/bin/wineserver" --version
if [ -z "${PROVISIONING_PROFILE:-}" ] && [ -z "${wine_experimental_marker:-}" ]; then
    printf 'relocated\n' > "$prefix/$wine_relocated_marker"
else
    rm -f "$prefix/$wine_relocated_marker"
fi
'''


def wine_plan(args):
    guest_experimental = bool(getattr(args, "guest_experimental", False))
    out_dir = getattr(args, "out_dir", None)
    if out_dir is None:
        out_dir = (
            ROOT / "target/harness/guest-build/macos/scripts"
            if guest_experimental
            else ROOT / "target/macos-build/scripts"
        )
    if guest_experimental:
        resolved_out = Path(out_dir).resolve()
        for release_dir in (
            ROOT / "target/macos-build",
            ROOT / "target/macos-runtime",
            BUILD,
            RUNTIME,
        ):
            resolved_release = release_dir.resolve()
            if resolved_out == resolved_release or resolved_out.is_relative_to(resolved_release):
                raise RuntimeError(
                    f"Refusing to write experimental Wine build script into release directory: {out_dir}"
                )
    revision = upstream.submodule_pin("upstream/wine")
    if not revision:
        raise RuntimeError("Missing Wine submodule pin")
    verify_wine_guest_header_mirror(ROOT)
    directory = output_dir(Path(out_dir))
    plist = directory / "wine-entitlements.plist"
    plist.write_bytes(plistlib.dumps({
        "com.apple.security.cs.allow-jit": True,
        "com.apple.security.cs.allow-unsigned-executable-memory": True,
    }))
    if guest_experimental:
        extra_vars = (
            'wine_default_prefix="$root/target/harness/guest-build/macos-runtime/wine"\n'
            'wine_default_build_root="$root/target/harness/guest-build/macos-build"\n'
            "wine_work_prefix='wine-experimental'\n"
            f"wine_experimental_marker={shlex.quote(WINE_GUEST_EXPERIMENTAL_MARKER)}\n"
        )
    else:
        extra_vars = "wine_experimental_marker=\n"
    script = directory / "build_wine_macos.sh"
    script.write_text(
        "#!/bin/sh\nset -eu\n"
        f"root={shlex.quote(str(ROOT))}\nrevision={revision}\ntarget={MACOS_TARGET}\n"
        + f"wine_relocated_marker={shlex.quote(WINE_RELOCATED_MARKER)}\n"
        + extra_vars
        + WINE_COMMANDS.replace("@MACOS_WINE_MINIMUM@", MACOS_WINE_MINIMUM),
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


def verify_wine_layout(wine):
    """Validate cached releases too. A legacy unprovisioned loader cannot boot Windows."""
    app = wine / "lib/wine/aarch64-unix/wine.app/Contents"
    profile = app / "embedded.provisionprofile"
    marker = wine / WINE_RELOCATED_MARKER
    if marker.is_file() == profile.is_file():
        raise RuntimeError(f"Expected exactly one of {marker} or {profile}. Rebuild Wine with wine-plan.")
    loader = app / "MacOS/wine"
    nls = wine / "share/wine/nls"
    required = [loader, wine / "lib/libfreetype.6.dylib", marker if marker.is_file() else profile]
    required.extend(nls / name for name in wine_prune.KEEP_NLS_FILES)
    for path in required:
        if not path.is_file() or not path.stat().st_size or not path.resolve().is_relative_to(wine.resolve()):
            raise RuntimeError(f"Missing, empty or external release Wine component: {path}")
    env = dict(os.environ, arm64_loader=str(loader), CODESIGN_IDENTITY=codesign_identity(),
               PROVISIONING_PROFILE=str(profile) if profile.is_file() else "")
    if profile.is_file() and not is_formal_codesign_identity():
        raise RuntimeError("The provisioned Wine loader requires a formal CODESIGN_IDENTITY.")
    subprocess.run(["sh", "-eu", "-c", WINE_VERIFY_LOADER_LAYOUT], env=env, check=True)
    return "relocated" if marker.is_file() else "fixed"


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


def parse_codesign_details(output):
    """Extract CodeDirectory flags, signature mode, and TeamIdentifier from codesign -dvv."""
    flags = set()
    flag_match = re.search(r"^CodeDirectory\b.*\bflags=0x[0-9a-fA-F]+\(([^)]*)\)", output, re.MULTILINE)
    if flag_match:
        flags = {item.strip() for item in flag_match.group(1).split(",") if item.strip()}
    sig_match = re.search(r"^Signature=(.+)$", output, re.MULTILINE)
    team_match = re.search(r"^TeamIdentifier=(.+)$", output, re.MULTILINE)
    return {
        "flags": flags,
        "signature": sig_match.group(1).strip() if sig_match else "",
        "team_id": team_match.group(1).strip() if team_match else "",
    }


def _ensure_writable(path):
    """Ensure a staged regular file has owner-write permission before re-signing."""
    if path.is_file() and not path.is_symlink():
        mode = path.stat().st_mode
        if not (mode & stat.S_IWUSR):
            path.chmod(mode | stat.S_IWUSR)


def _is_macho_file(path):
    if not path.is_file() or path.is_symlink():
        return False
    try:
        with path.open("rb") as fh:
            header = fh.read(4)
    except OSError:
        return False
    return header in MACHO_MAGICS


def verify_macos_minimum(stage):
    """All ARM64 images must load on Wine's deployment target, including optional libraries."""
    def version(value):
        parts = [int(part) for part in value.split(".")]
        return (parts + [0, 0])[:3]

    minimum = os.environ.get("MACOSX_DEPLOYMENT_TARGET") or MACOS_WINE_MINIMUM
    if version(minimum) < version(MACOS_WINE_MINIMUM):
        raise RuntimeError(f"ARM64 Wine requires macOS {MACOS_WINE_MINIMUM} or later")
    for image in sorted(stage.rglob("*")):
        if not _is_macho_file(image):
            continue
        commands = subprocess.check_output(["otool", "-arch", "arm64", "-l", image], text=True)
        match = re.search(r"^\s*minos\s+(\d+(?:\.\d+){0,2})\s*$", commands, re.MULTILINE)
        if not match or version(match[1]) > version(minimum):
            required = match[1] if match else "unknown"
            raise RuntimeError(f"{image} has ARM64 minimum macOS {required}, expected {minimum} or earlier")
    return minimum


def _is_adhoc_signature(info):
    return info["signature"] == "adhoc" or "adhoc" in info["flags"] or info["team_id"] == "not set"


def _is_app_bundle(path):
    return path.is_dir() and not path.is_symlink() and (path / "Contents/Info.plist").is_file()


def _is_framework_bundle(path):
    return (
        path.is_dir()
        and not path.is_symlink()
        and ((path / "Resources/Info.plist").is_file() or (path / "Versions/A/Resources/Info.plist").is_file())
    )


def _iter_macho_libs(directory):
    """List non-symlink .dylib/.so files under directory, skipping nested .app/.framework bundles."""
    if not directory.is_dir():
        return []
    found = []
    for path in sorted(directory.rglob("*")):
        if not path.is_file() or path.is_symlink() or path.suffix not in (".dylib", ".so"):
            continue
        rel_parents = path.relative_to(directory).parts[:-1]
        if any(part.endswith((".app", ".framework")) for part in rel_parents):
            continue
        found.append(path)
    return found


def _wine_macho_libs(wine):
    unix = wine / "lib/wine/aarch64-unix"
    libs = []
    if unix.is_dir():
        libs.extend(
            sorted(
                p for p in unix.iterdir()
                if p.is_file() and not p.is_symlink() and p.suffix in (".so", ".dylib")
            )
        )
    lib_dir = wine / "lib"
    if lib_dir.is_dir():
        libs.extend(
            sorted(
                p for p in lib_dir.iterdir()
                if p.is_file() and not p.is_symlink() and p.suffix == ".dylib"
            )
        )
    return libs


def _wine_loader_targets(wine):
    unix = wine / "lib/wine/aarch64-unix"
    targets = []
    bin_wine = wine / "bin/wine"
    if bin_wine.is_file() and not bin_wine.is_symlink():
        targets.append(bin_wine)
    wine_app = unix / "wine.app"
    app_exec = wine_app / "Contents/MacOS/wine"
    if _is_app_bundle(wine_app) and app_exec.is_file() and not app_exec.is_symlink():
        targets.append(wine_app)
    elif app_exec.is_file() and not app_exec.is_symlink():
        targets.append(app_exec)
    return targets


def _inspect_codesign(target):
    proc = subprocess.run(["codesign", "-dvv", str(target)], capture_output=True, text=True)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        raise RuntimeError(f"Cannot inspect code signature of {target}: {detail}")
    return parse_codesign_details(proc.stderr + "\n" + proc.stdout)


def _verify_codesign_bundle(target):
    proc = subprocess.run(["codesign", "--verify", "--deep", "--strict", str(target)], capture_output=True, text=True)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        raise RuntimeError(f"Code signature verification failed for {target}: {detail}")


def _runtime_libraries(runtime):
    for component in RUNTIME_MACHO_COMPONENTS:
        yield from _iter_macho_libs(runtime / component)


def _bundle_targets(stage):
    """Targets in signing order. The flag marks executables requiring Hardened Runtime."""
    for lib in _runtime_libraries(stage / "runtime"):
        yield lib, False
    backend = stage / "bin/umeshu-backend"
    if backend.is_file() and not backend.is_symlink():
        yield backend, True

    player = stage / PLAYER_APP
    for frameworks in (stage / "frameworks", player / "Contents/Frameworks"):
        for lib in _iter_macho_libs(frameworks):
            yield lib, False
        framework = frameworks / FRAMEWORK
        if _is_framework_bundle(framework):
            yield framework, False

    if _is_app_bundle(player):
        for lib in _iter_macho_libs(player / "Contents/Resources/runtime"):
            yield lib, False
        backend = player / "Contents/MacOS/umeshu-backend"
        if backend.is_file() and not backend.is_symlink():
            yield backend, True
        yield player, True


def sign_bundle_components(stage, *, identity=None):
    """The Wine build signs Wine itself. Sign the remaining staged components inside-out."""
    for target, executable in _bundle_targets(stage):
        entitlements = None
        if target == stage / PLAYER_APP:
            _ensure_writable(target / "Contents/MacOS/umeshu-player")
            entitlements = ROOT / "platforms/macos/umeshu/entitlements.plist"
        elif target.name == FRAMEWORK:
            _ensure_writable(target / "Versions/A/UmeshuRuntime")
        else:
            _ensure_writable(target)
        subprocess.run(codesign_command(target, identity=identity, hardened_runtime=executable,
                                        entitlements=entitlements), check=True)


def _verify_signatures(targets, *, expected_formal):
    """Establish the signing team from executables, then check libraries against it."""
    if not shutil.which("codesign"):
        if expected_formal:
            raise RuntimeError("codesign is required to verify formal macOS signatures.")
        return None

    targets = list(targets)
    inspected = {}
    team = None
    for target, executable in targets:
        if target.is_dir():
            _verify_codesign_bundle(target)
        if not executable:
            continue
        # Development bundles may use scripts as backend stand-ins.
        if target.name == "umeshu-backend" and not (expected_formal or team or _is_macho_file(target)):
            continue
        info = inspected[target] = _inspect_codesign(target)
        hardened = "runtime" in info["flags"]
        if _is_adhoc_signature(info):
            if hardened:
                raise RuntimeError(f"{target} is ad-hoc signed with Hardened Runtime. "
                                   "Remove --options runtime or sign with a formal CODESIGN_IDENTITY.")
            if expected_formal:
                raise RuntimeError(f"{target} is ad-hoc signed, but formal CODESIGN_IDENTITY is active.")
        elif hardened:
            if not info["team_id"]:
                raise RuntimeError(f"{target} has Hardened Runtime but lacks a valid TeamIdentifier.")
            team = team or info["team_id"]
        elif expected_formal:
            raise RuntimeError(f"{target} is missing Hardened Runtime for formal signing.")

    if team is not None:
        for target, executable in targets:
            info = inspected.get(target) or _inspect_codesign(target)
            if _is_adhoc_signature(info) or info["team_id"] != team:
                raise RuntimeError(f"{target} has TeamIdentifier={info['team_id'] or 'unknown'}, "
                                   f"expected TeamIdentifier={team}. Use the same CODESIGN_IDENTITY.")
            if executable and "runtime" not in info["flags"]:
                raise RuntimeError(f"{target} is missing Hardened Runtime for formal signing.")
    return team


def _wine_targets(wine, expected_formal):
    loaders = _wine_loader_targets(wine)
    if not loaders:
        if expected_formal:
            raise RuntimeError(f"Formal signing is active, but no Wine loaders were found under {wine}.")
        return
    for loader in loaders:
        yield loader, True
    server = wine / "bin/wineserver"
    if server.is_file() and not server.is_symlink():
        yield server, True
    for lib in _wine_macho_libs(wine):
        yield lib, False


def verify_wine_codesign(wine, *, runtime_dir=None, expected_formal=False):
    targets = list(_wine_targets(wine, expected_formal))
    if runtime_dir:
        targets.extend((lib, False) for lib in _runtime_libraries(runtime_dir))
    return _verify_signatures(targets, expected_formal=expected_formal)


def verify_bundle_codesign(stage, *, expected_formal=False):
    targets = []
    wine = stage / "runtime/wine"
    if wine.is_dir():
        targets.extend(_wine_targets(wine, expected_formal))
    targets.extend(_bundle_targets(stage))
    return _verify_signatures(targets, expected_formal=expected_formal)


def bundle(args):
    out = output_dir(args.out_dir)
    destination = out / BUNDLE
    runtime = args.runtime_dir.resolve()
    display = args.display_dir or runtime / "display"
    fex_override = getattr(args, "fex_dir", None)
    fex_dir = fex_override.resolve() if fex_override else runtime / "fex"
    for source in (args.backend, display / DISPLAY_LIB, display / LAYER_LIB, display / LAYER_JSON):
        if not source.is_file() or not source.stat().st_size:
            raise RuntimeError(f"Missing or empty bundle input: {source}")
    if destination.exists() and not (destination / "manifest.json").is_file():
        raise RuntimeError(f"Refusing to replace an unrecognized directory: {destination}")
    require_ffmpeg = os.environ.get("REQUIRE_FFMPEG") != "0"
    if require_ffmpeg and not (runtime / "wine").is_dir():
        raise RuntimeError(f"Missing Wine runtime at {runtime / 'wine'}. Stage Wine with FFmpeg or use "
                           "REQUIRE_FFMPEG=0 for a development bundle.")
    require_fex = os.environ.get("REQUIRE_FEX") != "0"
    if fex_override is not None and not fex_dir.is_dir():
        raise RuntimeError(f"Missing FEX directory: {fex_dir}")
    if require_fex and not fex_dir.is_dir():
        raise RuntimeError(
            f"Missing FEX translators at {fex_dir}. Run python3 tools/build_macos.py fex "
            "or use REQUIRE_FEX=0 for a development bundle."
        )

    complete_dxmt = os.environ.get("REQUIRE_DXMT") != "0"
    if complete_dxmt or (runtime / "dxmt").exists():
        verify_dxmt_runtime(runtime / "dxmt", complete=complete_dxmt)

    if os.environ.get("REQUIRE_WINEMETALGL") != "0" or (runtime / "winemetalgl").exists():
        verify_winemetalgl_runtime(runtime / "winemetalgl")

    with tempfile.TemporaryDirectory(dir=out) as scratch:
        stage = Path(scratch) / BUNDLE
        (stage / "bin").mkdir(parents=True)
        shutil.copy2(args.backend, stage / "bin/umeshu-backend")
        (stage / "runtime/display").mkdir(parents=True)
        for name in (DISPLAY_LIB, LAYER_LIB, LAYER_JSON):
            shutil.copy2(display / name, stage / "runtime/display" / name)
        components = ["display"]
        for name in COMPONENTS:
            source = fex_dir if name == "fex" else runtime / name
            if source.is_dir():
                if name == "wine" and (source / WINE_GUEST_EXPERIMENTAL_MARKER).exists():
                    raise RuntimeError(
                        f"Refusing to package experimental guest Wine runtime into a release bundle: {source}"
                    )
                if name == "fex":
                    verify_fex_pe_set(source, check_headers=True)
                if name == "dxvk":
                    for arch in ("x32", "x64", "arm64ec"):
                        if (source / arch).is_dir():
                            verify_dxvk_pe_set(source / arch)
                shutil.copytree(source, stage / "runtime" / name, symlinks=True)
                components.append(name)
                if name == "dxmt" and (source / dxmt_airconv.LIBRARY).is_file():
                    components.append("dxmt-airconv")
        template = getattr(args, "prefix_template", None)
        if template:
            if "wine" not in components:
                raise RuntimeError("The prefix template requires a staged Wine runtime")
            directory = stage / "runtime/wine/prefix-template"
            directory.mkdir()
            for rel, data in build_prefix_template.package_files(template, "macos").items():
                target = directory / rel
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            components.append("prefix-template")
        if require_ffmpeg:
            verify_wine_media(stage / "runtime/wine")
        manifest = dict(version=args.version, target=MACOS_TARGET, backend="bin/umeshu-backend",
                        runtime="runtime", components=components)
        if "wine" in components and "fex" in components:
            manifest["wine_guest_layout"] = verify_wine_layout(stage / "runtime/wine")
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
        formal_signing = is_formal_codesign_identity()
        if formal_signing:
            sign_bundle_components(stage)
        if "wine_guest_layout" in manifest:
            manifest["minimum_macos"] = verify_macos_minimum(stage)
        verify_bundle_codesign(stage, expected_formal=formal_signing)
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
    metal = commands.add_parser("dxmt", help="build DXMT PE DLLs and ARM64 WineMetal with LLVM 15 (DXMT_LLVM_PATH)")
    metal.add_argument("--arch", choices=("all", *DXMT_ARCHES), default="all")
    metal.add_argument("--out-dir", type=Path, default=RUNTIME / "dxmt")
    wine_source = metal.add_mutually_exclusive_group()
    wine_source.add_argument("--wine-build-path", type=Path)
    wine_source.add_argument("--wine-install-path", type=Path)
    metal.set_defaults(run=dxmt)
    native = commands.add_parser("dxmt-native", help="build the ARM64 Wine bridge, DXMT dylibs and x86 proxies")
    native.add_argument("--out-dir", type=Path, default=RUNTIME / "dxmt")
    mode = native.add_mutually_exclusive_group()
    mode.add_argument("--unix-only", action="store_true", help="build only the ARM64 bridge")
    mode.add_argument("--strict", action="store_true", help="require the full native and x86 proxy sets (default)")
    native.set_defaults(run=dxmt_native)
    wmgl = commands.add_parser("winemetalgl", help="build the pinned ARM64 Metal OpenGL core and stage its licenses")
    wmgl.add_argument("--out-dir", type=Path, default=RUNTIME / "winemetalgl")
    wmgl.set_defaults(run=winemetalgl)
    synth = commands.add_parser("midi", help="build the native DirectMusic synthesizer and stage a SoundFont")
    synth.add_argument("--out-dir", type=Path, default=RUNTIME / "midi")
    synth.add_argument("--soundfont", type=Path, help=f"override upstream/src/timgm6mb/{SOUNDFONT}")
    synth.set_defaults(run=midi)
    fonts = commands.add_parser("freetype", help="build the pinned ARM64 font library for wine-plan")
    fonts.add_argument("--out-dir", type=Path, required=True)
    fonts.set_defaults(run=freetype)
    media = commands.add_parser("ffmpeg", help="build pinned ARM64 shared codecs for wine-plan")
    media.add_argument("--out-dir", type=Path, default=RUNTIME / "ffmpeg")
    media.set_defaults(run=ffmpeg)
    fex_cmd = commands.add_parser(
        "fex",
        help="build pinned FEX WoW64 and ARM64EC PE DLLs (libwow64fex.dll, libarm64ecfex.dll)",
    )
    fex_cmd.add_argument("--out-dir", type=Path, default=RUNTIME / "fex")
    fex_cmd.set_defaults(run=fex)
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
    plan.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="script output directory (default: target/macos-build/scripts, or target/harness/guest-build/macos/scripts with --guest-experimental)",
    )
    plan.add_argument(
        "--guest-experimental",
        action="store_true",
        help="force guest support in a separate development tree excluded from release bundles",
    )
    plan.set_defaults(run=wine_plan)
    package = commands.add_parser(
        "bundle",
        help=f"assemble {BUNDLE} from staged files",
        description="Require Wine with FFmpeg, FEX, DXMT and WineMetalGL. Development builds can set REQUIRE_FFMPEG=0, REQUIRE_FEX=0, REQUIRE_DXMT=0 or REQUIRE_WINEMETALGL=0.",
    )
    package.add_argument("--version", default="0.1.0")
    package.add_argument("--backend", type=Path, default=TARGET / "release/umeshu-backend")
    package.add_argument("--runtime-dir", type=Path, default=RUNTIME,
                         help="staging root with display, Wine, FEX, DXMT, WineMetalGL and optional DXVK, cnc-ddraw, MoltenVK and MIDI")
    package.add_argument("--display-dir", type=Path, help="override the staged display directory")
    package.add_argument("--fex-dir", type=Path, help="override the staged FEX directory")
    package.add_argument("--prefix-template", type=Path, help="shared ARM64 prefix-template.tar.xz")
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
    if apple_silicon():
        os.environ.setdefault("MACOSX_DEPLOYMENT_TARGET", MACOS_WINE_MINIMUM)
    raise SystemExit(main())
