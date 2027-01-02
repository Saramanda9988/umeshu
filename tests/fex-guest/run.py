#!/usr/bin/env python3
"""Run native FEX IR and ARM64 code emitter checks, offline by default.

Requires the pinned upstream/src/fex checkout with its fmt submodule, a C++20
compiler and an ARM64 host permitted to run JIT code. No Wine or PE required.
"""

from pathlib import Path
import argparse
import os
import platform
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import upstream


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fetch-fmt", action="store_true",
                        help="initialize the pinned fmt submodule in the temporary build tree")
    args = parser.parse_args()
    if platform.machine().lower() not in ("aarch64", "arm64"):
        raise SystemExit("The native emitter test requires an ARM64 host")
    checkout = ROOT / "upstream/src/fex"
    fmt = checkout / "External/fmt/include"
    if not (checkout / ".git").exists() or (not args.fetch_fmt and not (fmt / "fmt/format.h").is_file()):
        raise SystemExit("Prepare upstream/src/fex and its pinned External/fmt submodule first")
    revision = upstream.load_versions()["fex"]["rev"]
    with tempfile.TemporaryDirectory(prefix="umeshu-fex-") as tmp:
        work = Path(tmp)
        src = work / "src"
        upstream.prepare_tree(src, checkout, revision, upstream.patches("fex"))
        if args.fetch_fmt:
            subprocess.run(["git", "-C", src, "submodule", "update", "--init", "--depth", "1",
                            "--", "External/fmt"], check=True)
            fmt = src / "External/fmt/include"
        source = src / "FEXCore/Source"
        scripts = src / "FEXCore/Scripts"
        ir = work / "FEXCore/IR"
        config = work / "FEXCore/Config"
        ir.mkdir(parents=True)
        config.mkdir()
        shutil.copyfile(ROOT / "crates/umeshu-guest/include/umeshu_guest.h",
                        src / "FEXCore/include/FEXCore/Core/umeshu_guest.h")
        subprocess.run([sys.executable, scripts / "json_ir_generator.py",
                        source / "Interface/IR/IR.json", ir / "IRDefines.inc",
                        ir / "IRDefines_Dispatch.inc"], check=True)
        subprocess.run([sys.executable, scripts / "config_generator.py",
                        source / "Interface/Config/Config.json.in", config / "ConfigValues.inl",
                        work / "FEX.1", config / "ConfigOptions.inl"], check=True)
        flags = []
        if sys.platform == "darwin":
            # The unused Linux allocator, mutex and signal helpers include
            # Linux-only headers and syscall constants not present on Darwin.
            (work / "malloc.h").write_text("#include <malloc/malloc.h>\n")
            (work / "linux").mkdir()
            (work / "linux/futex.h").write_text(
                "#pragma once\n"
                "#define FUTEX_WAIT_PRIVATE 128\n"
                "#define FUTEX_WAKE_PRIVATE 129\n"
                "#define FUTEX_PRIVATE_FLAG 128\n"
                "#define FUTEX_WAIT_BITSET 9\n"
                "#define FUTEX_WAKE_BITSET 10\n"
            )
            flags += [
                "-DMADV_HUGEPAGE=MADV_NORMAL",
                "-DMADV_NOHUGEPAGE=MADV_NORMAL",
                "-DSYS_rt_sigprocmask=0",
                "-DSYS_futex=0",
                "-Wno-deprecated-declarations",
            ]
        # OpcodeDispatcher.h transitively includes unordered_dense and xxhash.
        # Use the checkout's submodules when present, or minimal offline shims
        # so --fetch-fmt CI runs need no extra submodule downloads.
        unordered_dense = checkout / "External/unordered_dense/include"
        if (unordered_dense / "ankerl/unordered_dense.h").is_file():
            flags += ["-I", unordered_dense]
        else:
            (work / "ankerl").mkdir()
            (work / "ankerl/unordered_dense.h").write_text(
                "#pragma once\n"
                "#include <unordered_map>\n"
                "#include <unordered_set>\n"
                "namespace ankerl::unordered_dense {\n"
                "template<class K, class T, class H = std::hash<K>, class E = std::equal_to<K>, class A = void>\n"
                "using map = std::unordered_map<K, T, H, E>;\n"
                "template<class K, class H = std::hash<K>, class E = std::equal_to<K>, class A = void>\n"
                "using set = std::unordered_set<K, H, E>;\n"
                "}\n"
            )
        xxhash_dir = checkout / "External/xxhash"
        if (xxhash_dir / "xxhash.h").is_file():
            flags += ["-I", xxhash_dir]
        else:
            (work / "xxhash.h").write_text(
                "#pragma once\n"
                "#include <cstddef>\n"
                "#include <cstdint>\n"
                "struct XXH128_hash_t { uint64_t low64; uint64_t high64; };\n"
                "inline uint64_t XXH3_64bits(const void*, size_t) { return 0; }\n"
            )
        for inc in (work, source, src / "Source", src / "FEXCore/include", src / "FEXHeaderUtils",
                    src / "CodeEmitter", fmt):
            flags += ["-I", inc]
        cxx = os.environ.get("CXX", "c++")
        # Compile the real patched X86Tables units and emit trap stubs for the
        # uncalled OpDispatchBuilder member pointers stored in those tables.
        table_objs = []
        dispatch_syms = set()
        for table in ("BaseTables.cpp", "SecondaryTables.cpp", "VEXTables.cpp"):
            obj = work / f"{Path(table).stem}.o"
            subprocess.run([cxx, "-std=c++20", "-O2", "-c", *flags,
                            source / "Interface/Core/X86Tables" / table, "-o", obj], check=True)
            table_objs.append(obj)
            nm = subprocess.run(["nm", "-u", obj], capture_output=True, text=True, check=True)
            for line in nm.stdout.splitlines():
                parts = line.split()
                if parts and "OpDispatchBuilder" in parts[-1]:
                    dispatch_syms.add(parts[-1])
        stubs = work / "dispatch_stubs.S"
        stub_lines = [".text", ".p2align 2"]
        for sym in sorted(dispatch_syms):
            stub_lines += [f".globl {sym}", f"{sym}:", "    brk #0"]
        stubs.write_text("\n".join(stub_lines) + "\n")
        binary = work / "fex-guest"
        subprocess.run([cxx, "-std=c++20", "-O2", *flags,
                        HERE / "addresses.cpp", HERE / "ir.cpp", HERE / "mixed_pages.cpp",
                        HERE / "query.cpp", HERE / "side_effects.cpp",
                        source / "Interface/IR/IREmitter.cpp", *table_objs, stubs, "-pthread",
                        "-o", binary], check=True)
        return subprocess.run([binary, ROOT / "crates/umeshu-guest/tests/vectors/addresses.txt"]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
