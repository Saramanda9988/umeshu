//! arena 全局锁：基于共享 futex 的三态互斥锁（0 空闲 / 1 已持有 / 2 已持有且有等待者）。
//!
//! 所有对象状态与等待者表都由这一把锁保护，因此多对象 wait-all 的原子性由构造保证。
//! 锁内操作只是若干次内存读写，不做任何系统调用以外的阻塞。
//!
//! 持有者进程的 pid 记录在 `owner_pid` 中：客户端在持锁期间被强杀时，wineserver 调用
//! `cleanup_client` 可以接管这把锁（见 [`ArenaLock::lock_recovering`]）。

use core::sync::atomic::{AtomicU32, Ordering, fence};

use crate::futex::{self, Clock};

const UNLOCKED: u32 = 0;
const LOCKED: u32 = 1;
const CONTENDED: u32 = 2;

/// 位于共享内存中的锁状态。全零即为未加锁的有效状态。
#[repr(C)]
pub struct ArenaLock {
    state: AtomicU32,
    owner_pid: AtomicU32,
}

/// 持锁凭证，离开作用域时解锁。
pub struct LockGuard<'a> {
    lock: &'a ArenaLock,
}

impl Drop for LockGuard<'_> {
    fn drop(&mut self) {
        self.lock.owner_pid.store(0, Ordering::Relaxed);
        if self.lock.state.swap(UNLOCKED, Ordering::Release) == CONTENDED {
            futex::wake(&self.lock.state, 1);
        }
    }
}

fn current_pid() -> u32 {
    #[cfg(unix)]
    {
        // SAFETY: getpid() is always safe, async-signal-safe, and does not allocate.
        unsafe { libc::getpid() as u32 }
    }
    #[cfg(not(unix))]
    {
        std::process::id()
    }
}

impl ArenaLock {
    /// 获取锁，必要时阻塞。
    pub fn lock(&self) -> LockGuard<'_> {
        self.lock_recovering(None)
    }

    /// 获取锁；若锁正被 `dead_pid` 持有（该进程已死亡），直接接管。
    ///
    /// 接管后被打断的那次操作可能只完成了一半，这是用户态实现无法避免的代价；
    /// 锁内操作很短，实际发生概率很低。
    pub fn lock_recovering(&self, dead_pid: Option<u32>) -> LockGuard<'_> {
        let me = current_pid();
        if self
            .state
            .compare_exchange(UNLOCKED, LOCKED, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            loop {
                if let Some(dead) = dead_pid
                    && dead != 0
                    && self.owner_pid.load(Ordering::Relaxed) == dead
                {
                    // 锁仍处于持有状态，直接把所有权转给自己，同时标记为有竞争以免遗漏唤醒。
                    fence(Ordering::Acquire);
                    self.state.store(CONTENDED, Ordering::Release);
                    break;
                }
                if self.state.swap(CONTENDED, Ordering::Acquire) == UNLOCKED {
                    break;
                }
                // 带回收需求时周期性醒来检查持有者；否则无限等待。
                let deadline = dead_pid.map(|_| futex::now_ns(Clock::Monotonic) + 1_000_000);
                futex::wait(&self.state, CONTENDED, deadline, Clock::Monotonic);
            }
        }
        self.owner_pid.store(me, Ordering::Relaxed);
        LockGuard { lock: self }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    #[test]
    fn mutual_exclusion_between_threads() {
        struct Shared {
            lock: ArenaLock,
            counter: AtomicU32,
        }
        let shared = Arc::new(Shared {
            lock: ArenaLock {
                state: AtomicU32::new(0),
                owner_pid: AtomicU32::new(0),
            },
            counter: AtomicU32::new(0),
        });
        let threads: Vec<_> = (0..4)
            .map(|_| {
                let s = Arc::clone(&shared);
                std::thread::spawn(move || {
                    for _ in 0..500 {
                        let _g = s.lock.lock();
                        // 非原子的读-改-写，只有在锁正确时结果才精确。
                        let v = s.counter.load(Ordering::Relaxed);
                        s.counter.store(v + 1, Ordering::Relaxed);
                    }
                })
            })
            .collect();
        for t in threads {
            t.join().unwrap();
        }
        assert_eq!(shared.counter.load(Ordering::Relaxed), 2000);
    }

    #[test]
    fn recovers_lock_held_by_dead_process() {
        let lock = ArenaLock {
            state: AtomicU32::new(LOCKED),
            owner_pid: AtomicU32::new(0x7fff_0001),
        };
        let guard = lock.lock_recovering(Some(0x7fff_0001));
        assert_eq!(lock.owner_pid.load(Ordering::Relaxed), current_pid());
        drop(guard);
        assert_eq!(lock.state.load(Ordering::Relaxed), UNLOCKED);
    }
}
