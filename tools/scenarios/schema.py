"""Scenario, private game manifest, and fixture schema validation."""

from __future__ import annotations

import json
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from . import SCHEMA_VERSION, ScenarioBlockedError, ScenarioSchemaError
from .diagnostics import VALID_COVERAGES
from .vk import parse_vk

REPO_ROOT = Path(__file__).resolve().parents[2]

KNOWN_STEP_KEYS = frozenset(
    {
        # Inputs
        "click",
        "move",
        "mouse_down",
        "mouse_up",
        "key",
        "key_down",
        "key_up",
        "text",
        # Waits & visual/log/stats checks
        "wait_output",
        "wait_event",
        "wait_pixel",
        "wait_pixels",
        "wait_region",
        "wait_image",
        "wait_change",
        "wait_motion",
        "wait_stable",
        "wait_stats",
        "sleep",
        "wait_ms",
        # Evidence & lifecycle
        "capture",
        "stats",
        "assert_audio",
        "stop",
        "relaunch",
        "assert_exit",
    }
)

STEP_META_KEYS = frozenset({"label", "name", "timeout_ms", "checkpoint", "note"})

PUBLIC_FIXTURES: dict[str, dict[str, Any]] = {
    "wgl_probe_x86": {
        "game_dir": "target/wgl-probe/i686",
        "exe": "wgl.exe",
        "requires_runtime": True,
        "arch": "x86",
    },
    "wgl_probe_x64": {
        "game_dir": "target/wgl-probe/x86_64",
        "exe": "wgl.exe",
        "requires_runtime": True,
        "arch": "x64",
    },
    "audio_probe_x86": {
        "game_dir": "target/diagnostic-probe/audio-i686",
        "exe": "audio.exe",
        "requires_runtime": True,
        "arch": "x86",
    },
    "audio_probe_x64": {
        "game_dir": "target/diagnostic-probe/audio-x86_64",
        "exe": "audio.exe",
        "requires_runtime": True,
        "arch": "x64",
    },
    "dxvk_mixed_wsi": {
        "game_dir": "target/dxvk-probe",
        "exe": "wsi_launcher_x64.exe",
        "requires_runtime": True,
        "arch": "x64",
    },
    "gdi_probe_x86": {
        "game_dir": "tests/gdi-probe",
        "exe": "gdi_probe_x86.exe",
        "mock_mode": "gdi_probe",
        "arch": "x86",
    },
    "gdi_probe_x64": {
        "game_dir": "tests/gdi-probe",
        "exe": "gdi_probe_x64.exe",
        "mock_mode": "gdi_probe",
        "arch": "x64",
    },
    "mock_vn_story": {
        "game_dir": "tests/scenarios/fixtures/mock_vn_story",
        "exe": "vn_story.exe",
        "mock_mode": "vn_story",
        "virtual": True,
    },
    "mock_animated": {
        "game_dir": "tests/scenarios/fixtures/mock_animated",
        "exe": "animated.exe",
        "mock_mode": "animated",
        "virtual": True,
    },
    "story_probe_x86": {
        "game_dir": "target/story-probe/i686",
        "exe": "story.exe",
        "arch": "x86",
        "requires_runtime": True,
    },
    "story_probe_x64": {
        "game_dir": "target/story-probe/x86_64",
        "exe": "story.exe",
        "arch": "x64",
        "requires_runtime": True,
    },
    "missing_dll_x86": {
        "game_dir": "target/diagnostic-probe/i686",
        "exe": "missing.exe",
        "arch": "x86",
        "requires_runtime": True,
    },
    "missing_dll_x64": {
        "game_dir": "target/diagnostic-probe/x86_64",
        "exe": "missing.exe",
        "arch": "x64",
        "requires_runtime": True,
    },
    "mock_missing_dll": {
        "game_dir": "tests/scenarios/fixtures/mock_missing_dll",
        "exe": "game.exe",
        "mock_mode": "missing_dll",
        "virtual": True,
    },
}

_SAFE_ID_RE = re.compile(r"^[a-zA-Z0-9._-]{1,80}$")


@dataclass
class ResolvedTarget:
    """Resolved game directory and executable for a scenario run."""

    fixture_or_key: str
    game_dir: Path
    exe: str
    args: list[str] = field(default_factory=list)
    settings: dict[str, Any] = field(default_factory=dict)
    seed_dir: Path | None = None
    mock_mode: str | None = None
    virtual: bool = False
    version: str | None = None
    patch_sha256: str | None = None


def _check_xy(val: Any, context: str) -> tuple[int, int]:
    if not (isinstance(val, list) and len(val) == 2 and all(isinstance(v, int) and not isinstance(v, bool) for v in val)):
        raise ScenarioSchemaError(f"{context}: expected [x, y] integer pair, got {val!r}")
    if val[0] < 0 or val[1] < 0:
        raise ScenarioSchemaError(f"{context}: coordinates must be non-negative, got {val!r}")
    return (val[0], val[1])


def _check_rgb(val: Any, context: str) -> tuple[int, int, int]:
    if not (
        isinstance(val, list)
        and len(val) == 3
        and all(isinstance(v, int) and not isinstance(v, bool) and 0 <= v <= 255 for v in val)
    ):
        raise ScenarioSchemaError(f"{context}: expected [r, g, b] in 0..255, got {val!r}")
    return (val[0], val[1], val[2])


def _check_rect(val: Any, context: str) -> tuple[int, int, int, int]:
    if not (isinstance(val, list) and len(val) == 4 and all(isinstance(v, int) and not isinstance(v, bool) for v in val)):
        raise ScenarioSchemaError(f"{context}: expected [x, y, w, h] integers, got {val!r}")
    if val[0] < 0 or val[1] < 0 or val[2] <= 0 or val[3] <= 0:
        raise ScenarioSchemaError(f"{context}: rect requires x>=0, y>=0, w>0, h>0, got {val!r}")
    return (val[0], val[1], val[2], val[3])


def _check_exclude_rects(val: Any, context: str) -> list[tuple[int, int, int, int]]:
    if val is None:
        return []
    if not isinstance(val, list):
        raise ScenarioSchemaError(f"{context}: exclude_rects must be a list of [x, y, w, h]")
    return [_check_rect(r, f"{context}.exclude_rects[{i}]") for i, r in enumerate(val)]


_DETAIL_PREDICATE_OPS = frozenset({"eq", "ne", "gt", "gte", "lt", "lte", "in", "not_in"})


def _validate_event_matcher(matcher: Any, ctx: str) -> None:
    if not isinstance(matcher, dict) or not matcher:
        raise ScenarioSchemaError(f"{ctx}: event matcher must be a non-empty object")
    if "details" in matcher:
        details = matcher["details"]
        if not isinstance(details, dict):
            raise ScenarioSchemaError(f"{ctx}.details: expected object")
        for key, val in details.items():
            if not isinstance(key, str) or not key:
                raise ScenarioSchemaError(f"{ctx}.details: detail keys must be non-empty strings")
            if isinstance(val, dict) and val and set(val.keys()).issubset(_DETAIL_PREDICATE_OPS):
                for op in ("gt", "gte", "lt", "lte"):
                    if op in val and (isinstance(val[op], bool) or not isinstance(val[op], (int, float))):
                        raise ScenarioSchemaError(f"{ctx}.details.{key}.{op}: expected number")
                for op in ("in", "not_in"):
                    if op in val and not isinstance(val[op], list):
                        raise ScenarioSchemaError(f"{ctx}.details.{key}.{op}: expected list")
    if "absent_details" in matcher:
        absent = matcher["absent_details"]
        if not isinstance(absent, list) or not all(isinstance(k, str) and k for k in absent):
            raise ScenarioSchemaError(f"{ctx}.absent_details: expected list of non-empty strings")
    if "native_code" in matcher and not isinstance(matcher["native_code"], dict):
        raise ScenarioSchemaError(f"{ctx}.native_code: expected object")


def _validate_assert_exit_diagnostics(diag: Any, ctx: str) -> None:
    if not isinstance(diag, dict):
        raise ScenarioSchemaError(f"{ctx}.diagnostics: expected object")
    if "min_coverage" in diag and diag["min_coverage"] not in VALID_COVERAGES:
        raise ScenarioSchemaError(f"{ctx}.diagnostics.min_coverage: invalid value {diag['min_coverage']!r}")
    if "max_dropped_count" in diag:
        dropped = diag["max_dropped_count"]
        if isinstance(dropped, bool) or not isinstance(dropped, int) or dropped < 0:
            raise ScenarioSchemaError(f"{ctx}.diagnostics.max_dropped_count: expected non-negative int")
    if "primary_details" in diag and not isinstance(diag["primary_details"], dict):
        raise ScenarioSchemaError(f"{ctx}.diagnostics.primary_details: expected object")
    if "primary_absent_details" in diag:
        absent = diag["primary_absent_details"]
        if not isinstance(absent, list) or not all(isinstance(k, str) and k for k in absent):
            raise ScenarioSchemaError(f"{ctx}.diagnostics.primary_absent_details: expected list of non-empty strings")
    for list_key in ("has_events", "forbid_events"):
        if list_key in diag:
            items = diag[list_key]
            if not isinstance(items, list):
                raise ScenarioSchemaError(f"{ctx}.diagnostics.{list_key}: expected list of event matchers")
            for idx, item in enumerate(items):
                _validate_event_matcher(item, f"{ctx}.diagnostics.{list_key}[{idx}]")
    if "forbid_codes" in diag:
        codes = diag["forbid_codes"]
        if not isinstance(codes, list) or not all(isinstance(c, str) and c for c in codes):
            raise ScenarioSchemaError(f"{ctx}.diagnostics.forbid_codes: expected list of non-empty strings")


def extract_step_kind(step: dict[str, Any], idx: int) -> tuple[str, Any]:
    if not isinstance(step, dict):
        raise ScenarioSchemaError(f"Step #{idx} must be a JSON object")
    action_keys = [k for k in step.keys() if k not in STEP_META_KEYS]
    if len(action_keys) != 1:
        raise ScenarioSchemaError(
            f"Step #{idx} must contain exactly one action key (excluding {sorted(STEP_META_KEYS)}), got {action_keys!r}"
        )
    kind = action_keys[0]
    if kind not in KNOWN_STEP_KEYS:
        raise ScenarioSchemaError(f"Step #{idx} has unknown step type {kind!r}")
    return kind, step[kind]


def validate_step(step: dict[str, Any], idx: int) -> None:
    kind, val = extract_step_kind(step, idx)
    ctx = f"step[{idx}].{kind}"
    if "timeout_ms" in step:
        t = step["timeout_ms"]
        if isinstance(t, bool) or not isinstance(t, (int, float)) or t <= 0:
            raise ScenarioSchemaError(f"{ctx}: timeout_ms must be > 0, got {t!r}")

    if kind in ("click", "move", "mouse_down", "mouse_up"):
        if isinstance(val, list):
            _check_xy(val, ctx)
        elif isinstance(val, dict):
            if "xy" in val:
                _check_xy(val["xy"], ctx)
            else:
                _check_xy([val.get("x"), val.get("y")], ctx)
            if "button" in val and val["button"] not in ("left", "right", "middle"):
                raise ScenarioSchemaError(f"{ctx}: unsupported mouse button {val['button']!r}")
        else:
            raise ScenarioSchemaError(f"{ctx}: expected [x, y] or object, got {val!r}")
    elif kind in ("key", "key_down", "key_up"):
        if isinstance(val, dict):
            parse_vk(val.get("code", val.get("key")))
            if "hold_ms" in val and (isinstance(val["hold_ms"], bool) or not isinstance(val["hold_ms"], (int, float)) or val["hold_ms"] < 0):
                raise ScenarioSchemaError(f"{ctx}: hold_ms must be >= 0")
        else:
            parse_vk(val)
    elif kind == "text":
        text = val.get("text") if isinstance(val, dict) else val
        if not isinstance(text, str):
            raise ScenarioSchemaError(f"{ctx}: text must be a string, got {val!r}")
    elif kind == "wait_output":
        if isinstance(val, str):
            if not val:
                raise ScenarioSchemaError(f"{ctx}: pattern must be non-empty")
        elif isinstance(val, dict):
            pat = val.get("pattern", val.get("contains"))
            if not isinstance(pat, str) or not pat:
                raise ScenarioSchemaError(f"{ctx}: wait_output requires non-empty 'pattern' or 'contains'")
            if val.get("regex"):
                try:
                    re.compile(pat)
                except re.error as exc:
                    raise ScenarioSchemaError(f"{ctx}: invalid regex {pat!r}: {exc}") from exc
            if "stream" in val and val["stream"] not in ("stdout", "stderr", "any"):
                raise ScenarioSchemaError(f"{ctx}: stream must be stdout|stderr|any")
        else:
            raise ScenarioSchemaError(f"{ctx}: expected string or object")
    elif kind == "wait_event":
        if isinstance(val, str):
            if not val:
                raise ScenarioSchemaError(f"{ctx}: event name must be non-empty")
        elif isinstance(val, dict):
            if not isinstance(val.get("event"), str) or not val["event"]:
                raise ScenarioSchemaError(f"{ctx}: wait_event requires string 'event'")
        else:
            raise ScenarioSchemaError(f"{ctx}: expected string or object")
    elif kind == "wait_pixel":
        if not isinstance(val, dict):
            raise ScenarioSchemaError(f"{ctx}: expected object with 'xy' and 'rgb'")
        _check_xy(val.get("xy"), ctx)
        _check_rgb(val.get("rgb"), ctx)
        if "tolerance" in val and (isinstance(val["tolerance"], bool) or not isinstance(val["tolerance"], (int, float)) or val["tolerance"] < 0):
            raise ScenarioSchemaError(f"{ctx}: tolerance must be >= 0")
    elif kind == "wait_pixels":
        items = val.get("pixels") if isinstance(val, dict) else val
        if not isinstance(items, list) or not items:
            raise ScenarioSchemaError(f"{ctx}: wait_pixels requires non-empty list of pixel checks")
        for pi, item in enumerate(items):
            if not isinstance(item, dict):
                raise ScenarioSchemaError(f"{ctx}[{pi}]: expected object")
            _check_xy(item.get("xy"), f"{ctx}[{pi}]")
            _check_rgb(item.get("rgb"), f"{ctx}[{pi}]")
    elif kind == "wait_region":
        if not isinstance(val, dict):
            raise ScenarioSchemaError(f"{ctx}: expected object")
        _check_rect(val.get("rect"), ctx)
        if "rgb" in val:
            _check_rgb(val["rgb"], ctx)
        elif "reference" in val:
            if not isinstance(val["reference"], str) or not val["reference"]:
                raise ScenarioSchemaError(f"{ctx}: reference must be a non-empty path string")
        else:
            raise ScenarioSchemaError(f"{ctx}: wait_region requires either 'rgb' or 'reference'")
        _check_exclude_rects(val.get("exclude_rects"), ctx)
    elif kind == "wait_image":
        if not isinstance(val, dict) or not isinstance(val.get("reference"), str) or not val["reference"]:
            raise ScenarioSchemaError(f"{ctx}: wait_image requires object with 'reference' path")
        if "rect" in val and val["rect"] is not None:
            _check_rect(val["rect"], ctx)
        _check_exclude_rects(val.get("exclude_rects"), ctx)
        if "key_pixels" in val and val["key_pixels"] is not None:
            if not isinstance(val["key_pixels"], list):
                raise ScenarioSchemaError(f"{ctx}: key_pixels must be a list")
            for ki, kp in enumerate(val["key_pixels"]):
                if not isinstance(kp, dict):
                    raise ScenarioSchemaError(f"{ctx}.key_pixels[{ki}]: expected object")
                _check_xy(kp.get("xy"), f"{ctx}.key_pixels[{ki}]")
                _check_rgb(kp.get("rgb"), f"{ctx}.key_pixels[{ki}]")
    elif kind in ("wait_change", "wait_motion"):
        if not isinstance(val, dict):
            raise ScenarioSchemaError(f"{ctx}: expected object")
        if "rect" in val and val["rect"] is not None:
            _check_rect(val["rect"], ctx)
        _check_exclude_rects(val.get("exclude_rects"), ctx)
    elif kind == "wait_stable":
        if not isinstance(val, dict):
            raise ScenarioSchemaError(f"{ctx}: expected object")
        if "rect" in val and val["rect"] is not None:
            _check_rect(val["rect"], ctx)
        _check_exclude_rects(val.get("exclude_rects"), ctx)
        stable_ms = val.get("stable_ms", 300)
        if isinstance(stable_ms, bool) or not isinstance(stable_ms, (int, float)) or stable_ms <= 0:
            raise ScenarioSchemaError(f"{ctx}: stable_ms must be > 0")
    elif kind in ("sleep", "wait_ms"):
        if isinstance(val, bool) or not isinstance(val, (int, float)) or val < 0:
            raise ScenarioSchemaError(f"{ctx}: duration must be >= 0 ms")
    elif kind == "wait_stats":
        if not isinstance(val, dict) or not val:
            raise ScenarioSchemaError(f"{ctx}: wait_stats requires non-empty condition object")
    elif kind == "assert_audio":
        if val is not True and not isinstance(val, dict):
            raise ScenarioSchemaError(f"{ctx}: assert_audio requires true or an object")
        bounds = val if isinstance(val, dict) else {}
        minimum = bounds.get("min_samples", 1)
        maximum = bounds.get("max_samples", minimum)
        if type(minimum) is not int or type(maximum) is not int or not 0 <= minimum <= maximum:
            raise ScenarioSchemaError(f"{ctx}: expected 0 <= min_samples <= max_samples")
    elif kind in ("capture", "stats", "stop", "relaunch", "assert_exit"):
        if kind == "capture" and not isinstance(val, (str, dict, bool)):
            raise ScenarioSchemaError(f"{ctx}: expected checkpoint name string, bool, or object")
        if kind in ("stats", "stop", "relaunch", "assert_exit") and not isinstance(val, (dict, bool)):
            raise ScenarioSchemaError(f"{ctx}: expected object or bool")
        if kind == "assert_exit" and isinstance(val, dict) and "diagnostics" in val and val["diagnostics"] is not None:
            _validate_assert_exit_diagnostics(val["diagnostics"], ctx)


def validate_scenario(data: dict[str, Any], source: str = "<inline>") -> dict[str, Any]:
    """Validate a scenario JSON dict against schema_version 1."""
    if not isinstance(data, dict):
        raise ScenarioSchemaError(f"{source}: scenario root must be a JSON object")
    ver = data.get("schema_version")
    if ver != SCHEMA_VERSION:
        raise ScenarioSchemaError(f"{source}: unsupported schema_version {ver!r} (expected {SCHEMA_VERSION})")
    sid = data.get("id")
    if not isinstance(sid, str) or not _SAFE_ID_RE.match(sid):
        raise ScenarioSchemaError(f"{source}: invalid scenario id {sid!r}")
    if not (isinstance(data.get("fixture"), str) or isinstance(data.get("game_key"), str)):
        raise ScenarioSchemaError(f"{source}: scenario must declare public 'fixture' or 'game_key'")
    if "game_dir" in data:
        raise ScenarioSchemaError(
            f"{source}: public scenario files must NOT embed local 'game_dir'; use 'fixture'/'game_key' + private manifest"
        )
    if "client_size" in data and data["client_size"] is not None:
        w, h = _check_xy(data["client_size"], f"{source}.client_size")
        if w <= 0 or h <= 0:
            raise ScenarioSchemaError(f"{source}: client_size dimensions must be > 0")
    timeout_ms = data.get("timeout_ms", 30000)
    if isinstance(timeout_ms, bool) or not isinstance(timeout_ms, (int, float)) or timeout_ms <= 0:
        raise ScenarioSchemaError(f"{source}: timeout_ms must be > 0")
    _check_exclude_rects(data.get("exclude_rects"), source)
    if "capabilities" in data:
        caps = data["capabilities"]
        if not isinstance(caps, list) or not all(isinstance(c, str) and c for c in caps):
            raise ScenarioSchemaError(f"{source}: capabilities must be a list of non-empty strings")
    if "args" in data:
        args = data["args"]
        if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
            raise ScenarioSchemaError(f"{source}: args must be a list of strings")
    steps = data.get("steps")
    if not isinstance(steps, list) or not steps:
        raise ScenarioSchemaError(f"{source}: steps must be a non-empty list")
    for idx, step in enumerate(steps):
        validate_step(step, idx)
    return data


def load_scenario(path: Path) -> dict[str, Any]:
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScenarioSchemaError(f"Failed to read scenario {path}: {exc}") from exc
    data = validate_scenario(raw, source=str(path))
    data = dict(data)
    data["_scenario_path"] = str(path.resolve())
    return data


def load_manifest(path: Path | None) -> dict[str, Any]:
    if path is None:
        return {"games": {}}
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScenarioSchemaError(f"Failed to read manifest {path}: {exc}") from exc
    if not isinstance(raw, dict):
        raise ScenarioSchemaError(f"Manifest {path} must be a JSON object")
    games = raw.get("games", raw)
    if not isinstance(games, dict):
        raise ScenarioSchemaError(f"Manifest {path} 'games' field must be an object")
    return {"games": games, "path": str(path.resolve()), "meta": raw.get("meta", {})}


def resolve_target(
    scenario: dict[str, Any],
    manifest: dict[str, Any] | None = None,
    *,
    repo_root: Path = REPO_ROOT,
    allow_virtual: bool = False,
) -> ResolvedTarget:
    """Resolve a scenario's public `fixture` or `game_key` using public fixtures or a private manifest."""
    games = (manifest or {}).get("games", {})
    key = scenario.get("game_key") or scenario.get("fixture")
    assert isinstance(key, str)

    scenario_args = list(scenario.get("args", []))
    scenario_settings = dict(scenario.get("settings", {}))
    scenario_seed = scenario.get("seed_dir")
    scenario_dir = Path(scenario["_scenario_path"]).parent if "_scenario_path" in scenario else repo_root

    def _resolve_seed(raw_seed: str | None, base: Path) -> Path | None:
        if not raw_seed:
            return None
        p = Path(raw_seed)
        if not p.is_absolute():
            p = (base / p).resolve()
        if not p.is_dir():
            raise ScenarioBlockedError(f"Missing save seed directory: {p}")
        return p

    if key in games:
        entry = games[key]
        if not isinstance(entry, dict) or not entry.get("game_dir") or not entry.get("exe"):
            raise ScenarioSchemaError(f"Manifest entry for {key!r} must provide 'game_dir' and 'exe'")
        manifest_base = Path(manifest["path"]).parent if manifest and manifest.get("path") else repo_root
        gdir = Path(entry["game_dir"])
        if not gdir.is_absolute():
            gdir = (manifest_base / gdir).resolve()
        if not gdir.is_dir():
            raise ScenarioBlockedError(f"Manifest game_dir for {key!r} does not exist: {gdir}")
        exe_rel = str(entry["exe"]).replace("\\", "/")
        if Path(exe_rel).is_absolute() or ".." in Path(exe_rel).parts or ":" in exe_rel:
            raise ScenarioSchemaError("Manifest executable must be relative to game_dir")
        if not (gdir / exe_rel).is_file() and not allow_virtual:
            raise ScenarioBlockedError(f"Executable {exe_rel!r} not found in {gdir}")
        merged_args = list(entry.get("args", [])) + scenario_args
        merged_settings = dict(entry.get("settings", {}))
        merged_settings.update(scenario_settings)
        seed_path = _resolve_seed(entry.get("seed_dir") or scenario_seed, manifest_base)
        return ResolvedTarget(
            fixture_or_key=key,
            game_dir=gdir,
            exe=exe_rel,
            args=merged_args,
            settings=merged_settings,
            seed_dir=seed_path,
            mock_mode=entry.get("mock_mode") or scenario.get("mock_mode"),
            virtual=bool(entry.get("virtual", False)),
            version=entry.get("version"),
            patch_sha256=entry.get("patch_sha256"),
        )

    if key in PUBLIC_FIXTURES:
        fx = PUBLIC_FIXTURES[key]
        if fx.get("requires_runtime") and allow_virtual:
            raise ScenarioBlockedError(f"Public fixture {key!r} requires a real Android or macOS runtime")
        gdir = (repo_root / fx["game_dir"]).resolve()
        is_virtual = bool(fx.get("virtual", False))
        if key in ("gdi_probe_x86", "gdi_probe_x64"):
            built = (repo_root / "target" / "gdi-probe").resolve()
            if (built / fx["exe"]).is_file():
                gdir = built
            elif allow_virtual and not (gdir / fx["exe"]).is_file():
                # Simulator runs do not require a cross compiler or Windows binaries.
                is_virtual = True
                gdir = built
        if is_virtual:
            if not allow_virtual and not gdir.is_dir():
                raise ScenarioBlockedError(f"Virtual mock fixture {key!r} requires mock driver or local directory {gdir}")
        else:
            if not gdir.is_dir() or not (gdir / fx["exe"]).is_file():
                raise ScenarioBlockedError(f"Public fixture {key!r} missing binary at {gdir / fx['exe']}")
        seed_path = _resolve_seed(scenario_seed, scenario_dir)
        return ResolvedTarget(
            fixture_or_key=key,
            game_dir=gdir,
            exe=fx["exe"],
            args=scenario_args,
            settings=scenario_settings,
            seed_dir=seed_path,
            mock_mode=scenario.get("mock_mode") or fx.get("mock_mode"),
            virtual=is_virtual,
        )

    raise ScenarioBlockedError(
        f"Game key/fixture {key!r} not found in public fixtures or private manifest"
    )
