"""Unit tests for Wine platform profiles and module pruning rules."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import wine_prune  # noqa: E402


def _all_seed_modules(platform: str = "android") -> list[str]:
    return [mod for group in wine_prune.seed_keep_groups(platform).values() for mod in group]


class WinePrunePolicyTest(unittest.TestCase):
    def test_seed_keep_groups_has_no_duplicates(self) -> None:
        for platform in ("android", "macos"):
            with self.subTest(platform=platform):
                all_seeds = _all_seed_modules(platform)
                self.assertEqual(len(all_seeds), len(set(all_seeds)), "duplicate module in SEED_KEEP_GROUPS")

    def test_visual_novel_imports_on_both_platforms(self) -> None:
        required = {
            "dlls/d2d1", "dlls/oleacc", "dlls/xaudio2_8", "dlls/hhctrl.ocx", "dlls/winspool.drv",
            "dlls/wbemprox", "dlls/mfmediaengine", "dlls/msvcr110", "dlls/msvcp110",
        }
        for platform in ("android", "macos"):
            with self.subTest(platform=platform):
                self.assertEqual(required.difference(_all_seed_modules(platform)), set())
                self.assertEqual(required.intersection(wine_prune.I386_ONLY_MODULES), set())

    def test_font_name_tables_survive_wine_install_and_inf_pruning(self) -> None:
        pages = (932, 936, 950, 1361, *range(10000, 10009), 10010, 10017, 10021,
                 10029, 10079, 10081, 10082, 20127, 20949)
        required = [f"c_{code}.nls" for code in pages]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            nls = root / "share/wine/nls"
            nls.mkdir(parents=True)
            for name in required + ["c_037.nls"]:
                (nls / name).touch()
            inf = nls.parent / "wine.inf"
            inf.write_text("[NlsFiles]\nc_037.nls\n" + "\n".join(required) + "\n", encoding="utf-8")
            self.assertEqual(wine_prune.prune_installed_nls(root), (1, 1))
            self.assertEqual({f.name for f in nls.iterdir()}, set(required))
            self.assertEqual(inf.read_text(encoding="utf-8").splitlines(), ["[NlsFiles]", *required])

    def test_platform_drivers_and_configure_flags(self) -> None:
        android = set(_all_seed_modules())
        macos = set(_all_seed_modules("macos"))
        self.assertEqual(android, set(_all_seed_modules("android")))
        self.assertEqual(android - macos, {"dlls/wineandroid.drv", "dlls/wineaaudio.drv"})
        self.assertEqual(macos - android, {"dlls/winemac.drv", "dlls/winecoreaudio.drv"})
        self.assertTrue({
            "dlls/winevulkan", "dlls/vulkan-1", "dlls/opengl32", "dlls/wow64", "dlls/wow64cpu",
            "dlls/wow64win", "dlls/xtajit64", "dlls/d3d11", "dlls/d3dx9_43", "dlls/msvcrt",
            "dlls/winegstreamer", "dlls/shell32",
        }.issubset(android & macos))

        # Exercise the resolver even on CI checkouts without a Wine submodule.
        with tempfile.TemporaryDirectory() as tmp:
            wine_dir = Path(tmp)
            (wine_dir / "configure.ac").write_text(
                "".join(f"WINE_CONFIG_MAKEFILE({mod})\n" for mod in sorted(android | macos)),
                encoding="utf-8",
            )
            default = wine_prune.resolve_profile(wine_dir)
            self.assertEqual(default, wine_prune.resolve_profile(wine_dir, platform="android"))
            self.assertEqual(set(default["keep_modules"]), android)
            self.assertIn("--without-coreaudio", default["extra_configure_flags"])
            self.assertIn("--without-va", default["extra_configure_flags"])
            self.assertNotIn("dlls/winecrt0", default["keep_modules"])
            profile = wine_prune.resolve_profile(wine_dir, platform="macos")
            self.assertEqual(set(profile["keep_modules"]), macos)
            self.assertEqual(set(profile["disabled_modules"]), android - macos)
            flags = profile["extra_configure_flags"]
            self.assertNotIn("--without-coreaudio", flags)
            for flag in ("--disable-win16", "--disable-po", "--without-x", "--without-wayland", "--with-coreaudio"):
                self.assertIn(flag, flags)

    def test_i386_only_modules_has_no_duplicates_and_all_seeded(self) -> None:
        i386_only = list(wine_prune.I386_ONLY_MODULES)
        self.assertEqual(len(i386_only), len(set(i386_only)), "duplicate module in I386_ONLY_MODULES")
        missing = sorted(set(i386_only) - set(_all_seed_modules()))
        self.assertEqual(missing, [], f"I386_ONLY_MODULES not present in SEED_KEEP_GROUPS: {missing}")

    def test_d3dx9_versions_and_arch_policy(self) -> None:
        seeds = set(_all_seed_modules())
        i386_only = set(wine_prune.I386_ONLY_MODULES)
        expected = {f"dlls/d3dx9_{v}" for v in range(24, 44)}
        self.assertTrue(expected.issubset(seeds), f"missing d3dx9 modules: {sorted(expected - seeds)}")

        # d3dx9_36 is forwarded to by d3dx10_43.spec; 42 and 43 stay full-arch.
        for full_arch in ("dlls/d3dx9_36", "dlls/d3dx9_42", "dlls/d3dx9_43"):
            self.assertNotIn(full_arch, i386_only, f"{full_arch} must remain full-arch")

        expected_i386 = {f"dlls/d3dx9_{v}" for v in range(24, 42)} - {"dlls/d3dx9_36"}
        self.assertTrue(
            expected_i386.issubset(i386_only),
            f"expected legacy d3dx9 modules in I386_ONLY_MODULES: {sorted(expected_i386 - i386_only)}",
        )

    def test_d3dx10_and_d3dx11_versions_full_arch(self) -> None:
        seeds = set(_all_seed_modules())
        i386_only = set(wine_prune.I386_ONLY_MODULES)
        expected = {f"dlls/d3dx10_{v}" for v in range(33, 44)} | {"dlls/d3dx11_42", "dlls/d3dx11_43"}
        self.assertTrue(expected.issubset(seeds), f"missing d3dx10/11 modules: {sorted(expected - seeds)}")
        self.assertEqual(sorted(expected & i386_only), [], "d3dx10/11 modules must remain full-arch")

    def test_d3dcompiler_versions_and_arch_policy(self) -> None:
        seeds = set(_all_seed_modules())
        i386_only = set(wine_prune.I386_ONLY_MODULES)
        expected = {f"dlls/d3dcompiler_{v}" for v in range(33, 44)} | {
            "dlls/d3dcompiler_46",
            "dlls/d3dcompiler_47",
        }
        self.assertTrue(expected.issubset(seeds), f"missing d3dcompiler modules: {sorted(expected - seeds)}")

        # Wine 12's d3dx10_33..41 and d3d10 hard-import d3dcompiler_* on 64-bit,
        # so every d3dcompiler version must remain full-arch.
        self.assertEqual(sorted(expected & i386_only), [], "d3dcompiler modules must remain full-arch")

    def test_dxvk_and_d3dx_core_dlls_full_arch(self) -> None:
        seeds = set(_all_seed_modules())
        i386_only = set(wine_prune.I386_ONLY_MODULES)
        expected = {
            "dlls/opengl32",
            "dlls/d3dxof",
            "dlls/d3d8",
            "dlls/d3d9",
            "dlls/d3d10",
            "dlls/d3d10_1",
            "dlls/d3d10core",
            "dlls/d3d11",
            "dlls/dxgi",
        }
        self.assertTrue(expected.issubset(seeds), f"missing core D3D/OpenGL modules: {sorted(expected - seeds)}")
        self.assertEqual(sorted(expected & i386_only), [], "core D3D/OpenGL modules must remain full-arch")

    def test_resolve_profile_on_available_wine_tree(self) -> None:
        fork_dir = ROOT / "upstream" / "wine"
        vanilla_dir = ROOT / "upstream" / "src" / "wine"
        wine_dir = fork_dir if (fork_dir / "configure.ac").is_file() else vanilla_dir
        if not (wine_dir / "configure.ac").is_file():
            self.skipTest("neither upstream/wine nor upstream/src/wine configure.ac is present")
        if wine_dir == vanilla_dir:
            with self.assertRaises(RuntimeError) as ctx:
                wine_prune.resolve_profile(vanilla_dir)
            self.assertIn("dlls/wineaaudio.drv", str(ctx.exception))
        profile = wine_prune.resolve_profile(wine_dir, allow_missing_fork_modules=wine_dir == vanilla_dir)

        macos = wine_prune.resolve_profile(wine_dir, platform="macos")
        self.assertEqual(macos["dangling_forwarders"], [])
        self.assertEqual(macos["missing_wineboot_delayimports"], [])
        if wine_dir == fork_dir:
            self.assertEqual(macos["missing_i386_enable_archs"], [])
            self.assertEqual(profile["missing_i386_enable_archs"], [])
        self.assertIn("dlls/winemac.drv", macos["keep_modules"])
        self.assertIn("dlls/winecoreaudio.drv", macos["keep_modules"])
        self.assertNotIn("dlls/wineandroid.drv", macos["keep_modules"])
        self.assertNotIn("dlls/wineaaudio.drv", macos["keep_modules"])

        self.assertEqual(profile["dangling_forwarders"], [])
        self.assertEqual(profile["missing_wineboot_delayimports"], [])
        keep = set(profile["keep_modules"])
        i386_only = set(profile["i386_only_modules"])
        self.assertTrue(i386_only.issubset(keep))
        for mod in (
            "dlls/opengl32",
            "dlls/d3dxof",
            "dlls/d3d8",
            "dlls/d3d10",
            "dlls/d3d10_1",
            "dlls/d3d10core",
            "dlls/d3dx9_36",
            "dlls/d3dx9_42",
            "dlls/d3dx9_43",
            "dlls/d3dx10_33",
            "dlls/d3dx10_43",
            "dlls/d3dx11_42",
            "dlls/d3dx11_43",
            "dlls/d3dcompiler_39",
            "dlls/d3dcompiler_42",
            "dlls/d3dcompiler_43",
            "dlls/d3dcompiler_46",
            "dlls/d3dcompiler_47",
        ):
            self.assertIn(mod, keep)
            self.assertNotIn(mod, i386_only)

    def test_rejects_64bit_forwarder_to_i386_only(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wine_dir = Path(tmp)
            (wine_dir / "configure.ac").write_text(
                "WINE_CONFIG_MAKEFILE(dlls/caller)\n"
                "WINE_CONFIG_MAKEFILE(dlls/legacy)\n",
                encoding="utf-8",
            )
            caller = wine_dir / "dlls" / "caller"
            legacy = wine_dir / "dlls" / "legacy"
            caller.mkdir(parents=True)
            legacy.mkdir(parents=True)
            (caller / "Makefile.in").write_text("MODULE = caller.dll\n", encoding="utf-8")
            (caller / "caller.spec").write_text("@ stdcall Foo() legacy.Foo\n", encoding="utf-8")
            (legacy / "Makefile.in").write_text("MODULE = legacy.dll\n", encoding="utf-8")
            (legacy / "legacy.spec").write_text("@ stdcall Foo()\n", encoding="utf-8")

            with (
                mock.patch.dict(wine_prune.SEED_KEEP_GROUPS, {"test": ("dlls/caller", "dlls/legacy")}, clear=True),
                mock.patch.object(wine_prune, "I386_ONLY_MODULES", ("dlls/legacy",)),
            ):
                with self.assertRaises(RuntimeError) as ctx:
                    wine_prune.resolve_profile(wine_dir)
                self.assertIn("forward to i386-only modules", str(ctx.exception))

    def test_allow_missing_fork_modules_still_rejects_unknown_seed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wine_dir = Path(tmp)
            (wine_dir / "configure.ac").write_text("WINE_CONFIG_MAKEFILE(dlls/present)\n", encoding="utf-8")
            present = wine_dir / "dlls" / "present"
            present.mkdir(parents=True)
            (present / "Makefile.in").write_text("MODULE = present.dll\n", encoding="utf-8")

            with (
                mock.patch.dict(
                    wine_prune.SEED_KEEP_GROUPS,
                    {"test": ("dlls/present", "dlls/wineaaudio.drv", "dlls/typo")},
                    clear=True,
                ),
                mock.patch.object(wine_prune, "I386_ONLY_MODULES", ()),
            ):
                with self.assertRaises(RuntimeError) as ctx:
                    wine_prune.resolve_profile(wine_dir, allow_missing_fork_modules=True)
                self.assertIn("dlls/typo", str(ctx.exception))
                self.assertNotIn("dlls/wineaaudio.drv", str(ctx.exception))

    def test_reports_missing_enable_archs_for_i386_only_module(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wine_dir = Path(tmp)
            (wine_dir / "configure.ac").write_text(
                "WINE_CONFIG_MAKEFILE(dlls/legacy_ok)\n"
                "WINE_CONFIG_MAKEFILE(dlls/legacy_missing)\n",
                encoding="utf-8",
            )
            ok_dir = wine_dir / "dlls" / "legacy_ok"
            missing_dir = wine_dir / "dlls" / "legacy_missing"
            ok_dir.mkdir(parents=True)
            missing_dir.mkdir(parents=True)
            (ok_dir / "Makefile.in").write_text("MODULE = legacy_ok.dll\nENABLE_ARCHS = i386\n", encoding="utf-8")
            (missing_dir / "Makefile.in").write_text("MODULE = legacy_missing.dll\n", encoding="utf-8")

            with (
                mock.patch.dict(
                    wine_prune.SEED_KEEP_GROUPS,
                    {"test": ("dlls/legacy_ok", "dlls/legacy_missing")},
                    clear=True,
                ),
                mock.patch.object(wine_prune, "I386_ONLY_MODULES", ("dlls/legacy_ok", "dlls/legacy_missing")),
            ):
                profile = wine_prune.resolve_profile(wine_dir)
                self.assertEqual(profile["missing_i386_enable_archs"], ["dlls/legacy_missing"])

    def test_pure_unixlib_module_resolves_cleanly(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wine_dir = Path(tmp)
            (wine_dir / "configure.ac").write_text("WINE_CONFIG_MAKEFILE(dlls/wineaaudio.drv)\n", encoding="utf-8")
            mod_dir = wine_dir / "dlls" / "wineaaudio.drv"
            mod_dir.mkdir(parents=True)
            (mod_dir / "Makefile.in").write_text(
                "UNIXLIB = wineaaudio.so\nSOURCES = aaudio.c\n",
                encoding="utf-8",
            )
            (mod_dir / "aaudio.c").write_text("int ok;\n", encoding="utf-8")

            with (
                mock.patch.dict(wine_prune.SEED_KEEP_GROUPS, {"platform_drivers": ("dlls/wineaaudio.drv",)}, clear=True),
                mock.patch.object(wine_prune, "I386_ONLY_MODULES", ()),
            ):
                profile = wine_prune.resolve_profile(wine_dir)
                self.assertEqual(profile["keep_modules"], ["dlls/wineaaudio.drv"])
                self.assertEqual(profile["kept_unixlibs"], ["wineaaudio.so"])
                self.assertEqual(profile["dangling_forwarders"], [])

    def test_prune_installed_nls_removes_unused_icudtl_dat(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            install_dir = Path(tmp)
            nls_dir = install_dir / "share" / "wine" / "nls"
            nls_dir.mkdir(parents=True)
            (nls_dir / "locale.nls").write_bytes(b"keep")
            (nls_dir / "c_037.nls").write_bytes(b"drop")
            (nls_dir / "icudtl.dat").write_bytes(b"icu-data")

            removed_files, _ = wine_prune.prune_installed_nls(install_dir)
            self.assertEqual(removed_files, 2)
            self.assertTrue((nls_dir / "locale.nls").is_file())
            self.assertFalse((nls_dir / "c_037.nls").exists())
            self.assertFalse((nls_dir / "icudtl.dat").exists())

            # Preserves icudtl.dat if icu.dll is actually installed.
            (nls_dir / "icudtl.dat").write_bytes(b"icu-data")
            icu_dir = install_dir / "lib" / "wine" / "aarch64-windows"
            icu_dir.mkdir(parents=True)
            (icu_dir / "icu.dll").write_bytes(b"PE")
            removed_files, _ = wine_prune.prune_installed_nls(install_dir)
            self.assertEqual(removed_files, 0)
            self.assertTrue((nls_dir / "icudtl.dat").is_file())


if __name__ == "__main__":
    unittest.main()
