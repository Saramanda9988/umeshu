"""Check the Android toolchain, build probes and libraries, or collect device reports."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zlib
from zipfile import ZipFile, ZipInfo

import build_prefix_template
import upstream
from ffmpeg_config import FFMPEG_FLAGS
from verify import check_pe
import wine_prune

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "target"
HARNESS = TARGET / "harness"
ANDROID_TARGET = "aarch64-linux-android"
NDK_CC = "aarch64-linux-android33-clang"
PROBES = {"x86": ("i686", 0x014c), "x64": ("x86_64", 0x8664)}
DXVK_NATIVE_ARM64_LIBS = (
    "libdxvk_dxgi.so",
    "libdxvk_d3d11.so",
    "libdxvk_d3d10core.so",
    "libdxvk_d3d9.so",
    "libdxvk_d3d8.so",
)
DXVK_PE_DLLS = (
    "dxgi.dll",
    "d3d11.dll",
    "d3d10core.dll",
    "d3d10.dll",
    "d3d10_1.dll",
    "d3d9.dll",
    "d3d8.dll",
)
DXVK_PROBES = (
    "dxvk_probe_d3d11.exe",
    "dxvk_probe_d3d10.exe",
    "dxvk_probe_d3d9.exe",
    "dxvk_probe_d3d8.exe",
)
ZINK_ANDROID_REQUIRED_LIBS = (
    "libEGL_mesa.so",
    "libgallium_dri.so",
)
ZINK_ANDROID_OPTIONAL_LIBS = (
    "libGLESv2_mesa.so",
    "libGL.so",
)
ZINK_ANDROID_FORBIDDEN_LIBS = (
    "libEGL.so",
    "libGLESv2.so",
    "libGLESv1_CM.so",
    "libvulkan.so",
)
ZINK_ANDROID_FORBIDDEN_NEEDED = (
    "libhardware.so",
    "libcutils.so",
    "libutils.so",
    "libui.so",
    "libdrm.so",
    "libc++_shared.so",
)
WINE_BUILTIN_SIG = b"Wine builtin DLL" + b"\x00" * 16
ASSETS = ROOT / "apps/mobile/src/main/assets/probes"
REPORTS = "/sdcard/Android/data/io.umeshu.mobile/files/reports"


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
    for name in ("cmake", "ninja", "zstd"):
        executable(name, "--version")
    executable("java", "-version")
    wrapper = ROOT / "platforms/android/gradlew"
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
    report = HARNESS / "android-env.json"
    report.parent.mkdir(parents=True, exist_ok=True)
    ready = all(row["available"] for row in checks)
    report.write_text(json.dumps(dict(host=platform.platform(), ready=ready, checks=checks), indent=2) + "\n")
    print(report)
    return 2 if args.strict and not ready else 0


def stage_file(source, destination):
    resolved = destination.resolve()
    for protected in (ROOT / "upstream/src", ROOT / "upstream/wine", ROOT / "upstream/mesa"):
        if resolved.is_relative_to(protected.resolve()):
            raise RuntimeError(f"Cannot stage build output in an upstream checkout: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as scratch:
        staged = Path(scratch) / destination.name
        shutil.copy2(source, staged)
        staged.replace(destination)
    print(destination)


def check_pe_any(path, machines):
    """Check a PE image whose final machine header may be ARM64X or ARM64."""
    with path.open("rb") as image:
        if image.read(2) != b"MZ":
            raise RuntimeError(f"Missing DOS header in {path.name}")
        image.seek(0x3C)
        offset = int.from_bytes(image.read(4), "little")
        image.seek(offset)
        header = image.read(6)
        expected = b"PE\0\0"
        if not header.startswith(expected):
            raise RuntimeError(f"Missing PE signature in {path}")
        machine = int.from_bytes(header[4:6], "little")
        if machine not in machines:
            values = ", ".join(f"{value:#06x}" for value in machines)
            raise RuntimeError(f"Expected PE machine in ({values}), got {machine:#06x} in {path}")


def verify_arm64ec_image(path):
    # Both ARM64X and plain ARM64 use an AA64 machine header. Require the
    # hybrid metadata and at least one ARM64EC code range as well.
    tool = (Path(os.environ["LLVM_MINGW"]) / "bin/llvm-readobj"
            if os.environ.get("LLVM_MINGW") else "llvm-readobj")
    info = subprocess.check_output([tool, "--coff-load-config", path], text=True)
    if "CHPEMetadata [" not in info or not re.search(r"0x[\da-fA-F]+\s+-\s+0x[\da-fA-F]+\s+ARM64EC\b", info):
        raise RuntimeError(f"Missing ARM64EC code range in CHPE metadata: {path}")


def check_wine_builtin_stamp(path):
    """Verify the 32-byte Wine builtin DLL DOS stub signature at offset 0x40."""
    with path.open("rb") as image:
        image.seek(0x40)
        stamp = image.read(len(WINE_BUILTIN_SIG))
    if stamp != WINE_BUILTIN_SIG:
        raise RuntimeError(f"Missing Wine builtin DLL stamp in {path}")


def build_probes(args):
    source = ROOT / "tests" / args.probe_dir
    destination = args.out_dir or (ASSETS if ASSETS.is_dir() else TARGET / args.probe_dir)
    env = os.environ.copy()
    for arch, (cpu, _) in PROBES.items():
        key = "CC_" + arch.upper()
        compiler = mingw(cpu, key)
        if not compiler:
            raise RuntimeError(f"Missing {arch} PE compiler. Set {key} or install {cpu}-w64-mingw32-clang/gcc")
        env[key] = compiler
    with tempfile.TemporaryDirectory(prefix=args.probe_dir + "-") as scratch:
        subprocess.run(["make", "-C", source, f"OUT_DIR={scratch}"], env=env, check=True)
        images = []
        for arch, (_, machine) in PROBES.items():
            image = Path(scratch) / f"{args.probe_dir.replace('-', '_')}_{arch}.exe"
            check_pe(image, machine)
            images.append(image)
        for image in images:
            stage_file(image, destination / image.name)
    return 0


def cnc_ddraw(args):
    component = "cnc-ddraw"
    revision = upstream.load_versions()[component]["rev"]
    checkout = upstream.UPSTREAM / "src" / component
    if not (checkout / ".git").exists():
        raise RuntimeError(f"Missing {checkout}. Run tools/upstream.py fetch --component {component}")
    compiler = mingw("i686", "CC_X86")
    if not compiler:
        raise RuntimeError("Missing i686 MinGW compiler. Set CC_X86 or install i686-w64-mingw32-clang/gcc")
    compiler = os.path.abspath(compiler)
    bin_dirs = [os.path.dirname(compiler)]
    if os.environ.get("LLVM_MINGW"):
        bin_dirs.append(str(Path(os.environ["LLVM_MINGW"]).absolute() / "bin"))
    path = os.pathsep.join([*bin_dirs, os.environ.get("PATH", os.defpath)])
    windres = shutil.which("i686-w64-mingw32-windres", path=path)
    if not windres:
        raise RuntimeError("Missing i686-w64-mingw32-windres in the compiler directory, LLVM_MINGW/bin or PATH")
    with tempfile.TemporaryDirectory(prefix="cnc-ddraw-") as scratch:
        src = Path(scratch) / component
        upstream.prepare_tree(src, checkout, revision, upstream.patches(component))
        subprocess.run(["make", "-C", src, f"CC={shlex.quote(compiler)}",
                        f"WINDRES={shlex.quote(os.path.abspath(windres))}", "ddraw.dll"], env=dict(os.environ, PATH=path), check=True)
        dll = src / "ddraw.dll"
        check_pe(dll, 0x014c)
        stage_file(dll, args.out_dir / dll.name)
    return 0


def find_dxvk_toolchain(cpu):
    path = os.environ.get("PATH", os.defpath)
    if os.environ.get("LLVM_MINGW"):
        path = str(Path(os.environ["LLVM_MINGW"]).absolute() / "bin") + os.pathsep + path
    cc = cxx = None
    for c_name, cxx_name in (
        (f"{cpu}-w64-mingw32-gcc-posix", f"{cpu}-w64-mingw32-g++-posix"),
        (f"{cpu}-w64-mingw32-gcc", f"{cpu}-w64-mingw32-g++"),
        (f"{cpu}-w64-mingw32-clang", f"{cpu}-w64-mingw32-clang++"),
    ):
        found_c = shutil.which(c_name, path=path)
        found_cxx = shutil.which(cxx_name, path=path)
        if found_c and found_cxx:
            cc, cxx = os.path.abspath(found_c), os.path.abspath(found_cxx)
            break
    if not cc or not cxx:
        raise RuntimeError(
            f"Missing {cpu} MinGW C/C++ compiler. Install {cpu}-w64-mingw32-gcc-posix/g++-posix "
            f"(or gcc/g++ or clang/clang++)"
        )
    search_path = os.pathsep.join([os.path.dirname(cc), path])
    tools = {"c": cc, "cpp": cxx}
    for key, candidates in (
        ("ar", (f"{cpu}-w64-mingw32-ar", "llvm-ar")),
        ("strip", (f"{cpu}-w64-mingw32-strip", "llvm-strip")),
        ("windres", (f"{cpu}-w64-mingw32-windres", "llvm-windres")),
    ):
        found = next((shutil.which(name, path=search_path) for name in candidates if shutil.which(name, path=search_path)), None)
        if not found:
            raise RuntimeError(f"Missing {cpu} MinGW tool {key} (tried {', '.join(candidates)})")
        tools[key] = os.path.abspath(found)
    return tools


def build_d3d10_frontend(cc, arch, destination):
    source = ROOT / "crates/umeshu-dxvk"
    flags = {
        "x32": ["-Wl,--enable-stdcall-fixup,--kill-at"],
        "x64": [],
        "arm64ec": ["-marm64x"],
    }[arch]
    subprocess.run([
        cc, "-Os", "-shared", "-s", *flags, "-I", source / "include",
        source / "pe/d3d10_proxy.c", source / "pe" / (destination.stem + ".def"),
        "-o", destination,
    ], check=True)


def dxvk(args):
    arch_filter = getattr(args, "arch", "all")
    if getattr(args, "verify_only", False):
        for arch in (("x32", "x64", "arm64ec") if arch_filter == "all" else (arch_filter,)):
            verify_dxvk_pe_set(args.out_dir / arch, verify_arch=True)
        return 0
    component = "dxvk"
    revision = upstream.load_versions()[component]["rev"]
    checkout = upstream.UPSTREAM / "src" / component
    if not (checkout / ".git").exists():
        raise RuntimeError(f"Missing {checkout}. Run tools/upstream.py fetch --component {component}")
    meson = shutil.which("meson")
    ninja = shutil.which("ninja")
    if not meson or not ninja:
        raise RuntimeError("Missing meson or ninja. Install meson and ninja-build")
    if not (shutil.which("glslangValidator") or shutil.which("glslang")):
        raise RuntimeError("Missing glslangValidator. Install glslang-tools")
    all_targets = (
        ("x32", "i686", "x86"),
        ("x64", "x86_64", "x86_64"),
        ("arm64ec", "arm64ec", "aarch64"),
    )
    targets = tuple(t for t in all_targets if arch_filter in ("all", t[0]))
    toolchains = {subdir: find_dxvk_toolchain(cpu) for subdir, cpu, _ in targets}

    def meson_quote(value):
        return "'" + value.replace("\\", "\\\\").replace("'", "\\'") + "'"

    with tempfile.TemporaryDirectory(prefix="dxvk-") as scratch:
        scratch_dir = Path(scratch)
        src = scratch_dir / component
        upstream.prepare_tree(src, checkout, revision, upstream.patches(component))
        sub_cmd = ["git", "-C", str(src), "submodule", "update", "--init", "--recursive", "--depth", "1"]
        if subprocess.run(sub_cmd).returncode != 0:
            subprocess.run(["git", "-C", str(src), "submodule", "update", "--init", "--recursive"], check=True)
        for subdir, cpu, cpu_family in targets:
            tools = toolchains[subdir]
            cross_file = scratch_dir / f"cross-{subdir}.txt"
            cross_file.write_text(
                "[binaries]\n"
                f"c = {meson_quote(tools['c'])}\n"
                f"cpp = {meson_quote(tools['cpp'])}\n"
                f"ar = {meson_quote(tools['ar'])}\n"
                f"strip = {meson_quote(tools['strip'])}\n"
                f"windres = {meson_quote(tools['windres'])}\n\n"
                "[properties]\n"
                "needs_exe_wrapper = true\n\n"
                "[host_machine]\n"
                "system = 'windows'\n"
                f"cpu_family = {meson_quote(cpu_family)}\n"
                f"cpu = {meson_quote(cpu)}\n"
                "endian = 'little'\n",
                encoding="utf-8",
            )
            build_dir = scratch_dir / f"build-{subdir}"
            install_dir = scratch_dir / f"install-{subdir}"
            meson_opts = []
            opts_file = next(
                (p for p in (src / "meson.options", src / "meson_options.txt") if p.is_file()),
                None,
            )
            if opts_file is not None:
                opts_text = opts_file.read_text(encoding="utf-8", errors="replace")
                if "'enable_d3d8'" in opts_text or '"enable_d3d8"' in opts_text:
                    meson_opts.append("-Denable_d3d8=true")
                if "'enable_d3d10'" in opts_text or '"enable_d3d10"' in opts_text:
                    meson_opts.append("-Denable_d3d10=true")
            build_env = dict(os.environ)
            if subdir == "arm64ec":
                # ARM64X exposes native ARM64EC code to x64 games. Provide <new>
                # for dxbc-spirv's std::launder on LLVM-MinGW's libc++.
                build_env.update({
                    "CFLAGS": "-marm64x",
                    "CXXFLAGS": "-marm64x -include new",
                    "LDFLAGS": "-marm64x",
                })
            subprocess.run(
                [
                    meson, "setup",
                    "--buildtype", "minsize",
                    "--strip",
                    "-Db_ndebug=true",
                    *meson_opts,
                    "--cross-file", str(cross_file),
                    "--prefix", str(install_dir),
                    "--bindir", "bin",
                    str(build_dir),
                    str(src),
                ],
                check=True,
                env=build_env,
            )
            subprocess.run([ninja, "-C", str(build_dir), "install"], check=True)

            def locate_dll(name):
                direct = install_dir / "bin" / name
                if direct.is_file():
                    return direct
                return next((p for p in install_dir.rglob(name) if p.is_file()), None)

            images = []
            for name in DXVK_PE_DLLS:
                dll = locate_dll(name)
                # Some revisions ship only d3d10core. The public entry DLLs
                # can use the same D3D10CoreCreateDevice ABI in a PE build.
                if not dll and name in ("d3d10.dll", "d3d10_1.dll"):
                    dll = build_dir / name
                    build_d3d10_frontend(tools["c"], subdir, dll)
                if not dll:
                    raise RuntimeError(f"DXVK {subdir} build did not produce {name}")
                verify_dxvk_image(dll, subdir)
                images.append(dll)
            for dll in images:
                stage_file(dll, args.out_dir / subdir / dll.name)
    return 0


def dxvk_native(args):
    """Build ARM64 native DXVK backend (.so) and x86 PE proxy DLLs (dxgi/d3d11/d3d10/d3d9/d3d8 + Wine bridge)."""
    component = "dxvk"
    revision = upstream.load_versions()[component]["rev"]
    checkout = upstream.UPSTREAM / "src" / component
    if not (checkout / ".git").exists():
        raise RuntimeError(f"Missing {checkout}. Run tools/upstream.py fetch --component {component}")
    meson = shutil.which("meson")
    ninja = shutil.which("ninja")
    if not meson or not ninja:
        raise RuntimeError("Missing meson or ninja. Install meson and ninja-build")
    if not (shutil.which("glslangValidator") or shutil.which("glslang")):
        raise RuntimeError("Missing glslangValidator. Install glslang-tools")

    ndk = ndk_path()
    cc = ndk_linker(ndk)
    if not cc or ndk_version(ndk) < (26,):
        raise RuntimeError(f"NDK r26+ with {NDK_CC} required. See check-env")
    ndk_bin = cc.parent
    cxx = ndk_bin / f"{NDK_CC}++"
    ar = ndk_bin / "llvm-ar"
    strip = ndk_bin / "llvm-strip"
    readelf = ndk_bin / "llvm-readelf"
    for tool in (cxx, ar, strip, readelf):
        if not (tool.is_file() and os.access(tool, os.X_OK)):
            raise RuntimeError(f"Missing NDK tool {tool}")

    x86_compiler = mingw("i686", "CC_X86")
    if not x86_compiler:
        raise RuntimeError("Missing i686 MinGW compiler. Set CC_X86 or install i686-w64-mingw32-clang/gcc")

    def meson_quote(value):
        return "'" + str(value).replace("\\", "\\\\").replace("'", "\\'") + "'"

    with tempfile.TemporaryDirectory(prefix="dxvk-native-") as scratch:
        scratch_dir = Path(scratch)
        src = scratch_dir / component
        upstream.prepare_tree(src, checkout, revision, upstream.patches(component))
        sub_cmd = ["git", "-C", str(src), "submodule", "update", "--init", "--recursive", "--depth", "1"]
        if subprocess.run(sub_cmd).returncode != 0:
            subprocess.run(["git", "-C", str(src), "submodule", "update", "--init", "--recursive"], check=True)

        pc_dir = scratch_dir / "pkgconfig"
        pc_dir.mkdir()
        cross_file = scratch_dir / "cross-android-aarch64.txt"
        cross_file.write_text(
            "[binaries]\n"
            f"c = {meson_quote(cc)}\n"
            f"cpp = {meson_quote(cxx)}\n"
            f"ar = {meson_quote(ar)}\n"
            f"strip = {meson_quote(strip)}\n\n"
            "[properties]\n"
            "needs_exe_wrapper = true\n"
            f"pkg_config_libdir = {meson_quote(pc_dir)}\n\n"
            "[host_machine]\n"
            "system = 'android'\n"
            "cpu_family = 'aarch64'\n"
            "cpu = 'aarch64'\n"
            "endian = 'little'\n",
            encoding="utf-8",
        )
        build_dir = scratch_dir / "build-dxvk-arm64"
        install_dir = scratch_dir / "install-dxvk-arm64"
        subprocess.run(
            [
                meson, "setup",
                "--cross-file", str(cross_file),
                "--buildtype", "minsize",
                "--strip",
                "-Db_ndebug=true",
                "-Denable_d3d8=true",
                "-Denable_d3d9=true",
                "-Denable_d3d10=true",
                "-Denable_dxgi=true",
                "-Denable_d3d11=true",
                "-Dnative_umeshu=enabled",
                "-Dnative_sdl3=disabled",
                "-Dnative_sdl2=disabled",
                "-Dnative_glfw=disabled",
                "--force-fallback-for=libdisplay-info",
                "--prefix", str(install_dir),
                "--libdir", "lib",
                str(build_dir),
                str(src),
            ],
            check=True,
        )
        subprocess.run([ninja, "-C", str(build_dir), "install"], check=True)

        def check_android_so(path):
            hdr = subprocess.run([str(readelf), "-h", str(path)], capture_output=True, text=True, check=True)
            if "AArch64" not in hdr.stdout:
                raise RuntimeError(f"{path.name} is not an AArch64 ELF binary")
            dyn = subprocess.run([str(readelf), "-d", str(path)], capture_output=True, text=True, check=True)
            if "libc++_shared.so" in dyn.stdout:
                raise RuntimeError(f"{path.name} unexpectedly depends on libc++_shared.so")

        unix_out = args.out_dir / "arm64-v8a"
        for libname in DXVK_NATIVE_ARM64_LIBS:
            so = next((p for p in install_dir.rglob(libname) if p.is_file()), None)
            if not so:
                raise RuntimeError(f"Native ARM64 DXVK build did not produce {libname}")
            check_android_so(so)
            stage_file(so, unix_out / libname)

        # Build libwine_dxvk_native.so (ARM64 Unix dispatch + handle table + Wine thunk)
        bridge_out = scratch_dir / "bridge-out"
        subprocess.run(
            [
                "make", "-C", str(ROOT / "crates/umeshu-dxvk"),
                f"CXX={cxx}", f"OUT_DIR={bridge_out}",
                "UNIX_LDFLAGS=-static-libstdc++ -ldl -llog",
                "unix-so",
            ],
            check=True,
        )
        bridge_so = bridge_out / "libwine_dxvk_native.so"
        subprocess.run([str(strip), "--strip-unneeded", str(bridge_so)], check=True)
        check_android_so(bridge_so)
        stage_file(bridge_so, unix_out / "libwine_dxvk_native.so")

        # Build x86 PE proxy DLLs + Wine builtin dxvk_native.dll
        subprocess.run(
            [
                "make", "-C", str(ROOT / "crates/umeshu-dxvk"),
                f"CC_X86={x86_compiler}", f"OUT_DIR={bridge_out}", "pe-x86",
            ],
            check=True,
        )
        bridge_dll = bridge_out / "dxvk_native.dll"
        check_pe(bridge_dll, 0x014c)
        check_wine_builtin_stamp(bridge_dll)
        stage_file(bridge_dll, args.out_dir / "i386-windows" / "dxvk_native.dll")

        for dll_name in DXVK_PE_DLLS:
            dll = bridge_out / dll_name
            check_pe(dll, 0x014c)
            stage_file(dll, args.out_dir / "x32-native" / dll_name)
    return 0


def build_dxvk_probes(args):
    source = ROOT / "tests/dxvk-probe"
    destination = args.out_dir or (TARGET / "dxvk-probe")
    env = os.environ.copy()
    for arch, (cpu, _) in PROBES.items():
        key = "CC_" + arch.upper()
        compiler = mingw(cpu, key)
        if not compiler:
            raise RuntimeError(f"Missing {arch} PE compiler. Set {key} or install {cpu}-w64-mingw32-clang/gcc")
        env[key] = compiler
    with tempfile.TemporaryDirectory(prefix="dxvk-probe-") as scratch:
        subprocess.run(["make", "-C", source, f"OUT_DIR={scratch}", "all"], env=env, check=True)
        images = []
        for arch, (_, machine) in PROBES.items():
            for name in DXVK_PROBES:
                image = Path(scratch) / (name if arch == "x86" else name.replace(".exe", "_x64.exe"))
                check_pe(image, machine)
                images.append(image)
        for image in images:
            stage_file(image, destination / image.name)
    return 0


def _mesa_source():
    """Return the verified Mesa source checkout (submodule at upstream/mesa)."""
    component = "mesa"
    pin = upstream.load_versions()[component]
    if "submodule" in pin:
        rel = pin["submodule"]
        checkout = ROOT / rel
        if not (checkout / ".git").exists():
            raise RuntimeError(
                f"Missing initialized Mesa submodule at {checkout}. "
                f"Run: git submodule update --init --depth 1 {rel}"
            )
        pinned = upstream.submodule_pin(rel)
        actual = subprocess.check_output(
            ["git", "--no-optional-locks", "-C", str(checkout), "rev-parse", "--verify", "HEAD^{commit}"],
            text=True,
        ).strip()
        if pinned and actual != pinned and os.environ.get("MESA_ALLOW_UNPINNED") != "1":
            raise RuntimeError(
                f"Mesa submodule HEAD ({actual}) differs from pinned gitlink ({pinned}); "
                "set MESA_ALLOW_UNPINNED=1 to override"
            )
        return checkout
    checkout = upstream.UPSTREAM / "src" / component
    if not (checkout / ".git").exists():
        raise RuntimeError(f"Missing {checkout}. Run tools/upstream.py fetch --component {component}")
    return checkout


def turnip(args):
    src = _mesa_source()
    meson = shutil.which("meson")
    ninja = shutil.which("ninja")
    pkg_config = shutil.which("pkg-config")
    if not meson or not ninja or not pkg_config:
        raise RuntimeError("Missing meson, ninja, or pkg-config. Install meson (>=1.5), ninja-build, and pkg-config")
    ndk = ndk_path()
    cc = ndk_linker(ndk)
    if not cc or ndk_version(ndk) < (26,):
        raise RuntimeError(f"NDK r26+ with {NDK_CC} required. See check-env")
    ndk_bin = cc.parent
    cxx = ndk_bin / f"{NDK_CC}++"
    ar = ndk_bin / "llvm-ar"
    strip = ndk_bin / "llvm-strip"
    readelf = ndk_bin / "llvm-readelf"
    for tool in (cxx, ar, strip, readelf):
        if not (tool.is_file() and os.access(tool, os.X_OK)):
            raise RuntimeError(f"Missing NDK tool {tool}")

    def meson_quote(value):
        return "'" + str(value).replace("\\", "\\\\").replace("'", "\\'") + "'"

    with tempfile.TemporaryDirectory(prefix="turnip-") as scratch:
        scratch_dir = Path(scratch)
        # Expose only Android NDK's public libz.so to cross pkg-config so host
        # .pc files are never picked up and Meson does not download WrapDB fallbacks.
        pc_dir = scratch_dir / "pkgconfig"
        pc_dir.mkdir()
        (pc_dir / "zlib.pc").write_text(
            "Name: zlib\n"
            "Description: Android NDK zlib\n"
            "Version: 1.3.0\n"
            "Libs: -lz\n",
            encoding="utf-8",
        )
        cross_file = scratch_dir / "cross-android-aarch64.txt"
        cross_file.write_text(
            "[binaries]\n"
            f"c = {meson_quote(cc)}\n"
            f"cpp = {meson_quote(cxx)}\n"
            f"ar = {meson_quote(ar)}\n"
            f"strip = {meson_quote(strip)}\n"
            f"pkgconfig = {meson_quote(pkg_config)}\n"
            f"pkg-config = {meson_quote(pkg_config)}\n\n"
            "[properties]\n"
            "needs_exe_wrapper = true\n"
            f"pkg_config_libdir = {meson_quote(pc_dir)}\n\n"
            "[built-in options]\n"
            "cpp_link_args = ['-static-libstdc++', '-Wl,--exclude-libs,libc++_static.a', '-Wl,--exclude-libs,libc++abi.a']\n\n"
            "[host_machine]\n"
            "system = 'android'\n"
            "cpu_family = 'aarch64'\n"
            "cpu = 'aarch64'\n"
            "endian = 'little'\n",
            encoding="utf-8",
        )
        build_dir = scratch_dir / "build"
        subprocess.run(
            [
                meson, "setup",
                "--cross-file", str(cross_file),
                "--wrap-mode=nofallback",
                "--buildtype=minsize",
                "-Db_ndebug=true",
                "--strip",
                "-Dplatforms=android",
                "-Dplatform-sdk-version=33",
                "-Dandroid-stub=true",
                "-Dandroid-strict=false",
                "-Dandroid-libbacktrace=disabled",
                "-Dandroid-libperfetto=disabled",
                "-Dvulkan-drivers=freedreno",
                "-Dfreedreno-kmds=kgsl",
                "-Dgallium-drivers=",
                "-Dglx=disabled",
                "-Degl=disabled",
                "-Dgles1=disabled",
                "-Dgles2=disabled",
                "-Dopengl=false",
                "-Dllvm=disabled",
                "-Dzstd=disabled",
                "-Dexpat=disabled",
                "-Dxmlconfig=disabled",
                "-Dbuild-tests=false",
                str(build_dir),
                str(src),
            ],
            check=True,
        )
        subprocess.run(
            [ninja, "-C", str(build_dir), "src/freedreno/vulkan/libvulkan_freedreno.so"],
            check=True,
        )
        so = build_dir / "src/freedreno/vulkan/libvulkan_freedreno.so"
        if not so.is_file():
            so = next((p for p in build_dir.rglob("libvulkan_freedreno.so") if p.is_file()), None)
        if not so or not so.is_file():
            raise RuntimeError("Mesa Turnip build did not produce libvulkan_freedreno.so")

        hdr = subprocess.run([str(readelf), "-h", str(so)], capture_output=True, text=True, check=True)
        if "AArch64" not in hdr.stdout:
            raise RuntimeError(f"{so.name} is not an AArch64 ELF binary")
        dyn = subprocess.run([str(readelf), "-d", str(so)], capture_output=True, text=True, check=True)
        needed_lines = [line.strip() for line in dyn.stdout.splitlines() if "(NEEDED)" in line]
        for line in needed_lines:
            print(line)
        needed = [
            match.group(1)
            for line in needed_lines
            for match in [re.search(r"\[([^\]]+)\]", line)]
            if match
        ]
        bad_needed = [dep for dep in needed if dep in ZINK_ANDROID_FORBIDDEN_NEEDED]
        if bad_needed:
            raise RuntimeError(
                f"{so.name} links against forbidden Android libraries: {', '.join(bad_needed)}"
            )
        syms = subprocess.run([str(readelf), "--dyn-syms", str(so)], capture_output=True, text=True, check=True)
        if " HMI" not in syms.stdout and " vk_icdGetInstanceProcAddr" not in syms.stdout:
            raise RuntimeError(f"{so.name} exports neither Android HAL HMI nor vk_icdGetInstanceProcAddr")

        stage_file(so, args.out_dir / "libvulkan_freedreno.so")
    return 0


def zink_android(args):
    """Build pinned Mesa Zink OpenGL-on-Vulkan shared libraries for Android arm64-v8a."""
    src = _mesa_source()
    meson = shutil.which("meson")
    ninja = shutil.which("ninja")
    pkg_config = shutil.which("pkg-config")
    if not meson or not ninja or not pkg_config:
        raise RuntimeError("Missing meson, ninja, or pkg-config. Install meson (>=1.5), ninja-build, and pkg-config")
    ndk = ndk_path()
    cc = ndk_linker(ndk)
    if not cc or ndk_version(ndk) < (26,):
        raise RuntimeError(f"NDK r26+ with {NDK_CC} required. See check-env")
    ndk_bin = cc.parent
    cxx = ndk_bin / f"{NDK_CC}++"
    ar = ndk_bin / "llvm-ar"
    strip = ndk_bin / "llvm-strip"
    readelf = ndk_bin / "llvm-readelf"
    for tool in (cxx, ar, strip, readelf):
        if not (tool.is_file() and os.access(tool, os.X_OK)):
            raise RuntimeError(f"Missing NDK tool {tool}")

    def meson_quote(value):
        return "'" + str(value).replace("\\", "\\\\").replace("'", "\\'") + "'"

    with tempfile.TemporaryDirectory(prefix="zink-android-") as scratch:
        scratch_dir = Path(scratch)
        pc_dir = scratch_dir / "pkgconfig"
        pc_dir.mkdir()
        (pc_dir / "zlib.pc").write_text(
            "Name: zlib\n"
            "Description: Android NDK zlib\n"
            "Version: 1.3.0\n"
            "Libs: -lz\n",
            encoding="utf-8",
        )
        cross_file = scratch_dir / "cross-android-aarch64.txt"
        cross_file.write_text(
            "[binaries]\n"
            f"c = {meson_quote(cc)}\n"
            f"cpp = {meson_quote(cxx)}\n"
            f"ar = {meson_quote(ar)}\n"
            f"strip = {meson_quote(strip)}\n"
            f"pkgconfig = {meson_quote(pkg_config)}\n"
            f"pkg-config = {meson_quote(pkg_config)}\n\n"
            "[properties]\n"
            "needs_exe_wrapper = true\n"
            f"pkg_config_libdir = {meson_quote(pc_dir)}\n\n"
            "[built-in options]\n"
            "cpp_link_args = ['-static-libstdc++', '-Wl,--exclude-libs,libc++_static.a', '-Wl,--exclude-libs,libc++abi.a']\n\n"
            "[host_machine]\n"
            "system = 'android'\n"
            "cpu_family = 'aarch64'\n"
            "cpu = 'aarch64'\n"
            "endian = 'little'\n",
            encoding="utf-8",
        )
        build_dir = scratch_dir / "build"
        install_dir = scratch_dir / "install"
        subprocess.run(
            [
                meson, "setup",
                "--cross-file", str(cross_file),
                "--wrap-mode=nofallback",
                "--buildtype=minsize",
                "-Db_ndebug=true",
                "--strip",
                "-Dplatforms=android",
                "-Dplatform-sdk-version=33",
                "-Dandroid-stub=true",
                "-Dandroid-strict=false",
                "-Dandroid-libbacktrace=disabled",
                "-Dandroid-libperfetto=disabled",
                "-Dvulkan-drivers=",
                "-Dfreedreno-kmds=kgsl",
                "-Dgallium-drivers=zink",
                "-Dgbm=disabled",
                "-Dglx=disabled",
                "-Dglvnd=disabled",
                "-Dopengl=true",
                "-Degl=enabled",
                "-Degl-lib-suffix=_mesa",
                "-Dgles1=disabled",
                "-Dgles2=enabled",
                "-Dgles-lib-suffix=_mesa",
                "-Dllvm=disabled",
                "-Dzstd=disabled",
                "-Dexpat=disabled",
                "-Dxmlconfig=disabled",
                "-Dbuild-tests=false",
                "--prefix", str(install_dir),
                "--libdir", "lib",
                str(build_dir),
                str(src),
            ],
            check=True,
        )
        subprocess.run([ninja, "-C", str(build_dir), "install"], check=True)

        forbidden_found = sorted(
            p.name for p in install_dir.rglob("*.so*")
            if p.name in ZINK_ANDROID_FORBIDDEN_LIBS
        )
        if forbidden_found:
            raise RuntimeError(
                "Mesa Zink build produced forbidden Android system-shadowing libraries: "
                + ", ".join(forbidden_found)
            )

        installed_sos = {
            p.name: p
            for p in sorted((install_dir / "lib").rglob("*.so"))
            if p.is_file() and not p.is_symlink()
        }
        missing_required = [name for name in ZINK_ANDROID_REQUIRED_LIBS if name not in installed_sos]
        if missing_required:
            raise RuntimeError(
                "Mesa Zink build is missing required libraries: "
                + ", ".join(missing_required)
                + f" (installed: {sorted(installed_sos)})"
            )

        def parse_dynamic_entries(path):
            dyn = subprocess.run([str(readelf), "-d", str(path)], capture_output=True, text=True, check=True)
            soname = None
            needed = []
            for line in dyn.stdout.splitlines():
                if "(SONAME)" in line:
                    match = re.search(r"\[([^\]]+)\]", line)
                    if match:
                        soname = match.group(1)
                elif "(NEEDED)" in line:
                    match = re.search(r"\[([^\]]+)\]", line)
                    if match:
                        needed.append(match.group(1))
            return soname, needed

        selected = {}
        queue = [name for name in (*ZINK_ANDROID_REQUIRED_LIBS, *ZINK_ANDROID_OPTIONAL_LIBS) if name in installed_sos]
        while queue:
            name = queue.pop(0)
            if name in selected:
                continue
            so = installed_sos[name]
            selected[name] = so
            _, needed = parse_dynamic_entries(so)
            for dep in needed:
                if dep in installed_sos and dep not in selected:
                    queue.append(dep)

        for name in sorted(selected):
            if name in ZINK_ANDROID_FORBIDDEN_LIBS:
                raise RuntimeError(f"Refusing to stage forbidden Android library {name}")
            so = selected[name]
            hdr = subprocess.run([str(readelf), "-h", str(so)], capture_output=True, text=True, check=True)
            if "AArch64" not in hdr.stdout:
                raise RuntimeError(f"{so.name} is not an AArch64 ELF binary")
            soname, needed = parse_dynamic_entries(so)
            print(f"{so.name}: SONAME={soname or '<none>'} NEEDED={needed}")
            if soname and soname != so.name:
                raise RuntimeError(f"{so.name} has mismatched SONAME {soname} (expected {so.name})")
            bad_needed = [
                dep for dep in needed
                if dep in ZINK_ANDROID_FORBIDDEN_NEEDED or dep in ZINK_ANDROID_FORBIDDEN_LIBS
            ]
            if bad_needed:
                raise RuntimeError(f"{so.name} links against forbidden Android libraries: {', '.join(bad_needed)}")
            stage_file(so, args.out_dir / so.name)
    return 0


def rust_android(args):
    ndk = ndk_path()
    linker = ndk_linker(ndk)
    if not linker or ndk_version(ndk) < (26,):
        raise RuntimeError(f"NDK r26+ with {NDK_CC} required. See check-env")
    env = dict(os.environ, CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=str(linker))
    subprocess.run(
        [
            "cargo", "build", "--locked", "--release",
            "-p", "umeshu-host",
            "-p", "umeshu-display",
            "-p", "umeshu-audio",
            "-p", "umeshu-midi",
            "-p", "umeshu-media",
            "-p", "umeshu-sync",
            "-p", "umeshu-gl",
            "--target", ANDROID_TARGET,
            "--target-dir", TARGET,
        ],
        cwd=ROOT,
        env=env,
        check=True,
    )
    jni_dir = ROOT / "platforms/android/umeshu/src/main/jniLibs/arm64-v8a"
    strip = linker.parent / "llvm-strip"
    for library in (
        "libumeshu_host.so",
        "libumeshu_display.so",
        "libumeshu_audio.so",
        "libumeshu_midi.so",
        "libumeshu_media.so",
        "libumeshu_sync.so",
        "libumeshu_gl.so",
    ):
        staged = jni_dir / library
        stage_file(TARGET / ANDROID_TARGET / "release" / library, staged)
        if strip.is_file() and os.access(strip, os.X_OK):
            subprocess.run([str(strip), "--strip-unneeded", str(staged)], check=True)
    return 0


WINE_GUEST_EXPERIMENTAL_FLAG = "-DUMESHU_GUEST_EXPERIMENTAL=1"
WINE_GUEST_EXPERIMENTAL_MARKER = ".umeshu-guest-experimental"
WINE_GUEST_HEADER_CANONICAL = Path("crates/umeshu-guest/include/umeshu_guest.h")
WINE_GUEST_HEADER_MIRROR = Path("upstream/wine/include/umeshu_guest.h")

WINE_GUEST_HEADER_CHECK = r'''
guest_hdr="$root/crates/umeshu-guest/include/umeshu_guest.h"
wine_guest_hdr="$src/include/umeshu_guest.h"
test -f "$guest_hdr" || {
    printf 'Missing canonical guest header: %s\n' "$guest_hdr" >&2
    exit 1
}
test -f "$wine_guest_hdr" || {
    printf 'Missing Wine guest header mirror: %s\n' "$wine_guest_hdr" >&2
    exit 1
}
cmp -s "$guest_hdr" "$wine_guest_hdr" || {
    printf 'Wine guest header mirror differs from %s: %s\n' "$guest_hdr" "$wine_guest_hdr" >&2
    exit 1
}
'''


def verify_wine_guest_header_mirror(root=None, *, require_checkout=False):
    """Verify that upstream/wine/include/umeshu_guest.h matches the canonical crate header."""
    base = Path(root) if root is not None else ROOT
    canonical = base / WINE_GUEST_HEADER_CANONICAL
    if not canonical.is_file():
        raise RuntimeError(f"Missing canonical guest header: {canonical}")
    wine_configure_ac = base / "upstream/wine/configure.ac"
    mirror = base / WINE_GUEST_HEADER_MIRROR
    if not wine_configure_ac.is_file() and not mirror.is_file():
        if require_checkout:
            raise RuntimeError(
                f"Missing initialized Wine checkout for guest header mirror check: {base / 'upstream/wine'}"
            )
        return False
    if not mirror.is_file():
        raise RuntimeError(f"Missing Wine guest header mirror: {mirror}")
    if mirror.read_bytes() != canonical.read_bytes():
        raise RuntimeError(
            f"Wine guest header mirror differs from {canonical}: {mirror}"
        )
    return True


# The scripts run against private snapshots so configure, Git submodules and
# repository patches can only write inside the individual build directory.
# Wine is maintained as a Git submodule at upstream/wine and built out-of-tree.
WINE_SETUP = r'''
root="${root:-$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd -P)}"
src="$root/upstream/wine"
: "${LLVM_MINGW:?Set LLVM_MINGW to the llvm-mingw installation directory}"
mingw=$(CDPATH= cd -- "$LLVM_MINGW/bin" && pwd -P)
export LC_ALL=C
test -f "$src/configure" || {
    printf 'Missing initialized Wine submodule at %s. Run: git submodule update --init --depth 1 upstream/wine\n' "$src" >&2
    exit 1
}
if [ -n "${revision:-}" ] && [ "${WINE_ALLOW_UNPINNED:-0}" != "1" ]; then
    actual_rev=$(git -C "$src" rev-parse HEAD)
    if [ "$actual_rev" != "$revision" ]; then
        printf 'Wine submodule HEAD (%s) differs from pinned gitlink (%s); set WINE_ALLOW_UNPINNED=1 to override\n' "$actual_rev" "$revision" >&2
        exit 1
    fi
fi
''' + WINE_GUEST_HEADER_CHECK + r'''
build_root="${ANDROID_WINE_BUILD_DIR:-${wine_default_build_root:-$root/target/android-build}}"
if [ -n "${wine_experimental_marker:-}" ]; then
    canon_build=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$build_root")
    canon_release=$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$root/target/android-build")
    case "$canon_build" in
        "$canon_release"|"$canon_release"/*)
            printf 'ERROR: Refusing to build experimental Wine inside release directory: %s\n' "$build_root" >&2
            exit 1
            ;;
    esac
fi
mkdir -p "$build_root"
work=$(mktemp -d "$build_root/${wine_work_prefix:-$component}.XXXXXX")
printf 'Build directory: %s\n' "$work"
printf 'Wine source: %s (%s)\n' "$src" "$(git -C "$src" rev-parse --short HEAD)"
'''

PLAN_SETUP = r'''
mkdir -p "$root/target/android-build"
checkout="$root/upstream/src/$component"
: "${LLVM_MINGW:?Set LLVM_MINGW to the llvm-mingw installation directory}"
mingw=$(CDPATH= cd -- "$LLVM_MINGW/bin" && pwd -P)
export LC_ALL=C
work=$(mktemp -d "$root/target/android-build/$component.XXXXXX")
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

# Cross-compile pinned FreeType for Android arm64-v8a with an unversioned
# libfreetype.so SONAME so Wine win32u/dwrite can dlopen() it from nativeLibraryDir.
ft_checkout="$root/upstream/src/freetype"
test -d "$ft_checkout/.git"
ft_src="$work/freetype-src"
ft_build="$work/freetype-build"
ft_prefix="$work/freetype-install"
git init -q "$ft_src"
git -C "$ft_src" fetch --quiet --no-tags --depth 1 "$ft_checkout" "$freetype_revision"
git -C "$ft_src" checkout --quiet --detach FETCH_HEAD
test "$(git -C "$ft_src" rev-parse HEAD)" = "$freetype_revision"
for patch in "$root/upstream/freetype/patches/"*.patch; do
    [ -f "$patch" ] || continue
    git -C "$ft_src" apply --check "$patch"
    git -C "$ft_src" apply "$patch"
done
cmake_gen=""
if command -v ninja >/dev/null 2>&1; then
    cmake_gen="-G Ninja"
fi
# shellcheck disable=SC2086
cmake -S "$ft_src" -B "$ft_build" $cmake_gen \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-33 \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DBUILD_SHARED_LIBS=ON \
    -DCMAKE_PLATFORM_NO_VERSIONED_SONAME=ON \
    -DFT_DISABLE_ZLIB=TRUE \
    -DFT_DISABLE_BZIP2=TRUE \
    -DFT_DISABLE_PNG=TRUE \
    -DFT_DISABLE_HARFBUZZ=TRUE \
    -DFT_DISABLE_BROTLI=TRUE \
    -DCMAKE_INSTALL_PREFIX="$ft_prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$ft_build" --parallel "${JOBS:-2}"
cmake --install "$ft_build"
test -s "$ft_prefix/lib/libfreetype.so"
"$ndk_bin/llvm-readelf" -d "$ft_prefix/lib/libfreetype.so" | grep -Fq '[libfreetype.so]'

# Build only the FFmpeg libraries and media formats used by Wine on Android.
ff_checkout="$root/upstream/src/ffmpeg"
test -d "$ff_checkout/.git"
ff_src="$work/ffmpeg-src"
ff_prefix="$work/ffmpeg-install"
git init -q "$ff_src"
git -C "$ff_src" fetch --quiet --no-tags --depth 1 "$ff_checkout" "$ffmpeg_revision"
git -C "$ff_src" checkout --quiet --detach FETCH_HEAD
test "$(git -C "$ff_src" rev-parse HEAD)" = "$ffmpeg_revision"
for patch in "$root/upstream/ffmpeg/patches/"*.patch; do
    [ -f "$patch" ] || continue
    git -C "$ff_src" apply --check "$patch"
    git -C "$ff_src" apply "$patch"
done
cd "$ff_src"
# Built-in FFmpeg 7.1.6 components only (no external lib* codecs). Note: FFmpeg's
# built-in `av1` decoder covers bitstream/hwaccel paths; Android hardware AV1 uses AMediaCodec.
./configure --target-os=android --arch=aarch64 --enable-cross-compile \
    --prefix="$ff_prefix" \
    --cc="$ndk_bin/aarch64-linux-android33-clang" \
    --cxx="$ndk_bin/aarch64-linux-android33-clang++" \
    --ar="$ndk_bin/llvm-ar" --nm="$ndk_bin/llvm-nm" \
    --ranlib="$ndk_bin/llvm-ranlib" --strip="$ndk_bin/llvm-strip" \
    @FFMPEG_FLAGS@
make -j"${JOBS:-2}"
make install
for lib in libavutil.so libavcodec.so libavformat.so; do
    test -s "$ff_prefix/lib/$lib"
    "$ndk_bin/llvm-readelf" -d "$ff_prefix/lib/$lib" | grep -Fq "[$lib]"
done

mkdir "$work/host" "$work/android"
cd "$work/host"
if pkg-config --exists freetype2 2>/dev/null; then
    host_ft="--with-freetype"
    target_fonts=""
else
    host_ft="--without-freetype"
    target_fonts="enable_fonts=no"
fi
"$src/configure" --enable-archs=none --disable-tests --without-x "$host_ft"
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
# Size trimming. Android loads every PE image with pread() into anonymous
# memory, so page-sized file alignment buys no mmap sharing; winegcc otherwise
# pads ARM64/ARM64EC sections to 64 KiB on disk. Section alignment stays at the
# winegcc default. The flag goes into the generated Makefile after configure:
# winegcc translates the MinGW-style option for lld-link, but configure's
# compiler probes pass CROSSLDFLAGS to clang with an MSVC target and -Wl,-WX,
# where lld-link rejects it.
# Module pruning is computed from tools/wine_prune.py (allowlist + transitive
# IMPORTS closure + --disable-win16 + --disable-po + --without-*). wine.inf
# skips missing fake DLLs.
python3 "$root/tools/wine_prune.py" verify
prune_flags=$(python3 "$root/tools/wine_prune.py" flags | tr '\n' ' ')
wine_cflags="${WINE_CFLAGS:--Os}${wine_extra_cflags:+ $wine_extra_cflags}"
wine_cxxflags="${WINE_CXXFLAGS:--Os}${wine_extra_cflags:+ $wine_extra_cflags}"
wine_crosscflags="${WINE_CROSSCFLAGS:--Os}${wine_extra_crosscflags:+ $wine_extra_crosscflags}"
CC="$cc" CXX="$cxx" \
    CFLAGS="$wine_cflags" CXXFLAGS="$wine_cxxflags" CROSSCFLAGS="$wine_crosscflags" \
    FREETYPE_CFLAGS="-I$ft_prefix/include/freetype2" \
    FREETYPE_LIBS="-L$ft_prefix/lib -lfreetype" \
    FFMPEG_CFLAGS="-I$ff_prefix/include" \
    FFMPEG_LIBS="-L$ff_prefix/lib -Wl,-rpath-link,$ff_prefix/lib -lavformat -lavcodec -lavutil" \
    LD="$ndk_bin/ld.lld" STRIP="$ndk_bin/llvm-strip" READELF="$ndk_bin/llvm-readelf" \
    "$src/configure" --build="$(sh "$src/tools/config.guess")" --host=aarch64-linux-android \
    --with-wine-tools="$work/host" --with-mingw=clang --with-aaudio --with-freetype \
    --with-ffmpeg --with-umeshu-media \
    --enable-archs="${WINE_ARCHS:-i386,aarch64,arm64ec}" --disable-tests \
    ${target_fonts:+"$target_fonts"} $prune_flags \
    --prefix="$work/install" --exec-prefix="$work/install"
pe_ldflags="${WINE_PE_LDFLAGS:--Wl,--file-alignment,0x200}"
sed -E "s#^((aarch64|arm64ec|i386)_LDFLAGS = .*)\$#\\1 $pe_ldflags#" Makefile > Makefile.umeshu
mv Makefile.umeshu Makefile
for arch in $(printf '%s' "${WINE_ARCHS:-i386,aarch64,arm64ec}" | tr ',' ' '); do
    grep "^${arch}_LDFLAGS = " Makefile | grep -Fq -- "$pe_ldflags"
done
disabled_dirs=$(sed -n 's/^DISABLED_SUBDIRS = //p' Makefile | tr ' ' '\n')
printf '%s\n' "$disabled_dirs" | grep -Fqx "po"
for flag in $prune_flags; do
    case "$flag" in
        --disable-win16|--disable-po) ;;
        --disable-*)
            module=${flag#--disable-}
            printf '%s\n' "$disabled_dirs" | grep -Fqx -e "dlls/$module" -e "programs/$module"
            ;;
    esac
done
grep -q 'SONAME_LIBFREETYPE.*"libfreetype\.so"' include/config.h
grep -q 'SONAME_LIBVULKAN.*"libvulkan\.so"' include/config.h
grep -q '#define HAVE_FFMPEG 1' include/config.h
make -s -j"${JOBS:-2}" loader/wine server/wineserver
make -s -j"${JOBS:-2}" all
require_nonempty() {
    test -s "$1" || { printf 'Missing or empty Wine build output: %s\n' "$1" >&2; exit 1; }
}
require_nonempty dlls/wineandroid.drv/wineandroid.so
require_nonempty dlls/wineaaudio.drv/wineaaudio.so
require_nonempty dlls/dsound/dsound.so
require_nonempty dlls/winedmo/winedmo.so
require_nonempty dlls/winegstreamer/winegstreamer.so
require_nonempty dlls/winevulkan/winevulkan.so
require_nonempty dlls/winevulkan/aarch64-windows/winevulkan.dll
require_nonempty dlls/winevulkan/i386-windows/winevulkan.dll
pe_file_alignment() {
    lfanew=$(od -An -t u4 -j 60 -N 4 "$1" | tr -d ' ')
    od -An -t u4 -j $((lfanew + 60)) -N 4 "$1" | tr -d ' '
}
for arch in aarch64 i386; do
    pe="dlls/user32/$arch-windows/user32.dll"
    test -s "$pe"
    alignment=$(pe_file_alignment "$pe")
    test "$alignment" = 512 || { printf '%s FileAlignment is %s, expected 512\n' "$pe" "$alignment" >&2; exit 1; }
done
if [ -n "${wine_experimental_marker:-}" ]; then
    mkdir -p "$work/install"
    printf 'experimental_flags=%s\n' "${wine_extra_cflags:-}" > "$work/install/$wine_experimental_marker"
fi
'''.replace("@FFMPEG_FLAGS@", shlex.join(FFMPEG_FLAGS))

FEX_COMMANDS = r'''
# Compile the same private in-process ABI into both translators. Only write
# to the disposable build tree, never to the pinned source checkout.
cp "$root/crates/umeshu-guest/include/umeshu_guest.h" "$src/FEXCore/include/FEXCore/Core/"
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
    "$mingw/llvm-strip" --strip-unneeded "$build/Bin/lib$dll.dll"
    test -s "$build/Bin/lib$dll.dll"
    "$mingw/llvm-readobj" --coff-exports "$build/Bin/lib$dll.dll" > "$build/exports.txt"
    grep -Eq '^[[:space:]]*Name: __wine_umeshu_fex_guest_abi[[:space:]]*$' "$build/exports.txt" || {
        printf 'Missing guest ABI export in lib%s.dll\n' "$dll" >&2
        exit 1
    }
    printf 'Built %s\n' "$build/Bin/lib$dll.dll"
done
'''


def wine_fex_plan(args):
    guest_experimental = bool(getattr(args, "guest_experimental", False))
    out_dir = getattr(args, "out_dir", None)
    if out_dir is not None:
        directory = Path(out_dir)
    elif guest_experimental:
        directory = ROOT / "target" / "harness" / "guest-build" / "android" / "scripts"
    else:
        directory = ROOT / "target" / "android-build" / "scripts"
    if guest_experimental:
        resolved_dir = directory.resolve()
        for release_dir in (
            ROOT / "target" / "android-build",
            ROOT / "target" / "android-artifacts",
            ROOT / "target" / "runtime-bundle",
            TARGET / "android-build",
            TARGET / "android-artifacts",
            TARGET / "runtime-bundle",
        ):
            resolved_release = release_dir.resolve()
            if resolved_dir == resolved_release or resolved_dir.is_relative_to(resolved_release):
                raise RuntimeError(
                    f"Refusing to write experimental Wine build script into release directory: {directory}"
                )
    versions = upstream.load_versions()
    ft_pin = versions.get("freetype", {})
    if not ft_pin.get("version") or not ft_pin.get("rev"):
        raise RuntimeError("Missing version or revision for freetype")
    ff_pin = versions.get("ffmpeg", {})
    if not ff_pin.get("version") or not ff_pin.get("rev"):
        raise RuntimeError("Missing version or revision for ffmpeg")
    plans = [("wine", "build_wine_android.sh", WINE_SETUP, WINE_COMMANDS)]
    if not guest_experimental:
        plans.append(("fex", "build_fex_pe.sh", PLAN_SETUP, FEX_COMMANDS))
    for component, filename, setup, commands in plans:
        pin = versions.get(component, {})
        if "submodule" in pin:
            revision = upstream.submodule_pin(pin["submodule"])
        else:
            revision = pin.get("rev")
        if not pin.get("version") or not revision:
            raise RuntimeError(f"Missing version or revision for {component}")
        extra_vars = f"root={shlex.quote(str(ROOT))}\n"
        if component == "wine":
            verify_wine_guest_header_mirror(ROOT)
            if (wine_prune.WINE_DIR / "configure.ac").is_file():
                profile = wine_prune.resolve_profile()
                if profile["dangling_forwarders"]:
                    raise RuntimeError(f"Dangling Wine .spec forwarders: {profile['dangling_forwarders']}")
                if profile["missing_i386_enable_archs"]:
                    raise RuntimeError(
                        "I386_ONLY_MODULES missing ENABLE_ARCHS = i386: "
                        f"{profile['missing_i386_enable_archs']}"
                    )
            extra_vars += (
                f"freetype_version={shlex.quote(ft_pin['version'])}\n"
                + f"freetype_revision={shlex.quote(ft_pin['rev'])}\n"
                + f"ffmpeg_version={shlex.quote(ff_pin['version'])}\n"
                + f"ffmpeg_revision={shlex.quote(ff_pin['rev'])}\n"
            )
            if guest_experimental:
                extra_vars += (
                    f"wine_extra_cflags={shlex.quote(WINE_GUEST_EXPERIMENTAL_FLAG)}\n"
                    + f"wine_extra_crosscflags={shlex.quote(WINE_GUEST_EXPERIMENTAL_FLAG)}\n"
                    + 'wine_default_build_root="$root/target/harness/guest-build/android"\n'
                    + "wine_work_prefix='wine-experimental'\n"
                    + f"wine_experimental_marker={shlex.quote(WINE_GUEST_EXPERIMENTAL_MARKER)}\n"
                )
        script = ("#!/bin/sh\nset -eu\n" + f"component={component}\n"
                  + f"version={shlex.quote(pin['version'])}\nrevision={shlex.quote(revision)}\n"
                  + extra_vars
                  + setup + commands)
        path = directory / filename
        for protected in (ROOT / "upstream" / "src", ROOT / "upstream" / "wine"):
            if path.resolve().is_relative_to(protected.resolve()):
                raise RuntimeError(f"Script output resolves into an upstream checkout: {path}")
        directory.mkdir(parents=True, exist_ok=True)
        path.write_text(script, encoding="utf-8")
        path.chmod(0o755)
        print(f"{path}\n{script}")
    return 0


def verify_dxvk_image(dll, arch):
    if arch == "arm64ec":
        check_pe_any(dll, (0xAA64, 0x8664, 0xA641))
        verify_arm64ec_image(dll)
    else:
        check_pe(dll, {"x32": 0x014C, "x64": 0x8664}[arch])


def verify_dxvk_pe_set(directory, *, verify_arch=False):
    for name in DXVK_PE_DLLS:
        dll = directory / name
        if not dll.is_file() or not dll.stat().st_size:
            raise RuntimeError(f"Incomplete DXVK PE component: missing or empty {dll}")
        if verify_arch:
            verify_dxvk_image(dll, directory.name)


# Use zero-extended words in PE tables as anchors. Unlike fixed offsets,
# they survive changes in the size or placement of the preceding section.
# Only file order depends on these samples. All files are stored in full.
def _pe_samples(data):
    samples = set()
    for match in re.finditer(rb"\0\0", data):
        end = match.start()
        # Sample one quarter of the possible high bytes and skip padding.
        if end >= 12 and data[end - 2] and data[end - 1] and not (data[end - 1] & 3):
            samples.add(zlib.crc32(data[end - 12:end]))
            if len(samples) == 8192:
                break
    return samples


def _related_pe_order(samples):
    """Keep similar Wine modules near each other in the 8 MiB Zstd window."""
    remaining = samples.copy()
    previous = set()
    while remaining:
        def rank(name):
            current = remaining[name]
            # Normalize by both sample counts to avoid favoring large DLLs.
            overlap = len(previous & current) / (1 + len(previous) + len(current))
            return overlap, len(current), name

        name = max(remaining, key=rank)
        previous = remaining.pop(name)
        yield name


def _wine_bundle_files(archive, scratch):
    # Spool the tar in one pass: seeking back through .tar.xz for every
    # selected module would decompress the Wine archive hundreds of times.
    spans = {}
    samples = {}
    with tempfile.TemporaryFile(dir=scratch) as spool:
        with tarfile.open(archive, "r|*") as tf:
            for member in tf:
                if not member.isfile():
                    continue
                rel = member.name.removeprefix("./").lstrip("/")
                if not rel:
                    continue
                if rel == WINE_GUEST_EXPERIMENTAL_MARKER:
                    raise RuntimeError(
                        f"Refusing to package experimental guest Wine archive into a release bundle: {archive}"
                    )
                if rel in spans:
                    raise RuntimeError(f"Duplicate Wine bundle entry: {rel}")
                with tf.extractfile(member) as source:
                    data = source.read()
                spans[rel] = (spool.tell(), len(data))
                spool.write(data)
                if rel.startswith("lib/wine/") and data.startswith(b"MZ"):
                    samples[rel] = _pe_samples(data)

        order = list(_related_pe_order(samples))
        order.extend(sorted(spans.keys() - samples.keys()))
        for name in order:
            offset, length = spans[name]
            spool.seek(offset)
            yield name, spool.read(length)


def runtime_bundle(args):
    versions = upstream.load_versions()
    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    archive_path = out_dir / "umeshu-runtime-bundle.zip.zst"
    manifest_path = out_dir / "umeshu-runtime-bundle.json"

    components = {}
    stats = {}

    def add_bytes(zf, arcname, data, bucket):
        info = ZipInfo(arcname, date_time=(2026, 1, 1, 0, 0, 0))
        zf.writestr(info, data)
        raw_total, count = stats.get(bucket, (0, 0))
        stats[bucket] = (raw_total + len(data), count + 1)

    with tempfile.TemporaryDirectory(dir=out_dir) as scratch:
        # Keep local sizes and CRCs in the ZIP headers for Android ZipInputStream.
        # One Zstandard frame can reuse data across related Wine DLLs.
        staged_zip = Path(scratch) / "bundle.zip"
        with ZipFile(staged_zip, "w") as zf:
            if args.wine_tar and args.wine_tar.is_file():
                for rel, data in _wine_bundle_files(args.wine_tar, scratch):
                    add_bytes(zf, f"wine/{rel}", data, "wine-pe")
                if "wine-pe" in stats:
                    components["wine-pe"] = versions["wine"]["version"]

            if args.prefix_template:
                for rel, data in build_prefix_template.package_files(args.prefix_template, "android").items():
                    add_bytes(zf, f"wine/prefix-template/{rel}", data, "prefix-template")
                components["prefix-template"] = versions["wine"]["version"]

            if args.fex_dir and args.fex_dir.is_dir():
                for comp_id, dll_name in (
                    ("fex-wow64", "libwow64fex.dll"),
                    ("fex-arm64ec", "libarm64ecfex.dll"),
                ):
                    dll = args.fex_dir / dll_name
                    if dll.is_file():
                        add_bytes(zf, f"fex/{dll_name}", dll.read_bytes(), comp_id)
                        components[comp_id] = versions["fex"]["version"]

            if args.dxvk_dir and args.dxvk_dir.is_dir():
                for comp_id, subdir in (
                    ("dxvk-x86", "x32"),
                    ("dxvk-x86-native", "x32-native"),
                    ("dxvk-x64", "x64"),
                    ("dxvk-arm64ec", "arm64ec"),
                ):
                    sub = args.dxvk_dir / subdir
                    if not sub.is_dir():
                        continue
                    staged_any = False
                    if subdir == "x32-native":
                        dlls = [sub / name for name in sorted(DXVK_PE_DLLS) if (sub / name).is_file()]
                    else:
                        verify_dxvk_pe_set(sub)
                        dlls = sorted(sub.glob("*.dll"))
                    for dll in dlls:
                        add_bytes(zf, f"runtime/dxvk/{subdir}/{dll.name}", dll.read_bytes(), comp_id)
                        staged_any = True
                    if staged_any:
                        components[comp_id] = versions["dxvk"]["version"]
                native_bridge = args.dxvk_dir / "i386-windows" / "dxvk_native.dll"
                if native_bridge.is_file():
                    add_bytes(zf, "wine/lib/wine/i386-windows/dxvk_native.dll",
                              native_bridge.read_bytes(), "dxvk-x86-native")

            if args.ddraw_dir and args.ddraw_dir.is_dir():
                ddraw = args.ddraw_dir / "ddraw.dll"
                if ddraw.is_file():
                    add_bytes(zf, "runtime/ddraw.dll", ddraw.read_bytes(), "cnc-ddraw")
                    components["cnc-ddraw"] = versions["cnc-ddraw"]["version"]

            if args.midi_dir and args.midi_dir.is_dir():
                sf_timgm = args.midi_dir / "TimGM6mb.sf2"
                sf_fluid = args.midi_dir / "FluidR3Mono_GM.sf3"
                if sf_timgm.is_file():
                    add_bytes(zf, "runtime/midi/TimGM6mb.sf2", sf_timgm.read_bytes(), "midi-soundfont")
                    notice = args.midi_dir / "COPYING.txt"
                    if notice.is_file():
                        add_bytes(zf, "runtime/midi/COPYING.txt", notice.read_bytes(), "midi-soundfont")
                    components["midi-soundfont"] = versions["timgm6mb"]["version"]
                elif sf_fluid.is_file():
                    add_bytes(zf, "runtime/midi/2.312/FluidR3Mono_GM.sf3", sf_fluid.read_bytes(), "midi-soundfont")
                    notice = args.midi_dir / "FluidR3Mono_License.md"
                    if notice.is_file():
                        add_bytes(zf, "runtime/midi/2.312/FluidR3Mono_License.md", notice.read_bytes(), "midi-soundfont")
                    components["midi-soundfont"] = versions.get("fluidr3mono", {}).get("version", "2.312")

        if not components:
            raise RuntimeError("No runtime components found to package into runtime bundle")

        staged = Path(scratch) / archive_path.name
        subprocess.run(
            ["zstd", "-q", "-19", "--long=23", "--single-thread", "--check", "-o", str(staged), str(staged_zip)],
            check=True,
        )
        with staged.open("rb") as fh:
            sha256 = hashlib.file_digest(fh, "sha256").hexdigest()
        archive_size = staged.stat().st_size
        staged.replace(archive_path)

    manifest = {
        "schema_version": 2,
        "bundle_version": args.version,
        "sha256": sha256,
        "size_bytes": archive_size,
        "components": components,
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    raw_total = sum(v[0] for v in stats.values())
    print(f"Bundle: {archive_path} ({archive_size / (1024 * 1024):.2f} MiB compressed, {raw_total / (1024 * 1024):.2f} MiB raw)")
    for comp_id, (raw_bytes, count) in sorted(stats.items()):
        print(f"  {comp_id:16s}  {count:4d} file(s)  {raw_bytes / (1024 * 1024):6.2f} MiB raw")
    print(f"Manifest: {manifest_path}")
    return 0


def summarize_report(report):
    device = report.get("device") or {}
    print(f"  Device: {device.get('manufacturer', 'unreported')} {device.get('model', 'unreported')}, "
          f"API {device.get('apiLevel', 'unreported')}")
    execution = report.get("execution") or {}
    for name in ("native", *PROBES):
        probe = execution.get(name) or {}
        print(f"  {name}: {probe.get('outcome', 'unreported')}")


def collect_device(args):
    adb = adb_path()
    if not adb:
        raise RuntimeError("Missing adb. Install SDK platform-tools or add adb to PATH")
    command = [adb] + (["-s", args.serial] if args.serial else [])
    directory = HARNESS / datetime.now(timezone.utc).strftime("android-%Y%m%dT%H%M%S.%fZ")
    directory.mkdir(parents=True)
    print(f"Collecting device reports in {directory}", flush=True)
    subprocess.run([*command, "pull", REPORTS + "/.", directory], check=True)
    reports = sorted(directory.rglob("*.json"))
    print(f"{len(reports)} JSON report(s)")
    if not reports:
        raise RuntimeError(f"No device JSON reports in {directory}")
    malformed = False
    for path in reports:
        print(path.relative_to(directory))
        try:
            report = json.loads(path.read_text(encoding="utf-8"))
            if not isinstance(report, dict):
                raise ValueError("expected a JSON object")
            summarize_report(report)
        except (ValueError, OSError, TypeError, KeyError, AttributeError) as exc:
            print(f"  Cannot read report: {exc}", file=sys.stderr)
            malformed = True
    return int(malformed)


def add_pe_commands(commands, stage):
    ddraw = commands.add_parser("cnc-ddraw", help="build the pinned x86 DirectDraw DLL")
    ddraw.add_argument("--out-dir", type=Path, default=stage / "cnc-ddraw", help="staging directory")
    ddraw.set_defaults(run=cnc_ddraw)
    dxvk_cmd = commands.add_parser("dxvk", help="build pinned x32, x64, or ARM64EC DXVK DLLs")
    dxvk_cmd.add_argument(
        "--arch",
        choices=("all", "x32", "x64", "arm64ec"),
        default="all",
        help="architecture to build (default: x32, x64 and arm64ec)",
    )
    dxvk_cmd.add_argument("--out-dir", type=Path, default=stage / "dxvk", help="staging directory")
    dxvk_cmd.add_argument("--verify-only", action="store_true", help="verify staged PE architectures and ARM64EC code ranges")
    dxvk_cmd.set_defaults(run=dxvk)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    env = commands.add_parser("check-env", help="report Android build prerequisites")
    env.add_argument("--strict", action="store_true", help="exit 2 if a prerequisite is missing")
    env.set_defaults(run=check_env)
    for probe_dir, kind in (("pe-probe", "console"), ("gdi-probe", "GDI")):
        probes = commands.add_parser(probe_dir + "s", help=f"build and validate both {kind} executables")
        probes.add_argument("--out-dir", type=Path,
                            help=f"destination (default: existing app assets/probes or target/{probe_dir})")
        probes.set_defaults(run=build_probes, probe_dir=probe_dir)
    add_pe_commands(commands, TARGET)
    dxvk_native_cmd = commands.add_parser(
        "dxvk-native",
        help="build ARM64 native DXVK (.so) and x86 PE proxy DLLs (dxvk_native/dxgi/d3d11/d3d10/d3d9/d3d8)",
    )
    dxvk_native_cmd.add_argument(
        "--out-dir", type=Path, default=TARGET / "dxvk-native-dist",
        help="destination (default: target/dxvk-native-dist)",
    )
    dxvk_native_cmd.set_defaults(run=dxvk_native)
    dxvk_probes_cmd = commands.add_parser(
        "dxvk-probes",
        help="build x86/x64 DXVK D3D11/D3D10/D3D9/D3D8 probe executables",
    )
    dxvk_probes_cmd.add_argument("--out-dir", type=Path, help="destination (default: target/dxvk-probe)")
    dxvk_probes_cmd.set_defaults(run=build_dxvk_probes)
    turnip_cmd = commands.add_parser("turnip", help="build pinned Mesa Turnip Vulkan driver for Android arm64-v8a")
    turnip_cmd.add_argument("--out-dir", type=Path, default=TARGET / "turnip", help="destination (default: target/turnip)")
    turnip_cmd.set_defaults(run=turnip)
    zink_cmd = commands.add_parser("zink-android", help="build pinned Mesa Zink OpenGL-on-Vulkan runtime for Android arm64-v8a")
    zink_cmd.add_argument("--out-dir", type=Path, default=TARGET / "zink", help="destination (default: target/zink)")
    zink_cmd.set_defaults(run=zink_android)
    commands.add_parser("rust-android", help="build and stage the Android Rust libraries").set_defaults(run=rust_android)
    wine_fex = commands.add_parser("wine-fex-plan", help="write pinned out-of-tree build scripts")
    wine_fex.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="script output directory (default: target/android-build/scripts, or target/harness/guest-build/android/scripts with --guest-experimental)",
    )
    wine_fex.add_argument(
        "--guest-experimental",
        action="store_true",
        help="enable -DUMESHU_GUEST_EXPERIMENTAL=1 in Wine CFLAGS/CROSSCFLAGS (development only; isolated from release paths)",
    )
    wine_fex.set_defaults(run=wine_fex_plan)
    bundle = commands.add_parser("runtime-bundle", help="package Wine PE, FEX, DXVK, cnc-ddraw and MIDI into one bundle archive")
    bundle.add_argument("--version", default="0.1.0", help="bundle version string (default: 0.1.0)")
    bundle.add_argument("--wine-tar", type=Path, help="path to wine-android-arm64-v8a.tar.xz")
    bundle.add_argument("--prefix-template", type=Path, help="path to prebuilt prefix-template.tar.xz")
    bundle.add_argument("--fex-dir", type=Path, default=TARGET / "android-artifacts/fex", help="directory with FEX DLLs")
    bundle.add_argument("--dxvk-dir", type=Path, default=TARGET / "dxvk", help="directory with DXVK x32/x64/arm64ec DLLs")
    bundle.add_argument("--ddraw-dir", type=Path, default=TARGET / "cnc-ddraw", help="directory with ddraw.dll")
    bundle.add_argument("--midi-dir", type=Path, default=ROOT / "upstream/src/timgm6mb", help="directory with TimGM6mb.sf2")
    bundle.add_argument("--out-dir", type=Path, default=TARGET / "runtime-bundle", help="output directory (default: target/runtime-bundle)")
    bundle.set_defaults(run=runtime_bundle)
    evidence = commands.add_parser("collect-device", aliases=["collect-evidence"], help="pull device reports via adb")
    evidence.add_argument("--serial", help="adb device serial")
    evidence.set_defaults(run=collect_device)
    args = parser.parse_args()
    try:
        return args.run(args)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
