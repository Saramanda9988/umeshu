"""Compare the two system-service tables exported by our ARM64 wow64win.dll."""

import argparse
from pathlib import Path
import re
import struct
import subprocess


WINE = Path(__file__).resolve().parents[2] / "upstream/wine"
GDI_SERVICES = {
    "NtGdiGetGlyphIndicesW", "NtGdiGetCharABCWidthsW", "NtGdiGetCharWidthW",
    "NtGdiGetFontData", "NtGdiGetOutlineTextMetricsInternalW", "NtGdiCombineRgn",
    "NtGdiComputeXformCoefficients", "NtGdiGetRandomRgn", "NtGdiTransformPoints",
    "NtGdiExtCreatePen", "NtUserSetWindowFNID",
}


def verify_dll(dll, readobj):
    exports = subprocess.check_output([readobj, "--coff-exports", dll], text=True)
    data = dll.read_bytes()
    pe, = struct.unpack_from("<I", data, 0x3C)
    machine, count, opt_size = struct.unpack_from("<HH12xH", data, pe + 4)
    if machine != 0xAA64 or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Expected an ARM64 PE")
    base, = struct.unpack_from("<Q", data, pe + 24 + 24)

    def file_offset(rva):
        for i in range(count):
            start, length, offset = struct.unpack_from("<III", data, pe + 24 + opt_size + 40 * i + 12)
            if start <= rva < start + length:
                return offset + rva - start
        raise ValueError(f"Invalid service table RVA {rva:#x}")

    def table(name):
        match = re.search(r"Name: " + name + r"\s+RVA: (0x[0-9A-Fa-f]+)", exports)
        if not match:
            raise ValueError(f"Missing {name} export")
        va, _, slots, args = struct.unpack_from("<4Q", data, file_offset(int(match[1], 16)))
        return struct.unpack_from(f"<{slots}Q", data, file_offset(va - base)), args

    native, native_args = table("sdwhwin32")
    guest, guest_args = table("__wine_umeshu_sdwhwin32_v1")
    if len(guest) != len(native) or native_args != guest_args:
        raise ValueError("Mismatched limits or argument tables")
    source = (WINE / "dlls/wow64win/syscall.c").read_text()
    enabled = set(re.findall(r"\bENTRY\(\s*(Nt\w+)\s*\)", source))
    if GDI_SERVICES - enabled:
        raise ValueError(f"Missing reviewed services {GDI_SERVICES - enabled}")
    header = (WINE / "dlls/win32u/win32syscalls.h").read_text()
    ids = {name: int(slot, 16) & 0xFFF for slot, name in
           re.findall(r"SYSCALL_ENTRY\( (0x\w+), (Nt\w+),", header)}
    expected = [0] * len(native)
    for name in enabled:
        i = ids[name]
        if not native[i]:
            raise ValueError(f"Missing native entry {name}")
        expected[i] = native[i]
    if tuple(expected) != guest or len(enabled) == len(guest):
        raise ValueError("Guest service table differs from the reviewed entries")
    print(f"PASS {dll}: {len(enabled)} enabled including 11 GDI services, {guest.count(0)} rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--llvm-readobj", default="llvm-readobj")
    parser.add_argument("dll", nargs="+", type=Path)
    args = parser.parse_args()
    for filename in args.dll:
        verify_dll(filename, args.llvm_readobj)
