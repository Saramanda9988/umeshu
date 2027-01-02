"""Unit tests for Android Mesa Zink packaging, Meson flags, submodule pin, and release workflow wiring."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android
import upstream

BUILD_ANDROID = ROOT / "tools" / "build_android.py"
RELEASE_YML = ROOT / ".github" / "workflows" / "release.yml"


class ZinkAndroidConfigTest(unittest.TestCase):
    def test_zink_meson_flags_prevent_system_egl_shadowing_and_libdrm(self) -> None:
        text = BUILD_ANDROID.read_text(encoding="utf-8")
        marker = "def zink_android(args):"
        idx = text.find(marker)
        self.assertNotEqual(idx, -1, "zink_android() not found in tools/build_android.py")
        next_def = text.find("\ndef ", idx + len(marker))
        body = text[idx:next_def] if next_def != -1 else text[idx:]

        required_flags = (
            '"-Dplatforms=android"',
            '"-Dplatform-sdk-version=33"',
            '"-Dandroid-stub=true"',
            '"-Dandroid-strict=false"',
            '"-Dandroid-libbacktrace=disabled"',
            '"-Dandroid-libperfetto=disabled"',
            '"-Dvulkan-drivers="',
            '"-Dfreedreno-kmds=kgsl"',
            '"-Dgallium-drivers=zink"',
            '"-Dgbm=disabled"',
            '"-Dglx=disabled"',
            '"-Dglvnd=disabled"',
            '"-Dopengl=true"',
            '"-Degl=enabled"',
            '"-Degl-lib-suffix=_mesa"',
            '"-Dgles1=disabled"',
            '"-Dgles2=enabled"',
            '"-Dgles-lib-suffix=_mesa"',
            '"-Dllvm=disabled"',
            '"-Dzstd=disabled"',
            '"-Dexpat=disabled"',
            '"-Dxmlconfig=disabled"',
            '"-Dbuild-tests=false"',
            "'-static-libstdc++'",
        )
        for flag in required_flags:
            with self.subTest(flag=flag):
                self.assertIn(flag, body)

    def test_zink_library_lists_require_suffixed_and_forbid_bare_system_libs(self) -> None:
        self.assertIn("libEGL_mesa.so", build_android.ZINK_ANDROID_REQUIRED_LIBS)
        self.assertIn("libgallium_dri.so", build_android.ZINK_ANDROID_REQUIRED_LIBS)
        for forbidden in ("libEGL.so", "libGLESv2.so", "libGLESv1_CM.so", "libvulkan.so"):
            self.assertIn(forbidden, build_android.ZINK_ANDROID_FORBIDDEN_LIBS)
            self.assertNotIn(forbidden, build_android.ZINK_ANDROID_REQUIRED_LIBS)
            self.assertNotIn(forbidden, build_android.ZINK_ANDROID_OPTIONAL_LIBS)
        for forbidden_dep in ("libhardware.so", "libcutils.so", "libutils.so", "libui.so", "libdrm.so"):
            self.assertIn(forbidden_dep, build_android.ZINK_ANDROID_FORBIDDEN_NEEDED)

    def test_mesa_submodule_pin_and_fork_changes_present(self) -> None:
        mesa = upstream.load_versions()["mesa"]
        self.assertEqual(mesa.get("submodule"), "upstream/mesa")
        self.assertEqual(mesa.get("branch"), "umeshu-26.3.0")
        self.assertEqual(upstream.patches("mesa"), [])

        pin = upstream.submodule_pin("upstream/mesa")
        self.assertIsNotNone(pin, "upstream/mesa must be tracked as a git submodule")

        checkout = ROOT / "upstream" / "mesa"
        if (checkout / ".git").exists():
            row = upstream.inspect("mesa", mesa)
            self.assertEqual(row["state"], "submodule")
            self.assertTrue(row["matches_pin"], f"mesa submodule pin mismatch: {row}")
            self.assertFalse(row["dirty"], f"mesa submodule is dirty: {row}")

            # Spot-check that the key Umeshu fork changes are present on the submodule branch.
            zink_screen = (checkout / "src/gallium/drivers/zink/zink_screen.c").read_text(encoding="utf-8")
            self.assertIn("UMESHU_VULKAN_LIBRARY", zink_screen)
            platform_android = (checkout / "src/egl/drivers/dri2/platform_android.c").read_text(encoding="utf-8")
            self.assertIn("droid_clear_color_buffer_images", platform_android)
            zink_bo = (checkout / "src/gallium/drivers/zink/zink_bo.c").read_text(encoding="utf-8")
            self.assertIn("128 * 1024 * 1024", zink_bo)

    def test_release_workflow_builds_and_verifies_zink_arm64(self) -> None:
        release_text = RELEASE_YML.read_text(encoding="utf-8")
        prebuilt_text = (ROOT / ".github/workflows/prebuilt-android.yml").read_text(encoding="utf-8")
        try:
            import yaml
        except ImportError:
            yaml = None

        if yaml is not None:
            prebuilt_jobs = yaml.safe_load(prebuilt_text)["jobs"]
            self.assertIn("zink-arm64", prebuilt_jobs)
            release_jobs = yaml.safe_load(release_text)["jobs"]
            self.assertIn("prebuilt-android", release_jobs["android-packages"]["needs"])
            self.assertIn("needs.prebuilt-android.result == 'success'", release_jobs["android-packages"]["if"])

        self.assertIn("python3 tools/build_android.py zink-android --out-dir target/zink", prebuilt_text)
        self.assertIn("python3 tools/prebuilt_store.py push zink-arm64", prebuilt_text)
        self.assertIn("python3 tools/prebuilt_store.py pull zink-arm64", release_text)
        self.assertIn('"libEGL_mesa.so", "libgallium_dri.so"', release_text)
        self.assertIn("forbidden_system_libs", release_text)

    def test_turnip_statically_links_libcxx_and_cache_tracks_build_script(self) -> None:
        text = BUILD_ANDROID.read_text(encoding="utf-8")
        marker = "def turnip(args):"
        idx = text.find(marker)
        self.assertNotEqual(idx, -1, "turnip() not found in tools/build_android.py")
        next_def = text.find("\ndef ", idx + len(marker))
        body = text[idx:next_def] if next_def != -1 else text[idx:]

        self.assertIn("'-static-libstdc++'", body)
        self.assertIn("ZINK_ANDROID_FORBIDDEN_NEEDED", body)
        self.assertIn("libc++_shared.so", build_android.ZINK_ANDROID_FORBIDDEN_NEEDED)

        import prebuilt_store
        for comp in ("turnip-arm64", "zink-arm64"):
            spec = prebuilt_store.COMPONENTS[comp]
            self.assertIn("upstream/mesa", spec.submodules)
            self.assertIn("android_ndk", spec.env_params)
            self.assertIn("tools/build_android.py", spec.globs)


if __name__ == "__main__":
    unittest.main()
