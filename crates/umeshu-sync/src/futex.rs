//! futex 等待原语抽象。
//!
//! arena 位于多个进程共同映射的 memfd 上，因此在 Linux / Android 上使用
//! **共享**（不带 `FUTEX_PRIVATE_FLAG`）的 futex。其他平台只为桌面单元测试提供
//! 一个轮询实现，语义相同但不省电。

use core::sync::atomic::AtomicU32;

/// 等待使用的时钟。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Clock {
    /// `CLOCK_MONOTONIC`。
    Monotonic,
    /// `CLOCK_REALTIME`。
    Realtime,
}

/// 读取指定时钟的当前时间（纳秒）。
pub fn now_ns(clock: Clock) -> u64 {
    #[cfg(unix)]
    {
        let id = match clock {
            Clock::Monotonic => libc::CLOCK_MONOTONIC,
            Clock::Realtime => libc::CLOCK_REALTIME,
        };
        let mut ts = libc::timespec {
            tv_sec: 0,
            tv_nsec: 0,
        };
        // SAFETY: `ts` 是有效的可写 timespec；clock_gettime 不分配内存、可在信号上下文调用。
        unsafe { libc::clock_gettime(id, &mut ts) };
        (ts.tv_sec as u64)
            .saturating_mul(1_000_000_000)
            .saturating_add(ts.tv_nsec as u64)
    }
    #[cfg(not(unix))]
    {
        match clock {
            Clock::Monotonic => {
                use std::sync::OnceLock;
                use std::time::Instant;
                static EPOCH: OnceLock<Instant> = OnceLock::new();
                EPOCH.get_or_init(Instant::now).elapsed().as_nanos() as u64
            }
            Clock::Realtime => std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |d| d.as_nanos() as u64),
        }
    }
}

/// 等待结果。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WaitOutcome {
    /// 被唤醒、值已变化或虚假唤醒；调用方需要重新检查条件。
    Woken,
    /// 到达绝对超时。
    TimedOut,
    /// A signal interrupted the sleep. The wait request is still valid.
    Interrupted,
}

#[cfg(any(target_os = "linux", target_os = "android"))]
mod imp {
    use super::{Clock, WaitOutcome};
    use core::sync::atomic::AtomicU32;

    const FUTEX_WAKE: libc::c_int = 1;
    const FUTEX_WAIT_BITSET: libc::c_int = 9;
    const FUTEX_CLOCK_REALTIME: libc::c_int = 256;
    const FUTEX_BITSET_MATCH_ANY: u32 = u32::MAX;

    pub fn wait(word: &AtomicU32, expected: u32, deadline_ns: Option<u64>, clock: Clock) -> WaitOutcome {
        let mut op = FUTEX_WAIT_BITSET;
        if clock == Clock::Realtime {
            op |= FUTEX_CLOCK_REALTIME;
        }
        let ts;
        let ts_ptr = match deadline_ns {
            Some(ns) => {
                ts = libc::timespec {
                    tv_sec: (ns / 1_000_000_000) as libc::time_t,
                    tv_nsec: (ns % 1_000_000_000) as libc::c_long,
                };
                &ts as *const libc::timespec
            }
            None => core::ptr::null(),
        };
        // SAFETY: `word` 指向有效、4 字节对齐的共享内存；FUTEX_WAIT_BITSET 的超时为绝对时间，
        // 最后一个参数是 bitset。系统调用不分配内存、不修改信号处理。
        let ret = unsafe {
            libc::syscall(
                libc::SYS_futex,
                word.as_ptr(),
                op,
                expected,
                ts_ptr,
                core::ptr::null::<u32>(),
                FUTEX_BITSET_MATCH_ANY,
            )
        };
        if ret == 0 {
            return WaitOutcome::Woken;
        }
        // 只读取 errno，不分配内存。
        let err = std::io::Error::last_os_error().raw_os_error().unwrap_or(0);
        match err {
            libc::ETIMEDOUT => WaitOutcome::TimedOut,
            libc::EINTR => WaitOutcome::Interrupted,
            _ => WaitOutcome::Woken,
        }
    }

    pub fn wake(word: &AtomicU32, count: u32) -> bool {
        let n = count.min(i32::MAX as u32) as libc::c_int;
        // SAFETY: `word` 指向有效的共享内存；FUTEX_WAKE 不读取其余参数。
        unsafe {
            libc::syscall(libc::SYS_futex, word.as_ptr(), FUTEX_WAKE, n) > 0
        }
    }
}

#[cfg(not(any(target_os = "linux", target_os = "android")))]
mod imp {
    //! 桌面测试用的轮询实现：不具备跨进程唤醒能力，只保证语义正确。
    use super::{Clock, WaitOutcome, now_ns};
    use core::sync::atomic::{AtomicU32, Ordering};

    pub fn wait(word: &AtomicU32, expected: u32, deadline_ns: Option<u64>, clock: Clock) -> WaitOutcome {
        loop {
            if word.load(Ordering::Acquire) != expected {
                return WaitOutcome::Woken;
            }
            if deadline_ns.is_some_and(|d| now_ns(clock) >= d) {
                return WaitOutcome::TimedOut;
            }
            std::thread::sleep(std::time::Duration::from_micros(50));
        }
    }

    pub fn wake(_word: &AtomicU32, _count: u32) -> bool {
        false // Polling has no kernel sleep queue.
    }
}

/// 若 `*word == expected` 则阻塞，直到被唤醒或到达绝对超时 `deadline_ns`（`None` 表示无限）。
///
/// 可能虚假返回 [`WaitOutcome::Woken`]，调用方必须循环检查条件。
pub fn wait(word: &AtomicU32, expected: u32, deadline_ns: Option<u64>, clock: Clock) -> WaitOutcome {
    imp::wait(word, expected, deadline_ns, clock)
}

/// 唤醒最多 `count` 个阻塞在 `word` 上的线程（可跨进程）。
pub fn wake(word: &AtomicU32, count: u32) {
    imp::wake(word, count);
}

/// True only when the kernel actually dequeued a sleeper on this word.
pub(crate) fn wake_one(word: &AtomicU32) -> bool {
    imp::wake(word, 1)
}
