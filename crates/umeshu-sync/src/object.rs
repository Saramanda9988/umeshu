//! 同步对象的状态机：信号量、互斥体、事件与计时器。
//!
//! [`ObjState`] 是纯值类型，语义与 Linux ntsync 驱动一致，可脱离共享内存单独测试；
//! [`ObjectSlot`] 是它在 arena 中的存储形式，仅在持有对象锁时访问。

use core::sync::atomic::{AtomicU32, AtomicU64, Ordering};

use crate::abi::{self, MAX_CLIENTS};
use crate::lock::ArenaLock;
use crate::timer::Timer;

const KIND_FREE: u32 = 0;
const KIND_SEM: u32 = 1;
const KIND_MUTEX: u32 = 2;
const KIND_EVENT: u32 = 3;
const KIND_TIMER: u32 = 4;

/// wineserver 尚未销毁该对象（相当于服务器自己持有的一个引用）。
const FLAG_SERVER_ALIVE: u32 = 1 << 0;
/// 互斥体被遗弃：持有线程死亡，下一个获取者会得到 `EOWNERDEAD`。
const FLAG_OWNER_DEAD: u32 = 1 << 1;

/// 同步对象的当前状态。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ObjState {
    /// One-shot timer with optional server scheduling.
    Timer(Timer),
    /// 信号量。
    Sem {
        /// 当前计数。
        count: u32,
        /// 最大计数。
        max: u32,
    },
    /// 互斥体。
    Mutex {
        /// 持有者线程 ID，`0` 表示空闲。
        owner: u32,
        /// 递归计数。
        count: u32,
        /// 是否被遗弃。
        owner_dead: bool,
    },
    /// 事件。
    Event {
        /// 手动复位。
        manual: bool,
        /// 有信号。
        signaled: bool,
    },
}

impl ObjState {
    /// 对线程 `owner` 而言，该对象当前是否可被获取。
    #[must_use]
    pub fn is_signaled(&self, owner: u32) -> bool {
        match *self {
            Self::Sem { count, .. } => count > 0,
            Self::Mutex {
                owner: cur, count, ..
            } => (cur == 0 || cur == owner) && count != u32::MAX,
            Self::Timer(timer) => timer.signaled,
            Self::Event { signaled, .. } => signaled,
        }
    }

    /// 由线程 `owner` 获取对象（调用前必须已确认 [`Self::is_signaled`]）。
    ///
    /// 返回 `true` 表示获取的是被遗弃的互斥体。
    pub fn acquire(&mut self, owner: u32) -> bool {
        match self {
            Self::Sem { count, .. } => {
                *count -= 1;
                false
            }
            Self::Mutex {
                owner: cur,
                count,
                owner_dead,
            } => {
                *cur = owner;
                *count += 1;
                core::mem::replace(owner_dead, false)
            }
            Self::Timer(Timer {
                manual, signaled, ..
            })
            | Self::Event { manual, signaled } => {
                if !*manual {
                    *signaled = false;
                }
                false
            }
        }
    }

    /// 是否是互斥体（等待互斥体时 `owner` 不能为 0）。
    #[must_use]
    pub const fn is_mutex(&self) -> bool {
        matches!(self, Self::Mutex { .. })
    }
}

/// 释放信号量：返回释放前的计数。
pub fn sem_release(state: &mut ObjState, add: u32) -> Result<u32, i32> {
    let ObjState::Sem { count, max } = state else {
        return Err(abi::EINVAL);
    };
    let prev = *count;
    match prev.checked_add(add) {
        Some(new) if new <= *max => {
            *count = new;
            Ok(prev)
        }
        _ => Err(abi::EOVERFLOW),
    }
}

/// 释放互斥体一次：返回释放前的递归计数。
pub fn mutex_unlock(state: &mut ObjState, owner: u32) -> Result<u32, i32> {
    if owner == 0 {
        return Err(abi::EINVAL);
    }
    let ObjState::Mutex {
        owner: cur, count, ..
    } = state
    else {
        return Err(abi::EINVAL);
    };
    if *cur != owner {
        return Err(abi::EPERM);
    }
    let prev = *count;
    *count -= 1;
    if *count == 0 {
        *cur = 0;
    }
    Ok(prev)
}

/// 线程 `tid` 死亡时遗弃它持有的互斥体。
pub fn mutex_kill(state: &mut ObjState, tid: u32) -> Result<(), i32> {
    if tid == 0 {
        return Err(abi::EINVAL);
    }
    let ObjState::Mutex {
        owner,
        count,
        owner_dead,
    } = state
    else {
        return Err(abi::EINVAL);
    };
    if *owner != tid {
        return Err(abi::EPERM);
    }
    *owner = 0;
    *count = 0;
    *owner_dead = true;
    Ok(())
}

/// 设置或复位事件：返回之前的信号状态。
pub fn event_store(state: &mut ObjState, value: bool) -> Result<bool, i32> {
    let ObjState::Event { signaled, .. } = state else {
        return Err(abi::EINVAL);
    };
    Ok(core::mem::replace(signaled, value))
}

/// arena 中的对象槽位。全零表示空闲槽位。
#[repr(C)]
pub struct ObjectSlot {
    pub(crate) lock: ArenaLock,
    kind: AtomicU32,
    generation: AtomicU32,
    a: AtomicU32,
    b: AtomicU32,
    flags: AtomicU32,
    waiters: AtomicU32,
    refs: [AtomicU32; MAX_CLIENTS],
    timer_deadline_ns: AtomicU64,
}

impl ObjectSlot {
    /// 槽位是否空闲。
    pub fn is_free(&self) -> bool {
        self.kind.load(Ordering::Relaxed) == KIND_FREE
    }

    /// 校验槽位存活且代数匹配（调用方须持有本槽位锁）。
    pub fn matches(&self, expected_gen: u32) -> bool {
        !self.is_free() && self.generation.load(Ordering::Relaxed) == expected_gen
    }

    /// 当前代数（句柄的一部分，用于拒绝过期句柄）。
    pub fn generation(&self) -> u32 {
        self.generation.load(Ordering::Relaxed)
    }

    /// Check the object type under the slot lock.
    pub(crate) fn is_timer(&self) -> bool {
        self.kind.load(Ordering::Relaxed) == KIND_TIMER
    }

    /// 读取对象状态；空闲槽位返回 `None`。
    pub fn load(&self) -> Option<ObjState> {
        let a = self.a.load(Ordering::Relaxed);
        let b = self.b.load(Ordering::Relaxed);
        let flags = self.flags.load(Ordering::Relaxed);
        match self.kind.load(Ordering::Relaxed) {
            KIND_SEM => Some(ObjState::Sem { count: a, max: b }),
            KIND_MUTEX => Some(ObjState::Mutex {
                owner: a,
                count: b,
                owner_dead: flags & FLAG_OWNER_DEAD != 0,
            }),
            KIND_TIMER => Some(ObjState::Timer(Timer::decode(
                a,
                b,
                self.timer_deadline_ns.load(Ordering::Relaxed),
            ))),
            KIND_EVENT => Some(ObjState::Event {
                manual: a != 0,
                signaled: b != 0,
            }),
            _ => None,
        }
    }

    /// 写回对象状态（不改变对象类型以外的生命周期字段）。
    pub fn store(&self, state: ObjState) {
        let (kind, a, b, dead) = match state {
            ObjState::Sem { count, max } => (KIND_SEM, count, max, false),
            ObjState::Mutex {
                owner,
                count,
                owner_dead,
            } => (KIND_MUTEX, owner, count, owner_dead),
            ObjState::Timer(timer) => {
                let (options, state, deadline) = timer.encode();
                self.timer_deadline_ns.store(deadline, Ordering::Relaxed);
                (KIND_TIMER, options, state, false)
            }
            ObjState::Event { manual, signaled } => {
                (KIND_EVENT, u32::from(manual), u32::from(signaled), false)
            }
        };
        self.a.store(a, Ordering::Relaxed);
        self.b.store(b, Ordering::Relaxed);
        let flags = self.flags.load(Ordering::Relaxed);
        let flags = if dead {
            flags | FLAG_OWNER_DEAD
        } else {
            flags & !FLAG_OWNER_DEAD
        };
        self.flags.store(flags, Ordering::Relaxed);
        self.kind.store(kind, Ordering::Relaxed);
    }

    /// 在空闲槽位上创建对象，代数递增（跳过 0），返回新代数。
    pub fn activate(&self, state: ObjState, generation_mask: u32) -> u32 {
        let mut generation = self.generation.load(Ordering::Relaxed).wrapping_add(1) & generation_mask;
        if generation == 0 {
            generation = 1;
        }
        self.generation.store(generation, Ordering::Relaxed);
        for r in &self.refs {
            r.store(0, Ordering::Relaxed);
        }
        self.flags.store(FLAG_SERVER_ALIVE, Ordering::Relaxed);
        self.waiters.store(0, Ordering::Relaxed);
        self.store(state);
        generation
    }

    /// 当前阻塞在此对象上的等待者数量（调用方持锁）。
    pub fn waiter_count(&self) -> u32 {
        self.waiters.load(Ordering::Relaxed)
    }

    /// 登记一个等待者（调用方持锁）。
    pub fn inc_waiters(&self) {
        let cur = self.waiters.load(Ordering::Relaxed);
        self.waiters.store(cur.saturating_add(1), Ordering::Relaxed);
    }

    /// 移除一个等待者（调用方持锁）。
    pub fn dec_waiters(&self) {
        let cur = self.waiters.load(Ordering::Relaxed);
        self.waiters.store(cur.saturating_sub(1), Ordering::Relaxed);
    }

    /// 增加客户端引用。
    pub fn add_ref(&self, client: usize) -> Result<(), i32> {
        let r = self.refs.get(client).ok_or(abi::EINVAL)?;
        let v = r.load(Ordering::Relaxed);
        if v == u32::MAX {
            return Err(abi::EOVERFLOW);
        }
        r.store(v + 1, Ordering::Relaxed);
        Ok(())
    }

    /// 减少客户端引用。
    pub fn drop_ref(&self, client: usize) -> Result<(), i32> {
        let r = self.refs.get(client).ok_or(abi::EINVAL)?;
        let v = r.load(Ordering::Relaxed);
        if v == 0 {
            return Err(abi::EINVAL);
        }
        r.store(v - 1, Ordering::Relaxed);
        Ok(())
    }

    /// 清空某个客户端的全部引用（客户端异常退出）。
    pub fn clear_refs(&self, client: usize) {
        if let Some(r) = self.refs.get(client) {
            r.store(0, Ordering::Relaxed);
        }
    }

    /// 标记 wineserver 已销毁该对象。
    pub fn mark_server_destroyed(&self) {
        let flags = self.flags.load(Ordering::Relaxed);
        self.flags.store(flags & !FLAG_SERVER_ALIVE, Ordering::Relaxed);
    }

    /// 若服务器与所有客户端都已不再引用，则释放槽位，返回是否已释放。
    pub fn release_if_unreferenced(&self) -> bool {
        if self.flags.load(Ordering::Relaxed) & FLAG_SERVER_ALIVE != 0 {
            return false;
        }
        if self.refs.iter().any(|r| r.load(Ordering::Relaxed) != 0) {
            return false;
        }
        self.kind.store(KIND_FREE, Ordering::Relaxed);
        self.flags.store(0, Ordering::Relaxed);
        self.waiters.store(0, Ordering::Relaxed);
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn arena_v4_timer_slot_layout() {
        assert_eq!(core::mem::offset_of!(ObjectSlot, timer_deadline_ns), 160);
        assert_eq!(core::mem::size_of::<ObjectSlot>(), 168);
    }

    #[test]
    fn semaphore_release_and_overflow() {
        let mut s = ObjState::Sem { count: 1, max: 2 };
        assert!(s.is_signaled(0));
        assert_eq!(sem_release(&mut s, 1), Ok(1));
        assert_eq!(sem_release(&mut s, 1), Err(abi::EOVERFLOW));
        assert_eq!(sem_release(&mut s, u32::MAX), Err(abi::EOVERFLOW));
        s.acquire(7);
        s.acquire(7);
        assert!(!s.is_signaled(7));
    }

    #[test]
    fn mutex_recursion_ownership_and_abandon() {
        let mut m = ObjState::Mutex {
            owner: 0,
            count: 0,
            owner_dead: false,
        };
        assert!(m.is_signaled(10));
        assert!(!m.acquire(10));
        assert!(m.is_signaled(10), "持有者可以递归获取");
        assert!(!m.is_signaled(11));
        m.acquire(10);
        assert_eq!(mutex_unlock(&mut m, 11), Err(abi::EPERM));
        assert_eq!(mutex_unlock(&mut m, 0), Err(abi::EINVAL));
        assert_eq!(mutex_unlock(&mut m, 10), Ok(2));
        assert_eq!(mutex_kill(&mut m, 11), Err(abi::EPERM));
        assert_eq!(mutex_kill(&mut m, 10), Ok(()));
        assert!(m.is_signaled(11));
        assert!(m.acquire(11), "第一个获取者看到遗弃标记");
        assert_eq!(mutex_unlock(&mut m, 11), Ok(1));
        assert!(!m.acquire(12), "遗弃标记只报告一次");
    }

    #[test]
    fn auto_and_manual_events() {
        let mut auto = ObjState::Event {
            manual: false,
            signaled: false,
        };
        assert_eq!(event_store(&mut auto, true), Ok(false));
        auto.acquire(1);
        assert!(!auto.is_signaled(1), "自动复位事件被获取后复位");

        let mut manual = ObjState::Event {
            manual: true,
            signaled: true,
        };
        manual.acquire(1);
        assert!(manual.is_signaled(2), "手动复位事件保持有信号");
        assert_eq!(event_store(&mut manual, false), Ok(true));
    }
}
