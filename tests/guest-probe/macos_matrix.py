"""Generate relocated macOS PE, desktop input and DXMT scenarios without launching Wine."""
from __future__ import annotations

import argparse
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DXMT_CALLS = {
    "d3d8": ("CreateDevice", "CreateVertexBuffer", "LockVB", "DrawPrimitive", "CopyRects",
             "LockRead", "GetFrontBuffer", "Present1", "Reset", "Present2"),
    "d3d9": ("CreateDevice", "DrawPrimitive", "GetRenderTargetData", "LockRead", "Reset", "Present2"),
    "d3d10": ("D3D10CreateDeviceAndSwapChain", "CreateBuffer", "MapVB", "CreateVertexShader",
              "CreatePixelShader", "MapRead", "Present1", "ResizeBuffers", "Present2"),
    "d3d11": ("D3D11CreateDeviceAndSwapChain", "MapVB", "CreateVertexShader", "CreatePixelShader",
              "MapRead", "Present1", "ResizeBuffers", "Present2"),
}
MAP_CHECKS = ("dynamic_buffer", "staging_buffer_rw", "dynamic_linear_tex2d", "dynamic_tex3d")
GROUPS = ("basic", "advanced", "mixed", "gdi", "story", "wgl", *DXMT_CALLS, "d3d11_map")


def load(stem):
    return json.loads((ROOT / "tests/scenarios" / f"{stem}.json").read_text(encoding="utf-8"))


def contract(arch):
    source = load("guest_basic_x64_relocated" if arch == "x64" else "guest_advanced_x86_window_relocated")
    diagnostics = next(step["assert_exit"]["diagnostics"] for step in source["steps"] if "assert_exit" in step)
    # The shared scenarios also cover Android hosts with a different native page size.
    for event in diagnostics["has_events"]:
        if event["code"] == "guest_layout":
            event["details"]["host_page_size"] = 16384
    return diagnostics


def dxmt(api, arch, games):
    key = f"dxmt_{api}_{arch}"
    image = f"dxvk_probe_{api}" + ("_x64" if arch == "x64" else "") + ".exe"
    games[key] = dict(game_dir=str(ROOT / "target/dxvk-probe"), exe=image)
    markers = [f'"arch": "{arch}"', '"ok": true']
    if arch == "x64":
        # The x64 fallback uses winemetal.dll too. Require the loader to
        # identify native instructions in the loaded Direct3D module.
        markers.append('"d3d_arm64ec": true')
    if api == "d3d11_map":
        markers.extend(f'"{check}": true' for check in MAP_CHECKS)
    else:
        markers.extend(f'"{call}": "0x00000000"' for call in DXMT_CALLS[api])
        markers.append('"corner_rgba": [26, 51, 77, 255]')
    return {
        "schema_version": 1,
        "game_key": key,
        "settings": {"graphics_override": "dxmt", "env_overrides": {"WINEDEBUG": "-all,err+all,trace+loaddll"}},
        "steps": [
            {"wait_output": {"stream": "stderr", "contains": "dxmt_native.dll" if arch == "x86" else "winemetal.dll"},
             "timeout_ms": 60000},
            *({"wait_output": marker} for marker in markers),
            {"assert_exit": {"code": 0, "private_server_stopped": True}},
        ],
    }


def wmgl(arch):
    case = load(f"wgl_swap_{arch}")
    case["description"] = "WineMetalGL compatibility, client arrays, mapped VBO and host presentation"
    case["args"] = ["wmgl"]
    case["steps"].insert(0, {
        "wait_output": f"WMGL_PASS guest={32 if arch == 'x86' else 64} compat=3.1 immediate=1 glsl=140 "
                       "client=1 vbo=1 ebo=1 persistent=1 readback=1",
        "timeout_ms": 60000,
    })
    return case


def generate(probes, groups, *, defaults=False):
    manifest = json.loads((probes / "manifest.json").read_text(encoding="utf-8"))
    games = manifest["games"]
    for entry in games.values():
        entry["game_dir"] = str((probes / entry["game_dir"]).resolve())
    scenarios = []
    for group in groups:
        for arch in ("x64", "x86"):
            if group in ("mixed", "d3d11_map") and arch == "x86":
                continue
            if group == "wmgl":
                case = wmgl(arch)
            elif group in DXMT_CALLS or group == "d3d11_map":
                case = dxmt(group, arch, games)
            else:
                source = {
                    "basic": "guest_basic_", "advanced": "guest_advanced_",
                    "gdi": "gdi_click_and_key_", "story": "story_save_load_", "wgl": "wgl_swap_",
                }.get(group)
                case = load("guest_basic_x64_launches_x86" if group == "mixed" else source + arch)
            # Allow for cold starts on hosted runners, including the second
            # process used to test front-buffer flush. Keep input deadlines.
            if group in ("gdi", "wgl", "wmgl"):
                case["steps"][0].setdefault("timeout_ms", 60000)
                for prev, step in zip(case["steps"], case["steps"][1:]):
                    if "relaunch" in prev and "wait_output" in step:
                        step.setdefault("timeout_ms", 60000)
            mode = "defaults" if defaults else "relocated"
            key = f"macos-{group}-{arch}-{mode}"
            case["id"] = key
            case["timeout_ms"] = max(case.get("timeout_ms", 0), 180000 if group in ("wgl", "wmgl") else 120000)
            capabilities = case.setdefault("capabilities", [])
            if "diagnostics" not in capabilities:
                capabilities.append("diagnostics")
            env = case.setdefault("settings", {}).setdefault("env_overrides", {})
            env.setdefault("WINEDEBUG", "-all")
            if defaults:
                env.pop("UMESHU_SHARED_DATA_MODE", None)
                env.pop("UMESHU_GUEST32_MODE", None)
            else:
                env["UMESHU_SHARED_DATA_MODE"] = "relocated"
                # The CLI configures WoW64 helpers for a relocated prefix.
                # Only an actual x86 workload needs x86 layout evidence.
                if arch == "x86" or group == "mixed":
                    env["UMESHU_GUEST32_MODE"] = "window"
            diagnostics = contract(arch)
            if group == "mixed":
                child = contract("x86")["has_events"][0]
                child.pop("process_role")
                diagnostics["has_events"].append(child)
            for step in case["steps"]:
                if "assert_exit" in step:
                    step["assert_exit"]["diagnostics"] = diagnostics
            scenarios.append({"path": key + ".json", "critical": True, "inline": case})
    return manifest, scenarios


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probes", type=Path, default=ROOT / "target/harness/guest-pe")
    parser.add_argument("--out-dir", type=Path, default=ROOT / "target/harness/guest-macos")
    parser.add_argument("--groups", nargs="+", choices=(*GROUPS, "wmgl"), default=GROUPS)
    parser.add_argument("--defaults", action="store_true",
                        help="Omit guest layout overrides while keeping the same producer assertions")
    args = parser.parse_args()
    manifest, scenarios = generate(args.probes, dict.fromkeys(args.groups), defaults=args.defaults)
    args.out_dir.mkdir(parents=True, exist_ok=True)

    def write(path, obj):
        (args.out_dir / path).write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")

    for entry in scenarios:
        write(entry["path"], entry.pop("inline"))
    write("manifest.json", manifest)
    write("matrix.json", {"schema_version": 1, "id": "guest-macos", "scenarios": scenarios})
    print(args.out_dir / "matrix.json")


if __name__ == "__main__":
    main()
