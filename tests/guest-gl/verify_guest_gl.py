#!/usr/bin/env python3
"""Verify generated WoW64 dispatch and native bridge behavior without running PE code."""

from __future__ import annotations

import argparse
import os
import platform
import re
import subprocess
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WINE = ROOT / "upstream" / "wine"
DXMT = ROOT / "upstream" / "dxmt"
WM = DXMT / "src" / "winemetal"


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def static_audit():
    gl = WINE / "dlls" / "opengl32"
    gl_thunks = (gl / "unix_thunks.c").read_text()
    gl_table = gl_thunks.split("__wine_unix_call_wow64_funcs[] =")[-1].split("};")[0]
    gl_entries = set(re.findall(r"\b(wow64_(?:wgl|gl|ext)_\w+),", gl_table))
    gl_end = (gl / "unix_guest_wow64_end.h").read_text()
    gl_defines = set(re.findall(r"^#define (wow64_\w+) umeshu_\1$", gl_end, re.M))
    bodies = dict(re.findall(r"static NTSTATUS (wow64_\w+)\( void \*args \)\n\{(.*?)\n\}", gl_thunks, re.S))
    check(gl_entries and gl_defines <= gl_entries, "OpenGL dispatch table and overrides disagree")
    for entry in sorted(gl_entries - gl_defines):
        body = bodies[entry]
        check(not re.search(r"U[Ll]ongToPtr|PtrToUlong|copy_wow64_ptr32s|return_wow64_string", body),
              f"Missing pointer handling for {entry}")
    for name, binding in (("glDrawElements", "GL_ELEMENT_ARRAY_BUFFER_BINDING"),
                          ("glVertexPointer", "GL_ARRAY_BUFFER_BINDING"),
                          ("glVertexAttribPointer", "GL_ARRAY_BUFFER_BINDING"),
                          ("glReadPixels", "GL_PIXEL_PACK_BUFFER_BINDING"),
                          ("glTexImage2D", "GL_PIXEL_UNPACK_BUFFER_BINDING")):
        check(re.search(r"UMESHU_WOW64_BINDING\(wow64_\w+_" + name + ", " + binding + ",", gl_end),
              f"Missing buffer binding policy for {name}")

    android = (WINE / "dlls/wineandroid.drv/opengl.c").read_text()
    for front, back in (("GL_FRONT_LEFT", "GL_BACK_LEFT"), ("GL_FRONT", "GL_BACK"),
                        ("GL_FRONT_AND_BACK", "GL_BACK"), ("GL_FRONT_RIGHT", "GL_BACK_RIGHT")):
        check(re.search(r"opengl_drawable_map_buffer\([^,]+,\s*" + front + r",\s*" + back + r"\s*\)", android),
              f"Android EGL window does not emulate {front}")

    vk = WINE / "dlls" / "winevulkan"
    vk_thunks = (vk / "vulkan_thunks.c").read_text()
    vk_table = vk_thunks.split("__wine_unix_call_wow64_funcs[] =")[-1].split("};")[0]
    vk_entries = set(re.findall(r"\b(thunk32_\w+),", vk_table))
    vk_end = (vk / "vulkan_guest_wow64_end.h").read_text()
    redirects = set(re.findall(r"^#define (thunk32_\w+) umeshu_\1$", vk_end, re.M))
    fast = dict(re.findall(r"^WINE_VK_GUEST_PERF\((thunk32_\w+), (TRUE|FALSE)\)", vk_thunks, re.M))
    check(vk_entries and redirects.isdisjoint(fast), "Vulkan command wrapped twice")
    check(redirects | fast.keys() == vk_entries, f"Unhandled Vulkan commands: {vk_entries - redirects - fast.keys()}")
    check(fast["thunk32_vkCmdDraw"] == "TRUE" and fast["thunk32_vkCmdBindVertexBuffers"] == "FALSE",
          "Scalar or buffer-array Vulkan classification changed")
    loader = (vk / "loader_thunks.c").read_text()
    unsupported = set(re.findall(r"^WINE_VK_WOW64_UNADAPTED\(thunk32_(vk\w+)\)", vk_end, re.M))
    fatal = set(re.findall(r"UNIX_CALL_CHECKED\((vk\w+),", loader))
    check(unsupported and unsupported <= fatal, "A recoverable Vulkan probe would emit a fatal diagnostic")
    checked = set(re.findall(r"UNIX_CALL_PERF\((vk\w+),", loader))
    check({"thunk32_" + name for name in checked} == fast.keys(), "PE and Unix fast entries disagree")
    scalars = dict(re.findall(r"WINE_VK_GUEST_PERF\((thunk32_\w+), TRUE\)\s*\{\s*struct\s*\{([^}]+)\}", vk_thunks))
    check(scalars.keys() == {name for name, safe in fast.items() if safe == "TRUE"},
          "Unexpected scalar Vulkan thunk structure")
    for name, fields in scalars.items():
        check(fields.count("PTR32 ") == 1 and fields.strip().startswith("PTR32 commandBuffer;"),
              f"Non-scalar Vulkan argument in {name}")

    wm = (WM / "unix" / "winemetal_unix.c").read_text()
    def slots(table):
        body = re.search(table + r"\[\]\s*=\s*\{(.*?)\};", wm, re.S).group(1)
        return [tok.strip() for tok in body.split(",") if tok.strip()]

    native = slots("__wine_unix_call_funcs")
    wow = slots("__wine_unix_call_wow64_funcs")
    check(len(native) == len(wow) and len(wow) > 0, "WineMetal table size mismatch")
    check(all(name == "NULL" or name.startswith(("&wow64_", "&thunk32_")) for name in wow),
          "WineMetal WoW64 table contains unreviewed native entries")
    print(f"PASS {len(gl_entries)} GL, {len(vk_entries)} Vulkan ({len(fast)} fast), {len(wow)} WineMetal entries")


def run(cmd):
    env = os.environ.copy()
    env.pop("UMESHU_DIAGNOSTIC_SOCKET", None)
    env.pop("UMESHU_SHARED_DATA_MODE", None)
    env.pop("UMESHU_GUEST32_MODE", None)
    subprocess.run(cmd, env=env, check=True, timeout=150)


def build_bridges(build, output):
    native = build / "dlls"
    wine_flags = ["/usr/bin/clang", "-std=gnu23", "-Os", "-D__WINESRC__", "-DWINE_UNIX_LIB",
                  "-DUMESHU_GUEST_EXPERIMENTAL=1", "-I", build / "include", "-I", WINE / "include"]
    for module, units in (("opengl32", ["unix_wgl", "unix_thunks"]), ("winevulkan", ["vulkan", "vulkan_thunks"])):
        src = WINE / "dlls" / module
        flags = [*wine_flags, "-I", src, "-I", native / module]
        program = output / ("check_" + module)
        scope = ["-DTEST_OPENGL"] if module == "opengl32" else []
        run([*flags, *scope, "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections",
             "-Wl,-dead_strip", HERE / "bridge_contract.c", native / "ntdll/ntdll.so",
             native / "win32u/win32u.so", f"-Wl,-rpath,{native}/ntdll", f"-Wl,-rpath,{native}/win32u",
             "-o", program])
        run([program])
        program = output / f"test_{module}_guest"
        objects = [native / module / (unit + ".o") for unit in units]
        run([*flags, HERE / (program.name + ".c"), *objects, "-o", program])
        run([program])

    program = output / "test_winemetal_guest"
    run(["/usr/bin/clang", "-ObjC", "-Os", "-fblocks", "-I", DXMT / "include", "-I", DXMT / "libs",
         "-I", DXMT / "src/airconv", "-I", WM, "-I", ROOT / "crates/umeshu-guest/include",
         HERE / "test_winemetal_guest.m", WM / "unix/winemetal_unix.c", WM / "unix/cache.c",
         "-framework", "Cocoa", "-framework", "QuartzCore", "-framework", "Metal",
         "-framework", "MetalFX", "-framework", "ColorSync", "-framework", "IOSurface",
         "-Wl,-export_dynamic", "-lsqlite3", "-o", program])
    run([program])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wine-build", type=Path, default=os.environ.get("WINE_BUILD"))
    parser.add_argument("--out-dir", type=Path, default=ROOT / "target/harness/guest-gl")
    parser.add_argument("--llvm-mingw", type=Path, default=os.environ.get("LLVM_MINGW"))
    parser.add_argument("--static-only", action="store_true")
    args = parser.parse_args()
    static_audit()
    if args.static_only:
        return
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        parser.error("Native tests require Apple Silicon macOS")
    if not args.wine_build:
        parser.error("Supply --wine-build or WINE_BUILD pointing to an experimental Wine build")
    build = args.wine_build.resolve()
    if "-DUMESHU_GUEST_EXPERIMENTAL=1" not in (build / "Makefile").read_text():
        parser.error("Configure the build with --guest-experimental")
    output = args.out_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    build_bridges(build, output)
    if args.llvm_mingw:
        run([args.llvm_mingw / "bin/i686-w64-mingw32-clang", "-O2", "-Wl,--no-insert-timestamp", HERE / "guest32_gl_probe.c",
             "-lopengl32", "-lgdi32", "-luser32", "-o", output / "guest32_gl_probe.exe"])
        print("PASS PE32 probe compilation only")
    else:
        print("SKIP optional PE32 probe compilation (set LLVM_MINGW)")


if __name__ == "__main__":
    main()
