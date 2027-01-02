"""Check the macOS guest evidence requirements without Wine or any PE fixtures."""

import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


path = Path(__file__).parent / "guest-probe/macos_matrix.py"
spec = importlib.util.spec_from_file_location("macos_matrix", path)
matrix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(matrix)


class MacGuestMatrixTests(unittest.TestCase):
    def generate(self, *, defaults=False):
        with tempfile.TemporaryDirectory() as temp:
            probes = Path(temp)
            (probes / "manifest.json").write_text(json.dumps({"games": {}}), encoding="utf-8")
            _, entries = matrix.generate(probes, matrix.GROUPS, defaults=defaults)
        self.assertEqual(len(entries), 20)
        return {entry["inline"]["id"]: entry["inline"] for entry in entries}

    def test_winemetalgl_exercises_both_guests_without_replacing_legacy_wgl(self):
        with tempfile.TemporaryDirectory() as temp:
            probes = Path(temp)
            (probes / "manifest.json").write_text(json.dumps({"games": {}}), encoding="utf-8")
            _, entries = matrix.generate(probes, ["wgl", "wmgl"], defaults=True)
        cases = {entry["inline"]["id"]: entry["inline"] for entry in entries}
        for arch, bits in (("x86", 32), ("x64", 64)):
            standard = cases[f"macos-wgl-{arch}-defaults"]
            compat = cases[f"macos-wmgl-{arch}-defaults"]
            self.assertEqual(standard["fixture"], compat["fixture"])
            self.assertNotIn("args", standard)
            self.assertEqual(compat["args"], ["wmgl"])
            marker = compat["steps"][0]["wait_output"]
            for part in (f"guest={bits}", "compat=3.1", "immediate=1", "glsl=140",
                         "client=1", "vbo=1", "ebo=1", "persistent=1", "readback=1"):
                self.assertIn(part, marker)
            for case in (compat, standard):
                self.assertGreaterEqual(case["timeout_ms"], 150000)
                self.assertEqual(case["steps"][0]["timeout_ms"], 60000)
                reload_at = next(i for i, step in enumerate(case["steps"]) if "relaunch" in step)
                self.assertEqual(case["steps"][reload_at + 1]["timeout_ms"], 60000)
            self.assertEqual(len(compat["steps"]), len(standard["steps"]) + 1)
            for actual, expected in zip(compat["steps"][1:], standard["steps"]):
                if "wait_output" in expected:
                    self.assertEqual(actual["wait_output"], expected["wait_output"])
                else:
                    self.assertEqual(actual, expected)

    def test_gdi_startup_budget_matches_basic_probes_without_relaxing_input(self):
        cases = self.generate(defaults=True)
        for arch in ("x86", "x64"):
            steps = cases[f"macos-gdi-{arch}-defaults"]["steps"]
            self.assertEqual(steps[0]["wait_output"], "GDI_PROBE_READY")
            self.assertEqual(steps[0]["timeout_ms"], cases[f"macos-basic-{arch}-defaults"]["steps"][0]["timeout_ms"])
            original = matrix.load(f"gdi_click_and_key_{arch}")["steps"]
            self.assertEqual(steps[1:-1], original[1:-1])
            self.assertEqual(steps[-1].get("timeout_ms"), original[-1].get("timeout_ms"))

    def test_guest_layout_belongs_to_the_architecture_that_executed(self):
        for key, case in self.generate().items():
            mixed = "-mixed-" in key
            x86 = "-x86-" in key
            env = case["settings"]["env_overrides"]
            self.assertEqual(env["UMESHU_SHARED_DATA_MODE"], "relocated")
            self.assertEqual(env.get("UMESHU_GUEST32_MODE"), "window" if mixed or x86 else None)
            exits = [step["assert_exit"] for step in case["steps"] if "assert_exit" in step]
            self.assertTrue(exits, key)
            for expected in exits:
                events = expected["diagnostics"]["has_events"]
                self.assertEqual(len(events), 2 if mixed else 1)
                self.assertEqual(events[0]["process_role"], "game")
                self.assertEqual(events[0]["details"]["guest_arch"], "x86" if x86 else "x64")
                if mixed:
                    self.assertEqual(events[1]["details"]["guest_arch"], "x86")
                    self.assertNotIn("process_role", events[1])
                for event in events:
                    self.assertEqual(event["evidence"], "producer")
                    details = event["details"]
                    self.assertEqual(details["state"], "active")
                    self.assertEqual(details["host_page_size"], 16384)
                    self.assertEqual(details["shared_data_mode"], "relocated")
                    if details["guest_arch"] == "x86":
                        self.assertEqual(details["guest32_mode"], "window")
                    else:
                        self.assertIn("guest32_mode", event["absent_details"])

    def test_defaults_preserve_evidence_and_omit_layout_overrides(self):
        explicit = self.generate()
        for key, case in self.generate(defaults=True).items():
            env = case["settings"]["env_overrides"]
            self.assertNotIn("UMESHU_GUEST32_MODE", env)
            self.assertNotIn("UMESHU_SHARED_DATA_MODE", env)
            self.assertEqual(case["steps"], explicit[key.replace("-defaults", "-relocated")]["steps"])

    def test_each_d3d_version_requires_the_correct_dxmt_module_and_readback(self):
        cases = self.generate()
        for arch, module in (("x86", "dxmt_native.dll"), ("x64", "winemetal.dll")):
            for version, read in ((8, "GetFrontBuffer"), (9, "GetRenderTargetData"),
                                  (10, "MapRead"), (11, "MapRead")):
                case = cases[f"macos-d3d{version}-{arch}-relocated"]
                self.assertEqual(case["settings"]["graphics_override"], "dxmt")
                outputs = [step["wait_output"] for step in case["steps"] if "wait_output" in step]
                self.assertIn({"stream": "stderr", "contains": module}, outputs)
                self.assertEqual('"d3d_arm64ec": true' in outputs, arch == "x64")
                self.assertIn(f'"{read}": "0x00000000"', outputs)
                self.assertIn('"corner_rgba": [26, 51, 77, 255]', outputs)

    def test_d3d11_checks_native_mapping_readback_and_resize(self):
        cases = self.generate(defaults=True)
        mapped = cases["macos-d3d11_map-x64-defaults"]
        self.assertEqual(mapped["game_key"], "dxmt_d3d11_map_x64")
        for field in ("d3d_arm64ec", "dynamic_buffer", "staging_buffer_rw", "dynamic_linear_tex2d", "dynamic_tex3d"):
            self.assertIn({"wait_output": f'"{field}": true'}, mapped["steps"])
        for arch in ("x86", "x64"):
            case = cases[f"macos-d3d11-{arch}-defaults"]
            outputs = [s["wait_output"] for s in case["steps"] if "wait_output" in s]
            self.assertEqual('"d3d_arm64ec": true' in outputs, arch == "x64")
            for call in ("MapVB", "MapRead", "ResizeBuffers", "Present2"):
                self.assertIn(f'"{call}": "0x00000000"', outputs)
            self.assertIn('"corner_rgba": [26, 51, 77, 255]', outputs)
