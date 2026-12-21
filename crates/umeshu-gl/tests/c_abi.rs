//! Verifies `include/umeshu_gl.h` compiles as strict C11 and matches Rust `#[repr(C)]` layouts.

use std::mem::{offset_of, size_of};
use std::path::PathBuf;
use std::process::Command;
use umeshu_gl::abi::{
    UMESHU_GL_ABI_VERSION, UMESHU_GL_CAP_COMPAT_PROFILE, UMESHU_GL_CAP_CORE_PROFILE,
    UMESHU_GL_CAP_EGL, UMESHU_GL_CAP_PACER, UMESHU_GL_CAP_SWAP_CONTROL, UMESHU_GL_CAP_ZINK,
    UMESHU_GL_CTX_FLAG_DEBUG, UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE,
    UMESHU_GL_PF_FLAG_DOUBLEBUFFER, UMESHU_GL_PF_FLAG_SRGB, UMESHU_GL_PROFILE_COMPATIBILITY,
    UMESHU_GL_PROFILE_CORE, UmeshuGlCaps, UmeshuGlContextDesc, UmeshuGlPixelFormat,
    UmeshuGlSurfaceDesc,
};

#[test]
fn c11_header_matches_rust_abi() {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let include_dir = manifest_dir.join("include");
    let c_src = manifest_dir.join("tests/c_abi_check.c");
    let out_bin =
        std::env::temp_dir().join(format!("umeshu_gl_c_abi_check_{}", std::process::id()));

    let compile = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(&include_dir)
        .arg(&c_src)
        .arg("-o")
        .arg(&out_bin)
        .output()
        .expect("invoke C compiler");
    assert!(
        compile.status.success(),
        "C11 compile failed:\n{}",
        String::from_utf8_lossy(&compile.stderr)
    );

    let run = Command::new(&out_bin).output().expect("run c_abi_check");
    let _ = std::fs::remove_file(&out_bin);
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );

    let stdout = String::from_utf8(run.stdout).expect("utf-8 output");
    let expected = format!(
        concat!(
            "abi={}\n",
            "caps={},{},{},{}\n",
            "pf={},{},{},{},{}\n",
            "ctx={},{},{},{},{}\n",
            "surf={},{},{},{},{},{}\n",
            "cap_flags={},{},{},{},{},{}\n",
            "prof_ctx_pf={},{},{},{},{},{}\n"
        ),
        UMESHU_GL_ABI_VERSION,
        size_of::<UmeshuGlCaps>(),
        offset_of!(UmeshuGlCaps, max_gl_major),
        offset_of!(UmeshuGlCaps, max_gl_minor),
        offset_of!(UmeshuGlCaps, cap_flags),
        size_of::<UmeshuGlPixelFormat>(),
        offset_of!(UmeshuGlPixelFormat, depth_bits),
        offset_of!(UmeshuGlPixelFormat, stencil_bits),
        offset_of!(UmeshuGlPixelFormat, samples),
        offset_of!(UmeshuGlPixelFormat, flags),
        size_of::<UmeshuGlContextDesc>(),
        offset_of!(UmeshuGlContextDesc, major),
        offset_of!(UmeshuGlContextDesc, profile_mask),
        offset_of!(UmeshuGlContextDesc, flags),
        offset_of!(UmeshuGlContextDesc, share_context),
        size_of::<UmeshuGlSurfaceDesc>(),
        offset_of!(UmeshuGlSurfaceDesc, pixel_format_id),
        offset_of!(UmeshuGlSurfaceDesc, window_id),
        offset_of!(UmeshuGlSurfaceDesc, native_window),
        offset_of!(UmeshuGlSurfaceDesc, width),
        offset_of!(UmeshuGlSurfaceDesc, height),
        UMESHU_GL_CAP_EGL,
        UMESHU_GL_CAP_ZINK,
        UMESHU_GL_CAP_CORE_PROFILE,
        UMESHU_GL_CAP_COMPAT_PROFILE,
        UMESHU_GL_CAP_SWAP_CONTROL,
        UMESHU_GL_CAP_PACER,
        UMESHU_GL_PROFILE_CORE,
        UMESHU_GL_PROFILE_COMPATIBILITY,
        UMESHU_GL_CTX_FLAG_DEBUG,
        UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE,
        UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        UMESHU_GL_PF_FLAG_SRGB,
    );
    assert_eq!(stdout, expected);
}
