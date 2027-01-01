"""Compute and verify Umeshu's pruned Wine module profile from upstream/wine.

Instead of deleting upstream Wine directories (which would cause massive merge
conflicts on upstream Wine upgrades), Umeshu maintains a curated allowlist of
Wine modules needed for visual novels, 2D games, fan-translation hook proxies,
and lightweight 64-bit Unity titles on Android and macOS.

All hard IMPORTS dependencies of kept modules are automatically added via
transitive closure so neither compilation nor runtime DLL loading breaks.
Every remaining non-Win16 module is disabled via configure --disable-<module>,
alongside --disable-win16 and --disable-po.
"""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
WINE_DIR = ROOT / "upstream" / "wine"

# Categorized seed allowlist of Wine modules to keep.
# Hard IMPORTS of any module listed here are pulled in automatically.
SEED_KEEP_GROUPS: dict[str, tuple[str, ...]] = {
    "core_os_and_wow64": (
        "dlls/ntdll",
        "dlls/kernel32",
        "dlls/kernelbase",
        "dlls/sechost",
        "dlls/advapi32",
        "dlls/apisetschema",
        "dlls/wow64",
        "dlls/wow64cpu",
        "dlls/wow64win",
        "dlls/xtajit64",
        "dlls/ntoskrnl.exe",
        "dlls/hal",
        "dlls/mountmgr.sys",
        "dlls/nsiproxy.sys",
    ),
    "win32_gui_fonts_shell_com": (
        "dlls/win32u",
        "dlls/user32",
        "dlls/gdi32",
        "dlls/gdiplus",
        "dlls/dwrite",
        "dlls/d2d1",
        "dlls/msimg32",
        "dlls/imm32",
        "dlls/usp10",
        "dlls/uxtheme",
        "dlls/dwmapi",
        "dlls/dcomp",
        "dlls/comctl32",
        "dlls/comctl32_v6",
        "dlls/comdlg32",
        "dlls/winspool.drv",
        "dlls/shell32",
        "dlls/shcore",
        "dlls/shlwapi",
        "dlls/shfolder",
        "dlls/propsys",
        "dlls/msctf",
        "dlls/mlang",
        "dlls/normaliz",
        "dlls/riched20",
        "dlls/riched32",
        "dlls/msftedit",
        "dlls/msls31",
        "dlls/ole32",
        "dlls/oleacc",
        "dlls/oleaut32",
        "dlls/combase",
        "dlls/coml2",
        "dlls/comcat",
        "dlls/rpcrt4",
        "dlls/actxprxy",
        "dlls/olepro32",
        "dlls/stdole2.tlb",
        "dlls/stdole32.tlb",
        "dlls/wintypes",
        "dlls/windowscodecs",
    ),
    "system_utilities": (
        "dlls/version",
        "dlls/psapi",
        "dlls/dbghelp",
        "dlls/imagehlp",
        "dlls/setupapi",
        "dlls/newdev",
        "dlls/cfgmgr32",
        "dlls/userenv",
        "dlls/profapi",
        "dlls/powrprof",
        "dlls/sxs",
        "dlls/cabinet",
        "dlls/lz32",
        "dlls/apphelp",
        "dlls/hhctrl.ocx",
        "dlls/wbemprox",
        "dlls/winnls32",
        "dlls/wtsapi32",
        "dlls/xmllite",
    ),
    "crt_and_cpp_runtimes": (
        "dlls/msvcrt",
        "dlls/ucrtbase",
        "dlls/vcruntime140",
        "dlls/vcruntime140_1",
        "dlls/concrt140",
        "dlls/msvcp140",
        "dlls/msvcp140_1",
        "dlls/msvcp140_2",
        "dlls/msvcp140_atomic_wait",
        "dlls/msvcp140_codecvt_ids",
        "dlls/msvcp_win",
        "dlls/msvcr120",
        "dlls/msvcp120",
        "dlls/msvcr110",
        "dlls/msvcp110",
        "dlls/msvcr100",
        "dlls/msvcp100",
        "dlls/msvcr90",
        "dlls/msvcp90",
        "dlls/msvcr80",
        "dlls/msvcp80",
        "dlls/msvcr71",
        "dlls/msvcp71",
        "dlls/msvcp60",
        "dlls/atl",
        "dlls/atl100",
        "dlls/atlthunk",
    ),
    "crypto_and_basic_net": (
        "dlls/bcrypt",
        "dlls/bcryptprimitives",
        "dlls/crypt32",
        "dlls/cryptbase",
        "dlls/cryptsp",
        "dlls/rsaenh",
        "dlls/dssenh",
        "dlls/msasn1",
        "dlls/ncrypt",
        "dlls/wintrust",
        "dlls/secur32",
        "dlls/sspicli",
        "dlls/schannel",
        "dlls/ws2_32",
        "dlls/wsock32",
        "dlls/mswsock",
        "dlls/iphlpapi",
        "dlls/dnsapi",
        "dlls/nsi",
        "dlls/mpr",
        "dlls/wininet",
        "dlls/winhttp",
        "dlls/dhcpcsvc",
    ),
    "platform_drivers": (
        "dlls/wineandroid.drv",
        "dlls/wineaaudio.drv",
    ),
    "display_vulkan_and_d3d": (
        "dlls/winevulkan",
        "dlls/vulkan-1",
        "dlls/opengl32",
        "dlls/ddraw",
        "dlls/d3d8",
        "dlls/d3d9",
        "dlls/d3d10",
        "dlls/d3d10_1",
        "dlls/d3d10core",
        "dlls/d3d11",
        "dlls/dxgi",
        "dlls/dxcore",
        "dlls/dciman32",
    ),
    "d3dx_and_d3dcompiler": (
        "dlls/d3dxof",
        # D3DX9 (all 20 versions in Wine 12.0). d3dx9_24..35 and d3dx9_37..41 are
        # restricted to i386-only via ENABLE_ARCHS = i386 in their Makefile.in;
        # d3dx9_36 stays full-arch because d3dx10_43.spec forwards math helpers
        # directly to it.
        "dlls/d3dx9_24",
        "dlls/d3dx9_25",
        "dlls/d3dx9_26",
        "dlls/d3dx9_27",
        "dlls/d3dx9_28",
        "dlls/d3dx9_29",
        "dlls/d3dx9_30",
        "dlls/d3dx9_31",
        "dlls/d3dx9_32",
        "dlls/d3dx9_33",
        "dlls/d3dx9_34",
        "dlls/d3dx9_35",
        "dlls/d3dx9_36",
        "dlls/d3dx9_37",
        "dlls/d3dx9_38",
        "dlls/d3dx9_39",
        "dlls/d3dx9_40",
        "dlls/d3dx9_41",
        "dlls/d3dx9_42",
        "dlls/d3dx9_43",
        # D3DX10 (all 11 versions; 33..42 are lightweight forwarders to d3dx10_43).
        "dlls/d3dx10_33",
        "dlls/d3dx10_34",
        "dlls/d3dx10_35",
        "dlls/d3dx10_36",
        "dlls/d3dx10_37",
        "dlls/d3dx10_38",
        "dlls/d3dx10_39",
        "dlls/d3dx10_40",
        "dlls/d3dx10_41",
        "dlls/d3dx10_42",
        "dlls/d3dx10_43",
        # D3DX11 (all 2 versions in Wine 12.0).
        "dlls/d3dx11_42",
        "dlls/d3dx11_43",
        # D3DCompiler (all 13 versions in Wine 12.0; 44 and 45 do not exist).
        # All versions stay full-arch because Wine 12's d3dx10_33..41 and d3d10
        # hard-import them on 64-bit.
        "dlls/d3dcompiler_33",
        "dlls/d3dcompiler_34",
        "dlls/d3dcompiler_35",
        "dlls/d3dcompiler_36",
        "dlls/d3dcompiler_37",
        "dlls/d3dcompiler_38",
        "dlls/d3dcompiler_39",
        "dlls/d3dcompiler_40",
        "dlls/d3dcompiler_41",
        "dlls/d3dcompiler_42",
        "dlls/d3dcompiler_43",
        "dlls/d3dcompiler_46",
        "dlls/d3dcompiler_47",
    ),
    "input": (
        "dlls/dinput",
        "dlls/dinput8",
        "dlls/xinput1_3",
        "dlls/xinput1_4",
        "dlls/xinput9_1_0",
        "dlls/hid",
        "dlls/hidparse.sys",
        "dlls/winexinput.sys",
    ),
    "audio_midi_and_xaudio": (
        "dlls/mmdevapi",
        "dlls/winmm",
        "dlls/winmmbase",
        "dlls/avrt",
        "dlls/dsound",
        "dlls/dsdmo",
        "dlls/msacm32",
        "dlls/msacm32.drv",
        "dlls/midimap",
        "dlls/l3codeca.acm",
        "dlls/l3codecx.ax",
        "dlls/imaadp32.acm",
        "dlls/msadp32.acm",
        "dlls/msg711.acm",
        "dlls/msgsm32.acm",
        "dlls/dmusic",
        "dlls/dmband",
        "dlls/dmcompos",
        "dlls/dmime",
        "dlls/dmloader",
        "dlls/dmscript",
        "dlls/dmstyle",
        "dlls/dmsynth",
        "dlls/dswave",
        "dlls/xaudio2_7",
        "dlls/xaudio2_8",
        "dlls/xaudio2_9",
        "dlls/x3daudio1_7",
        "dlls/xapofx1_5",
        "dlls/xactengine3_7",
    ),
    "video_and_media": (
        "dlls/winegstreamer",
        "dlls/winedmo",
        "dlls/msdmo",
        "dlls/quartz",
        "dlls/amstream",
        "dlls/devenum",
        "dlls/qasf",
        "dlls/qedit",
        "dlls/mciavi32",
        "dlls/mciqtz32",
        "dlls/mciseq",
        "dlls/mciwave",
        "dlls/avifil32",
        "dlls/msvfw32",
        "dlls/msvidc32",
        "dlls/msrle32",
        "dlls/iccvid",
        "dlls/ir50_32",
        "dlls/mp3dmod",
        "dlls/wmadmod",
        "dlls/wmasf",
        "dlls/wmvcore",
        "dlls/wmvdecod",
        "dlls/msmpeg2vdec",
        "dlls/mf",
        "dlls/mfplat",
        "dlls/mfreadwrite",
        "dlls/mfplay",
        "dlls/mfmediaengine",
        "dlls/mferror",
        "dlls/msauddecmft",
        "dlls/colorcnv",
        "dlls/msvproc",
        "dlls/vidreszr",
        "dlls/evr",
        "dlls/dxva2",
        "dlls/resampledmo",
        "dlls/rtworkq",
    ),
    "prefix_programs": (
        "programs/wineboot",
        "programs/services",
        "programs/explorer",
        "programs/conhost",
        "programs/rundll32",
        "programs/cmd",
        "programs/start",
        "programs/rpcss",
        "programs/reg",
        "programs/regedit",
        "programs/regsvr32",
        "programs/dllhost",
        "programs/svchost",
        "programs/winedevice",
        "programs/plugplay",
    ),
}

# Modules added by the Umeshu Wine fork (absent from vanilla upstream Wine).
# Only ignored when explicitly opted in via --allow-missing-fork-modules.
FORK_ONLY_MODULES: frozenset[str] = frozenset({
    "dlls/wineaaudio.drv",
    "dlls/winmmbase",
})

# Legacy VC6-VS2008 C/C++ runtimes and pre-2010 DirectX helper DLLs are only
# needed by older 32-bit x86 visual novels/games. Wine 12 controls per-module
# architectures via `ENABLE_ARCHS = i386` in each module's `Makefile.in` (rather
# than configure `--enable-<mod>=i386`), avoiding unused hybrid ARM64+ARM64EC PE DLLs.
# Kept full-arch on purpose:
#   - dlls/d3dx9_36: forwarded to by dlls/d3dx10_43.spec
#   - dlls/d3dx9_42, dlls/d3dx9_43, dlls/d3dx10_*, dlls/d3dx11_*
#   - dlls/d3dcompiler_*: hard-imported on 64-bit by dlls/d3dx10_33..41 and dlls/d3d10
I386_ONLY_MODULES: tuple[str, ...] = (
    "dlls/msvcp60",
    "dlls/msvcp71",
    "dlls/msvcp80",
    "dlls/msvcp90",
    "dlls/msvcr71",
    "dlls/msvcr80",
    "dlls/msvcr90",
    "dlls/d3dx9_24",
    "dlls/d3dx9_25",
    "dlls/d3dx9_26",
    "dlls/d3dx9_27",
    "dlls/d3dx9_28",
    "dlls/d3dx9_29",
    "dlls/d3dx9_30",
    "dlls/d3dx9_31",
    "dlls/d3dx9_32",
    "dlls/d3dx9_33",
    "dlls/d3dx9_34",
    "dlls/d3dx9_35",
    "dlls/d3dx9_37",
    "dlls/d3dx9_38",
    "dlls/d3dx9_39",
    "dlls/d3dx9_40",
    "dlls/d3dx9_41",
)

# Essential Wine NLS files (locale/collation/normalization + Windows ANSI,
# CJK Shift-JIS/GBK/Korean/Big5/EUC-JP, common OEM and ISO-8859 codepages).
# win32u/opentype.c decodes names in Windows Wansung and Johab, while
# win32u/freetype.c selects 10000 + encoding_id for Macintosh font records.
# Fonts on either host can contain these records regardless of the UI locale.
KEEP_NLS_FILES: tuple[str, ...] = (
    "locale.nls",
    "sortdefault.nls",
    "l_intl.nls",
    "normidna.nls",
    "normnfc.nls",
    "normnfd.nls",
    "normnfkc.nls",
    "normnfkd.nls",
    "c_437.nls",
    "c_850.nls",
    "c_852.nls",
    "c_866.nls",
    "c_874.nls",
    "c_932.nls",
    "c_936.nls",
    "c_949.nls",
    "c_950.nls",
    "c_1250.nls",
    "c_1251.nls",
    "c_1252.nls",
    "c_1253.nls",
    "c_1254.nls",
    "c_1255.nls",
    "c_1256.nls",
    "c_1257.nls",
    "c_1258.nls",
    "c_1361.nls",
    "c_10000.nls",
    "c_10001.nls",
    "c_10002.nls",
    "c_10003.nls",
    "c_10004.nls",
    "c_10005.nls",
    "c_10006.nls",
    "c_10007.nls",
    "c_10008.nls",
    "c_10010.nls",
    "c_10017.nls",
    "c_10021.nls",
    "c_10029.nls",
    "c_10079.nls",
    "c_10081.nls",
    "c_10082.nls",
    "c_20127.nls",
    "c_20866.nls",
    "c_20932.nls",
    "c_20949.nls",
    "c_28591.nls",
    "c_28605.nls",
)

# Explicit Android configure flags that turn off desktop/enterprise host features
# and multi-language .po resource catalogs (49 languages / ~24 MB source).
EXTRA_CONFIGURE_FLAGS: tuple[str, ...] = (
    "--disable-win16",
    "--disable-po",
    "--without-alsa",
    "--without-capi",
    "--without-coreaudio",
    "--without-cups",
    "--without-dbus",
    "--without-fontconfig",
    "--without-gettext",
    "--without-gettextpo",
    "--without-gphoto",
    "--without-gnutls",
    "--without-gssapi",
    "--without-gstreamer",
    "--without-krb5",
    "--without-netapi",
    "--without-opencl",
    "--without-oss",
    "--without-pcap",
    "--without-pcsclite",
    "--without-pulse",
    "--without-sane",
    "--without-sdl",
    "--without-udev",
    "--without-usb",
    "--without-v4l2",
    "--without-va",
    "--without-wayland",
    "--without-x",
)


MACOS_CONFIGURE_FLAGS = (
    "--disable-win16",
    "--disable-po",
    "--without-x",
    "--without-wayland",
    "--with-coreaudio",
)


def seed_keep_groups(platform: str = "android") -> dict[str, tuple[str, ...]]:
    if platform == "android":
        return SEED_KEEP_GROUPS
    if platform == "macos":
        return {**SEED_KEEP_GROUPS, "platform_drivers": ("dlls/winemac.drv", "dlls/winecoreaudio.drv")}
    raise ValueError(f"Unknown Wine platform: {platform}")


def _get_var(text: str, name: str) -> str:
    match = re.search(rf"^\s*{name}\s*=\s*(.*)$", text, re.M)
    return match.group(1).strip() if match else ""


def _parse_spec_forwarders(module_dir: Path, base: str, module_name: str) -> set[str]:
    own = {base.lower()}
    if module_name:
        own.add(module_name.lower())
        if "." in module_name:
            own.add(module_name.rsplit(".", 1)[0].lower())
    targets: set[str] = set()
    for spec in module_dir.glob("*.spec"):
        for raw_line in spec.read_text(encoding="utf-8", errors="replace").splitlines():
            line = raw_line.split("#", 1)[0].strip()
            if not line or line.startswith(";"):
                continue
            tokens = line.split()
            if not tokens:
                continue
            last = tokens[-1]
            if "." in last and not last.startswith("."):
                target = last.split(".", 1)[0].strip('"').lower()
                if target not in own:
                    targets.add(target)
    return targets


def _effective_source_bytes(module_dir: Path, parent: str, sources: list[str]) -> int:
    total = 0
    for src in sources:
        p1 = module_dir / src
        p2 = (module_dir / parent / src) if parent else None
        if p1.is_file():
            total += p1.stat().st_size
        elif p2 and p2.is_file():
            total += p2.stat().st_size
    if total == 0:
        total = sum(
            f.stat().st_size
            for f in module_dir.rglob("*")
            if f.is_file() and f.suffix in (".c", ".cpp", ".rc", ".idl")
        )
    return total


def resolve_profile(
    wine_dir: Path = WINE_DIR,
    *,
    platform: str = "android",
    allow_missing_fork_modules: bool = False,
) -> dict:
    conf_path = wine_dir / "configure.ac"
    if not conf_path.is_file():
        raise RuntimeError(
            f"Missing {conf_path}. Initialize the Wine submodule first: "
            "git submodule update --init --depth 1 upstream/wine"
        )
    conf = conf_path.read_text(encoding="utf-8", errors="replace")
    entries = re.findall(r"WINE_CONFIG_MAKEFILE\(([^,)]+)", conf)
    all_mods = sorted(
        e.strip()
        for e in entries
        if (e.startswith("dlls/") or e.startswith("programs/")) and "/tests" not in e
    )

    mod_by_name: dict[str, str] = {}
    meta: dict[str, dict] = {}
    for mod in all_mods:
        d = wine_dir / mod
        mk = d / "Makefile.in"
        text = re.sub(r"\\\n", " ", mk.read_text(encoding="utf-8", errors="replace")) if mk.is_file() else ""
        base = mod.split("/", 1)[1]
        extradll = _get_var(text, "EXTRADLLFLAGS").split()
        is_win16 = bool(re.search(r"\.(.*16|vxd)$", mod)) or "-m16" in extradll
        imp_lib = _get_var(text, "IMPORTLIB")
        module_name = _get_var(text, "MODULE")
        parent = _get_var(text, "PARENTSRC")
        sources = _get_var(text, "SOURCES").split()
        meta[mod] = {
            "base": base,
            "is_win16": is_win16,
            "module": module_name,
            "imports": _get_var(text, "IMPORTS").split(),
            "delayimports": _get_var(text, "DELAYIMPORTS").split(),
            "enable_archs": _get_var(text, "ENABLE_ARCHS").split(),
            "has_makefile": mk.is_file(),
            "unixlib": _get_var(text, "UNIXLIB"),
            "forwarders": _parse_spec_forwarders(d, base, module_name),
            "src_bytes": _effective_source_bytes(d, parent, sources),
        }
        if not is_win16:
            mod_by_name[base.lower()] = mod
            if imp_lib:
                mod_by_name[imp_lib.lower()] = mod
            if module_name:
                mod_by_name[module_name.lower()] = mod
                if "." in module_name:
                    mod_by_name[module_name.rsplit(".", 1)[0].lower()] = mod

    seed_keep: set[str] = set()
    duplicates: list[str] = []
    for mods in seed_keep_groups(platform).values():
        for mod in mods:
            if mod in seed_keep:
                duplicates.append(mod)
            seed_keep.add(mod)
    if duplicates:
        raise RuntimeError(f"Duplicate modules in SEED_KEEP_GROUPS: {sorted(duplicates)}")

    unknown_seeds = sorted(seed_keep - set(meta))
    if allow_missing_fork_modules:
        ignored = sorted(set(unknown_seeds) & FORK_ONLY_MODULES)
        if ignored:
            seed_keep -= set(ignored)
            unknown_seeds = sorted(seed_keep - set(meta))
    if unknown_seeds:
        raise RuntimeError(f"Unknown Wine modules in SEED_KEEP_GROUPS: {unknown_seeds}")

    # Transitive closure over hard IMPORTS
    keep = set(seed_keep)
    pulled_by: dict[str, str] = {}
    changed = True
    while changed:
        changed = False
        for mod in sorted(keep):
            for imp in meta[mod]["imports"]:
                target = mod_by_name.get(imp.lower())
                if target and target not in keep:
                    keep.add(target)
                    pulled_by[target] = mod
                    changed = True

    # Verify zero dangling .spec forwarders outside apisetschema
    dangling_forwarders: list[tuple[str, str]] = []
    for mod in sorted(keep):
        if mod == "dlls/apisetschema":
            continue
        for fwd in sorted(meta[mod]["forwarders"]):
            target = mod_by_name.get(fwd)
            if target and target not in keep:
                dangling_forwarders.append((mod, target))

    # Verify wineboot DELAYIMPORTS are all kept (wineboot --init calls them unconditionally)
    missing_wineboot_delayimports: list[str] = []
    if "programs/wineboot" in meta:
        for di in meta["programs/wineboot"]["delayimports"]:
            target = mod_by_name.get(di.lower())
            if target and target not in keep:
                missing_wineboot_delayimports.append(target)

    win16_mods = sorted(m for m in all_mods if meta[m]["is_win16"])
    non16_mods = sorted(m for m in all_mods if not meta[m]["is_win16"])
    disabled_mods = sorted(set(non16_mods) - keep)
    disabled_names = sorted(meta[m]["base"] for m in disabled_mods)

    # Ensure configure --disable-<name> names are unique (no dlls/foo vs programs/foo collision)
    base_to_mods: dict[str, list[str]] = defaultdict(list)
    for mod in non16_mods:
        base_to_mods[meta[mod]["base"]].append(mod)
    collisions = [
        (base, mods)
        for base, mods in base_to_mods.items()
        if len(mods) > 1 and any(m in keep for m in mods) and any(m in disabled_mods for m in mods)
    ]
    if collisions:
        raise RuntimeError(f"Configure --disable-<name> collision between kept and disabled modules: {collisions}")

    # Verify i386-only modules are in keep and not hard-imported by any 64-bit kept module
    i386_only = set(I386_ONLY_MODULES)
    bad_i386_only = sorted(i386_only - keep)
    if bad_i386_only:
        raise RuntimeError(f"I386_ONLY_MODULES not in keep set: {bad_i386_only}")
    broken_64_deps: list[tuple[str, str]] = []
    for mod in sorted(keep - i386_only):
        for imp in meta[mod]["imports"]:
            target = mod_by_name.get(imp.lower())
            if target in i386_only:
                broken_64_deps.append((mod, target))
    if broken_64_deps:
        raise RuntimeError(f"64-bit kept modules hard-import i386-only modules: {broken_64_deps}")
    broken_64_fwds: list[tuple[str, str]] = []
    for mod in sorted(keep - i386_only):
        if mod == "dlls/apisetschema":
            continue
        for fwd in sorted(meta[mod]["forwarders"]):
            target = mod_by_name.get(fwd)
            if target in i386_only:
                broken_64_fwds.append((mod, target))
    if broken_64_fwds:
        raise RuntimeError(f"64-bit kept modules forward to i386-only modules: {broken_64_fwds}")
    missing_i386_enable_archs = sorted(
        m for m in i386_only
        if meta[m]["has_makefile"] and meta[m]["enable_archs"] != ["i386"]
    )
    i386_only_names = sorted(meta[m]["base"] for m in i386_only)

    total_src = sum(meta[m]["src_bytes"] for m in all_mods)
    kept_src = sum(meta[m]["src_bytes"] for m in keep)
    cut_src = total_src - kept_src

    return {
        "total_modules": len(all_mods),
        "total_dlls": sum(1 for m in all_mods if m.startswith("dlls/")),
        "total_programs": sum(1 for m in all_mods if m.startswith("programs/")),
        "win16_modules": win16_mods,
        "keep_modules": sorted(keep),
        "kept_dlls": sorted(m for m in keep if m.startswith("dlls/")),
        "kept_programs": sorted(m for m in keep if m.startswith("programs/")),
        "pulled_by_imports": dict(sorted(pulled_by.items())),
        "disabled_modules": disabled_mods,
        "disabled_dlls": sorted(m for m in disabled_mods if m.startswith("dlls/")),
        "disabled_programs": sorted(m for m in disabled_mods if m.startswith("programs/")),
        "disabled_names": disabled_names,
        "i386_only_modules": sorted(i386_only),
        "i386_only_names": i386_only_names,
        "missing_i386_enable_archs": missing_i386_enable_archs,
        "keep_nls_files": list(KEEP_NLS_FILES),
        "dangling_forwarders": dangling_forwarders,
        "missing_wineboot_delayimports": sorted(missing_wineboot_delayimports),
        "kept_unixlibs": sorted(meta[m]["unixlib"] for m in keep if meta[m]["unixlib"]),
        "total_unixlibs": sum(1 for m in all_mods if meta[m]["unixlib"]),
        "total_src_bytes": total_src,
        "kept_src_bytes": kept_src,
        "cut_src_bytes": cut_src,
        "extra_configure_flags": list(MACOS_CONFIGURE_FLAGS if platform == "macos" else EXTRA_CONFIGURE_FLAGS),
    }


def _has_installed_icu(install_dir: Path) -> bool:
    wine_lib = install_dir / "lib" / "wine"
    return wine_lib.is_dir() and any(wine_lib.rglob("icu.dll"))


def prune_installed_nls(install_dir: Path) -> tuple[int, int]:
    """Prune non-essential .nls files, unused icudtl.dat, and sync [NlsFiles] in share/wine/wine.inf."""
    keep_set = set(KEEP_NLS_FILES)
    share_wine = install_dir / "share" / "wine"
    nls_dir = share_wine / "nls"
    wine_inf = share_wine / "wine.inf"

    removed_files = 0
    if nls_dir.is_dir():
        for nls in sorted(nls_dir.glob("*.nls")):
            if nls.name not in keep_set:
                nls.unlink()
                removed_files += 1
        icudtl = nls_dir / "icudtl.dat"
        if icudtl.is_file() and not _has_installed_icu(install_dir):
            icudtl.unlink()
            removed_files += 1

    removed_inf_entries = 0
    if wine_inf.is_file():
        existing_nls = {p.name.lower() for p in nls_dir.glob("*.nls")} if nls_dir.is_dir() else set()
        out_lines: list[str] = []
        in_nls = False
        for line in wine_inf.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True):
            stripped = line.strip()
            if stripped.startswith("[") and stripped.endswith("]"):
                in_nls = stripped.lower() == "[nlsfiles]"
                out_lines.append(line)
                continue
            if in_nls and stripped and not stripped.startswith(";"):
                entry_name = stripped.split(",", 1)[0].strip().lower()
                if entry_name.endswith(".nls") and entry_name not in existing_nls:
                    removed_inf_entries += 1
                    continue
            out_lines.append(line)
        wine_inf.write_text("".join(out_lines), encoding="utf-8")

        # Sanity-check that no [NlsFiles] entry points to a missing file.
        in_nls = False
        missing: list[str] = []
        for line in out_lines:
            stripped = line.strip()
            if stripped.startswith("[") and stripped.endswith("]"):
                in_nls = stripped.lower() == "[nlsfiles]"
                continue
            if in_nls and stripped and not stripped.startswith(";"):
                entry_name = stripped.split(",", 1)[0].strip()
                if entry_name.lower().endswith(".nls") and not (nls_dir / entry_name).is_file():
                    missing.append(entry_name)
        if missing:
            raise RuntimeError(f"wine.inf [NlsFiles] still references missing files: {missing}")

    return removed_files, removed_inf_entries


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", choices=("android", "macos"), default="android",
                        help="select native drivers and configure options (default: android)")
    parser.add_argument(
        "--wine-dir",
        type=Path,
        default=WINE_DIR,
        help=f"path to Wine source tree containing configure.ac (default: {WINE_DIR})",
    )
    parser.add_argument(
        "--allow-missing-fork-modules",
        action="store_true",
        help="allow Umeshu fork-only modules (e.g. dlls/wineaaudio.drv) to be absent when checking vanilla upstream Wine",
    )
    sub = parser.add_subparsers(dest="command", required=True)
    rep = sub.add_parser("report", help="print pruning summary and cut breakdown")
    rep.add_argument("--json", action="store_true")
    sub.add_parser("flags", help="print configure flags one per line")
    sub.add_parser("nls-keep", help="print kept NLS filenames one per line")
    p_nls = sub.add_parser("prune-nls", help="prune NLS files in an installed Wine tree and sync wine.inf")
    p_nls.add_argument("install_dir", type=Path, help="path to Wine install prefix containing share/wine")
    sub.add_parser("verify", help="verify allowlist validity and zero dangling dependencies")
    args = parser.parse_args()

    if args.command == "nls-keep":
        for name in KEEP_NLS_FILES:
            print(name)
        return 0
    if args.command == "prune-nls":
        removed_files, removed_entries = prune_installed_nls(args.install_dir)
        print(f"Pruned {removed_files} NLS files and {removed_entries} [NlsFiles] entries in wine.inf")
        return 0

    profile = resolve_profile(
        args.wine_dir,
        platform=args.platform,
        allow_missing_fork_modules=args.allow_missing_fork_modules,
    )
    if args.command == "verify":
        if profile["dangling_forwarders"]:
            print(f"ERROR: dangling .spec forwarders: {profile['dangling_forwarders']}", file=sys.stderr)
            return 1
        if profile["missing_wineboot_delayimports"]:
            print(
                f"ERROR: wineboot DELAYIMPORTS pruned: {profile['missing_wineboot_delayimports']}",
                file=sys.stderr,
            )
            return 1
        if profile["missing_i386_enable_archs"]:
            print(
                "ERROR: I386_ONLY_MODULES missing 'ENABLE_ARCHS = i386' in Makefile.in: "
                f"{profile['missing_i386_enable_archs']}",
                file=sys.stderr,
            )
            return 1
        print(
            f"OK: {len(profile['keep_modules'])}/{profile['total_modules']} modules kept "
            f"({len(profile['i386_only_modules'])} i386-only), "
            f"{len(profile['disabled_modules']) + len(profile['win16_modules'])} cut "
            f"(0 dangling IMPORTS, 0 dangling .spec forwarders)"
        )
        return 0
    if args.command == "flags":
        for flag in profile["extra_configure_flags"]:
            print(flag)
        for name in profile["disabled_names"]:
            print(f"--disable-{name}")
        return 0
    if args.json:
        print(json.dumps(profile, indent=2))
        return 0

    total = profile["total_modules"]
    cut_total = len(profile["win16_modules"]) + len(profile["disabled_modules"])
    print(f"Wine modules total:      {total} ({profile['total_dlls']} dlls + {profile['total_programs']} programs)")
    print(f"  Win16/VxD cut:         {len(profile['win16_modules'])} (--disable-win16)")
    print(
        f"  Explicitly disabled:   {len(profile['disabled_modules'])} "
        f"({len(profile['disabled_dlls'])} dlls + {len(profile['disabled_programs'])} programs)"
    )
    print(f"  Total CUT:             {cut_total} / {total} ({cut_total / total * 100:.1f}%)")
    print(
        f"  Total KEPT:            {len(profile['keep_modules'])} "
        f"({len(profile['kept_dlls'])} dlls + {len(profile['kept_programs'])} programs)"
    )
    print(f"Unix libraries kept:     {len(profile['kept_unixlibs'])} / {profile['total_unixlibs']}")
    print(
        f"Effective source size:   {profile['total_src_bytes'] / 1024 / 1024:.1f} MB -> "
        f"{profile['kept_src_bytes'] / 1024 / 1024:.1f} MB "
        f"(cut {profile['cut_src_bytes'] / 1024 / 1024:.1f} MB / "
        f"{profile['cut_src_bytes'] / profile['total_src_bytes'] * 100:.1f}%)"
    )
    print(f"Auto-pulled via IMPORTS: {len(profile['pulled_by_imports'])}")
    for mod, by in profile["pulled_by_imports"].items():
        print(f"  {mod} <- {by}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
