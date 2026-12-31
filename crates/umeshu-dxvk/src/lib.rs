//! ABI metadata for Umeshu's in-process DXVK bridge.
//!
//! The 32-bit x86 PE COM proxies in `pe/` send fixed-width calls through Wine's
//! WoW64 Unix dispatcher to the native ARM64 DXVK backend in `unix/`. Opaque
//! generation-tagged handles identify native objects across the ABI boundary.
//! The Makefile builds both sides. This crate checks their shared C header.

/// Version carried by every DXVK call header.
pub const UMESHU_DXVK_ABI_VERSION: u32 = 2;
/// Sentinel for an invalid native object handle.
pub const UMESHU_DXVK_HANDLE_INVALID: u64 = 0;

/// Wine Unix call table index shared by DXGI and Direct3D 8 through 11.
pub const UMESHU_DXVK_UNIX_DISPATCH: u32 = 0;
/// Number of entries in each Wine Unix call table.
pub const UMESHU_DXVK_UNIX_FUNC_COUNT: u32 = 1;

/// No backend is active.
pub const UMESHU_DXVK_BACKEND_NONE: u32 = 0;
/// Native DXVK backend on ARM64.
pub const UMESHU_DXVK_BACKEND_DXVK_NATIVE: u32 = 1;
/// Software backend used by host tests.
pub const UMESHU_DXVK_BACKEND_MOCK: u32 = 2;

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    #[test]
    fn constants_match_c_header() {
        let header = include_str!("../include/umeshu_dxvk_abi.h");
        for declaration in [
            format!("#define UMESHU_DXVK_ABI_VERSION {UMESHU_DXVK_ABI_VERSION}u"),
            format!("#define UMESHU_DXVK_HANDLE_INVALID ((uint64_t){UMESHU_DXVK_HANDLE_INVALID})"),
            format!("UMESHU_DXVK_UNIX_DISPATCH = {UMESHU_DXVK_UNIX_DISPATCH},"),
            format!("UMESHU_DXVK_UNIX_FUNC_COUNT = {UMESHU_DXVK_UNIX_FUNC_COUNT},"),
            format!("UMESHU_DXVK_BACKEND_NONE = {UMESHU_DXVK_BACKEND_NONE},"),
            format!("UMESHU_DXVK_BACKEND_DXVK_NATIVE = {UMESHU_DXVK_BACKEND_DXVK_NATIVE},"),
            format!("UMESHU_DXVK_BACKEND_MOCK = {UMESHU_DXVK_BACKEND_MOCK},"),
        ] {
            assert!(
                header
                    .lines()
                    .any(|line| line.split_whitespace().eq(declaration.split_whitespace())),
                "expected in umeshu_dxvk_abi.h: {declaration}"
            );
        }
    }

    #[test]
    fn native_build_inputs_exist() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"));
        for file in [
            "Makefile",
            "pe/d3d8.def",
            "pe/d3d8_proxy.c",
            "pe/d3d9.def",
            "pe/d3d9_proxy.c",
            "pe/d3d10.def",
            "pe/d3d10_1.def",
            "pe/d3d10_proxy.c",
            "pe/d3d10core.def",
            "pe/d3d10core_proxy.c",
            "pe/d3d11.def",
            "pe/d3d11_proxy.c",
            "pe/dxgi.def",
            "pe/dxgi_proxy.c",
            "pe/dxvk_native_bridge.c",
            "pe/dxvk_native_bridge.def",
            "pe/proxy_common.c",
            "pe/proxy_common.h",
            "pe/stamp_wine_builtin.py",
            "unix/backend_d3d8_dxvk.cpp",
            "unix/backend_d3d8_mock.cpp",
            "unix/backend_d3d9_dxvk.cpp",
            "unix/backend_d3d9_mock.cpp",
            "unix/backend_d3d10_dxvk.cpp",
            "unix/backend_d3d10_mock.cpp",
            "unix/backend_dxvk.cpp",
            "unix/backend_iface.hpp",
            "unix/backend_mock.cpp",
            "unix/d3d_fixed_function.hpp",
            "unix/d3d_raster.hpp",
            "unix/present.hpp",
            "unix/wsi_modes.hpp",
            "unix/handle_table.hpp",
            "unix/unix_dispatch.cpp",
            "unix/wine_unix_entry.hpp",
        ] {
            assert!(root.join(file).is_file(), "missing build input: {file}");
        }
    }
}
