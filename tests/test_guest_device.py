"""Headless Android test acceptance requires matching probe and producer evidence."""
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    "guest_android_device", Path(__file__).parent / "guest-probe" / "android_device.py"
)
device = importlib.util.module_from_spec(spec)
spec.loader.exec_module(device)


class GuestDeviceTest(unittest.TestCase):
    def test_matrix(self):
        cases = list(device.cases(True))
        self.assertEqual(len(set(cases)), len(cases))
        self.assertIn(("window", "relocated", "candidate", "x86_laa", "threads17"), cases)
        self.assertIn(("window", "fixed", "candidate", "mixed", "ipc"), cases)
        self.assertIn(("identity", "relocated", "candidate", "x64", "exceptions"), cases)
        self.assertFalse(any(case[:2] == ("identity", "relocated") and case[3] == "x86" for case in cases))

    def test_mixed_guest_requires_matching_child(self):
        def success(text):
            return device.evaluate(text, 42, 4096, "window", "fixed", "candidate", "mixed", "ipc")
        report = "\n".join([
            "layout 123 x64 identity fixed 4096",
            "layout 456 x86 window fixed 4096",
            "exit 123 42 guest_launcher_x64.exe",
            "exit 456 42 guest_probe_x86.exe",
            "GUEST_LAUNCHER_X64_IPC_OK child_exit=42",
        ])
        self.assertTrue(success(report))
        self.assertFalse(success(report.replace("layout 456", "layout 789")))
        self.assertFalse(success(report.replace("window", "identity")))
        self.assertFalse(success(report.replace("exit 456 42", "exit 456 0")))
        self.assertFalse(success(report + "\nfatal 456 7 c0000005"))
        self.assertFalse(success(report.replace("4096", "16384")))

    def test_audio_requires_probe_owned_metrics(self):
        case = ("window", "relocated", "candidate", "audio_x86", "nonzero")
        sample = "PCM_NONZERO_DONE\nlayout 9 x86 window relocated 4096\naudio 9 96000 0\nexit 9 0 guest_audio_x86.exe"
        self.assertTrue(device.evaluate(sample, 0, 4096, *case))
        self.assertFalse(device.evaluate(sample.replace("audio 9", "audio 8"), 0, 4096, *case))
        for count in (0, 1000, 48000, 88200, 95998, 96002, 192000):
            with self.subTest(count=count):
                self.assertFalse(device.evaluate(sample.replace("96000", str(count)), 0, 4096, *case))
        for text in (
            sample.replace("96000 0", "96000 1"),
            sample.replace("audio 9", "audio 9 100 2\naudio 9"),
            sample.replace("audio 9", "audio 9 100 0\naudio 9 98 0\naudio 9"),
            sample.replace("exit 9", "exit 10"),
            sample.replace("guest_audio_x86", "guest_audio_x64"),
            sample.replace("audio 9", "audio 9 1000 0\naudio 90"),
            sample.replace("layout 9", "layout 8"),
        ):
            self.assertFalse(device.evaluate(text, 0, 4096, *case))
        silent = sample.replace("NONZERO", "SILENT")
        self.assertFalse(device.evaluate(silent, 0, 4096, *case[:-1], "silent"))
        self.assertTrue(device.evaluate(silent.replace("96000", "0"), 0, 4096, *case[:-1], "silent"))
        self.assertFalse(device.evaluate(silent.replace("96000 0", "0 3"), 0, 4096, *case[:-1], "silent"))
        self.assertFalse(device.evaluate(silent.replace("audio 9 96000", "audio 1 0"), 0, 4096, *case[:-1], "silent"))

    def simulate_device(self, problem):
        packages = []
        removed = []

        def adb(*argv, **kwargs):
            action, *args = argv[3:]
            if action == "shell":
                if args[:3] == ["pm", "list", "packages"]:
                    packages.append(args[-1])
                    text = "package:" + args[-1] if problem == "occupied" else ""
                elif args[:2] == ["pm", "path"]:
                    text = "/data/app/test/base.apk"
                elif args[0] == "mktemp":
                    text = "/data/local/tmp/umeshu-guest-Ab123456"
                elif "run-as" in args[0]:
                    raise subprocess.CalledProcessError(1, argv, stderr="run-as: Permission denied")
                elif args[0] == "rm":
                    self.assertEqual(args[2], "/data/local/tmp/umeshu-guest-Ab123456")
                    text = ""
                else:
                    text = {"uname": "aarch64", "getconf": "4096", "getprop": "Android"}[args[0]]
            elif action == "install":
                self.assertNotIn("-r", args)
                if problem == "denied":
                    raise subprocess.CalledProcessError(7, argv, output="Failure [INSTALL_FAILED_USER_RESTRICTED]")
                if problem == "install error":
                    raise subprocess.CalledProcessError(8, argv, output="Failure [INSTALL_FAILED_INVALID_APK]")
                text = "Failure" if problem == "ambiguous" else "Performing Streamed Install\nSuccess\n"
            elif action == "push":
                text = ""
            elif action == "uninstall":
                removed.append(args[0])
                text = "Success"
            else:
                self.fail(argv)
            return subprocess.CompletedProcess(argv, 0, text)

        with tempfile.TemporaryDirectory() as tmp, patch.object(device, "prepare", return_value={}), \
             patch.object(device, "run", side_effect=adb), patch.object(subprocess, "run", side_effect=AssertionError):
            code = device.run_report(SimpleNamespace(serial="fake", legacy_fex=None), Path(tmp))
            report = json.loads((Path(tmp) / "result.json").read_text())
        self.assertEqual(report["exit_code"], code)
        self.assertEqual(packages, [report["package"]])
        self.assertRegex(report["package"], r"^io\.umeshu\.guestqa\.q[a-f0-9]{16}$")
        return report, removed

    def test_install_refusal_does_not_remove_package(self):
        for issue, status, exit_code, command_code in [
            ("occupied", "blocked", 2, None),
            ("denied", "blocked", 2, 7),
            ("ambiguous", "error", 3, None),
            ("install error", "error", 3, 8),
        ]:
            with self.subTest(issue=issue):
                report, removed = self.simulate_device(issue)
                self.assertEqual(report["status"], status)
                self.assertEqual(report["exit_code"], exit_code)
                self.assertEqual(report.get("command_exit_code"), command_code)
                self.assertEqual(report["stage"], "install")
                self.assertEqual(removed, [])

    def test_run_as_error_removes_only_this_package(self):
        report, removed = self.simulate_device("run-as denied")
        self.assertEqual(report["status"], "blocked")
        self.assertEqual(report["stage"], "staging")
        self.assertEqual(report["command_exit_code"], 1)
        self.assertEqual(report["exit_code"], 2)
        self.assertTrue(report["removed"])
        self.assertEqual(removed, [report["package"]])

    def test_abi_mismatch_must_be_classified(self):
        case = ("identity", "relocated", "legacy", "x64", "basic")
        text = "unavailable 123 c0000059 guest_fex_abi"
        self.assertTrue(device.evaluate(text, 89, 4096, *case))
        self.assertFalse(device.evaluate(text, 42, 4096, *case))
        self.assertFalse(device.evaluate(text + "\nGUEST_PROBE_START", 89, 4096, *case))
        self.assertFalse(device.evaluate("", 89, 4096, *case))


class GuestGraphicsMatrixTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        graphics_spec = importlib.util.spec_from_file_location(
            "guest_graphics", Path(__file__).parent / "guest-probe" / "android_graphics.py"
        )
        graphics = importlib.util.module_from_spec(graphics_spec)
        graphics_spec.loader.exec_module(graphics)
        cls.graphics = graphics

    def test_generated_public_scenarios(self):
        from tools.scenarios.schema import validate_scenario
        graphics = self.graphics
        matrix, manifest = graphics.generate(graphics.GROUPS)
        cases = [entry["inline"] for entry in matrix["scenarios"]]
        self.assertEqual(len({case["id"] for case in cases}), 23)
        for case in cases:
            with self.subTest(scenario=case["id"]):
                validate_scenario(case)
                if "game_key" in case:
                    self.assertIn(case["game_key"], manifest["games"])
                _, group, arch, mode, shared = case["id"].split("-")
                env = case["settings"]["env_overrides"]
                self.assertEqual(env["UMESHU_GUEST32_MODE"], mode)
                self.assertEqual(env["UMESHU_SHARED_DATA_MODE"], shared)
                exits = [step["assert_exit"] for step in case["steps"] if "assert_exit" in step]
                self.assertTrue(exits)
                for expectation in exits:
                    self.assertTrue(expectation["private_server_stopped"])
                    diag = expectation["diagnostics"]
                    self.assertIn("guest_address_space_unavailable", diag["forbid_codes"])
                    if mode == "identity" and shared == "fixed":
                        self.assertTrue(diag["forbid_events"])
                    else:
                        self.assertTrue(any(rule.get("details", {}).get("guest_arch") == arch
                                            for rule in diag["has_events"]))
                if group == "mixed":
                    self.assertEqual(arch, "x86")
                    self.assertEqual(case["fixture"], "dxvk_mixed_wsi")

    def test_d3d9_readbacks_must_match_same_backend(self):
        cases, _ = self.graphics.generate(("d3d9", "indexed", "mixed"))
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            scenarios = {}
            for entry in cases["scenarios"]:
                case = entry["inline"]["id"]
                arch = case.split("-")[2]
                folder = directory / f"{case}-r1"
                folder.mkdir()
                report = {
                    "ok": True, "arch": arch,
                    "dlls": {"dxvk_native_bridge": arch == "x86", "d3d_arm64ec": arch == "x64"},
                    "resources": {"created": 7, "released": 7},
                    "readback": {"corner_rgba": [26, 51, 77, 255], "center_rgba": [128, 64, 64, 255],
                                 "width": 64, "height": 64, "fnv1a_32": "0x54064ac4"},
                }
                prefix = "WSI_LAUNCHER_PE_OK\n" if "-mixed-" in case else ""
                (folder / "stdout.log").write_text(prefix + json.dumps(report))
                scenarios[case] = {"runs": [{"repeat": 1, "status": "passed"}]}
            (directory / "matrix-result.json").write_text(json.dumps({
                "matrix_id": cases["id"], "scenarios": scenarios, "status": "passed"
            }))
            self.assertEqual(self.graphics.check_d3d9(directory), {"x86": "0x54064ac4", "x64": "0x54064ac4"})
            native = directory / "guest-d3d9-x64-identity-relocated-r1/stdout.log"
            text = native.read_text()
            native.write_text(text.replace('"d3d_arm64ec": true', '"d3d_arm64ec": false'))
            with self.assertRaisesRegex(ValueError, "ARM64EC"):
                self.graphics.check_d3d9(directory)
            native.write_text(text)
            log = directory / "guest-indexed-x86-window-relocated-r1/stdout.log"
            text = log.read_text()
            for original, wrong in [("54064ac4", "54064ac5"), ('"released": 7', '"released": 6'),
                                    ("128, 64, 64", "0, 0, 0"), ('"dxvk_native_bridge": true',
                                    '"dxvk_native_bridge": false')]:
                with self.subTest(original=original):
                    log.write_text(text.replace(original, wrong))
                    with self.assertRaises(ValueError):
                        self.graphics.check_d3d9(directory)
