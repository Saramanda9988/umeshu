#!/usr/bin/env python3
"""Stamp Wine's 32-byte 'Wine builtin DLL' DOS stub signature into a PE DLL.

Wine's server/mapping.c recognizes a PE file in WINEDLLPATH as a builtin module
(and pairs it with its native Unix .so) iff bytes [0x40..0x60) equal
b"Wine builtin DLL" padded with NULs to 32 bytes.
"""
import argparse
from pathlib import Path
import struct
import sys

BUILTIN_SIG = b"Wine builtin DLL" + b"\x00" * 16
assert len(BUILTIN_SIG) == 32


def stamp_pe(path: Path, expected_machine: int | None) -> None:
    data = bytearray(path.read_bytes())
    if len(data) < 0x60 or data[:2] != b"MZ":
        raise RuntimeError(f"{path}: missing DOS MZ header")
    lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if lfanew < 0x60:
        raise RuntimeError(
            f"{path}: e_lfanew={lfanew:#x} < 0x60; cannot fit 32-byte Wine builtin signature"
        )
    if lfanew + 6 > len(data) or data[lfanew : lfanew + 4] != b"PE\x00\x00":
        raise RuntimeError(f"{path}: invalid PE signature at {lfanew:#x}")
    machine = struct.unpack_from("<H", data, lfanew + 4)[0]
    if expected_machine is not None and machine != expected_machine:
        raise RuntimeError(
            f"{path}: expected PE machine {expected_machine:#06x}, got {machine:#06x}"
        )
    data[0x40:0x60] = BUILTIN_SIG
    path.write_bytes(data)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pe_path", type=Path)
    parser.add_argument(
        "--machine",
        type=lambda s: int(s, 0),
        default=0x014C,
        help="expected PE machine word (default: 0x014c for i386)",
    )
    args = parser.parse_args()
    stamp_pe(args.pe_path, args.machine)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
