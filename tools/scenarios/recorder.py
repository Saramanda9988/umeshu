"""Convert recorded manual input streams (`inputs.ndjson`) into deterministic replay scenarios."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

from . import SCHEMA_VERSION, ScenarioSchemaError
from .schema import validate_scenario
from .vk import parse_vk, vk_name

SUPPORTED_RECORDED_CMDS = frozenset(
    {"click", "move", "mouse_down", "mouse_up", "key", "key_down", "key_up", "text"}
)


def load_recorded_inputs(path: Path) -> list[dict[str, Any]]:
    """Parse `DIR/inputs.ndjson` preserving exact chronological order."""
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ScenarioSchemaError(f"Failed to read recorded inputs {path}: {exc}") from exc
    events: list[dict[str, Any]] = []
    prev_at = -1.0
    for line_no, raw in enumerate(lines, start=1):
        stripped = raw.strip()
        if not stripped:
            continue
        try:
            obj = json.loads(stripped)
        except json.JSONDecodeError as exc:
            raise ScenarioSchemaError(f"{path}:{line_no}: invalid JSON: {exc}") from exc
        if not isinstance(obj, dict):
            raise ScenarioSchemaError(f"{path}:{line_no}: expected JSON object")
        cmd = obj.get("cmd")
        if cmd not in SUPPORTED_RECORDED_CMDS:
            raise ScenarioSchemaError(f"{path}:{line_no}: unsupported recorded cmd {cmd!r}")
        at_ms = obj.get("at_ms", 0)
        if isinstance(at_ms, bool) or not isinstance(at_ms, (int, float)) or at_ms < 0:
            raise ScenarioSchemaError(f"{path}:{line_no}: invalid at_ms {at_ms!r}")
        if at_ms < prev_at:
            raise ScenarioSchemaError(f"{path}:{line_no}: non-monotonic at_ms {at_ms} < {prev_at}")
        prev_at = float(at_ms)
        events.append(obj)
    return events


def convert_recording_to_scenario(
    recorded: list[dict[str, Any]],
    *,
    scenario_id: str,
    fixture: str | None = None,
    game_key: str | None = None,
    client_size: tuple[int, int] | None = (640, 480),
    timeout_ms: int = 30000,
    coalesce_clicks: bool = False,
    coalesce_click_max_ms: int = 350,
    coalesce_click_radius_px: int = 4,
    coalesce_keys: bool = False,
    coalesce_key_max_ms: int = 350,
    drop_intermediate_moves: bool = True,
    insert_wait_hints: bool = True,
    min_wait_hint_ms: int = 80,
    max_wait_hint_ms: int = 5000,
    wait_ready_output: str | None = None,
    wait_exit_output: str | None = None,
    assert_exit: dict[str, Any] | None = None,
    use_stable_waits: bool = False,
    capabilities: list[str] | None = None,
) -> dict[str, Any]:
    """Convert recorded `inputs.ndjson` entries into a validated `schema_version: 1` replay scenario.

    By default preserves exact press/release ordering (`mouse_down`/`mouse_up`, `key_down`/`key_up`),
    auto-releases any dangling held keys or buttons at the end of the recording, and emits monotonic
    wait hints or condition waits so playback does not depend on brittle OS timing.
    """
    if not fixture and not game_key:
        raise ScenarioSchemaError("convert_recording_to_scenario requires either 'fixture' or 'game_key'")
    if not recorded:
        raise ScenarioSchemaError("Cannot convert empty recording into a scenario")

    # Optional move-jitter pruning: collapse consecutive moves keeping the final move before a non-move.
    filtered: list[dict[str, Any]] = []
    for idx, ev in enumerate(recorded):
        if drop_intermediate_moves and ev["cmd"] == "move":
            if idx + 1 < len(recorded) and recorded[idx + 1]["cmd"] == "move":
                continue
        filtered.append(ev)

    steps: list[dict[str, Any]] = []
    if wait_ready_output:
        steps.append({"wait_output": wait_ready_output})

    held_keys: list[int] = []
    held_buttons: list[tuple[int, int, str]] = []
    prev_at: float | None = None
    i = 0
    n = len(filtered)

    while i < n:
        ev = filtered[i]
        at_ms = float(ev.get("at_ms", 0.0))
        if prev_at is not None:
            gap = int(round(at_ms - prev_at))
            if insert_wait_hints and gap >= min_wait_hint_ms:
                clamped = min(gap, max_wait_hint_ms)
                if use_stable_waits:
                    steps.append({"wait_stable": {"stable_ms": min(clamped, 500)}, "timeout_ms": max(2000, clamped * 3)})
                else:
                    steps.append({"wait_ms": clamped})

        cmd = ev["cmd"]

        # Optional mouse_down + mouse_up coalescing into `click`
        if (
            coalesce_clicks
            and cmd == "mouse_down"
            and i + 1 < n
            and filtered[i + 1]["cmd"] == "mouse_up"
        ):
            nxt = filtered[i + 1]
            dt = float(nxt.get("at_ms", at_ms)) - at_ms
            btn_a = ev.get("button", "left")
            btn_b = nxt.get("button", "left")
            dx = abs(int(nxt.get("x", 0)) - int(ev.get("x", 0)))
            dy = abs(int(nxt.get("y", 0)) - int(ev.get("y", 0)))
            if btn_a == btn_b and dt <= coalesce_click_max_ms and dx <= coalesce_click_radius_px and dy <= coalesce_click_radius_px:
                if btn_a == "left":
                    steps.append({"click": [int(ev["x"]), int(ev["y"])]})
                else:
                    steps.append({"click": {"xy": [int(ev["x"]), int(ev["y"])], "button": btn_a}})
                prev_at = float(nxt.get("at_ms", at_ms))
                i += 2
                continue

        # Optional key_down + key_up coalescing into `key`
        if (
            coalesce_keys
            and cmd == "key_down"
            and i + 1 < n
            and filtered[i + 1]["cmd"] == "key_up"
        ):
            nxt = filtered[i + 1]
            dt = float(nxt.get("at_ms", at_ms)) - at_ms
            code_a = parse_vk(ev["code"])
            code_b = parse_vk(nxt["code"])
            if code_a == code_b and dt <= coalesce_key_max_ms:
                steps.append({"key": vk_name(code_a)})
                prev_at = float(nxt.get("at_ms", at_ms))
                i += 2
                continue

        if cmd == "click":
            btn = ev.get("button", "left")
            xy = [int(ev["x"]), int(ev["y"])]
            steps.append({"click": xy} if btn == "left" else {"click": {"xy": xy, "button": btn}})
        elif cmd == "move":
            steps.append({"move": [int(ev["x"]), int(ev["y"])]})
        elif cmd == "mouse_down":
            x, y = int(ev["x"]), int(ev["y"])
            btn = str(ev.get("button", "left"))
            held_buttons = [b for b in held_buttons if b[2] != btn]
            held_buttons.append((x, y, btn))
            steps.append({"mouse_down": {"xy": [x, y], "button": btn}})
        elif cmd == "mouse_up":
            x, y = int(ev["x"]), int(ev["y"])
            btn = str(ev.get("button", "left"))
            held_buttons = [b for b in held_buttons if b[2] != btn]
            steps.append({"mouse_up": {"xy": [x, y], "button": btn}})
        elif cmd == "key":
            code = parse_vk(ev["code"])
            steps.append({"key": vk_name(code)})
        elif cmd == "key_down":
            code = parse_vk(ev["code"])
            if code not in held_keys:
                held_keys.append(code)
            steps.append({"key_down": vk_name(code)})
        elif cmd == "key_up":
            code = parse_vk(ev["code"])
            if code in held_keys:
                held_keys.remove(code)
            steps.append({"key_up": vk_name(code)})
        elif cmd == "text":
            steps.append({"text": str(ev.get("text", ""))})

        prev_at = at_ms
        i += 1

    # Always auto-balance any dangling held inputs so replay never leaves keys stuck.
    while held_keys:
        code = held_keys.pop()
        steps.append({"key_up": vk_name(code), "note": "auto-balanced release"})
    while held_buttons:
        x, y, btn = held_buttons.pop()
        steps.append({"mouse_up": {"xy": [x, y], "button": btn}, "note": "auto-balanced release"})

    if wait_exit_output:
        steps.append({"wait_output": wait_exit_output})
    if assert_exit is not None:
        steps.append({"assert_exit": assert_exit})

    scenario: dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "id": scenario_id,
        "timeout_ms": timeout_ms,
        "steps": steps,
    }
    if fixture:
        scenario["fixture"] = fixture
    if game_key:
        scenario["game_key"] = game_key
    if client_size:
        scenario["client_size"] = [client_size[0], client_size[1]]
    if capabilities:
        scenario["capabilities"] = list(capabilities)
    return validate_scenario(scenario, source=f"recorded:{scenario_id}")


def convert_recording_file(inputs_path: Path, out_path: Path, **kwargs: Any) -> dict[str, Any]:
    recorded = load_recorded_inputs(inputs_path)
    scenario = convert_recording_to_scenario(recorded, **kwargs)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(scenario, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return scenario
