"""Distinguish unrequested DXMT checks from missing or broken inputs."""
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from tools import eval_dxmt_parity as parity


class ParityTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        (self.root / "upstream/dxmt").mkdir(parents=True)
        (self.root / ".gitmodules").write_text("path = upstream/dxmt\n")
        (self.root / "upstream/versions.toml").write_text('[dxmt]\nsubmodule = "upstream/dxmt"\n')

    def sources(self, pin="160000 abc"):
        with mock.patch.object(parity, "ROOT", self.root), mock.patch.object(
            parity, "run_cmd", return_value=(0, pin, "")
        ):
            return parity.check_upstream_and_wine12()

    def test_absent_sources_and_unrequested_gpu_are_skipped(self):
        up = self.sources()
        self.assertTrue(up["ok"])
        self.assertIsNone(up["dxmt_d3d11_getdc_implemented"])
        self.assertIsNone(up["wine12_exports_narrow_metal_api"])
        with mock.patch.object(parity, "run_cmd", return_value=(0, "", "")):
            pixels = parity.check_pixel_and_metal_parity()
        self.assertIsNone(pixels["apple_metal_gpu"]["ok"])
        markdown = parity.render_markdown({
            "generated_utc": "", "host": "", "arch": "", "ok": False,
            "gates": {
                "abi_and_exports": parity.check_abi_and_exports(),
                "pixel_and_metal_parity": pixels, "upstream_and_wine12": up,
                "macos_native_artifact": {"skipped": True},
                "planner_and_cli_parity": {"skipped": True, "total_rust_tests_passed": 0},
            },
        })
        for name in ("Native DXMT GPU", "DXMT source", "Wine source"):
            self.assertIn(f"{name} | SKIP |", markdown)

    def test_unregistered_submodule_fails_even_without_checkout(self):
        self.assertFalse(self.sources(pin="")["ok"])

    def test_incomplete_checkout_fails_even_without_entry_files(self):
        (self.root / "upstream/dxmt/.git").touch()
        (self.root / "upstream/wine/dlls/winemac.drv").mkdir(parents=True)
        up = self.sources()
        self.assertFalse(up["ok"])
        self.assertFalse(up["dxmt_source_ok"])
        self.assertFalse(up["wine_source_ok"])
        self.assertIn("meson.build", up["dxmt_missing_files"])
        self.assertFalse(up["dxmt_swapchain_no_abort"])

    def test_requested_gpu_must_report_all_drawing_checks(self):
        with mock.patch.object(parity, "run_cmd", return_value=(0, "", "")):
            pixels = parity.check_pixel_and_metal_parity(gpu_dir=self.root)
        self.assertIs(pixels["apple_metal_gpu"]["ok"], False)
        self.assertFalse(pixels["ok"])
