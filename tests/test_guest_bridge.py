"""Exercise private Wine loader visibility and per-call instance validation."""

from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform in ("darwin", "linux"), "Unix loader required")
class GuestBridgeTests(unittest.TestCase):
    def test_local_provider_and_legacy_fallback(self):
        guest = ROOT / "crates/umeshu-guest"
        cxx = [os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
               "-I", guest / "include", guest / "tests/bridge.cpp"]
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "bridge"
            local = Path(tmp) / ("ntdll.so" if sys.platform == "darwin" else "libwine_ntdll.so")
            library = "-dynamiclib" if sys.platform == "darwin" else "-shared"
            subprocess.run([*cxx, library, "-fPIC", "-DUMESHU_TEST_OWNER", "-o", local], check=True)
            subprocess.run([*cxx, "-ldl", "-o", driver], check=True)
            env = dict(os.environ)
            env.pop("UMESHU_GUEST32_MODE", None)
            env.pop("UMESHU_SHARED_DATA_MODE", None)
            subprocess.run([driver, "missing"], check=True, env=env)
            env["UMESHU_GUEST32_MODE"] = "window"
            subprocess.run([driver, "missing"], check=True, env=env)
            subprocess.run([driver, local], check=True, env=env)


if __name__ == "__main__":
    unittest.main()
