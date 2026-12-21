//! Native frame-rate pacer honoring `UMESHU_TARGET_FPS_FILE`, `UMESHU_TARGET_FPS`,
//! and `WGL_EXT_swap_control` swap intervals without installing signal handlers.

use std::env;
use std::fs;
use std::path::PathBuf;
use std::time::{Duration, Instant, SystemTime};

/// Default assumed display refresh rate (Hz) when deriving frame intervals from swap interval.
pub const DEFAULT_DISPLAY_REFRESH_HZ: u32 = 60;

/// Maximum accepted FPS cap before clamping.
pub const MAX_TARGET_FPS: u32 = 120;

/// Minimum accepted positive FPS cap before clamping.
pub const MIN_TARGET_FPS: u32 = 15;

/// Minimum interval between stat checks on `UMESHU_TARGET_FPS_FILE`.
const HOT_RELOAD_POLL_INTERVAL: Duration = Duration::from_millis(250);

/// Stateful frame pacer invoked from `umeshu_gl_swap_buffers`.
pub struct FramePacer {
    fps_file: Option<PathBuf>,
    last_poll: Option<Instant>,
    last_mtime: Option<SystemTime>,
    cached_file_fps: Option<u32>,
    fallback_env_fps: u32,
    swap_interval: i32,
    display_refresh_hz: u32,
    next_deadline: Option<Instant>,
}

impl Default for FramePacer {
    fn default() -> Self {
        Self::new()
    }
}

impl FramePacer {
    /// Construct a new pacer reading initial configuration from process environment variables.
    #[must_use]
    pub fn new() -> Self {
        let fps_file = env::var_os("UMESHU_TARGET_FPS_FILE")
            .filter(|v| !v.is_empty())
            .map(PathBuf::from);
        let fallback_env_fps = env::var("UMESHU_TARGET_FPS")
            .ok()
            .and_then(|s| parse_target_fps(&s))
            .unwrap_or(0);
        Self::with_config(fps_file, fallback_env_fps, DEFAULT_DISPLAY_REFRESH_HZ)
    }

    /// Construct a pacer with explicit configuration (useful for deterministic unit tests).
    #[must_use]
    pub fn with_config(
        fps_file: Option<PathBuf>,
        fallback_env_fps: u32,
        display_refresh_hz: u32,
    ) -> Self {
        Self {
            fps_file,
            last_poll: None,
            last_mtime: None,
            cached_file_fps: None,
            fallback_env_fps: normalize_fps(fallback_env_fps),
            swap_interval: 1,
            display_refresh_hz: display_refresh_hz.max(1),
            next_deadline: None,
        }
    }

    /// Update the `WGL_EXT_swap_control` swap interval.
    pub fn set_swap_interval(&mut self, interval: i32) {
        self.swap_interval = interval;
        if interval == 0 && self.effective_fps_cap() == 0 {
            self.next_deadline = None;
        }
    }

    /// Return the currently configured swap interval.
    #[must_use]
    pub const fn swap_interval(&self) -> i32 {
        self.swap_interval
    }

    /// Resolve the effective target frame interval in nanoseconds (`0` means uncapped).
    pub fn target_frame_ns(&mut self, now: Instant) -> u64 {
        self.maybe_reload_fps_file(now);
        let fps_cap = self.effective_fps_cap();
        effective_frame_interval_ns(fps_cap, self.swap_interval, self.display_refresh_hz)
    }

    /// Compute how many nanoseconds to sleep for the next frame and advance the deadline.
    pub fn next_sleep_ns(&mut self) -> u64 {
        let now = Instant::now();
        let interval_ns = self.target_frame_ns(now);
        if interval_ns == 0 {
            self.next_deadline = None;
            return 0;
        }

        let (sleep_ns, new_deadline) = compute_pace_step(now, self.next_deadline, interval_ns);
        self.next_deadline = Some(new_deadline);
        sleep_ns
    }

    /// Wait until the next frame deadline (if pacing is active) and advance the deadline.
    pub fn wait_for_next_frame(&mut self) {
        let sleep_ns = self.next_sleep_ns();
        if sleep_ns > 0 {
            sleep_precise_ns(sleep_ns);
        }
    }

    fn effective_fps_cap(&self) -> u32 {
        self.cached_file_fps.unwrap_or(self.fallback_env_fps)
    }

    fn maybe_reload_fps_file(&mut self, now: Instant) {
        let Some(ref path) = self.fps_file else {
            return;
        };
        if let Some(last) = self.last_poll
            && now.saturating_duration_since(last) < HOT_RELOAD_POLL_INTERVAL
        {
            return;
        }
        self.last_poll = Some(now);

        let Ok(meta) = fs::metadata(path) else {
            self.cached_file_fps = None;
            self.last_mtime = None;
            return;
        };
        let mtime = meta.modified().ok();
        if mtime.is_some() && mtime == self.last_mtime {
            return;
        }
        if let Ok(contents) = fs::read_to_string(path)
            && let Some(parsed) = parse_target_fps(&contents)
        {
            self.cached_file_fps = Some(parsed);
            self.last_mtime = mtime;
        }
    }
}

/// Parse a target FPS string (`"0"` = unlimited, positive integer clamped to `15..=120`).
#[must_use]
pub fn parse_target_fps(raw: &str) -> Option<u32> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return None;
    }
    let val = trimmed.parse::<u32>().ok()?;
    Some(normalize_fps(val))
}

/// Clamp positive FPS values to `MIN_TARGET_FPS..=MAX_TARGET_FPS`, preserving `0` as unlimited.
#[must_use]
pub const fn normalize_fps(fps: u32) -> u32 {
    if fps == 0 {
        0
    } else if fps < MIN_TARGET_FPS {
        MIN_TARGET_FPS
    } else if fps > MAX_TARGET_FPS {
        MAX_TARGET_FPS
    } else {
        fps
    }
}

/// Combine an explicit FPS cap with a WGL swap interval into a target frame period (ns).
///
/// Returns `0` when both are uncapped. When both apply, chooses the longer period (lower rate).
#[must_use]
pub const fn effective_frame_interval_ns(
    fps_cap: u32,
    swap_interval: i32,
    display_refresh_hz: u32,
) -> u64 {
    let cap_ns = if fps_cap > 0 {
        1_000_000_000u64 / (fps_cap as u64)
    } else {
        0
    };
    let vsync_ns = if swap_interval > 0 && display_refresh_hz > 0 {
        (1_000_000_000u64 * (swap_interval as u64)) / (display_refresh_hz as u64)
    } else {
        0
    };
    if cap_ns > vsync_ns { cap_ns } else { vsync_ns }
}

/// Compute `(sleep_ns, next_deadline)` for a single pacing tick.
#[must_use]
pub fn compute_pace_step(
    now: Instant,
    prev_deadline: Option<Instant>,
    interval_ns: u64,
) -> (u64, Instant) {
    let interval = Duration::from_nanos(interval_ns);
    let Some(prev) = prev_deadline else {
        return (0, now + interval);
    };
    if now < prev {
        let wait = prev.saturating_duration_since(now);
        let sleep_ns = u64::try_from(wait.as_nanos()).unwrap_or(u64::MAX);
        (sleep_ns, prev + interval)
    } else {
        // Missed the deadline; avoid burst catch-up frames.
        (0, now + interval)
    }
}

/// Sleep for `ns` nanoseconds using `clock_nanosleep` (Linux/Android) or `nanosleep` (macOS/other).
pub(crate) fn sleep_precise_ns(mut ns: u64) {
    if ns == 0 {
        return;
    }
    while ns > 0 {
        let mut req = libc::timespec {
            tv_sec: (ns / 1_000_000_000) as libc::time_t,
            tv_nsec: (ns % 1_000_000_000) as libc::c_long,
        };
        let mut rem = libc::timespec {
            tv_sec: 0,
            tv_nsec: 0,
        };
        #[cfg(any(target_os = "android", target_os = "linux"))]
        let rc = {
            // SAFETY: Both `req` and `rem` are valid initialized `timespec` stack values.
            unsafe { libc::clock_nanosleep(libc::CLOCK_MONOTONIC, 0, &req, &mut rem) }
        };
        #[cfg(not(any(target_os = "android", target_os = "linux")))]
        let rc = {
            // SAFETY: Both `req` and `rem` are valid initialized `timespec` stack values.
            let res = unsafe { libc::nanosleep(&req, &mut rem) };
            if res == 0 {
                0
            } else {
                // SAFETY: Reading errno immediately after a failing libc call on the same thread.
                unsafe { read_errno() }
            }
        };
        if rc == libc::EINTR {
            let rem_sec = rem.tv_sec.max(0) as u64;
            let rem_nsec = rem.tv_nsec.max(0) as u64;
            ns = rem_sec
                .saturating_mul(1_000_000_000)
                .saturating_add(rem_nsec);
            let _ = &mut req;
            continue;
        }
        break;
    }
}

#[cfg(not(any(target_os = "android", target_os = "linux")))]
unsafe fn read_errno() -> i32 {
    #[cfg(target_os = "macos")]
    {
        // SAFETY: `__error()` returns a valid thread-local pointer on macOS.
        unsafe { *libc::__error() }
    }
    #[cfg(not(target_os = "macos"))]
    {
        0
    }
}
