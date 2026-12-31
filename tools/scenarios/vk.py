"""Windows Virtual-Key (VK_*) code mapping for cross-platform scenario inputs."""

from __future__ import annotations

from . import ScenarioSchemaError

# Standard Win32 virtual key codes (winuser.h).
NAME_TO_VK: dict[str, int] = {
    "BACKSPACE": 0x08,
    "BACK": 0x08,
    "TAB": 0x09,
    "CLEAR": 0x0C,
    "ENTER": 0x0D,
    "RETURN": 0x0D,
    "SHIFT": 0x10,
    "CTRL": 0x11,
    "CONTROL": 0x11,
    "ALT": 0x12,
    "MENU": 0x12,
    "PAUSE": 0x13,
    "CAPSLOCK": 0x14,
    "CAPS_LOCK": 0x14,
    "ESC": 0x1B,
    "ESCAPE": 0x1B,
    "SPACE": 0x20,
    "SPACEBAR": 0x20,
    "PAGE_UP": 0x21,
    "PAGEUP": 0x21,
    "PRIOR": 0x21,
    "PAGE_DOWN": 0x22,
    "PAGEDOWN": 0x22,
    "NEXT": 0x22,
    "END": 0x23,
    "HOME": 0x24,
    "LEFT": 0x25,
    "UP": 0x26,
    "RIGHT": 0x27,
    "DOWN": 0x28,
    "SELECT": 0x29,
    "PRINT": 0x2A,
    "SNAPSHOT": 0x2C,
    "PRINT_SCREEN": 0x2C,
    "INSERT": 0x2D,
    "INS": 0x2D,
    "DELETE": 0x2E,
    "DEL": 0x2E,
    "LWIN": 0x5B,
    "RWIN": 0x5C,
    "APPS": 0x5D,
    "NUMPAD0": 0x60,
    "NUMPAD1": 0x61,
    "NUMPAD2": 0x62,
    "NUMPAD3": 0x63,
    "NUMPAD4": 0x64,
    "NUMPAD5": 0x65,
    "NUMPAD6": 0x66,
    "NUMPAD7": 0x67,
    "NUMPAD8": 0x68,
    "NUMPAD9": 0x69,
    "MULTIPLY": 0x6A,
    "ADD": 0x6B,
    "SEPARATOR": 0x6C,
    "SUBTRACT": 0x6D,
    "DECIMAL": 0x6E,
    "DIVIDE": 0x6F,
    "NUMLOCK": 0x90,
    "SCROLL": 0x91,
    "LSHIFT": 0xA0,
    "RSHIFT": 0xA1,
    "LCTRL": 0xA2,
    "LCONTROL": 0xA2,
    "RCTRL": 0xA3,
    "RCONTROL": 0xA3,
    "LALT": 0xA4,
    "LMENU": 0xA4,
    "RALT": 0xA5,
    "RMENU": 0xA5,
    "SEMICOLON": 0xBA,
    "OEM_1": 0xBA,
    "PLUS": 0xBB,
    "OEM_PLUS": 0xBB,
    "COMMA": 0xBC,
    "OEM_COMMA": 0xBC,
    "MINUS": 0xBD,
    "OEM_MINUS": 0xBD,
    "PERIOD": 0xBE,
    "OEM_PERIOD": 0xBE,
    "SLASH": 0xBF,
    "OEM_2": 0xBF,
    "GRAVE": 0xC0,
    "OEM_3": 0xC0,
    "LBRACKET": 0xDB,
    "OEM_4": 0xDB,
    "BACKSLASH": 0xDC,
    "OEM_5": 0xDC,
    "RBRACKET": 0xDD,
    "OEM_6": 0xDD,
    "QUOTE": 0xDE,
    "OEM_7": 0xDE,
}

for _digit in range(10):
    NAME_TO_VK[str(_digit)] = 0x30 + _digit
for _idx, _ch in enumerate("ABCDEFGHIJKLMNOPQRSTUVWXYZ"):
    NAME_TO_VK[_ch] = 0x41 + _idx
for _fn in range(1, 25):
    NAME_TO_VK[f"F{_fn}"] = 0x70 + (_fn - 1)

# Canonical reverse map preferring clean short names.
_CANONICAL_PREFERRED: dict[int, str] = {
    0x08: "BACKSPACE",
    0x09: "TAB",
    0x0D: "ENTER",
    0x10: "SHIFT",
    0x11: "CTRL",
    0x12: "ALT",
    0x1B: "ESC",
    0x20: "SPACE",
    0x21: "PAGE_UP",
    0x22: "PAGE_DOWN",
    0x23: "END",
    0x24: "HOME",
    0x25: "LEFT",
    0x26: "UP",
    0x27: "RIGHT",
    0x28: "DOWN",
    0x2D: "INSERT",
    0x2E: "DELETE",
    0xA0: "LSHIFT",
    0xA1: "RSHIFT",
    0xA2: "LCTRL",
    0xA3: "RCTRL",
    0xA4: "LALT",
    0xA5: "RALT",
}

VK_TO_NAME: dict[int, str] = {}
for _name, _code in NAME_TO_VK.items():
    VK_TO_NAME.setdefault(_code, _name)
VK_TO_NAME.update(_CANONICAL_PREFERRED)


def validate_vk(code: int) -> int:
    if isinstance(code, bool) or not isinstance(code, int) or not (1 <= code <= 254):
        raise ScenarioSchemaError(f"Windows VK code must be an integer in 1..254, got {code!r}")
    return code


def parse_vk(key: str | int) -> int:
    """Convert a key name (e.g. 'SPACE', 'ESC', 'VK_RETURN', 'A') or int to a Win32 VK integer."""
    if isinstance(key, int) and not isinstance(key, bool):
        return validate_vk(key)
    if not isinstance(key, str) or not key.strip():
        raise ScenarioSchemaError(f"Invalid key specifier: {key!r}")
    norm = key.strip().upper()
    if norm.startswith("VK_"):
        norm = norm[3:]
    if norm in NAME_TO_VK:
        return NAME_TO_VK[norm]
    if norm.startswith("0X"):
        try:
            return validate_vk(int(norm, 16))
        except ValueError as exc:
            raise ScenarioSchemaError(f"Invalid hex VK code: {key!r}") from exc
    raise ScenarioSchemaError(f"Unknown Windows virtual key name: {key!r}")


def vk_name(code: int) -> str:
    """Return canonical readable name for a VK integer, or hex string if unnamed."""
    validate_vk(code)
    return VK_TO_NAME.get(code, f"0x{code:02X}")
