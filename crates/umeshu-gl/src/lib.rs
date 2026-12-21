//! Native ARM64 OpenGL (EGL/Zink) bridge, WGL context state machine, and frame pacer.
//!
//! Loaded via `dlopen("libumeshu_gl.so")` inside the Wine game process.
//! Installs no signal handlers and brings no async runtime dependencies.

pub mod abi;
pub mod context;
pub mod pacer;
pub mod pixel_format;
pub mod zink;

use crate::abi::{
    GlStatus, UMESHU_GL_ABI_VERSION, UMESHU_GL_CAP_PACER, UmeshuGlCaps, UmeshuGlContextDesc,
    UmeshuGlPixelFormat, UmeshuGlSurfaceDesc,
};
use crate::context::{ContextRegistry, WGL_EXTENSIONS};
use crate::pixel_format::{all_pixel_formats, choose_pixel_format};
use crate::zink::ZinkBackend;
use std::ffi::{CStr, c_char, c_void};
use std::ptr;
use std::sync::OnceLock;

fn registry() -> &'static ContextRegistry {
    static REGISTRY: OnceLock<ContextRegistry> = OnceLock::new();
    REGISTRY.get_or_init(ContextRegistry::new)
}

fn backend() -> Option<&'static ZinkBackend> {
    static BACKEND: OnceLock<Option<ZinkBackend>> = OnceLock::new();
    BACKEND.get_or_init(ZinkBackend::probe).as_ref()
}

/// Return the C ABI version implemented by `libumeshu_gl.so`.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_abi_version() -> u32 {
    UMESHU_GL_ABI_VERSION
}

/// Probe runtime OpenGL/EGL/Zink capabilities into `out_caps`.
///
/// # Safety
/// `out_caps` must be either null (returns `UMESHU_GL_ERR_INVALID`) or a valid
/// writable pointer to [`UmeshuGlCaps`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_probe_caps(out_caps: *mut UmeshuGlCaps) -> i32 {
    if out_caps.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    let caps = if let Some(b) = backend() {
        let (major, minor) = b.max_gl_version();
        UmeshuGlCaps {
            abi_version: UMESHU_GL_ABI_VERSION,
            max_gl_major: major,
            max_gl_minor: minor,
            cap_flags: b.cap_flags(),
        }
    } else {
        UmeshuGlCaps {
            abi_version: UMESHU_GL_ABI_VERSION,
            max_gl_major: 0,
            max_gl_minor: 0,
            cap_flags: UMESHU_GL_CAP_PACER,
        }
    };
    // SAFETY: Caller guarantees `out_caps` is valid and writable.
    unsafe { out_caps.write_unaligned(caps) };
    if backend().is_some() {
        GlStatus::Ok.as_i32()
    } else {
        GlStatus::ErrNoBackend.as_i32()
    }
}

/// Enumerate supported desktop OpenGL pixel formats.
///
/// When `out_formats` is null or `capacity == 0`, writes the required count to `out_count`
/// and returns `UMESHU_GL_OK`.
///
/// # Safety
/// If `out_formats` is non-null and `capacity > 0`, it must be writable for `capacity`
/// entries of [`UmeshuGlPixelFormat`]. `out_count` must be non-null and writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_enumerate_pixel_formats(
    out_formats: *mut UmeshuGlPixelFormat,
    capacity: u32,
    out_count: *mut u32,
) -> i32 {
    if out_count.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    let formats = all_pixel_formats();
    let total = formats.len() as u32;
    // SAFETY: Caller guarantees `out_count` is valid and writable.
    unsafe { out_count.write_unaligned(total) };
    if out_formats.is_null() || capacity == 0 {
        return GlStatus::Ok.as_i32();
    }
    if capacity < total {
        return GlStatus::ErrBufferTooSmall.as_i32();
    }
    for (idx, fmt) in formats.iter().enumerate() {
        // SAFETY: Caller guarantees `out_formats` can hold at least `capacity >= total` elements.
        unsafe { out_formats.add(idx).write_unaligned(*fmt) };
    }
    GlStatus::Ok.as_i32()
}

/// Choose the closest desktop OpenGL pixel format ID matching `desired`.
///
/// # Safety
/// `desired` and `out_format_id` must be valid non-null pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_choose_pixel_format(
    desired: *const UmeshuGlPixelFormat,
    out_format_id: *mut i32,
) -> i32 {
    if desired.is_null() || out_format_id.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees `desired` points to a readable struct.
    let copy = unsafe { desired.read_unaligned() };
    let chosen = choose_pixel_format(&copy);
    // SAFETY: Caller guarantees `out_format_id` is valid and writable.
    unsafe { out_format_id.write_unaligned(chosen) };
    GlStatus::Ok.as_i32()
}

/// Create a surface handle tracked by the generation table.
///
/// # Safety
/// `desc` and `out_surface` must be valid non-null pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_create_surface(
    desc: *const UmeshuGlSurfaceDesc,
    out_surface: *mut u64,
) -> i32 {
    if out_surface.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    // SAFETY: `out_surface` is non-null; initialize to 0 on error paths.
    unsafe { out_surface.write_unaligned(0) };
    if desc.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees `desc` points to a readable struct.
    let copy = unsafe { desc.read_unaligned() };
    match registry().create_surface(&copy) {
        Ok(handle) => {
            // SAFETY: Caller guarantees `out_surface` is valid and writable.
            unsafe { out_surface.write_unaligned(handle) };
            GlStatus::Ok.as_i32()
        }
        Err(status) => status.as_i32(),
    }
}

/// Update the dimensions of an existing surface.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_resize_surface(surface: u64, width: u32, height: u32) -> i32 {
    match registry().resize_surface(surface, width, height) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Destroy an existing surface handle.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_destroy_surface(surface: u64) -> i32 {
    match registry().destroy_surface(surface) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Create an OpenGL context handle tracked by the generation table.
///
/// # Safety
/// `desc` and `out_context` must be valid non-null pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_create_context(
    desc: *const UmeshuGlContextDesc,
    out_context: *mut u64,
) -> i32 {
    if out_context.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    // SAFETY: `out_context` is non-null; initialize to 0 on error paths.
    unsafe { out_context.write_unaligned(0) };
    if desc.is_null() {
        return GlStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees `desc` points to a readable struct.
    let copy = unsafe { desc.read_unaligned() };
    match registry().create_context(&copy) {
        Ok(handle) => {
            // SAFETY: Caller guarantees `out_context` is valid and writable.
            unsafe { out_context.write_unaligned(handle) };
            GlStatus::Ok.as_i32()
        }
        Err(status) => status.as_i32(),
    }
}

/// Destroy an existing OpenGL context handle.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_destroy_context(context: u64) -> i32 {
    match registry().destroy_context(context) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Bind `(surface, context)` as current on the calling thread (`context == 0` unbinds).
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_make_current(surface: u64, context: u64) -> i32 {
    match registry().make_current(surface, context) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Return the calling thread's current OpenGL context handle (`0` if none).
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_get_current_context() -> u64 {
    registry().current_context()
}

/// Present a surface buffer and pace the frame using `UMESHU_TARGET_FPS_FILE` / `UMESHU_TARGET_FPS`.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_swap_buffers(surface: u64) -> i32 {
    match registry().swap_buffers(surface) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Configure the swap interval for `WGL_EXT_swap_control` (`0..=4`).
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_set_swap_interval(interval: i32) -> i32 {
    match registry().set_swap_interval(interval) {
        Ok(()) => GlStatus::Ok.as_i32(),
        Err(status) => status.as_i32(),
    }
}

/// Resolve an OpenGL/EGL procedure address via the loaded native backend.
///
/// # Safety
/// `name` must be either null (returns null) or a valid NUL-terminated C string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_gl_get_proc_address(name: *const c_char) -> *mut c_void {
    if name.is_null() {
        return ptr::null_mut();
    }
    let Some(b) = backend() else {
        return ptr::null_mut();
    };
    // SAFETY: Caller guarantees `name` is a valid NUL-terminated C string.
    let c_name = unsafe { CStr::from_ptr(name) };
    b.get_proc_address(c_name)
}

/// Return the static NUL-terminated WGL extensions string supported by this bridge.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_gl_get_wgl_extensions() -> *const c_char {
    WGL_EXTENSIONS.as_ptr()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::abi::{
        UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE, UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        UMESHU_GL_PF_FLAG_SRGB, UMESHU_GL_PROFILE_COMPATIBILITY, UMESHU_GL_PROFILE_CORE,
    };
    use crate::pacer::{
        FramePacer, compute_pace_step, effective_frame_interval_ns, normalize_fps, parse_target_fps,
    };
    use std::time::{Duration, Instant};

    #[test]
    fn pixel_format_enumeration_and_matching() {
        let formats = all_pixel_formats();
        assert!(formats.len() >= 10);

        // Default desktop RGBA8 + D24S8 + double buffer selects format 1.
        let want_default = UmeshuGlPixelFormat {
            red_bits: 8,
            green_bits: 8,
            blue_bits: 8,
            alpha_bits: 8,
            depth_bits: 24,
            stencil_bits: 8,
            samples: 0,
            flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
            ..Default::default()
        };
        assert_eq!(choose_pixel_format(&want_default), 1);

        // Requesting sRGB prefers format 2.
        let want_srgb = UmeshuGlPixelFormat {
            flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER | UMESHU_GL_PF_FLAG_SRGB,
            ..want_default
        };
        assert_eq!(choose_pixel_format(&want_srgb), 2);

        // Requesting 4x MSAA prefers format 8.
        let want_msaa4 = UmeshuGlPixelFormat {
            samples: 4,
            ..want_default
        };
        assert_eq!(choose_pixel_format(&want_msaa4), 8);

        // Requesting single buffer prefers format 6.
        let want_single = UmeshuGlPixelFormat {
            flags: 0,
            ..want_default
        };
        assert_eq!(choose_pixel_format(&want_single), 6);
    }

    #[test]
    fn context_version_validation_and_share_groups() {
        let reg = ContextRegistry::new();

        // Reject invalid versions and Core < 3.2.
        let bad_cases = [
            (0, 0, 0, 0, GlStatus::ErrVersion),
            (1, 6, 0, 0, GlStatus::ErrVersion),
            (2, 2, 0, 0, GlStatus::ErrVersion),
            (3, 4, 0, 0, GlStatus::ErrVersion),
            (4, 7, 0, 0, GlStatus::ErrVersion),
            (5, 0, 0, 0, GlStatus::ErrVersion),
            (3, 1, UMESHU_GL_PROFILE_CORE, 0, GlStatus::ErrUnsupported),
            (
                2,
                1,
                0,
                UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE,
                GlStatus::ErrUnsupported,
            ),
            (
                4,
                6,
                UMESHU_GL_PROFILE_CORE | UMESHU_GL_PROFILE_COMPATIBILITY,
                0,
                GlStatus::ErrInvalid,
            ),
        ];
        for (major, minor, profile_mask, flags, expected) in bad_cases {
            let desc = UmeshuGlContextDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                major,
                minor,
                profile_mask,
                flags,
                _pad0: 0,
                share_context: 0,
            };
            assert_eq!(
                reg.create_context(&desc),
                Err(expected),
                "case {major}.{minor} profile={profile_mask} flags={flags}"
            );
        }

        // Valid 4.6 Core and 4.6 Compatibility + share group lifecycle.
        let c1 = reg
            .create_context(&UmeshuGlContextDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                major: 4,
                minor: 6,
                profile_mask: UMESHU_GL_PROFILE_CORE,
                ..Default::default()
            })
            .expect("create c1");
        let c2 = reg
            .create_context(&UmeshuGlContextDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                major: 4,
                minor: 6,
                profile_mask: UMESHU_GL_PROFILE_COMPATIBILITY,
                share_context: c1,
                ..Default::default()
            })
            .expect("create shared c2");

        let g1 = reg.context_state(c1).unwrap().share_group_id;
        let g2 = reg.context_state(c2).unwrap().share_group_id;
        assert_eq!(g1, g2);
        assert_eq!(reg.share_group_ref_count(g1), 2);

        // Destroying c1 keeps the group alive for c2 and rejects double destroy.
        assert_eq!(reg.destroy_context(c1), Ok(()));
        assert_eq!(reg.destroy_context(c1), Err(GlStatus::ErrBadHandle));
        assert_eq!(reg.share_group_ref_count(g1), 1);
        assert_eq!(reg.destroy_context(c2), Ok(()));
        assert_eq!(reg.share_group_ref_count(g1), 0);
        // Sharing with a destroyed handle fails with ErrBadHandle.
        assert_eq!(
            reg.create_context(&UmeshuGlContextDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                major: 3,
                minor: 3,
                share_context: c1,
                ..Default::default()
            }),
            Err(GlStatus::ErrBadHandle)
        );
    }

    #[test]
    fn surface_lifecycle_and_tls_make_current() {
        let reg = ContextRegistry::new();
        let surf = reg
            .create_surface(&UmeshuGlSurfaceDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                pixel_format_id: 1,
                window_id: 0x1001,
                native_window: 0,
                width: 1280,
                height: 720,
            })
            .expect("create surface");
        let ctx = reg
            .create_context(&UmeshuGlContextDesc {
                abi_version: UMESHU_GL_ABI_VERSION,
                major: 4,
                minor: 5,
                ..Default::default()
            })
            .expect("create context");

        assert_eq!(reg.resize_surface(surf, 1920, 1080), Ok(()));
        assert_eq!(reg.resize_surface(surf, 0, 1080), Err(GlStatus::ErrInvalid));
        let st = reg.surface_state(surf).unwrap();
        assert_eq!((st.width, st.height), (1920, 1080));

        assert_eq!(reg.current_context(), 0);
        assert_eq!(reg.make_current(surf, ctx), Ok(()));
        assert_eq!(reg.current_context(), ctx);

        // Separate thread sees independent TLS current context.
        let other_cur = std::thread::spawn(|| registry().current_context())
            .join()
            .unwrap();
        assert_eq!(other_cur, 0);

        // Destroying surface unbinds current context on this thread.
        assert_eq!(reg.destroy_surface(surf), Ok(()));
        assert_eq!(reg.current_context(), 0);
        assert_eq!(reg.destroy_surface(surf), Err(GlStatus::ErrBadHandle));
        assert_eq!(reg.resize_surface(surf, 800, 600), Err(GlStatus::ErrBadHandle));
        assert_eq!(reg.destroy_context(ctx), Ok(()));
    }

    #[test]
    fn frame_pacer_math_and_hot_reload() {
        assert_eq!(parse_target_fps("0\n"), Some(0));
        assert_eq!(parse_target_fps("10"), Some(15));
        assert_eq!(parse_target_fps("60"), Some(60));
        assert_eq!(parse_target_fps("240"), Some(120));
        assert_eq!(parse_target_fps("abc"), None);
        assert_eq!(normalize_fps(5), 15);
        assert_eq!(normalize_fps(0), 0);

        // Combined FPS cap & swap interval picks the slower rate (longer period).
        assert_eq!(effective_frame_interval_ns(0, 0, 60), 0);
        assert_eq!(effective_frame_interval_ns(60, 0, 60), 16_666_666);
        assert_eq!(effective_frame_interval_ns(60, 2, 60), 33_333_333);
        assert_eq!(effective_frame_interval_ns(30, 1, 60), 33_333_333);

        let t0 = Instant::now();
        let interval = 16_666_666u64;
        let (sleep0, d0) = compute_pace_step(t0, None, interval);
        assert_eq!(sleep0, 0);
        let (sleep1, d1) = compute_pace_step(t0 + Duration::from_millis(5), Some(d0), interval);
        assert!(sleep1 > 10_000_000 && sleep1 < 12_500_000);
        assert!(d1 > d0);

        // Late frame resets deadline forward without catching up.
        let late = t0 + Duration::from_millis(100);
        let (sleep_late, d_late) = compute_pace_step(late, Some(d0), interval);
        assert_eq!(sleep_late, 0);
        assert_eq!(d_late, late + Duration::from_nanos(interval));

        // Hot-reload reads UMESHU_TARGET_FPS_FILE.
        let tmp_path =
            std::env::temp_dir().join(format!("umeshu_gl_fps_test_{}.txt", std::process::id()));
        std::fs::write(&tmp_path, "30\n").unwrap();
        let mut pacer = FramePacer::with_config(Some(tmp_path.clone()), 60, 60);
        pacer.set_swap_interval(0);
        assert_eq!(pacer.target_frame_ns(t0), 33_333_333);
        let _ = std::fs::remove_file(&tmp_path);
    }

    #[test]
    fn wgl_extensions_and_c_abi_smoke() {
        assert_eq!(umeshu_gl_abi_version(), UMESHU_GL_ABI_VERSION);
        let ext_ptr = umeshu_gl_get_wgl_extensions();
        assert!(!ext_ptr.is_null());
        // SAFETY: `umeshu_gl_get_wgl_extensions` returns a static NUL-terminated C string.
        let ext = unsafe { CStr::from_ptr(ext_ptr) }.to_str().unwrap();
        for required in [
            "WGL_ARB_create_context",
            "WGL_ARB_create_context_profile",
            "WGL_ARB_pixel_format",
            "WGL_EXT_swap_control",
        ] {
            assert!(ext.contains(required), "missing {required} in {ext}");
        }
        assert_eq!(umeshu_gl_set_swap_interval(5), GlStatus::ErrUnsupported.as_i32());
        assert_eq!(umeshu_gl_set_swap_interval(0), GlStatus::Ok.as_i32());
    }
}
