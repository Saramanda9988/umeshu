"""Host-side unit tests for Android SurfaceControl geometry clipping."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOST_CPP_DIR = ROOT / "platforms" / "android" / "umeshu" / "src" / "main" / "cpp" / "host"

TEST_SRC = r"""
#include "surface_geometry.hpp"

#include <cassert>

int main() {
    using umeshu_host::SurfaceRect;
    using umeshu_host::clip_surface_geometry;

    SurfaceRect src{}, dst{};

    // Fit (1280x720 on 2400x1080): centered pillarbox, full source.
    {
        const int32_t vp[4] = {240, 0, 1920, 1080};
        assert(clip_surface_geometry(1280, 720, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 0 && src.right == 1280 && src.bottom == 720);
        assert(dst.left == 240 && dst.top == 0 && dst.right == 2160 && dst.bottom == 1080);
    }

    // Integer (1280x720 on 2400x1080): 1x centered, full source.
    {
        const int32_t vp[4] = {560, 180, 1280, 720};
        assert(clip_surface_geometry(1280, 720, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 0 && src.right == 1280 && src.bottom == 720);
        assert(dst.left == 560 && dst.top == 180 && dst.right == 1840 && dst.bottom == 900);
    }

    // Stretch (1280x720 on 2400x1080): full screen, full source.
    {
        const int32_t vp[4] = {0, 0, 2400, 1080};
        assert(clip_surface_geometry(1280, 720, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 0 && src.right == 1280 && src.bottom == 720);
        assert(dst.left == 0 && dst.top == 0 && dst.right == 2400 && dst.bottom == 1080);
    }

    // Fill vertical crop (1x and 2x upscaled): non-negative dst, symmetric src crop.
    {
        const int32_t vp[4] = {0, -135, 2400, 1350};
        assert(clip_surface_geometry(1280, 720, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 72 && src.right == 1280 && src.bottom == 648);
        assert(dst.left == 0 && dst.top == 0 && dst.right == 2400 && dst.bottom == 1080);

        assert(clip_surface_geometry(2560, 1440, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 144 && src.right == 2560 && src.bottom == 1296);
        assert(dst.left == 0 && dst.top == 0 && dst.right == 2400 && dst.bottom == 1080);
    }

    // Fill horizontal crop (21:9 on 16:9).
    {
        const int32_t vp[4] = {-320, 0, 2560, 1080};
        assert(clip_surface_geometry(2560, 1080, vp, 1920, 1080, src, dst));
        assert(src.left == 320 && src.top == 0 && src.right == 2240 && src.bottom == 1080);
        assert(dst.left == 0 && dst.top == 0 && dst.right == 1920 && dst.bottom == 1080);
    }

    // Overhanging popup and completely off-screen popup.
    {
        const int32_t vp[4] = {2200, 980, 400, 200};
        assert(clip_surface_geometry(400, 200, vp, 2400, 1080, src, dst));
        assert(src.left == 0 && src.top == 0 && src.right == 200 && src.bottom == 100);
        assert(dst.left == 2200 && dst.top == 980 && dst.right == 2400 && dst.bottom == 1080);

        const int32_t off[4] = {2500, 0, 200, 200};
        assert(!clip_surface_geometry(200, 200, off, 2400, 1080, src, dst));
    }

    return 0;
}
"""


class SurfaceGeometryTest(unittest.TestCase):
    def test_clip_surface_geometry(self):
        compiler = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("no C++ compiler on PATH")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test_surface_geometry.cpp"
            exe = Path(tmp) / "test_surface_geometry"
            src.write_text(TEST_SRC, encoding="utf-8")
            subprocess.run(
                [compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                 f"-I{HOST_CPP_DIR}", str(src), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
