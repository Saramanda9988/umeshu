"""Unit tests for Android Mesa Zink packaging, Meson flags, patches, and release workflow wiring."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_android
import upstream

BUILD_ANDROID = ROOT / "tools" / "build_android.py"
RELEASE_YML = ROOT / ".github" / "workflows" / "release.yml"
MESA_PATCHES_DIR = ROOT / "upstream" / "mesa" / "patches"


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

    def test_mesa_patches_exist_and_apply_cleanly_when_checkout_present(self) -> None:
        patch_names = [p.name for p in upstream.patches("mesa")]
        self.assertIn("0001-android-stub-static-hardware.patch", patch_names)
        self.assertIn("0002-zink-android-vulkan-library-env.patch", patch_names)
        self.assertIn("0003-meson-android-kgsl-zink-no-libdrm.patch", patch_names)
        self.assertIn("0004-android-egl-zink-without-drm.patch", patch_names)
        self.assertIn("0005-android-egl-opengl-and-dmabuf-without-libdrm.patch", patch_names)
        self.assertIn("0006-egl-dri2-gl31-compat-when-supported.patch", patch_names)
        self.assertIn("0007-zink-android-bo-cache-and-device-lost.patch", patch_names)

        checkout = upstream.UPSTREAM / "src" / "mesa"
        if (checkout / ".git").exists():
            rev = upstream.load_versions()["mesa"]["rev"]
            with tempfile.TemporaryDirectory(prefix="mesa-patch-test-") as td:
                td_path = Path(td)
                lf_patches = []
                for patch in upstream.patches("mesa"):
                    staged = td_path / patch.name
                    staged.write_bytes(patch.read_bytes().replace(b"\r\n", b"\n"))
                    lf_patches.append(staged)
                upstream.prepare_tree(
                    td_path / "mesa",
                    checkout,
                    rev,
                    lf_patches,
                )

    def test_release_workflow_builds_and_verifies_zink_arm64(self) -> None:
        text = RELEASE_YML.read_text(encoding="utf-8")
        try:
            import yaml
        except ImportError:
            yaml = None

        if yaml is not None:
            data = yaml.safe_load(text)
            jobs = data["jobs"]
            self.assertIn("zink-arm64", jobs)
            self.assertIn("zink-arm64", jobs["android-packages"]["needs"])
            self.assertIn("zink-arm64", jobs["cleanup-handoff-caches"]["needs"])
            self.assertIn("needs.zink-arm64.result == 'success'", jobs["android-packages"]["if"])

        self.assertIn("python3 tools/build_android.py zink-android --out-dir target/zink", text)
        self.assertIn("handoff-${{ github.run_id }}-zink-arm64-${{ github.run_attempt }}", text)
        self.assertIn('"libEGL_mesa.so", "libgallium_dri.so"', text)
        self.assertIn("forbidden_system_libs", text)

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

        wf = RELEASE_YML.read_text(encoding="utf-8")
        self.assertIn(
            "key: turnip-v3-${{ env.ANDROID_NDK_VERSION }}-${{ needs.prepare.outputs.mesa_rev }}-${{ hashFiles('upstream/mesa/patches/**', 'tools/build_android.py') }}",
            wf,
        )


if __name__ == "__main__":
    unittest.main()
