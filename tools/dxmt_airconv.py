"""Link both ARM64 WineMetal entry points to one private shader compiler.

DXMT builds the Unix and native entry points in separate Meson configurations.
Use the target metadata from each build to retain its own objects, SDK, flags
and frameworks. Never share the display, COM, cache or Unix dispatch state.
"""
import json
from pathlib import Path
import subprocess

LIBRARY = "libdxmt_airconv.dylib"
INSTALL_NAME = f"@rpath/{LIBRARY}"
# Wine maps winemetal.so from the user's prefix. Its executable lives at
# runtime/wine/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine.
WINE_RPATH = "@executable_path/" + "../" * 7 + "dxmt"
EXPORTS = frozenset("""
    _DXSOCompile _DXSODestroy _DXSODestroyBitcode _DXSOGetCompiledBitcode _DXSOInitialize
    _SM50Compile _SM50CompileGeometryPipelineGeometry _SM50CompileGeometryPipelineVertex
    _SM50CompileTessellationPipelineDomain _SM50CompileTessellationPipelineHull
    _SM50Destroy _SM50DestroyBitcode _SM50FreeError _SM50GetArgumentsInfo
    _SM50GetCompiledBitcode _SM50GetErrorMessage _SM50Initialize
""".split())


def _link_inputs(build, image):
    targets = json.loads((build / "meson-info/intro-targets.json").read_text())
    target, = (t for t in targets if any(Path(f).resolve() == image for f in t["filename"]))
    groups = target["target_sources"]
    link, = (g for g in groups if "linker" in g)
    sources = {Path(src).resolve() for g in groups for src in g.get("sources", [])}
    commands = json.loads((build / "compile_commands.json").read_text())
    objects = []
    for item in commands:
        source = (Path(item["directory"]) / item["file"]).resolve()
        obj = (Path(item["directory"]) / item["output"]).resolve()
        if source in sources and obj.parent == image.with_name(image.name + ".p") and obj.is_file():
            objects.append(obj)
    if not sources or len(objects) != len(sources):
        raise RuntimeError(f"Incomplete Meson object list for {image}")
    return link["linker"], link["parameters"], objects


def _compiler_arg(arg):
    return (arg.startswith(("-lLLVM", "-L")) or arg in ("-lcurses", "-lxml2", "-lz")
            or Path(arg).name in ("libairconv.a", "libDXBCParserNative.a", "libzstd.a", "libunwind.a"))


def relink(build, image):
    """Produce a standalone pair for either the PE or native DXMT build."""
    build, image = build.resolve(), image.resolve()
    linker, args, objects = _link_inputs(build, image)
    libs = [arg for arg in args if _compiler_arg(arg)]
    archives = [lib for lib in libs if Path(lib).name == "libairconv.a"]
    if len(archives) != 1 or "-lLLVMCore" not in libs:
        raise RuntimeError("DXMT shader compiler dependencies missing from Meson link metadata")

    # Keep all C entry points including those only called by the other bridge.
    # Nothing accesses LLVM's private C++ symbols outside this library.
    library = image.with_name(LIBRARY)
    symbols = build / "dxmt-airconv.exports"
    symbols.write_text("".join(name + "\n" for name in sorted(EXPORTS)))
    libs.remove(archives[0])
    subprocess.run([*linker, "-arch", "arm64", "-dynamiclib", "-install_name", INSTALL_NAME,
                    "-o", library, "-Wl,-dead_strip", "-Wl,-x", "-Xlinker", "-exported_symbols_list",
                    "-Xlinker", symbols, "-Xlinker", "-force_load", "-Xlinker", archives[0],
                    *libs], cwd=build, check=True)
    verify_exports(library)

    # Existing DXMT clients link SM50/DXSO through winemetal.dylib. Re-export
    # those names on both entry points to preserve the two-level Mach-O ABI.
    front = [arg for arg in args if not _compiler_arg(arg)]
    if image.name == "winemetal.so":
        front.insert(0, "-Wl,-rpath," + WINE_RPATH)
    subprocess.run([*linker, "-o", image, *objects, *front, "-Xlinker", "-reexport_library",
                    "-Xlinker", library], cwd=build, check=True)
    return library


def verify_exports(library):
    names = set(subprocess.check_output(["nm", "-gjU", library], text=True).splitlines())
    if names != EXPORTS:
        raise RuntimeError(f"Unexpected DXMT shader compiler ABI in {library}: "
                           f"missing {sorted(EXPORTS - names)}, extra {sorted(names - EXPORTS)[:8]}")


def verify_entry(image):
    commands = subprocess.check_output(["otool", "-l", image], text=True)
    if image.name == "winemetal.so" and "path @executable_path/../../.. (offset " not in commands:
        raise RuntimeError("WineMetal cannot locate the Wine Unix libraries from an isolated prefix")
    runpath = WINE_RPATH if image.name == "winemetal.so" else "@loader_path"
    if f"path {runpath} (offset " not in commands:
        raise RuntimeError(f"{image} cannot locate the shared DXMT shader compiler")
    if not any("cmd LC_REEXPORT_DYLIB" in command and f"name {INSTALL_NAME} (offset " in command
               for command in commands.split("Load command ")):
        raise RuntimeError(f"{image} must re-export {INSTALL_NAME}")
