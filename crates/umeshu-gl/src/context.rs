//! Thread-safe generation-handled WGL context, surface, and share-group state machine.

use crate::abi::{
    GlStatus, UMESHU_GL_ABI_VERSION, UMESHU_GL_CTX_FLAG_DEBUG,
    UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE, UMESHU_GL_PROFILE_COMPATIBILITY, UMESHU_GL_PROFILE_CORE,
    UmeshuGlContextDesc, UmeshuGlSurfaceDesc,
};
use crate::pacer::FramePacer;
use crate::pixel_format::find_pixel_format;
use std::cell::Cell;
use std::collections::BTreeMap;
use std::sync::Mutex;

/// Maximum valid swap interval accepted by `umeshu_gl_set_swap_interval`.
pub const MAX_SWAP_INTERVAL: i32 = 4;

/// Static NUL-terminated WGL extension string returned by `umeshu_gl_get_wgl_extensions`.
pub const WGL_EXTENSIONS: &core::ffi::CStr = c"WGL_ARB_create_context WGL_ARB_create_context_profile WGL_ARB_pixel_format WGL_ARB_multisample WGL_ARB_framebuffer_sRGB WGL_ARB_extensions_string WGL_EXT_extensions_string WGL_EXT_swap_control";

thread_local! {
    // Already uses `const { ... }`; clippy 1.95 emits a target-specific false positive on Android.
    #[allow(clippy::missing_const_for_thread_local)]
    static CURRENT_BINDING: Cell<(u64, u64)> = const { Cell::new((0, 0)) };
}

/// Validated OpenGL version & profile resolved from [`UmeshuGlContextDesc`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ValidatedContextConfig {
    /// OpenGL major version (`1..=4`).
    pub major: u32,
    /// OpenGL minor version.
    pub minor: u32,
    /// Resolved profile mask (`UMESHU_GL_PROFILE_CORE` or `UMESHU_GL_PROFILE_COMPATIBILITY`).
    pub profile_mask: u32,
    /// Validated context flags.
    pub flags: u32,
}

/// Validate OpenGL version, profile mask, and context flags (1.1–4.6 Core & Compatibility).
pub fn validate_context_desc(desc: &UmeshuGlContextDesc) -> Result<ValidatedContextConfig, GlStatus> {
    if desc.abi_version != UMESHU_GL_ABI_VERSION {
        return Err(GlStatus::ErrInvalid);
    }

    let valid_version = matches!(
        (desc.major, desc.minor),
        (1, 1..=5) | (2, 0..=1) | (3, 0..=3) | (4, 0..=6)
    );
    if !valid_version {
        return Err(GlStatus::ErrVersion);
    }

    let known_flags = UMESHU_GL_CTX_FLAG_DEBUG | UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE;
    if (desc.flags & !known_flags) != 0 {
        return Err(GlStatus::ErrUnsupported);
    }
    if (desc.flags & UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE) != 0 && desc.major < 3 {
        return Err(GlStatus::ErrUnsupported);
    }

    let known_profiles = UMESHU_GL_PROFILE_CORE | UMESHU_GL_PROFILE_COMPATIBILITY;
    if (desc.profile_mask & !known_profiles) != 0 {
        return Err(GlStatus::ErrUnsupported);
    }
    // Reject requesting both profiles simultaneously.
    if (desc.profile_mask & UMESHU_GL_PROFILE_CORE) != 0
        && (desc.profile_mask & UMESHU_GL_PROFILE_COMPATIBILITY) != 0
    {
        return Err(GlStatus::ErrInvalid);
    }

    let profile_mask = if desc.profile_mask == 0 {
        if (desc.major > 3) || (desc.major == 3 && desc.minor >= 2) {
            UMESHU_GL_PROFILE_CORE
        } else {
            UMESHU_GL_PROFILE_COMPATIBILITY
        }
    } else {
        desc.profile_mask
    };

    // Core profile was introduced in OpenGL 3.2.
    if profile_mask == UMESHU_GL_PROFILE_CORE
        && (desc.major < 3 || (desc.major == 3 && desc.minor < 2))
    {
        return Err(GlStatus::ErrUnsupported);
    }

    Ok(ValidatedContextConfig {
        major: desc.major,
        minor: desc.minor,
        profile_mask,
        flags: desc.flags,
    })
}

/// Pack a 1-based slot index and non-zero generation counter into a 64-bit handle.
const fn pack_handle(index: usize, generation: u32) -> u64 {
    ((generation as u64) << 32) | ((index as u64) + 1)
}

/// Unpack a 64-bit generation handle into `(slot_index, generation)`.
fn unpack_handle(handle: u64) -> Option<(usize, u32)> {
    let low = (handle & 0xffff_ffff) as u32;
    let generation = (handle >> 32) as u32;
    if low == 0 || generation == 0 {
        return None;
    }
    Some(((low - 1) as usize, generation))
}

#[derive(Debug)]
struct Slot<T> {
    generation: u32,
    entry: Option<T>,
}

impl<T> Slot<T> {
    fn new(generation: u32, entry: T) -> Self {
        Self {
            generation,
            entry: Some(entry),
        }
    }
}

/// Live surface entry tracked by [`ContextRegistry`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SurfaceState {
    /// Win32 `HWND` value.
    pub window_id: u64,
    /// Native platform window pointer (`0` when headless).
    pub native_window: u64,
    /// Pixel format ID validated against [`crate::pixel_format`].
    pub pixel_format_id: u32,
    /// Current surface width in pixels.
    pub width: u32,
    /// Current surface height in pixels.
    pub height: u32,
    /// Number of swaps executed on this surface.
    pub swap_count: u64,
}

/// Live context entry tracked by [`ContextRegistry`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ContextState {
    /// Validated OpenGL version/profile configuration.
    pub config: ValidatedContextConfig,
    /// Share-group identifier linking contexts created with `share_context`.
    pub share_group_id: u64,
    /// Currently bound surface handle (`0` when unbound).
    pub bound_surface: u64,
}

struct RegistryInner {
    surfaces: Vec<Slot<SurfaceState>>,
    contexts: Vec<Slot<ContextState>>,
    next_share_group: u64,
    share_group_refs: BTreeMap<u64, usize>,
    pacer: FramePacer,
}

impl RegistryInner {
    fn new() -> Self {
        Self {
            surfaces: Vec::new(),
            contexts: Vec::new(),
            next_share_group: 1,
            share_group_refs: BTreeMap::new(),
            pacer: FramePacer::new(),
        }
    }

    fn insert_surface(&mut self, state: SurfaceState) -> u64 {
        for (idx, slot) in self.surfaces.iter_mut().enumerate() {
            if slot.entry.is_none() {
                slot.generation = slot.generation.wrapping_add(1).max(1);
                slot.entry = Some(state);
                return pack_handle(idx, slot.generation);
            }
        }
        let idx = self.surfaces.len();
        self.surfaces.push(Slot::new(1, state));
        pack_handle(idx, 1)
    }

    fn get_surface(&self, handle: u64) -> Option<&SurfaceState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.surfaces.get(idx)?;
        if slot.generation != generation {
            return None;
        }
        slot.entry.as_ref()
    }

    fn get_surface_mut(&mut self, handle: u64) -> Option<&mut SurfaceState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.surfaces.get_mut(idx)?;
        if slot.generation != generation {
            return None;
        }
        slot.entry.as_mut()
    }

    fn remove_surface(&mut self, handle: u64) -> Option<SurfaceState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.surfaces.get_mut(idx)?;
        if slot.generation != generation {
            return None;
        }
        let removed = slot.entry.take()?;
        slot.generation = slot.generation.wrapping_add(1).max(1);
        Some(removed)
    }

    fn insert_context(&mut self, state: ContextState) -> u64 {
        for (idx, slot) in self.contexts.iter_mut().enumerate() {
            if slot.entry.is_none() {
                slot.generation = slot.generation.wrapping_add(1).max(1);
                slot.entry = Some(state);
                return pack_handle(idx, slot.generation);
            }
        }
        let idx = self.contexts.len();
        self.contexts.push(Slot::new(1, state));
        pack_handle(idx, 1)
    }

    fn get_context(&self, handle: u64) -> Option<&ContextState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.contexts.get(idx)?;
        if slot.generation != generation {
            return None;
        }
        slot.entry.as_ref()
    }

    fn get_context_mut(&mut self, handle: u64) -> Option<&mut ContextState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.contexts.get_mut(idx)?;
        if slot.generation != generation {
            return None;
        }
        slot.entry.as_mut()
    }

    fn remove_context(&mut self, handle: u64) -> Option<ContextState> {
        let (idx, generation) = unpack_handle(handle)?;
        let slot = self.contexts.get_mut(idx)?;
        if slot.generation != generation {
            return None;
        }
        let removed = slot.entry.take()?;
        slot.generation = slot.generation.wrapping_add(1).max(1);
        Some(removed)
    }

    fn acquire_share_group(&mut self, share_handle: u64) -> Result<u64, GlStatus> {
        if share_handle == 0 {
            let group_id = self.next_share_group;
            self.next_share_group = self.next_share_group.wrapping_add(1).max(1);
            self.share_group_refs.insert(group_id, 1);
            return Ok(group_id);
        }
        let group_id = self
            .get_context(share_handle)
            .map(|ctx| ctx.share_group_id)
            .ok_or(GlStatus::ErrBadHandle)?;
        *self.share_group_refs.entry(group_id).or_insert(0) += 1;
        Ok(group_id)
    }

    fn release_share_group(&mut self, group_id: u64) {
        if let Some(count) = self.share_group_refs.get_mut(&group_id) {
            if *count <= 1 {
                self.share_group_refs.remove(&group_id);
            } else {
                *count -= 1;
            }
        }
    }
}

/// Process-wide WGL context & surface registry with generation handles and TLS current state.
pub struct ContextRegistry {
    inner: Mutex<RegistryInner>,
}

impl Default for ContextRegistry {
    fn default() -> Self {
        Self::new()
    }
}

impl ContextRegistry {
    /// Create an empty context registry.
    #[must_use]
    pub fn new() -> Self {
        Self {
            inner: Mutex::new(RegistryInner::new()),
        }
    }

    /// Create a surface bound to a validated pixel format ID.
    pub fn create_surface(&self, desc: &UmeshuGlSurfaceDesc) -> Result<u64, GlStatus> {
        if desc.abi_version != UMESHU_GL_ABI_VERSION {
            return Err(GlStatus::ErrInvalid);
        }
        if find_pixel_format(desc.pixel_format_id).is_none() {
            return Err(GlStatus::ErrUnsupported);
        }
        if desc.width == 0 || desc.height == 0 {
            return Err(GlStatus::ErrInvalid);
        }
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        let handle = inner.insert_surface(SurfaceState {
            window_id: desc.window_id,
            native_window: desc.native_window,
            pixel_format_id: desc.pixel_format_id,
            width: desc.width,
            height: desc.height,
            swap_count: 0,
        });
        Ok(handle)
    }

    /// Resize a live surface.
    pub fn resize_surface(&self, surface: u64, width: u32, height: u32) -> Result<(), GlStatus> {
        if width == 0 || height == 0 {
            return Err(GlStatus::ErrInvalid);
        }
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        let entry = inner
            .get_surface_mut(surface)
            .ok_or(GlStatus::ErrBadHandle)?;
        entry.width = width;
        entry.height = height;
        Ok(())
    }

    /// Destroy a live surface, unbinding it from the calling thread if current.
    pub fn destroy_surface(&self, surface: u64) -> Result<(), GlStatus> {
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        inner.remove_surface(surface).ok_or(GlStatus::ErrBadHandle)?;
        for slot in &mut inner.contexts {
            if let Some(ctx) = slot.entry.as_mut()
                && ctx.bound_surface == surface
            {
                ctx.bound_surface = 0;
            }
        }
        CURRENT_BINDING.with(|cell| {
            let (cur_surface, _) = cell.get();
            if cur_surface == surface {
                cell.set((0, 0));
            }
        });
        Ok(())
    }

    /// Create a validated OpenGL context, optionally joining an existing share group.
    pub fn create_context(&self, desc: &UmeshuGlContextDesc) -> Result<u64, GlStatus> {
        let config = validate_context_desc(desc)?;
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        let share_group_id = inner.acquire_share_group(desc.share_context)?;
        let handle = inner.insert_context(ContextState {
            config,
            share_group_id,
            bound_surface: 0,
        });
        Ok(handle)
    }

    /// Destroy a live context, decrementing its share group reference count.
    pub fn destroy_context(&self, context: u64) -> Result<(), GlStatus> {
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        let removed = inner.remove_context(context).ok_or(GlStatus::ErrBadHandle)?;
        inner.release_share_group(removed.share_group_id);
        CURRENT_BINDING.with(|cell| {
            let (_, cur_ctx) = cell.get();
            if cur_ctx == context {
                cell.set((0, 0));
            }
        });
        Ok(())
    }

    /// Bind `(surface, context)` as current on the calling thread.
    ///
    /// Passing `context == 0` releases the current binding on this thread.
    pub fn make_current(&self, surface: u64, context: u64) -> Result<(), GlStatus> {
        if context == 0 {
            let prev = CURRENT_BINDING.with(|cell| cell.replace((0, 0)));
            if prev.1 != 0 {
                let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
                if let Some(ctx) = inner.get_context_mut(prev.1) {
                    ctx.bound_surface = 0;
                }
            }
            return Ok(());
        }

        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        if inner.get_surface(surface).is_none() {
            return Err(GlStatus::ErrBadHandle);
        }
        if inner.get_context(context).is_none() {
            return Err(GlStatus::ErrBadHandle);
        }

        let prev = CURRENT_BINDING.with(Cell::get);
        if prev.1 != 0
            && prev.1 != context
            && let Some(prev_ctx) = inner.get_context_mut(prev.1)
        {
            prev_ctx.bound_surface = 0;
        }
        if let Some(ctx) = inner.get_context_mut(context) {
            ctx.bound_surface = surface;
        }
        CURRENT_BINDING.with(|cell| cell.set((surface, context)));
        Ok(())
    }

    /// Return the calling thread's current context handle (`0` if none is current).
    #[must_use]
    pub fn current_context(&self) -> u64 {
        CURRENT_BINDING.with(|cell| cell.get().1)
    }

    /// Validate a surface handle, increment its swap counter, and pace the frame.
    pub fn swap_buffers(&self, surface: u64) -> Result<(), GlStatus> {
        let sleep_ns = {
            let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
            let entry = inner
                .get_surface_mut(surface)
                .ok_or(GlStatus::ErrBadHandle)?;
            entry.swap_count = entry.swap_count.saturating_add(1);
            inner.pacer.next_sleep_ns()
        };
        if sleep_ns > 0 {
            crate::pacer::sleep_precise_ns(sleep_ns);
        }
        Ok(())
    }

    /// Set the swap interval for `WGL_EXT_swap_control` (`0..=4`).
    pub fn set_swap_interval(&self, interval: i32) -> Result<(), GlStatus> {
        if !(0..=MAX_SWAP_INTERVAL).contains(&interval) {
            return Err(GlStatus::ErrUnsupported);
        }
        let mut inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        inner.pacer.set_swap_interval(interval);
        Ok(())
    }

    /// Return the current snapshot of a surface (for tests/diagnostics).
    #[must_use]
    pub fn surface_state(&self, surface: u64) -> Option<SurfaceState> {
        let inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        inner.get_surface(surface).copied()
    }

    /// Return the current snapshot of a context (for tests/diagnostics).
    #[must_use]
    pub fn context_state(&self, context: u64) -> Option<ContextState> {
        let inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        inner.get_context(context).copied()
    }

    /// Return the live reference count of a share group (for tests/diagnostics).
    #[must_use]
    pub fn share_group_ref_count(&self, group_id: u64) -> usize {
        let inner = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        inner.share_group_refs.get(&group_id).copied().unwrap_or(0)
    }
}
