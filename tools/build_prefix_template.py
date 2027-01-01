"""Generate, sanitize, and verify Umeshu's shared ARM64 Wine prefix template.

Umeshu builds a pruned headless Linux x86_64+i386 Wine from the same pinned
`upstream/wine` revision in CI, runs `wineboot --init` + `wineserver -w` once to
populate all COM/DirectShow/MediaFoundation/Shell32/Wow6432Node registrations,
and uses this script to:

1. `flags`: emit headless Linux x86_64+i386 `configure` flags derived from
   `tools/wine_prune.py` (disabling Android-only drivers and desktop host libs
   while keeping every PE DLL that `wine.inf` registers).
2. `sanitize`: adapt the generated prefix for ARM64+WoW64+ARM64EC
   (`xtajit.dll`, `xtajit64.dll`, `wowarmhw.dll`, `ProgramFilesDir (Arm)`,
   `VCRuntime\\arm64`, `PROCESSOR_ARCHITECTURE=ARM64`), disable unneeded desktop background services
   (synchronized with `crates/umeshu-host/src/wine_registry.rs`), strip CI host user artifacts
   and duplicate PE/NLS/WinMD binaries, and pack a deterministic `.tar.xz`.
3. `verify`: validate the resulting template archive before Android and macOS
   packaging. Each package supplies its own drivers and PE modules.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import io
import json
import lzma
from pathlib import Path
import re
import shutil
import sys
import tarfile
import tempfile

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import wine_prune  # noqa: E402

# Synchronized with `crates/umeshu-host/src/wine_registry.rs`.
# Services safe to disable (`Start = dword:00000004`) for Android visual novel
# and 2D/3D game workloads. Essential services (`MountMgr`, `RpcSs`, `nsiproxy`)
# are intentionally NOT listed.
DISABLED_DESKTOP_SERVICES: tuple[str, ...] = (
    "EventLog",
    "BITS",
    "HTTP",
    "MSIServer",
    "Spooler",
    "StiSvc",
    "SamSs",
    "scardsvr",
    "NDIS",
    "PlugPlay",
    "winebus",
    "winebth",
    "winehid",
    "wineusb",
    "winexinput",
)

RUN_KEY_PATH = r"Software\Microsoft\Windows\CurrentVersion\Run"
WINEMENUBUILDER_VALUE = "winemenubuilder"

# The host restores PE modules, WinSxS, NLS and WinMD from target Wine.
STRIPPED_SYSTEM_EXTS: frozenset[str] = frozenset({
    ".dll",
    ".exe",
    ".drv",
    ".ocx",
    ".cpl",
    ".sys",
    ".acm",
    ".ax",
    ".ds",
    ".scr",
    ".tsp",
    ".tlb",
    ".nls",
    ".winmd",
    ".vxd",
})

# Additional configure flags for the headless Linux x86_64+i386 Wine build used
# solely to run `wineboot --init` in CI.
HEADLESS_EXTRA_FLAGS: tuple[str, ...] = (
    "--with-umeshu-media",
    "--without-ffmpeg",
    "--without-vulkan",
    "--disable-tests",
    "--disable-wineandroid.drv",
    "--disable-wineaaudio.drv",
    "--disable-xtajit64",
)

# Deterministic archive timestamp (2026-01-01T00:00:00Z).
FIXED_MTIME = 1767225600

TEMPLATE_MANIFEST = "template.json"
SHARED_METADATA = {"schema_version": 1, "arch": "arm64", "wow64": True}
DRIVER_KEY = r"Software\Wine\Drivers"
USER_TOKEN = "__UMESHU_WINE_USER__"

SECTION_HEADER_RE = re.compile(r"^\[(.+)\](?:\s+(-?\d+)(?:\s+.*)?|\s*)$")


def escape_wine_str(text: str) -> str:
    """Escape a string using Wine's 7-bit ASCII registry syntax (server/unicode.c)."""
    out: list[str] = []
    raw_u16 = text.encode("utf-16-le")
    for idx in range(0, len(raw_u16), 2):
        code = int.from_bytes(raw_u16[idx : idx + 2], "little")
        if code == 0x5C:  # backslash
            out.append("\\\\")
        elif code == 0x22:  # quote
            out.append('\\"')
        elif code == 0x0A:
            out.append("\\n")
        elif code == 0x0D:
            out.append("\\r")
        elif code == 0x09:
            out.append("\\t")
        elif code == 0x00:
            out.append("\\0")
        elif 0x20 <= code <= 0x7E:
            out.append(chr(code))
        else:
            out.append(f"\\x{code:04x}")
    return "".join(out)


def unescape_wine_str(token: str) -> str:
    """Decode an escaped Wine registry string (without enclosing quotes)."""
    units: list[int] = []
    i = 0
    n = len(token)
    while i < n:
        ch = token[i]
        if ch == "\\" and i + 1 < n:
            nxt = token[i + 1]
            if nxt == "x":
                i += 2
                hex_digits = []
                while i < n and len(hex_digits) < 4 and token[i] in "0123456789abcdefABCDEF":
                    hex_digits.append(token[i])
                    i += 1
                if hex_digits:
                    units.append(int("".join(hex_digits), 16))
                continue
            mapping = {
                "\\": 0x5C,
                '"': 0x22,
                "a": 0x07,
                "b": 0x08,
                "e": 0x1B,
                "f": 0x0C,
                "n": 0x0A,
                "r": 0x0D,
                "t": 0x09,
                "v": 0x0B,
                "0": 0x00,
            }
            units.append(mapping.get(nxt, ord(nxt)))
            i += 2
        else:
            for b_idx in range(0, len(ch.encode("utf-16-le")), 2):
                units.append(int.from_bytes(ch.encode("utf-16-le")[b_idx : b_idx + 2], "little"))
            i += 1
    raw = b"".join(u.to_bytes(2, "little") for u in units)
    return raw.decode("utf-16-le", errors="surrogatepass")


def encode_wine_path(path: str) -> str:
    """Encode a registry key path for Wine `[section]` headers (`\\` -> `\\\\`)."""
    return escape_wine_str(path)


def normalize_key(path: str) -> str:
    """Canonical lowercase key path with single backslashes."""
    return unescape_wine_str(path).strip("\\").lower()


def _parse_value_name_and_rhs(line: str) -> tuple[str | None, str | None]:
    """Parse a Wine registry value line into `(name, rhs)` or `(None, None)`."""
    stripped = line.lstrip()
    if not stripped or stripped.startswith((";", "#", "[")):
        return None, None
    if stripped.startswith("@="):
        return "@", stripped[2:]
    if stripped.startswith('"'):
        i = 1
        n = len(stripped)
        while i < n:
            if stripped[i] == "\\":
                i += 2
                continue
            if stripped[i] == '"':
                break
            i += 1
        if i >= n:
            return None, None
        raw_name = stripped[1:i]
        rest = stripped[i + 1 :].lstrip()
        if not rest.startswith("="):
            return None, None
        return unescape_wine_str(raw_name), rest[1:]
    return None, None


@dataclass
class RegSection:
    header_line: str
    canonical_path: str
    lines: list[str] = field(default_factory=list)


class WineRegFile:
    """Parser and in-place editor for `WINE REGISTRY Version 2` hive files."""

    def __init__(self, preamble: list[str], sections: list[RegSection]) -> None:
        self.preamble = preamble
        self.sections = sections

    @classmethod
    def parse(cls, text: str) -> "WineRegFile":
        preamble: list[str] = []
        sections: list[RegSection] = []
        current: RegSection | None = None
        for line in text.splitlines():
            m = SECTION_HEADER_RE.match(line)
            if m and not line.startswith((";", "#")):
                raw_path = m.group(1)
                current = RegSection(
                    header_line=line,
                    canonical_path=normalize_key(raw_path),
                    lines=[],
                )
                sections.append(current)
            elif current is None:
                preamble.append(line)
            else:
                current.lines.append(line)
        return cls(preamble=preamble, sections=sections)

    @classmethod
    def load(cls, path: Path) -> "WineRegFile":
        return cls.parse(path.read_text(encoding="utf-8", errors="surrogateescape"))

    def dumps(self) -> str:
        out: list[str] = list(self.preamble)
        for sec in self.sections:
            if out and out[-1] != "":
                out.append("")
            out.append(sec.header_line)
            out.extend(sec.lines)
        while out and out[-1] == "":
            out.pop()
        return "\n".join(out) + "\n"

    def save(self, path: Path) -> None:
        path.write_text(self.dumps(), encoding="utf-8", errors="surrogateescape", newline="\n")

    def _find_section(self, key_path: str) -> RegSection | None:
        target = key_path.strip("\\").lower()
        for sec in self.sections:
            if sec.canonical_path == target:
                return sec
        return None

    def has_section(self, key_path: str) -> bool:
        return self._find_section(key_path) is not None

    def section_paths(self) -> list[str]:
        return [sec.canonical_path for sec in self.sections]

    def get_raw_value(self, key_path: str, value_name: str) -> str | None:
        sec = self._find_section(key_path)
        if sec is None:
            return None
        want = "@" if value_name == "@" else value_name.lower()
        i = 0
        while i < len(sec.lines):
            line = sec.lines[i]
            parsed_name, rhs = _parse_value_name_and_rhs(line)
            end = i
            while end < len(sec.lines) and sec.lines[end].endswith("\\"):
                end += 1
            if parsed_name is not None:
                got = "@" if parsed_name == "@" else parsed_name.lower()
                if got == want:
                    if end == i:
                        return rhs
                    joined = [rhs or ""]
                    for cont in sec.lines[i + 1 : end + 1]:
                        joined.append(cont)
                    return "\n".join(joined)
            i = end + 1
        return None

    def set_raw_value(self, key_path: str, value_name: str, raw_rhs: str) -> None:
        sec = self._find_section(key_path)
        formatted_name = "@" if value_name == "@" else f'"{escape_wine_str(value_name)}"'
        new_line = f"{formatted_name}={raw_rhs}"

        if sec is None:
            encoded = encode_wine_path(key_path.strip("\\"))
            sec = RegSection(
                header_line=f"[{encoded}] 0",
                canonical_path=key_path.strip("\\").lower(),
                lines=[new_line],
            )
            self.sections.append(sec)
            return

        want = "@" if value_name == "@" else value_name.lower()
        new_lines: list[str] = []
        replaced = False
        i = 0
        while i < len(sec.lines):
            line = sec.lines[i]
            parsed_name, _ = _parse_value_name_and_rhs(line)
            end = i
            while end < len(sec.lines) and sec.lines[end].endswith("\\"):
                end += 1
            if parsed_name is not None:
                got = "@" if parsed_name == "@" else parsed_name.lower()
                if got == want:
                    if not replaced:
                        new_lines.append(new_line)
                        replaced = True
                    i = end + 1
                    continue
            new_lines.extend(sec.lines[i : end + 1])
            i = end + 1

        if not replaced:
            # Insert before trailing blank lines so formatting stays clean.
            insert_at = len(new_lines)
            while insert_at > 0 and new_lines[insert_at - 1] == "":
                insert_at -= 1
            new_lines.insert(insert_at, new_line)

        sec.lines = new_lines

    def set_str(self, key_path: str, value_name: str, value: str) -> None:
        self.set_raw_value(key_path, value_name, f'"{escape_wine_str(value)}"')

    def set_dword(self, key_path: str, value_name: str, value: int) -> None:
        self.set_raw_value(key_path, value_name, f"dword:{value & 0xFFFFFFFF:08x}")

    def delete_value(self, key_path: str, value_name: str) -> bool:
        sec = self._find_section(key_path)
        if sec is None:
            return False
        want = "@" if value_name == "@" else value_name.lower()
        new_lines: list[str] = []
        removed = False
        i = 0
        while i < len(sec.lines):
            line = sec.lines[i]
            parsed_name, _ = _parse_value_name_and_rhs(line)
            end = i
            while end < len(sec.lines) and sec.lines[end].endswith("\\"):
                end += 1
            if parsed_name is not None:
                got = "@" if parsed_name == "@" else parsed_name.lower()
                if got == want:
                    removed = True
                    i = end + 1
                    continue
            new_lines.extend(sec.lines[i : end + 1])
            i = end + 1
        sec.lines = new_lines
        return removed

    def delete_section(self, key_path: str) -> bool:
        target = key_path.strip("\\").lower()
        before = len(self.sections)
        self.sections = [s for s in self.sections if s.canonical_path != target]
        return len(self.sections) != before


def patch_system_reg_for_arm64(reg: WineRegFile) -> dict[str, int]:
    """Adapt an x86_64+i386 system.reg for ARM64+WoW64+ARM64EC and prune desktop services."""
    # [CurrentVersionWow64.ntarm64] in upstream/wine/loader/wine.inf.in
    reg.set_str(r"Software\Microsoft\Wow64\x86", "@", "xtajit.dll")
    reg.set_str(r"Software\Microsoft\Wow64\amd64", "@", "xtajit64.dll")
    reg.set_str(r"Software\Microsoft\Wow64\arm", "@", "wowarmhw.dll")

    reg.set_str(r"Software\Microsoft\Windows\CurrentVersion", "ProgramFilesDir (Arm)", r"C:\Program Files (Arm)")
    reg.set_str(
        r"Software\Microsoft\Windows\CurrentVersion",
        "CommonFilesDir (Arm)",
        r"C:\Program Files (Arm)\Common Files",
    )

    # [VCRuntime.ntarm64] in upstream/wine/loader/wine.inf.in
    vc_arm64 = r"Software\Microsoft\VisualStudio\14.0\VC\Runtimes\arm64"
    reg.set_dword(vc_arm64, "Bld", 0x00008D97)
    reg.set_dword(vc_arm64, "Installed", 0x00000001)
    reg.set_dword(vc_arm64, "Major", 0x0000000E)
    reg.set_dword(vc_arm64, "Minor", 0x00000033)
    reg.set_dword(vc_arm64, "Rbld", 0x00000000)
    reg.set_str(vc_arm64, "Version", "14.51.36247.00")

    # Actual Wine hives use ControlSet001. CurrentControlSet is an alias.
    for control in ("CurrentControlSet", "ControlSet001"):
        base = rf"System\{control}"
        env = base + r"\Control\Session Manager\Environment"
        if reg.has_section(env) or control == "CurrentControlSet":
            reg.set_str(env, "PROCESSOR_ARCHITECTURE", "ARM64")
            for name in ("PROCESSOR_IDENTIFIER", "PROCESSOR_LEVEL", "PROCESSOR_REVISION", "NUMBER_OF_PROCESSORS"):
                reg.delete_value(env, name)
        reg.delete_value(base + r"\Control\ComputerName\ComputerName", "ComputerName")
        for name in ("Hostname", "Domain"):
            reg.delete_value(base + r"\Services\Tcpip\Parameters", name)
    reg.delete_value(r"Software\Microsoft\Cryptography", "MachineGuid")
    reg.delete_section(r"System\MountedDevices")

    # Prune desktop background services that exist in the hive
    disabled_count = 0
    for svc in DISABLED_DESKTOP_SERVICES:
        for base in (r"System\CurrentControlSet\Services", r"System\ControlSet001\Services"):
            key = f"{base}\\{svc}"
            if reg.has_section(key):
                reg.set_dword(key, "Start", 4)
                disabled_count += 1

    removed_run = sum(reg.delete_value(key, WINEMENUBUILDER_VALUE) for key in (RUN_KEY_PATH, RUN_KEY_PATH + "Services"))
    return {"disabled_services": disabled_count, "removed_run_entries": removed_run}


def _portable_hive(reg: WineRegFile) -> bytes:
    """Drop host font locations and defer Windows profile names to the clone."""
    for sec in reg.sections:
        sec.lines = [line for line in sec.lines if r'z:\\' not in line.lower()]
    text = re.sub(r'(?i)(C:\\\\users\\\\)(?!Public\b|Default\b)[^"\\]+',
                  lambda m: m.group(1) + USER_TOKEN, reg.dumps())
    return text.encode("utf-8", errors="surrogateescape")


def _should_skip_drive_c_rel(rel_parts: tuple[str, ...]) -> bool:
    """Return True if a relative path inside `drive_c/` should be omitted from the template."""
    if not rel_parts:
        return True
    lower = tuple(p.lower() for p in rel_parts)

    # Strip CI runner's user profile (keep only drive_c/users/Public).
    if lower[0] == "users" and len(lower) >= 2 and lower[1] != "public":
        return True

    # All binaries, including WinSxS, must come from the target Wine build.
    # The host reconstructs side-by-side assemblies from the saved manifests.
    if Path(lower[-1]).suffix in STRIPPED_SYSTEM_EXTS:
        return True

    return False


def _add_file_to_tar(tf: tarfile.TarFile, arcname: str, data: bytes) -> None:
    info = tarfile.TarInfo(name=arcname)
    info.size = len(data)
    info.mtime = FIXED_MTIME
    info.mode = 0o644
    info.uid = 0
    info.gid = 0
    info.uname = ""
    info.gname = ""
    tf.addfile(info, io.BytesIO(data))


def sanitize_prefix(raw_prefix: Path, out_tar: Path) -> dict[str, int]:
    """Sanitize a freshly initialized Wine prefix into a deterministic `.tar.xz` template."""
    raw_prefix = raw_prefix.resolve()
    for hive in ("system.reg", "user.reg", "userdef.reg"):
        if not (raw_prefix / hive).is_file():
            raise RuntimeError(f"Raw prefix is missing required hive: {raw_prefix / hive}")

    system_reg = WineRegFile.load(raw_prefix / "system.reg")
    user_reg = WineRegFile.load(raw_prefix / "user.reg")
    userdef_reg = WineRegFile.load(raw_prefix / "userdef.reg")

    sys_stats = patch_system_reg_for_arm64(system_reg)
    user_reg.delete_section(DRIVER_KEY)
    user_reg.delete_section("Volatile Environment")
    user_reg.delete_section(r"Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders")
    userdef_reg.delete_section("Volatile Environment")

    entries: list[tuple[str, bytes]] = [
        (TEMPLATE_MANIFEST, json.dumps(SHARED_METADATA, sort_keys=True).encode() + b"\n"),
        ("system.reg", _portable_hive(system_reg)),
        ("user.reg", _portable_hive(user_reg)),
        ("userdef.reg", _portable_hive(userdef_reg)),
    ]

    drive_c = raw_prefix / "drive_c"
    if drive_c.is_dir():
        for path in sorted(drive_c.rglob("*")):
            if path.is_symlink() or not path.is_file():
                continue
            rel = path.relative_to(drive_c)
            if _should_skip_drive_c_rel(rel.parts):
                continue
            arcname = "drive_c/" + rel.as_posix()
            data = path.read_bytes()
            if arcname.startswith("drive_c/windows/winsxs/manifests/amd64_"):
                arcname = arcname.replace("/amd64_", "/arm64_")
                data = data.replace(b'processorArchitecture="amd64"', b'processorArchitecture="arm64"')
            entries.append((arcname, data))

    entries.sort(key=lambda item: item[0])
    out_tar = out_tar.resolve()
    out_tar.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.NamedTemporaryFile(dir=out_tar.parent, prefix=".tpl-", suffix=".tar.xz", delete=False) as tmp:
        tmp_path = Path(tmp.name)

    try:
        with lzma.open(tmp_path, "wb", preset=9) as xz_fh:
            with tarfile.open(fileobj=xz_fh, mode="w") as tf:
                for arcname, data in entries:
                    _add_file_to_tar(tf, arcname, data)
        shutil.move(str(tmp_path), str(out_tar))
    finally:
        if tmp_path.exists():
            tmp_path.unlink()

    raw_bytes = sum(len(data) for _, data in entries)
    compressed_bytes = out_tar.stat().st_size
    return {
        "files": len(entries),
        "raw_bytes": raw_bytes,
        "compressed_bytes": compressed_bytes,
        **sys_stats,
    }


def _read_template(tar_path: Path) -> dict[str, bytes]:
    if not tar_path.is_file():
        raise RuntimeError(f"Template archive not found: {tar_path}")
    files: dict[str, bytes] = {}
    seen: set[str] = set()
    with tarfile.open(tar_path, "r:*") as tf:
        for member in tf:
            rel = member.name
            if (not member.isfile() or "\\" in rel or ":" in rel
                    or any(part in ("", ".", "..") for part in rel.split("/"))
                    or rel.casefold() in seen
                    or (rel not in (TEMPLATE_MANIFEST, "user.reg", "userdef.reg", "system.reg")
                        and not rel.startswith("drive_c/"))):
                raise RuntimeError(f"Unexpected prefix template entry: {rel}")
            seen.add(rel.casefold())
            fh = tf.extractfile(member)
            if fh is not None:
                files[rel] = fh.read()
    return files


def _verify_files(files: dict[str, bytes]) -> dict[str, int]:
    if json.loads(files.get(TEMPLATE_MANIFEST, b"{}")) != SHARED_METADATA:
        raise RuntimeError("Expected shared ARM64 prefix template schema 1")
    for required in ("system.reg", "user.reg", "userdef.reg"):
        if required not in files or not files[required]:
            raise RuntimeError(f"Template missing required file: {required}")

    for rel in files:
        parts = tuple(p.lower() for p in Path(rel).parts)
        if not parts:
            continue
        if parts[0] in ("dosdevices", ".wineserver") or rel == ".update-timestamp":
            raise RuntimeError(f"Template must not include runtime-specific path: {rel}")
        if len(parts) >= 3 and parts[0] == "drive_c" and parts[1] == "users" and parts[2] != "public":
            raise RuntimeError(f"Template leaked CI user profile file: {rel}")
        if Path(rel).suffix.lower() in STRIPPED_SYSTEM_EXTS or files[rel].startswith(b"MZ"):
            raise RuntimeError(f"Template still contains runtime binary: {rel}")
        if rel.endswith(".manifest") and ("amd64_" in rel or b'processorArchitecture="amd64"' in files[rel]):
            raise RuntimeError(f"Template still contains a build-host assembly: {rel}")
        if rel.endswith(".reg"):
            if not files[rel].startswith(b"WINE REGISTRY Version 2") or b"#arch=win64" not in files[rel][:512]:
                raise RuntimeError(f"Invalid Wine registry hive: {rel}")
            if rb'z:\\' in files[rel].lower():
                raise RuntimeError(f"Absolute host path found in {rel}")

    sys_text = files["system.reg"].decode("utf-8", errors="surrogateescape")
    sys_reg = WineRegFile.parse(sys_text)
    expected_sys = (
        (r"Software\Microsoft\Wow64\x86", "@", '"xtajit.dll"'),
        (r"Software\Microsoft\Wow64\amd64", "@", '"xtajit64.dll"'),
        (r"Software\Microsoft\Wow64\arm", "@", '"wowarmhw.dll"'),
        (r"Software\Microsoft\Windows\CurrentVersion", "ProgramFilesDir (Arm)", r'"C:\\Program Files (Arm)"'),
        (
            r"Software\Microsoft\Windows\CurrentVersion",
            "CommonFilesDir (Arm)",
            r'"C:\\Program Files (Arm)\\Common Files"',
        ),
        (r"Software\Microsoft\VisualStudio\14.0\VC\Runtimes\arm64", "Installed", "dword:00000001"),
        (r"System\CurrentControlSet\Control\Session Manager\Environment", "PROCESSOR_ARCHITECTURE", '"ARM64"'),
    )
    for key, name, expected in expected_sys:
        got = sys_reg.get_raw_value(key, name)
        if got != expected:
            raise RuntimeError(f"system.reg [{key}] {name}: expected {expected!r}, got {got!r}")

    if any(sys_reg.get_raw_value(key, WINEMENUBUILDER_VALUE) is not None for key in (RUN_KEY_PATH, RUN_KEY_PATH + "Services")):
        raise RuntimeError("system.reg still contains winemenubuilder in Run key")

    disabled_verified = 0
    for svc in DISABLED_DESKTOP_SERVICES:
        for base in (r"System\CurrentControlSet\Services", r"System\ControlSet001\Services"):
            key = f"{base}\\{svc}"
            if sys_reg.has_section(key):
                got = sys_reg.get_raw_value(key, "Start")
                if got != "dword:00000004":
                    raise RuntimeError(f"Service {key} not disabled (Start={got!r})")
                disabled_verified += 1
    if disabled_verified == 0:
        raise RuntimeError("No disabled desktop services found in system.reg (incomplete prefix?)")

    sec_paths = sys_reg.section_paths()
    clsid_64 = sum(1 for p in sec_paths if p.startswith(r"software\classes\clsid\{"))
    clsid_32 = sum(1 for p in sec_paths if p.startswith(r"software\classes\wow6432node\clsid\{"))
    if clsid_64 == 0:
        raise RuntimeError("system.reg has no 64-bit CLSID registrations (RegisterDllsSection failed?)")
    if clsid_32 == 0:
        raise RuntimeError("system.reg has no 32-bit Wow6432Node CLSID registrations (Wow64Install failed?)")

    user_reg = WineRegFile.parse(files["user.reg"].decode("utf-8", errors="surrogateescape"))
    if user_reg.has_section(DRIVER_KEY):
        raise RuntimeError("Shared user.reg must not select a platform driver")
    if user_reg.has_section("Volatile Environment"):
        raise RuntimeError("user.reg still contains Volatile Environment")
    if user_reg.has_section(r"Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders"):
        raise RuntimeError("user.reg still contains host-specific Shell Folders")

    return {
        "files": len(files),
        "disabled_services": disabled_verified,
        "clsid_64": clsid_64,
        "clsid_32": clsid_32,
    }


def verify_template(tar_path: Path) -> dict[str, int]:
    """Check the neutral archive before passing it to either packaging job."""
    return _verify_files(_read_template(tar_path))


def package_files(tar_path: Path, platform: str) -> dict[str, bytes]:
    """Materialize the same template with platform-local driver defaults."""
    if platform not in ("android", "macos"):
        raise ValueError(f"Unknown prefix platform: {platform}")
    files = _read_template(tar_path)
    _verify_files(files)
    if platform == "android":
        user = WineRegFile.parse(files["user.reg"].decode("utf-8", errors="surrogateescape"))
        user.set_str(DRIVER_KEY, "Graphics", "android")
        user.set_str(DRIVER_KEY, "Audio", "aaudio")
        files["user.reg"] = user.dumps().encode("utf-8", errors="surrogateescape")
    files[TEMPLATE_MANIFEST] = json.dumps({**SHARED_METADATA, "platform": platform}, sort_keys=True).encode() + b"\n"
    return files


def headless_configure_flags() -> list[str]:
    """Compute configure flags for the headless Linux x86_64+i386 Wine template builder."""
    profile = wine_prune.resolve_profile()
    flags: list[str] = list(profile["extra_configure_flags"])
    seen = set(flags)
    for flag in HEADLESS_EXTRA_FLAGS:
        if flag not in seen:
            flags.append(flag)
            seen.add(flag)
    for name in profile["disabled_names"]:
        flag = f"--disable-{name}"
        if flag not in seen:
            flags.append(flag)
            seen.add(flag)
    return flags


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("flags", help="print headless Linux x86_64+i386 Wine configure flags one per line")

    p_san = sub.add_parser("sanitize", help="sanitize a raw Wine prefix into a shared ARM64 template .tar.xz")
    p_san.add_argument("raw_prefix", type=Path, help="path to initialized WINEPREFIX directory")
    p_san.add_argument("--out", type=Path, required=True, help="output .tar.xz path")

    p_ver = sub.add_parser("verify", help="verify a generated prefix template .tar.xz")
    p_ver.add_argument("template_tar", type=Path, help="path to prefix-template.tar.xz")

    args = parser.parse_args()
    if args.command == "flags":
        for flag in headless_configure_flags():
            print(flag)
        return 0
    if args.command == "sanitize":
        stats = sanitize_prefix(args.raw_prefix, args.out)
        print(
            f"Sanitized prefix template -> {args.out} "
            f"({stats['files']} files, {stats['raw_bytes'] / 1024:.1f} KiB raw, "
            f"{stats['compressed_bytes'] / 1024:.1f} KiB compressed, "
            f"{stats['disabled_services']} services disabled)"
        )
        return 0
    if args.command == "verify":
        info = verify_template(args.template_tar)
        print(
            f"OK: {args.template_tar} ({info['files']} files, "
            f"{info['clsid_64']} 64-bit CLSIDs, {info['clsid_32']} 32-bit CLSIDs, "
            f"{info['disabled_services']} services disabled)"
        )
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
