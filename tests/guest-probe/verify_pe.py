#!/usr/bin/env python3
"""Verify built guest-probe PE headers/relocations/instructions and emit manifest.json."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

IMAGE_FILE_RELOCS_STRIPPED = 0x0001
IMAGE_FILE_LARGE_ADDRESS_AWARE = 0x0020
IMAGE_FILE_MACHINE_I386 = 0x014C
IMAGE_FILE_MACHINE_AMD64 = 0x8664
IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE = 0x0040
IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA = 0x0020
PE32_MAGIC = 0x10B
PE32PLUS_MAGIC = 0x20B

EXPECTED_BINARIES: dict[str, dict[str, Any]] = {
    "x86/guest_probe_x86.exe": {
        "game_key": "guest_probe_x86",
        "machine": IMAGE_FILE_MACHINE_I386,
        "magic": PE32_MAGIC,
        "image_base": 0x00400000,
        "reloc": True,
        "dynamic_base": True,
        "laa": False,
        "required_asm_tokens": ["7ffe0004", "7ffe0000", "fs:", "movdqu", "lock", "cmpxchg"],
    },
    "x86-laa/guest_probe_x86_laa.exe": {
        "game_key": "guest_probe_x86_laa",
        "machine": IMAGE_FILE_MACHINE_I386,
        "magic": PE32_MAGIC,
        "image_base": 0x00400000,
        "reloc": True,
        "dynamic_base": True,
        "laa": True,
        "required_asm_tokens": ["7ffe0004", "fs:", "movdqu", "cmpxchg"],
    },
    "x86-noreloc/guest_probe_x86_noreloc.exe": {
        "game_key": "guest_probe_x86_noreloc",
        "machine": IMAGE_FILE_MACHINE_I386,
        "magic": PE32_MAGIC,
        "image_base": 0x00400000,
        "reloc": False,
        "dynamic_base": False,
        "laa": False,
        "required_asm_tokens": ["7ffe0004", "fs:", "movdqu", "cmpxchg"],
    },
    "x64/guest_probe_x64.exe": {
        "game_key": "guest_probe_x64",
        "machine": IMAGE_FILE_MACHINE_AMD64,
        "magic": PE32PLUS_MAGIC,
        "image_base": 0x140000000,
        "reloc": True,
        "dynamic_base": True,
        "laa": True,
        "required_asm_tokens": ["7ffe0004", "7ffe0000", "gs:", "movdqu", "lock", "cmpxchg"],
    },
    "x64-noreloc/guest_probe_x64_noreloc.exe": {
        "game_key": "guest_probe_x64_noreloc",
        "machine": IMAGE_FILE_MACHINE_AMD64,
        "magic": PE32PLUS_MAGIC,
        "image_base": 0x140000000,
        "reloc": False,
        "dynamic_base": False,
        "laa": True,
        "required_asm_tokens": ["7ffe0004", "gs:", "movdqu", "cmpxchg"],
    },
    "mixed-x64-x86/guest_launcher_x64.exe": {
        "game_key": "guest_launcher_x64",
        "machine": IMAGE_FILE_MACHINE_AMD64,
        "magic": PE32PLUS_MAGIC,
        "image_base": 0x140000000,
        "reloc": True,
        "dynamic_base": True,
        "laa": True,
        "required_asm_tokens": ["7ffe0004"],
    },
}


def parse_pe(path: Path) -> dict[str, Any]:
    data = path.read_bytes()
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise ValueError(f"{path}: missing MZ DOS header")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\0\0":
        raise ValueError(f"{path}: missing PE signature at {pe_off:#x}")

    coff_off = pe_off + 4
    machine, num_sections, _ts, _sym, _nsym, opt_size, characteristics = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == PE32_MAGIC:
        image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
        dll_characteristics = struct.unpack_from("<H", data, opt_off + 70)[0]
        num_rva_sizes = struct.unpack_from("<I", data, opt_off + 92)[0]
        dd_off = opt_off + 96
    elif magic == PE32PLUS_MAGIC:
        image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
        dll_characteristics = struct.unpack_from("<H", data, opt_off + 70)[0]
        num_rva_sizes = struct.unpack_from("<I", data, opt_off + 108)[0]
        dd_off = opt_off + 112
    else:
        raise ValueError(f"{path}: unknown optional header magic {magic:#x}")

    basereloc_rva = basereloc_size = 0
    if num_rva_sizes > 5:
        basereloc_rva, basereloc_size = struct.unpack_from("<II", data, dd_off + 5 * 8)

    sec_off = opt_off + opt_size
    sections: list[str] = []
    for i in range(num_sections):
        raw_name = data[sec_off + i * 40 : sec_off + i * 40 + 8]
        sections.append(raw_name.split(b"\0", 1)[0].decode("ascii", errors="replace"))

    return {
        "path": str(path),
        "size_bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "machine": machine,
        "magic": magic,
        "image_base": image_base,
        "characteristics": characteristics,
        "dll_characteristics": dll_characteristics,
        "relocs_stripped": bool(characteristics & IMAGE_FILE_RELOCS_STRIPPED),
        "laa": bool(characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE),
        "dynamic_base": bool(dll_characteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE),
        "high_entropy_va": bool(dll_characteristics & IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA),
        "basereloc_rva": basereloc_rva,
        "basereloc_size": basereloc_size,
        "sections": sections,
    }


def find_objdump() -> str | None:
    llvm_mingw = os.environ.get("LLVM_MINGW")
    if llvm_mingw:
        cand = Path(llvm_mingw) / "bin" / "llvm-objdump"
        if cand.is_file():
            return str(cand)
    return shutil.which("llvm-objdump") or shutil.which("x86_64-w64-mingw32-objdump")


def verify_binaries(out_dir: Path) -> dict[str, dict[str, Any]]:
    objdump = find_objdump()
    summary: dict[str, dict[str, Any]] = {}

    for rel, spec in EXPECTED_BINARIES.items():
        path = (out_dir / rel).resolve()
        if not path.is_file():
            raise RuntimeError(f"Missing built PE binary: {path}")
        info = parse_pe(path)
        if info["machine"] != spec["machine"]:
            raise RuntimeError(f"{rel}: machine {info['machine']:#06x} != expected {spec['machine']:#06x}")
        if info["magic"] != spec["magic"]:
            raise RuntimeError(f"{rel}: optional magic {info['magic']:#x} != expected {spec['magic']:#x}")
        if info["image_base"] != spec["image_base"]:
            raise RuntimeError(f"{rel}: image_base {info['image_base']:#x} != expected {spec['image_base']:#x}")
        if info["laa"] != spec["laa"]:
            raise RuntimeError(f"{rel}: LAA={info['laa']} != expected {spec['laa']}")
        if info["dynamic_base"] != spec["dynamic_base"]:
            raise RuntimeError(f"{rel}: DYNAMIC_BASE={info['dynamic_base']} != expected {spec['dynamic_base']}")

        has_reloc_dir = info["basereloc_rva"] != 0 and info["basereloc_size"] != 0
        has_reloc_sec = ".reloc" in info["sections"]
        if spec["reloc"]:
            if info["relocs_stripped"] or not has_reloc_dir or not has_reloc_sec:
                raise RuntimeError(
                    f"{rel}: expected relocatable PE (stripped={info['relocs_stripped']} "
                    f"dir_size={info['basereloc_size']} sections={info['sections']})"
                )
        else:
            if not info["relocs_stripped"] or has_reloc_dir or has_reloc_sec:
                raise RuntimeError(
                    f"{rel}: expected non-relocatable PE (stripped={info['relocs_stripped']} "
                    f"dir_size={info['basereloc_size']} sections={info['sections']})"
                )

        if objdump and spec.get("required_asm_tokens"):
            proc = subprocess.run(
                [objdump, "-d", str(path)],
                capture_output=True,
                text=True,
                check=True,
                timeout=30,
            )
            asm_lower = proc.stdout.lower()
            missing = [tok for tok in spec["required_asm_tokens"] if tok not in asm_lower]
            if missing:
                raise RuntimeError(f"{rel}: missing expected disassembly tokens: {missing}")
            info["disasm_verified"] = True
        else:
            info["disasm_verified"] = False

        summary[rel] = info

    # Ensure mixed-x64-x86 sibling copies match their source PEs byte-for-byte.
    for src_rel, dst_rel in (
        ("x86/guest_probe_x86.exe", "mixed-x64-x86/guest_probe_x86.exe"),
        ("x86-laa/guest_probe_x86_laa.exe", "mixed-x64-x86/guest_probe_x86_laa.exe"),
        ("x86-noreloc/guest_probe_x86_noreloc.exe", "mixed-x64-x86/guest_probe_x86_noreloc.exe"),
    ):
        src_p = out_dir / src_rel
        dst_p = out_dir / dst_rel
        if not dst_p.is_file() or src_p.read_bytes() != dst_p.read_bytes():
            raise RuntimeError(f"{dst_rel} missing or differs from {src_rel}")

    return summary


def write_manifest(out_dir: Path) -> Path:
    games: dict[str, dict[str, str]] = {}
    for rel, spec in EXPECTED_BINARIES.items():
        p = Path(rel)
        games[spec["game_key"]] = {
            "game_dir": p.parent.as_posix(),
            "exe": p.name,
        }
    manifest_path = out_dir / "manifest.json"
    manifest_path.write_text(
        json.dumps({"games": games}, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )
    return manifest_path


def check_scenarios(out_dir: Path) -> int:
    from tools.scenarios.matrix import load_matrix
    from tools.scenarios.schema import load_manifest, load_scenario, resolve_target

    manifest_path = out_dir / "manifest.json"
    manifest = load_manifest(manifest_path)
    sc_paths = sorted((REPO_ROOT / "tests" / "scenarios").glob("guest*.json"))
    if not sc_paths:
        raise RuntimeError("No tests/scenarios/guest*.json files found")

    checked = 0
    for path in sc_paths:
        raw = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(raw, dict) and "scenarios" in raw:
            mat = load_matrix(path)
            for entry in mat["scenarios"]:
                ref = entry["path"] if isinstance(entry, dict) else entry
                ref_path = (path.parent / ref).resolve()
                if not ref_path.is_file():
                    raise RuntimeError(f"{path.name}: missing matrix target {ref}")
        else:
            sc = load_scenario(path)
            resolved = resolve_target(sc, manifest=manifest, allow_virtual=False)
            if not (resolved.game_dir / resolved.exe).is_file():
                raise RuntimeError(f"{path.name}: resolved binary missing: {resolved.game_dir / resolved.exe}")
        checked += 1
    return checked


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=REPO_ROOT / "target" / "harness" / "guest-pe")
    parser.add_argument("--write-manifest", action="store_true")
    parser.add_argument("--check-scenarios", action="store_true")
    parser.add_argument("--json-out", type=Path, default=None)
    args = parser.parse_args(argv)

    out_dir = args.out_dir.resolve()
    summary = verify_binaries(out_dir)
    if args.write_manifest:
        mpath = write_manifest(out_dir)
        print(f"manifest: {mpath}")

    for rel, info in summary.items():
        print(
            f"ok: {rel} machine=0x{info['machine']:04x} base=0x{info['image_base']:x} "
            f"reloc={int(not info['relocs_stripped'])} dynbase={int(info['dynamic_base'])} "
            f"laa={int(info['laa'])} reloc_size={info['basereloc_size']} "
            f"disasm={int(info['disasm_verified'])} size={info['size_bytes']}"
        )

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    if args.check_scenarios:
        n = check_scenarios(out_dir)
        print(f"scenarios: validated and resolved {n} files against {out_dir / 'manifest.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
