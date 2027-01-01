/* ARM64X appears as AMD64 to x64 callers. Ask the loader which pages of the
 * loaded Direct3D image actually contain native code, including modules whose
 * exported functions point at x64 entry thunks. */
#pragma once
#include <windows.h>

static const char *probe_arm64ec(HMODULE module) {
#ifdef _WIN64
    typedef BOOLEAN (WINAPI *is_ec_fn)(ULONG_PTR);
    is_ec_fn is_ec = (is_ec_fn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlIsEcCode");
    if (!module || !is_ec) return "null";

    const BYTE *base = (const BYTE *)module;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        for (ULONG_PTR offset = 0; offset < section->Misc.VirtualSize; offset += 4096) {
            if (is_ec((ULONG_PTR)base + section->VirtualAddress + offset)) return "true";
        }
    }
    return "false";
#else
    (void)module;
    return "null";
#endif
}
