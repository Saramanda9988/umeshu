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
            # The unused Linux allocator helpers include malloc.h and refer
            # to huge-page advice constants, which Darwin spells differently.
            (work / "malloc.h").write_text("#include <malloc/malloc.h>\n")
            flags += ["-DMADV_HUGEPAGE=MADV_NORMAL", "-DMADV_NOHUGEPAGE=MADV_NORMAL"]
        for inc in (work, source, src / "Source", src / "FEXCore/include", src / "FEXHeaderUtils",
                    src / "CodeEmitter", fmt):
            flags += ["-I", inc]
        binary = work / "fex-guest"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-O2", *flags,
                        HERE / "addresses.cpp", HERE / "ir.cpp", HERE / "mixed_pages.cpp", HERE / "query.cpp",
                        source / "Interface/IR/IREmitter.cpp", "-pthread",
                        "-o", binary], check=True)
        return subprocess.run([binary, ROOT / "crates/umeshu-guest/tests/vectors/addresses.txt"]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
