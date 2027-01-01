"""Generate Android C2 scenarios from public fixtures and guest layout assertions.

This step does not access a device. Run the generated matrix with tools.scenarios.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCENARIOS = ROOT / "tests/scenarios"
LAYOUTS = (
    ("x86", "identity", "fixed", "guest_basic_x86"),
    ("x86", "window", "fixed", "guest_basic_x86_window"),
    ("x86", "window", "relocated", "guest_advanced_x86_window_relocated"),
    ("x64", "identity", "relocated", "guest_basic_x64_relocated"),
)
TEMPLATES = {
    "gdi": "gdi_click_and_key_{arch}",
    "wgl": "wgl_swap_{arch}",
    "mixed": "dxvk_mixed_wsi",
    "story": "story_save_load_{arch}",
}
GROUPS = (*TEMPLATES, "d3d9", "indexed")


def load(name):
    return json.loads((SCENARIOS / f"{name}.json").read_text(encoding="utf-8"))


def d3d9(arch, indexed, games):
    suffix = ("_indexed" if indexed else "") + ("_x64" if arch == "x64" else "")
    key = "dxvk_probe_d3d9" + suffix
    games[key] = {"game_dir": str(ROOT / "target/dxvk-probe"), "exe": key + ".exe"}
    calls = ["CreateVertexBuffer", "LockVB"]
    if indexed:
        calls.extend(["CreateIndexBuffer", "LockIB", "SetIndices", "DrawIndexedPrimitive"])
    else:
        calls.append("DrawPrimitive")
    calls.extend(["GetRenderTargetData", "LockRead", "Present1", "Reset", "Present2"])
    markers = [f'"arch": "{arch}"', '"ok": true']
    if arch == "x86":
        markers.append('"dxvk_native_bridge": true')
    else:
        markers.append('"d3d_arm64ec": true')
    markers.extend(f'"{call}": "0x00000000"' for call in calls)
    return {
        "schema_version": 1, "game_key": key, "settings": {"graphics_override": "dxvk"},
        "steps": [
            *({"wait_output": marker, "timeout_ms": 60000} for marker in markers),
            {"assert_exit": {"code": 0, "private_server_stopped": True}},
        ],
    }


def generate(groups):
    games, scenarios = {}, []
    for group in groups:
        for arch, mode, shared, contract in LAYOUTS:
            if group == "mixed" and arch == "x64":
                continue  # The mixed launcher always runs an x86 child.
            if group in TEMPLATES:
                case = load(TEMPLATES[group].format(arch=arch))
            else:
                case = d3d9(arch, group == "indexed", games)
            case["id"] = f"guest-{group}-{arch}-{mode}-{shared}"
            case["timeout_ms"] = max(case.get("timeout_ms", 0), 100000)
            capabilities = case.setdefault("capabilities", [])
            if "diagnostics" not in capabilities:
                capabilities.append("diagnostics")
            case.setdefault("settings", {}).setdefault("env_overrides", {}).update(
                UMESHU_GUEST32_MODE=mode, UMESHU_SHARED_DATA_MODE=shared
            )
            diagnostics = next(step["assert_exit"]["diagnostics"] for step in load(contract)["steps"]
                               if "assert_exit" in step)
            if group == "mixed":
                # The layout sought is the x86 child, not the x64 launcher.
                for kind in ("has_events", "forbid_events"):
                    for event in diagnostics.get(kind, []):
                        event.pop("process_role", None)
                        event["details"]["guest_arch"] = "x86"
            for step in case["steps"]:
                if "assert_exit" in step:
                    step["assert_exit"]["diagnostics"] = diagnostics
            scenarios.append({"inline": case, "critical": True})
    return {"schema_version": 1, "id": "guest-android-c2", "scenarios": scenarios}, {"games": games}


def check_d3d9(directory):
    """Check readbacks against the ordinary draws on the same backend."""
    matrix = json.loads((directory / "matrix-result.json").read_text(encoding="utf-8"))
    if matrix.get("matrix_id") != "guest-android-c2" or matrix.get("status") != "passed":
        raise ValueError("C2 matrix must pass before comparing D3D9 readbacks")
    fingerprints = {}
    for group in ("d3d9", "indexed", "mixed"):
        for arch, mode, shared, _ in LAYOUTS:
            if group == "mixed" and arch == "x64":
                continue
            case = f"guest-{group}-{arch}-{mode}-{shared}"
            runs = matrix["scenarios"][case]["runs"]
            if not runs:
                raise ValueError(f"{case}: missing runs")
            for run in runs:
                log = directory / f"{case}-r{int(run['repeat'])}" / "stdout.log"
                text = log.read_text(encoding="utf-8")
                data = json.loads(text.removeprefix("WSI_LAUNCHER_PE_OK\n"))
                if run["status"] != "passed" or data["arch"] != arch or data["ok"] is not True:
                    raise ValueError(f"{log}: unsuccessful probe or wrong architecture")
                if data["dlls"]["dxvk_native_bridge"] != (arch == "x86"):
                    raise ValueError(f"{log}: unexpected DXVK backend")
                if arch == "x64" and data["dlls"].get("d3d_arm64ec") is not True:
                    raise ValueError(f"{log}: loaded D3D9 module has no ARM64EC code")
                resources = data["resources"]
                if resources["created"] <= 0 or resources["created"] != resources["released"]:
                    raise ValueError(f"{log}: unbalanced resource counts")
                image = data["readback"]
                if (image["width"], image["height"]) != (64, 64):
                    raise ValueError(f"{log}: unexpected readback size")
                for field, expected in (("corner_rgba", [26, 51, 77, 255]), ("center_rgba", [128, 64, 64, 255])):
                    # Permit one unit of UNORM rounding across GPU implementations.
                    if len(image[field]) != 4 or any(abs(x - y) > 1 for x, y in zip(image[field], expected)):
                        raise ValueError(f"{log}: unexpected {field}")
                digest = image["fnv1a_32"]
                if not re.fullmatch(r"0x[0-9a-fA-F]{8}", digest) or fingerprints.setdefault(arch, digest) != digest:
                    raise ValueError(f"{log}: readback differs from ordinary {arch} draw")
    return fingerprints


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--groups", nargs="+", choices=GROUPS, default=GROUPS)
    parser.add_argument("--out-dir", type=Path, default=ROOT / "target/harness/guest-c2")
    parser.add_argument("--check-d3d9", type=Path, metavar="RESULT_DIR",
                        help="check ordinary, indexed and mixed D3D9 matrix readbacks")
    args = parser.parse_args()
    if args.check_d3d9:
        print(json.dumps(check_d3d9(args.check_d3d9)))
        return
    matrix, manifest = generate(dict.fromkeys(args.groups))
    args.out_dir.mkdir(parents=True, exist_ok=True)
    for name, obj in (("matrix", matrix), ("manifest", manifest)):
        path = args.out_dir / f"{name}.json"
        path.write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")
        print(path)


if __name__ == "__main__":
    main()
