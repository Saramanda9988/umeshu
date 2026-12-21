//! Stable C11 ABI definitions matching `include/umeshu_gl.h`.
//!
//! All structures use explicit fixed-width integers and explicit padding so
//! 32-bit and 64-bit layouts match byte-for-byte.

/// Current C ABI version returned by [`crate::umeshu_gl_abi_version`].
pub const UMESHU_GL_ABI_VERSION: u32 = 1;

/// Capability bit indicating a native EGL library was dynamically loaded.
pub const UMESHU_GL_CAP_EGL: u32 = 1 << 0;
/// Capability bit indicating the Mesa Zink Vulkan Gallium backend is available/selected.
pub const UMESHU_GL_CAP_ZINK: u32 = 1 << 1;
/// Capability bit indicating OpenGL Core Profile contexts are supported.
pub const UMESHU_GL_CAP_CORE_PROFILE: u32 = 1 << 2;
/// Capability bit indicating OpenGL Compatibility Profile contexts are supported.
pub const UMESHU_GL_CAP_COMPAT_PROFILE: u32 = 1 << 3;
/// Capability bit indicating `WGL_EXT_swap_control` is supported.
pub const UMESHU_GL_CAP_SWAP_CONTROL: u32 = 1 << 4;
/// Capability bit indicating the native frame rate pacer is active.
pub const UMESHU_GL_CAP_PACER: u32 = 1 << 5;

/// OpenGL Core Profile bit for [`UmeshuGlContextDesc::profile_mask`].
pub const UMESHU_GL_PROFILE_CORE: u32 = 1 << 0;
/// OpenGL Compatibility Profile bit for [`UmeshuGlContextDesc::profile_mask`].
pub const UMESHU_GL_PROFILE_COMPATIBILITY: u32 = 1 << 1;

/// Debug context flag for [`UmeshuGlContextDesc::flags`].
pub const UMESHU_GL_CTX_FLAG_DEBUG: u32 = 1 << 0;
/// Forward-compatible context flag for [`UmeshuGlContextDesc::flags`].
pub const UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE: u32 = 1 << 1;

/// Pixel format flag indicating double buffering (`PFD_DOUBLEBUFFER`).
pub const UMESHU_GL_PF_FLAG_DOUBLEBUFFER: u32 = 1 << 0;
/// Pixel format flag indicating sRGB-capable framebuffer (`WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB`).
pub const UMESHU_GL_PF_FLAG_SRGB: u32 = 1 << 1;
/// Pixel format flag indicating floating-point color buffer (`WGL_TYPE_RGBA_FLOAT_ARB`).
pub const UMESHU_GL_PF_FLAG_FLOAT: u32 = 1 << 2;
/// Pixel format flag indicating stereo buffering (`PFD_STEREO`).
pub const UMESHU_GL_PF_FLAG_STEREO: u32 = 1 << 3;

/// Status codes returned by the C ABI matching `enum umeshu_gl_status`.
#[repr(i32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum GlStatus {
    /// Operation succeeded.
    Ok = 0,
    /// Invalid argument, null pointer, or ABI version mismatch.
    ErrInvalid = -1,
    /// Requested profile, flag, pixel format, or swap interval is unsupported.
    ErrUnsupported = -2,
    /// No native EGL/Zink backend library is available at runtime.
    ErrNoBackend = -3,
    /// Handle is zero, malformed, stale, or already destroyed.
    ErrBadHandle = -4,
    /// Caller-supplied array capacity is smaller than required.
    ErrBufferTooSmall = -5,
    /// Underlying EGL/Zink backend call failed.
    ErrBackend = -6,
    /// Requested OpenGL major/minor version is invalid or unsupported.
    ErrVersion = -7,
    /// Resource is currently bound or busy on another context/thread.
    ErrBusy = -8,
}

impl GlStatus {
    /// Convert status code to its C `int32_t` value.
    #[must_use]
    pub const fn as_i32(self) -> i32 {
        self as i32
    }
}

/// Runtime capability summary matching `struct umeshu_gl_caps`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuGlCaps {
    /// ABI version implemented by the library.
    pub abi_version: u32,
    /// Maximum supported OpenGL major version (`0` when no native backend is loaded).
    pub max_gl_major: u32,
    /// Maximum supported OpenGL minor version (`0` when no native backend is loaded).
    pub max_gl_minor: u32,
    /// Bitmask of `UMESHU_GL_CAP_*` flags.
    pub cap_flags: u32,
}

/// Desktop OpenGL pixel format description matching `struct umeshu_gl_pixel_format`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuGlPixelFormat {
    /// 1-based WGL pixel format index.
    pub format_id: i32,
    /// Red channel bit depth.
    pub red_bits: u32,
    /// Green channel bit depth.
    pub green_bits: u32,
    /// Blue channel bit depth.
    pub blue_bits: u32,
    /// Alpha channel bit depth.
    pub alpha_bits: u32,
    /// Depth buffer bit depth.
    pub depth_bits: u32,
    /// Stencil buffer bit depth.
    pub stencil_bits: u32,
    /// MSAA sample count (`0` or `1` means single-sampled).
    pub samples: u32,
    /// Bitmask of `UMESHU_GL_PF_FLAG_*` flags.
    pub flags: u32,
    /// Explicit trailing padding for 8-byte alignment.
    pub _pad0: u32,
}

/// OpenGL context creation parameters matching `struct umeshu_gl_context_desc`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuGlContextDesc {
    /// Must equal [`UMESHU_GL_ABI_VERSION`].
    pub abi_version: u32,
    /// Requested OpenGL major version (`1..=4`).
    pub major: u32,
    /// Requested OpenGL minor version.
    pub minor: u32,
    /// Bitmask of `UMESHU_GL_PROFILE_*` (`0` picks default profile for the version).
    pub profile_mask: u32,
    /// Bitmask of `UMESHU_GL_CTX_FLAG_*`.
    pub flags: u32,
    /// Explicit padding before 64-bit handle.
    pub _pad0: u32,
    /// Optional generation handle of an existing context to share objects with.
    pub share_context: u64,
}

/// OpenGL surface binding parameters matching `struct umeshu_gl_surface_desc`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuGlSurfaceDesc {
    /// Must equal [`UMESHU_GL_ABI_VERSION`].
    pub abi_version: u32,
    /// 1-based pixel format identifier from [`crate::pixel_format`].
    pub pixel_format_id: u32,
    /// Win32 `HWND` value encoded as `u64`.
    pub window_id: u64,
    /// Platform native window pointer (`ANativeWindow*` / `EGLNativeWindowType`), or `0` for headless.
    pub native_window: u64,
    /// Surface width in pixels.
    pub width: u32,
    /// Surface height in pixels.
    pub height: u32,
}

const _: () = {
    assert!(core::mem::size_of::<UmeshuGlCaps>() == 16);
    assert!(core::mem::size_of::<UmeshuGlPixelFormat>() == 40);
    assert!(core::mem::size_of::<UmeshuGlContextDesc>() == 32);
    assert!(core::mem::size_of::<UmeshuGlSurfaceDesc>() == 32);
    assert!(core::mem::offset_of!(UmeshuGlPixelFormat, flags) == 32);
    assert!(core::mem::offset_of!(UmeshuGlContextDesc, share_context) == 24);
    assert!(core::mem::offset_of!(UmeshuGlSurfaceDesc, window_id) == 8);
    assert!(core::mem::offset_of!(UmeshuGlSurfaceDesc, native_window) == 16);
    assert!(core::mem::offset_of!(UmeshuGlSurfaceDesc, width) == 24);
    assert!(core::mem::offset_of!(UmeshuGlSurfaceDesc, height) == 28);
};
