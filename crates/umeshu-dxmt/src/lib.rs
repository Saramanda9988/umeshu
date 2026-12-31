//! ABI metadata for Umeshu's in-process DXMT bridge.
//!
//! The 32-bit x86 PE COM proxies in `pe/` send fixed-width calls through Wine's
//! WoW64 Unix dispatcher to the native ARM64 DXMT backend in `unix/`. Opaque
//! generation-tagged handles identify native objects across the ABI boundary.
//! The Makefile builds both sides. This crate checks their shared C header.

/// Version carried by every DXMT call header.
pub const UMESHU_DXMT_ABI_VERSION: u32 = 2;
/// Sentinel for an invalid native object handle.
pub const UMESHU_DXMT_HANDLE_INVALID: u64 = 0;

/// Wine Unix call table index shared by DXGI and Direct3D 8 through 11.
pub const UMESHU_DXMT_UNIX_DISPATCH: u32 = 0;
/// Number of entries in each Wine Unix call table.
pub const UMESHU_DXMT_UNIX_FUNC_COUNT: u32 = 1;

/// No backend is active.
pub const UMESHU_DXMT_BACKEND_NONE: u32 = 0;
/// Native DXMT backend on ARM64.
pub const UMESHU_DXMT_BACKEND_DXMT_NATIVE: u32 = 1;
/// Direct Metal rendering on Apple Silicon.
pub const UMESHU_DXMT_BACKEND_METAL_DIRECT: u32 = 2;
/// Software backend used by host tests.
pub const UMESHU_DXMT_BACKEND_MOCK: u32 = 3;

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    #[test]
    fn constants_match_c_header() {
        let header = include_str!("../include/umeshu_dxmt_abi.h");
        for declaration in [
            format!("#define UMESHU_DXMT_ABI_VERSION {UMESHU_DXMT_ABI_VERSION}u"),
            format!("#define UMESHU_DXMT_HANDLE_INVALID ((uint64_t){UMESHU_DXMT_HANDLE_INVALID})"),
            format!("UMESHU_DXMT_UNIX_DISPATCH = {UMESHU_DXMT_UNIX_DISPATCH},"),
            format!("UMESHU_DXMT_UNIX_FUNC_COUNT = {UMESHU_DXMT_UNIX_FUNC_COUNT},"),
            format!("UMESHU_DXMT_BACKEND_NONE = {UMESHU_DXMT_BACKEND_NONE},"),
            format!("UMESHU_DXMT_BACKEND_DXMT_NATIVE = {UMESHU_DXMT_BACKEND_DXMT_NATIVE},"),
            format!("UMESHU_DXMT_BACKEND_METAL_DIRECT = {UMESHU_DXMT_BACKEND_METAL_DIRECT},"),
            format!("UMESHU_DXMT_BACKEND_MOCK = {UMESHU_DXMT_BACKEND_MOCK},"),
        ] {
            assert!(
                header
                    .lines()
                    .any(|line| line.split_whitespace().eq(declaration.split_whitespace())),
                "expected in umeshu_dxmt_abi.h: {declaration}"
            );
        }
    }

    #[test]
    fn native_build_inputs_exist() {
        let root = option_env!("CARGO_MANIFEST_DIR").map_or_else(
            || Path::new(file!()).parent().unwrap().parent().unwrap(),
            Path::new,
        );
        for file in [
            "Cargo.toml",
            "Makefile",
            "README.md",
            "include/umeshu_dxmt_abi.h",
            "include/umeshu_dxmt_d3d10_abi.h",
            "include/umeshu_dxmt_d3d10_defs.h",
            "include/umeshu_dxmt_d3d11_defs.h",
            "include/umeshu_dxmt_d3d8_abi.h",
            "include/umeshu_dxmt_d3d8_defs.h",
            "include/umeshu_dxmt_d3d9_abi.h",
            "include/umeshu_dxmt_d3d9_defs.h",
            "pe/d3d10.def",
            "pe/d3d10_1.def",
            "pe/d3d10_proxy.c",
            "pe/d3d10core.def",
            "pe/d3d10core_proxy.c",
            "pe/d3d11.def",
            "pe/d3d11_proxy.c",
            "pe/d3d8.def",
            "pe/d3d8_proxy.c",
            "pe/d3d9.def",
            "pe/d3d9_proxy.c",
            "pe/d3d_device_cache.h",
            "pe/dxgi.def",
            "pe/dxgi_proxy.c",
            "pe/dxmt_native_bridge.c",
            "pe/dxmt_native_bridge.def",
            "pe/proxy_common.c",
            "pe/proxy_common.h",
            "pe/stamp_wine_builtin.py",
            "tests/d3d_cache_test.h",
            "tests/dxmt_fixture.cpp",
            "tests/render_test.h",
            "tests/test_abi_layout.c",
            "tests/test_com_d3d10_e2e.c",
            "tests/test_com_d3d8_e2e.c",
            "tests/test_com_d3d9_e2e.c",
            "tests/test_com_proxy_e2e.c",
            "tests/test_host_present_e2e.cpp",
            "tests/test_metal_e2e.cpp",
            "tests/test_native_backend.cpp",
            "unix/backend_d3d10_dxmt.cpp",
            "unix/backend_d3d10_mock.cpp",
            "unix/backend_d3d8_dxmt.cpp",
            "unix/backend_d3d8_mock.cpp",
            "unix/backend_d3d9_dxmt.cpp",
            "unix/backend_d3d9_mock.cpp",
            "unix/backend_dxmt.cpp",
            "unix/backend_iface.hpp",
            "unix/backend_metal.mm",
            "unix/backend_mock.cpp",
            "unix/call_sizes.hpp",
            "unix/color_pipeline.hpp",
            "unix/d3d9_common.hpp",
            "unix/d3d_fixed_function.hpp",
            "unix/d3d_raster.hpp",
            "unix/handle_table.hpp",
            "unix/metal_wsi.hpp",
            "unix/present.hpp",
            "unix/renderer.hpp",
            "unix/surface_dc.hpp",
            "unix/unix_dispatch.cpp",
            "unix/wine_unix_entry.hpp",
            "unix/wsi_modes.hpp",
        ] {
            assert!(root.join(file).is_file(), "missing build input: {file}");
        }
    }
}
