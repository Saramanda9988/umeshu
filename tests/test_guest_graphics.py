"""Keep generated WoW64 dispatch tables consistent with the reviewed bridge policies."""

from pathlib import Path
import subprocess
import sys
import unittest


ROOT = Path(__file__).resolve().parents[1]


class GuestGraphicsTests(unittest.TestCase):
    @unittest.skipUnless(
        (ROOT / "upstream/wine/dlls/opengl32/unix_thunks.c").is_file()
        and (ROOT / "upstream/dxmt/src/winemetal/unix/winemetal_unix.c").is_file(),
        "Wine and DXMT checkouts required",
    )
    def test_generated_dispatch_coverage(self):
        subprocess.run([sys.executable, ROOT / "tests/guest-gl/verify_guest_gl.py", "--static-only"], check=True)
