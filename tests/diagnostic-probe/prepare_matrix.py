#!/usr/bin/env python3
"""Generate an Android device matrix and a local manifest from the public probe builds."""

import json
import os
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TARGET = ROOT / "target"
OUTPUT = TARGET / "diagnostic-probe" / "matrix"
PUBLIC = ROOT / "tests" / "scenarios"


def diagnostic(mode):
    fault = mode in {"unhandled", "handoff", "wrong"}
    expected = {"min_coverage": "partial", "max_dropped_count": 0}
    if fault:
        wrong = mode == "wrong"
        expected.update(
            require_producer_evidence=True,
            primary_code="dll_load_failed" if wrong else "unhandled_exception",
            primary_source="wine.loader" if wrong else "wine.seh",
            primary_native_code={"domain": "ntstatus", "value": "0xC000007B" if wrong else "0xE0424321"},
        )
        if wrong:
            expected.update(
                primary_details={"module": "umeshu_probe_missing.dll", "importer": "missing.exe"},
                has_events=[{"code": "loader_init_failed", "severity": "fatal"}],
            )
    else:
        expected.update(
            forbid_codes=["unhandled_exception", "dll_not_found", "loader_init_failed"],
            has_events=[{
                "code": "process_exited",
                "evidence": "producer",
                "native_code": {"domain": "exit_code", "value": "0x81234567" if mode == "helper" else "0x00000000"},
            }],
        )
    outcome = {"abnormal": fault, "private_server_stopped": True, "diagnostics": expected}
    if not fault:
        outcome["code"] = 0
    return [{"wait_event": "launched", "timeout_ms": 90000}, {"assert_exit": outcome, "timeout_ms": 30000}]


def graphics():
    return [
        {"wait_output": '"ok": true', "timeout_ms": 90000},
        {"wait_output": '"Present2": "0x00000000"'},
        {"assert_exit": {"code": 0, "abnormal": False, "private_server_stopped": True}},
    ]


def prepare():
    OUTPUT.mkdir(parents=True, exist_ok=True)
    cases = []
    games = {}

    def add(key, exe, steps, *, args=(), dxvk=False):
        settings = {"env_overrides": {"WINEDEBUG": "-all"}}
        if dxvk:
            settings["graphics_override"] = "dxvk"
        games[key] = {"game_dir": os.path.relpath(exe.parent, OUTPUT), "exe": exe.name}
        cases.append({"critical": True, "inline": {
            "schema_version": 1, "id": key, "game_key": key, "settings": settings,
            "timeout_ms": 120000, "args": list(args), "capabilities": ["diagnostics"], "steps": steps,
        }})

    for arch, triple in (("x86", "i686"), ("x64", "x86_64")):
        for fixture in ("diagnostics_missing_dll", "gdi_click_and_key", "story_save_load", "audio_samples"):
            cases.append({"path": f"tests/scenarios/{fixture}_{arch}.json", "critical": True})
        for mode in ("optional", "handled", "unhandled", "helper", "handoff"):
            exe = TARGET / "diagnostic-probe" / triple / "probe.exe"
            add(f"device-{arch}-{mode}", exe, diagnostic(mode), args=[mode])
        exe = TARGET / "diagnostic-probe" / f"wrong-{triple}" / "missing.exe"
        add(f"device-{arch}-wrong", exe, diagnostic("wrong"))
        for api in ("d3d9", "d3d11"):
            suffix = "_x64" if arch == "x64" else ""
            exe = TARGET / "dxvk-probe" / f"dxvk_probe_{api}{suffix}.exe"
            add(f"device-{arch}-{api}", exe, graphics(), dxvk=True)

    cases.append({"path": "tests/scenarios/dxvk_mixed_wsi.json", "critical": True})
    # This launcher exits before its child. The public WSI launcher waits for its child.
    for mode, child in (("gdi", "gdi-probe/gdi_probe_x86.exe"), ("d3d11", "dxvk-probe/dxvk_probe_d3d11.exe")):
        directory = OUTPUT / f"mixed-{mode}"
        directory.mkdir(exist_ok=True)
        launcher = directory / "launch64.exe"
        shutil.copyfile(TARGET / "diagnostic-probe/launcher/launch64.exe", launcher)
        shutil.copyfile(TARGET / child, directory / "child32.exe")
        if mode == "gdi":
            template = json.loads((PUBLIC / "gdi_click_and_key_x86.json").read_text())
            template["steps"][-1]["assert_exit"]["handed_off"] = True
            template.update(id="device-mixed-gdi", game_key="mixed-gdi", timeout_ms=100000,
                            settings={"graphics_override": "dxvk", "env_overrides": {"WINEDEBUG": "-all"}})
            del template["fixture"]
            games["mixed-gdi"] = {"game_dir": os.path.relpath(directory, OUTPUT), "exe": launcher.name}
            cases.append({"critical": True, "inline": template})
        else:
            steps = graphics()
            steps.insert(1, {"wait_output": '"dxvk_native_bridge": true'})
            add("device-mixed-d3d11", launcher, steps, dxvk=True)

    matrix = {"schema_version": 1, "id": "android-guest-regression", "scenarios": cases}
    for name, doc in (("matrix", matrix), ("manifest", {"games": games})):
        (OUTPUT / f"{name}.json").write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    print(f"Prepared {len(cases)} scenarios in {OUTPUT}")


if __name__ == "__main__":
    prepare()
