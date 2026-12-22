//! Dynamic `dlopen`/`dlsym` loader for Android/Unix Mesa Zink & EGL libraries.
//!
//! No link-time dependencies on `libEGL`, `libGL`, or `libvulkan`; gracefully
//! reports `NoBackend` when no EGL library is installed on the host.

use crate::abi::{
    UMESHU_GL_CAP_COMPAT_PROFILE, UMESHU_GL_CAP_CORE_PROFILE, UMESHU_GL_CAP_EGL,
    UMESHU_GL_CAP_PACER, UMESHU_GL_CAP_SWAP_CONTROL, UMESHU_GL_CAP_ZINK,
};
use std::env;
use std::ffi::{CStr, CString, c_char, c_void};
use std::ptr;

/// Candidate EGL shared libraries probed in priority order.
const EGL_CANDIDATES: &[&str] = &["libEGL_mesa.so", "libEGL.so", "libEGL.so.1"];

/// Candidate desktop OpenGL / glapi shared libraries probed in priority order.
const GL_CANDIDATES: &[&str] = &["libGL.so", "libGL.so.1", "libglapi.so"];

type EglGetProcAddressFn = unsafe extern "C" fn(*const c_char) -> *mut c_void;
type GlXGetProcAddressFn = unsafe extern "C" fn(*const c_char) -> *mut c_void;

/// Dynamically loaded EGL/GL backend handle.
pub struct ZinkBackend {
    egl_lib: *mut c_void,
    gl_lib: *mut c_void,
    egl_get_proc_address: Option<EglGetProcAddressFn>,
    gl_get_proc_address: Option<GlXGetProcAddressFn>,
    zink_active: bool,
}

// SAFETY: Dynamic library handles returned by `dlopen` are process-global and
// `eglGetProcAddress` / `glXGetProcAddress` are thread-safe symbol resolvers.
unsafe impl Send for ZinkBackend {}
// SAFETY: Shared access only reads immutable function pointers and handles.
unsafe impl Sync for ZinkBackend {}

impl Drop for ZinkBackend {
    fn drop(&mut self) {
        if !self.gl_lib.is_null() {
            // SAFETY: `gl_lib` came from a successful `dlopen` call in `probe`.
            unsafe { libc::dlclose(self.gl_lib) };
            self.gl_lib = ptr::null_mut();
        }
        if !self.egl_lib.is_null() {
            // SAFETY: `egl_lib` came from a successful `dlopen` call in `probe`.
            unsafe { libc::dlclose(self.egl_lib) };
            self.egl_lib = ptr::null_mut();
        }
    }
}

impl ZinkBackend {
    /// Attempt to dynamically open EGL and optional GL/glapi libraries without failing.
    #[must_use]
    pub fn probe() -> Option<Self> {
        let egl_candidates = egl_candidate_paths();
        let egl_lib = try_dlopen_any(&egl_candidates)?;
        let gl_candidates = gl_candidate_paths();
        let gl_lib = try_dlopen_any(&gl_candidates).unwrap_or(ptr::null_mut());

        // SAFETY: `egl_lib` is a valid non-null handle from `dlopen`, and the symbol name is NUL-terminated.
        let egl_gpa_sym = unsafe { libc::dlsym(egl_lib, c"eglGetProcAddress".as_ptr()) };
        let egl_get_proc_address = if egl_gpa_sym.is_null() {
            None
        } else {
            // SAFETY: `eglGetProcAddress` conforms to `extern "C" fn(*const c_char) -> *mut c_void`.
            Some(unsafe {
                core::mem::transmute::<*mut c_void, EglGetProcAddressFn>(egl_gpa_sym)
            })
        };

        let gl_get_proc_address = if gl_lib.is_null() {
            None
        } else {
            // SAFETY: `gl_lib` is a valid non-null handle from `dlopen`.
            let sym = unsafe { libc::dlsym(gl_lib, c"glXGetProcAddress".as_ptr()) };
            if sym.is_null() {
                None
            } else {
                // SAFETY: `glXGetProcAddress` conforms to `extern "C" fn(*const c_char) -> *mut c_void`.
                Some(unsafe { core::mem::transmute::<*mut c_void, GlXGetProcAddressFn>(sym) })
            }
        };

        let zink_active = detect_zink_configured();
        Some(Self {
            egl_lib,
            gl_lib,
            egl_get_proc_address,
            gl_get_proc_address,
            zink_active,
        })
    }

    /// Return the reported capability bitmask for this loaded backend.
    #[must_use]
    pub const fn cap_flags(&self) -> u32 {
        let mut flags = UMESHU_GL_CAP_EGL
            | UMESHU_GL_CAP_CORE_PROFILE
            | UMESHU_GL_CAP_COMPAT_PROFILE
            | UMESHU_GL_CAP_SWAP_CONTROL
            | UMESHU_GL_CAP_PACER;
        if self.zink_active {
            flags |= UMESHU_GL_CAP_ZINK;
        }
        flags
    }

    /// Return maximum supported OpenGL version `(major, minor)`.
    #[must_use]
    pub const fn max_gl_version(&self) -> (u32, u32) {
        (4, 6)
    }

    /// Return whether Zink mode was explicitly enabled or probed.
    #[must_use]
    pub const fn is_zink_active(&self) -> bool {
        self.zink_active
    }

    /// Resolve a GL/EGL extension or core entry point by NUL-terminated symbol name.
    #[must_use]
    pub fn get_proc_address(&self, name: &CStr) -> *mut c_void {
        if let Some(egl_gpa) = self.egl_get_proc_address {
            // SAFETY: `name` is a valid NUL-terminated C string.
            let ptr = unsafe { egl_gpa(name.as_ptr()) };
            if !ptr.is_null() {
                return ptr;
            }
        }
        if !self.gl_lib.is_null() {
            // SAFETY: `self.gl_lib` is a valid handle and `name` is NUL-terminated.
            let ptr = unsafe { libc::dlsym(self.gl_lib, name.as_ptr()) };
            if !ptr.is_null() {
                return ptr;
            }
        }
        if let Some(gl_gpa) = self.gl_get_proc_address {
            // SAFETY: `name` is a valid NUL-terminated C string.
            let ptr = unsafe { gl_gpa(name.as_ptr()) };
            if !ptr.is_null() {
                return ptr;
            }
        }
        // SAFETY: `self.egl_lib` is a valid handle and `name` is NUL-terminated.
        unsafe { libc::dlsym(self.egl_lib, name.as_ptr()) }
    }
}

fn candidate_paths_with_override(
    override_val: Option<&str>,
    defaults: &[&str],
) -> Vec<String> {
    let mut out = Vec::with_capacity(defaults.len() + 1);
    if let Some(path) = override_val.map(str::trim).filter(|s| !s.is_empty()) {
        out.push(path.to_owned());
    }
    for name in defaults {
        if !out.iter().any(|existing| existing == name) {
            out.push((*name).to_owned());
        }
    }
    out
}

fn egl_candidate_paths() -> Vec<String> {
    let override_val = env::var("UMESHU_EGL_LIBRARY").ok();
    candidate_paths_with_override(override_val.as_deref(), EGL_CANDIDATES)
}

fn gl_candidate_paths() -> Vec<String> {
    let override_val = env::var("UMESHU_GL_DESKTOP_LIBRARY").ok();
    candidate_paths_with_override(override_val.as_deref(), GL_CANDIDATES)
}

fn try_dlopen_any(names: &[String]) -> Option<*mut c_void> {
    for name in names {
        let Ok(c_name) = CString::new(name.as_str()) else {
            continue;
        };
        // SAFETY: `c_name` is a valid NUL-terminated string. `RTLD_NOW | RTLD_LOCAL`
        // avoids polluting the game process global symbol namespace.
        let handle = unsafe { libc::dlopen(c_name.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
        if !handle.is_null() {
            return Some(handle);
        }
    }
    None
}

fn detect_zink_configured() -> bool {
    let gallium_zink = env::var("GALLIUM_DRIVER")
        .is_ok_and(|v| v.eq_ignore_ascii_case("zink"));
    let loader_override_zink = env::var("MESA_LOADER_DRIVER_OVERRIDE")
        .is_ok_and(|v| v.eq_ignore_ascii_case("zink"));
    let has_vk_loader = env::var_os("UMESHU_VULKAN_LIBRARY").is_some_and(|v| !v.is_empty());
    gallium_zink || loader_override_zink || has_vk_loader
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn egl_override_is_probed_before_defaults() {
        let paths = candidate_paths_with_override(
            Some("/data/app/io.umeshu/lib/arm64/libEGL_mesa.so"),
            EGL_CANDIDATES,
        );
        assert_eq!(
            paths[0],
            "/data/app/io.umeshu/lib/arm64/libEGL_mesa.so"
        );
        assert_eq!(&paths[1..], EGL_CANDIDATES);
    }

    #[test]
    fn empty_or_whitespace_override_falls_back_to_defaults() {
        assert_eq!(
            candidate_paths_with_override(None, EGL_CANDIDATES),
            EGL_CANDIDATES
        );
        assert_eq!(
            candidate_paths_with_override(Some(""), EGL_CANDIDATES),
            EGL_CANDIDATES
        );
        assert_eq!(
            candidate_paths_with_override(Some("   "), GL_CANDIDATES),
            GL_CANDIDATES
        );
    }

    #[test]
    fn gl_desktop_override_is_probed_first_without_duplicates() {
        let custom = candidate_paths_with_override(
            Some("/data/app/io.umeshu/lib/arm64/libGL.so"),
            GL_CANDIDATES,
        );
        assert_eq!(custom[0], "/data/app/io.umeshu/lib/arm64/libGL.so");
        assert_eq!(&custom[1..], GL_CANDIDATES);

        let dedup = candidate_paths_with_override(Some("libGL.so"), GL_CANDIDATES);
        assert_eq!(dedup, GL_CANDIDATES);
    }
}
