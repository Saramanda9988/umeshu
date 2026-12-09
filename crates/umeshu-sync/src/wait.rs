//! 单对象与多对象等待（wait-any / wait-all）。
//!
//! 采用与内核驱动相同的“交接”模型：等待者在 arena 的等待者表中登记，
//! 任何改变对象状态的操作在持锁期间扫描等待者，**代替等待者完成获取**，
//! 再通过等待者自己的 futex 字唤醒它。这样：
//! - wait-all 的原子性由全局锁保证；
//! - `event_pulse` 这类瞬时信号也能被已登记的等待者看到；
//! - 唤醒后的等待者不需要重新竞争。

use core::sync::atomic::{AtomicU32, Ordering};

use crate::abi::{self, MAX_WAIT_COUNT, TIMEOUT_INFINITE, WAIT_REALTIME, WaitArgs};
use crate::arena::Arena;
use crate::futex::{self, Clock, WaitOutcome};

const SLOT_FREE: u32 = 0;
const SLOT_WAITING: u32 = 1;
const SLOT_DONE: u32 = 2;

/// 等待者表中的一项。`state` 同时是等待者阻塞用的 futex 字。
#[repr(C)]
pub struct WaiterSlot {
    state: AtomicU32,
    client: AtomicU32,
    all: AtomicU32,
    count: AtomicU32,
    owner: AtomicU32,
    alert: AtomicU32,
    index: AtomicU32,
    owner_dead: AtomicU32,
    objs: [AtomicU32; MAX_WAIT_COUNT],
}

/// 一次等待请求（已从用户内存复制到栈上）。
#[derive(Clone, Copy)]
struct Request {
    objs: [i32; MAX_WAIT_COUNT],
    count: usize,
    all: bool,
    owner: u32,
    alert: i32,
}

/// 等待成功的结果。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Satisfied {
    /// 被满足的对象下标；等于对象个数时表示被 alert 唤醒。
    pub index: u32,
    /// 获取的是被遗弃的互斥体。
    pub owner_dead: bool,
}

impl Arena {
    /// 尝试立即满足请求；成功时已完成获取（调用方持锁）。
    fn try_satisfy(&self, req: &Request) -> Option<Satisfied> {
        let objs = &req.objs[..req.count];
        if req.all {
            let mut all_signaled = true;
            for &h in objs {
                match self.state(h) {
                    Ok((_, s)) if s.is_signaled(req.owner) => {}
                    _ => {
                        all_signaled = false;
                        break;
                    }
                }
            }
            if all_signaled {
                let mut owner_dead = false;
                for &h in objs {
                    if let Ok((slot, mut s)) = self.state(h) {
                        owner_dead |= s.acquire(req.owner);
                        slot.store(s);
                    }
                }
                return Some(Satisfied {
                    index: 0,
                    owner_dead,
                });
            }
        } else {
            for (i, &h) in objs.iter().enumerate() {
                if let Ok((slot, mut s)) = self.state(h)
                    && s.is_signaled(req.owner)
                {
                    let owner_dead = s.acquire(req.owner);
                    slot.store(s);
                    return Some(Satisfied {
                        index: i as u32,
                        owner_dead,
                    });
                }
            }
        }
        if req.alert != 0
            && let Ok((slot, mut s)) = self.state(req.alert)
            && s.is_signaled(req.owner)
        {
            s.acquire(req.owner);
            slot.store(s);
            return Some(Satisfied {
                index: req.count as u32,
                owner_dead: false,
            });
        }
        None
    }

    /// 登记等待者占用的位图与每个被监听对象的 waiter_count（调用方持锁）。
    fn register_waiter(&self, slot_idx: usize, client: u32, req: &Request) {
        let slot = &self.waiters[slot_idx];
        slot.store_request(client, req);
        slot.state.store(SLOT_WAITING, Ordering::Relaxed);
        let word = slot_idx / 64;
        let bit = 1u64 << (slot_idx % 64);
        let prev = self.waiter_mask[word].load(Ordering::Relaxed);
        self.waiter_mask[word].store(prev | bit, Ordering::Relaxed);
        self.active_waiters.fetch_add(1, Ordering::Relaxed);
        for &h in &req.objs[..req.count] {
            if let Ok(obj) = self.slot(h) {
                obj.inc_waiters();
            }
        }
        if req.alert != 0
            && let Ok(obj) = self.slot(req.alert)
        {
            obj.inc_waiters();
        }
    }

    /// 解除等待者的位图占位与每个被监听对象的 waiter_count（调用方持锁）。
    fn unregister_waiter(&self, slot_idx: usize, req: &Request) {
        let word = slot_idx / 64;
        let bit = 1u64 << (slot_idx % 64);
        let prev = self.waiter_mask[word].load(Ordering::Relaxed);
        self.waiter_mask[word].store(prev & !bit, Ordering::Relaxed);
        self.active_waiters.fetch_sub(1, Ordering::Relaxed);
        for &h in &req.objs[..req.count] {
            if let Ok(obj) = self.slot(h) {
                obj.dec_waiters();
            }
        }
        if req.alert != 0
            && let Ok(obj) = self.slot(req.alert)
        {
            obj.dec_waiters();
        }
    }

    /// 对象状态变化后，通过活跃位图仅扫描等待中的槽位，代替等待者完成获取并唤醒它们（调用方持锁）。
    pub(crate) fn wake_waiters(&self) {
        if self.active_waiters.load(Ordering::Relaxed) == 0 {
            return;
        }
        for (word_idx, mask_word) in self.waiter_mask.iter().enumerate() {
            let mut bits = mask_word.load(Ordering::Relaxed);
            while bits != 0 {
                let tz = bits.trailing_zeros() as usize;
                bits &= bits - 1;
                let slot_idx = word_idx * 64 + tz;
                let w = &self.waiters[slot_idx];
                if w.state.load(Ordering::Relaxed) != SLOT_WAITING {
                    continue;
                }
                let req = w.load_request();
                if let Some(sat) = self.try_satisfy(&req) {
                    self.unregister_waiter(slot_idx, &req);
                    w.index.store(sat.index, Ordering::Relaxed);
                    w.owner_dead.store(u32::from(sat.owner_dead), Ordering::Relaxed);
                    w.state.store(SLOT_DONE, Ordering::Release);
                    futex::wake(&w.state, 1);
                }
            }
        }
    }

    /// 清理某个客户端的等待者槽位（调用方持锁）。
    pub(crate) fn remove_client_waiters(&self, client: u32) {
        for (slot_idx, w) in self.waiters.iter().enumerate() {
            let state = w.state.load(Ordering::Relaxed);
            if state != SLOT_FREE && w.client.load(Ordering::Relaxed) == client {
                if state == SLOT_WAITING {
                    let req = w.load_request();
                    self.unregister_waiter(slot_idx, &req);
                }
                w.state.store(SLOT_FREE, Ordering::Release);
            }
        }
    }

    /// 从 `args` 解析并校验等待请求。
    ///
    /// # Safety
    /// `args.objs` 必须指向至少 `args.count` 个可读的 `i32`。
    unsafe fn parse_request(&self, args: &WaitArgs, all: bool) -> Result<Request, i32> {
        let count = args.count as usize;
        if count == 0 || count > MAX_WAIT_COUNT || args.objs == 0 || args.pad != 0 {
            return Err(abi::EINVAL);
        }
        let mut objs = [0i32; MAX_WAIT_COUNT];
        // SAFETY: 调用方保证 `objs` 指向 `count` 个可读的 i32；count 已限制在数组容量内。
        unsafe {
            core::ptr::copy_nonoverlapping(args.objs as usize as *const i32, objs.as_mut_ptr(), count);
        }
        if all {
            for i in 0..count {
                if objs[..i].contains(&objs[i]) {
                    return Err(abi::EINVAL);
                }
            }
        }
        Ok(Request {
            objs,
            count,
            all,
            owner: args.owner,
            alert: args.alert as i32,
        })
    }

    /// 校验请求中的句柄与 owner（调用方持锁）。
    fn validate_request(&self, req: &Request) -> Result<(), i32> {
        for &h in &req.objs[..req.count] {
            let (_, s) = self.state(h)?;
            if s.is_mutex() && req.owner == 0 {
                return Err(abi::EINVAL);
            }
        }
        if req.alert != 0 {
            match self.state(req.alert)?.1 {
                crate::object::ObjState::Event { .. } => {}
                _ => return Err(abi::EINVAL),
            }
        }
        Ok(())
    }

    /// 等待任意一个对象（`all == false`）或全部对象（`all == true`）。
    ///
    /// 成功时 `args.index` 写入被满足的下标；被遗弃的互斥体返回 `Err(EOWNERDEAD)`，
    /// 此时 `args.index` 同样有效。
    ///
    /// # Safety
    /// `args.objs` 必须指向至少 `args.count` 个可读的 `i32`。
    pub unsafe fn wait(&self, client: u32, args: &mut WaitArgs, all: bool) -> Result<(), i32> {
        if client as usize >= abi::MAX_CLIENTS {
            return Err(abi::EINVAL);
        }
        // SAFETY: 由调用方保证。
        let req = unsafe { self.parse_request(args, all)? };
        let clock = if args.flags & WAIT_REALTIME != 0 {
            Clock::Realtime
        } else {
            Clock::Monotonic
        };
        let deadline = (args.timeout != TIMEOUT_INFINITE).then_some(args.timeout);

        let (slot_idx, slot) = {
            let _g = self.lock.lock();
            self.validate_request(&req)?;
            if let Some(sat) = self.try_satisfy(&req) {
                return finish(args, sat);
            }
            if deadline.is_some_and(|d| futex::now_ns(clock) >= d) {
                return Err(abi::ETIMEDOUT);
            }
            let slot_idx = self
                .waiters
                .iter()
                .position(|w| w.state.load(Ordering::Acquire) == SLOT_FREE)
                .ok_or(abi::ENOMEM)?;
            self.register_waiter(slot_idx, client, &req);
            (slot_idx, &self.waiters[slot_idx])
        };

        loop {
            match slot.state.load(Ordering::Acquire) {
                SLOT_DONE => return finish(args, slot.take_result()),
                SLOT_FREE => return Err(abi::ETIMEDOUT),
                _ => {}
            }
            if futex::wait(&slot.state, SLOT_WAITING, deadline, clock) == WaitOutcome::TimedOut {
                let _g = self.lock.lock();
                if slot.state.load(Ordering::Acquire) == SLOT_DONE {
                    return finish(args, slot.take_result());
                }
                if slot.state.load(Ordering::Relaxed) == SLOT_WAITING {
                    self.unregister_waiter(slot_idx, &req);
                }
                slot.state.store(SLOT_FREE, Ordering::Release);
                return Err(abi::ETIMEDOUT);
            }
        }
    }
}

fn finish(args: &mut WaitArgs, sat: Satisfied) -> Result<(), i32> {
    args.index = sat.index;
    if sat.owner_dead {
        Err(abi::EOWNERDEAD)
    } else {
        Ok(())
    }
}

impl WaiterSlot {
    fn store_request(&self, client: u32, req: &Request) {
        self.client.store(client, Ordering::Relaxed);
        self.all.store(u32::from(req.all), Ordering::Relaxed);
        self.count.store(req.count as u32, Ordering::Relaxed);
        self.owner.store(req.owner, Ordering::Relaxed);
        self.alert.store(req.alert as u32, Ordering::Relaxed);
        self.index.store(u32::MAX, Ordering::Relaxed);
        self.owner_dead.store(0, Ordering::Relaxed);
        for (dst, &src) in self.objs.iter().zip(&req.objs[..req.count]) {
            dst.store(src as u32, Ordering::Relaxed);
        }
    }

    fn load_request(&self) -> Request {
        let count = (self.count.load(Ordering::Relaxed) as usize).min(MAX_WAIT_COUNT);
        let mut objs = [0i32; MAX_WAIT_COUNT];
        for (dst, src) in objs.iter_mut().zip(&self.objs[..count]) {
            *dst = src.load(Ordering::Relaxed) as i32;
        }
        Request {
            objs,
            count,
            all: self.all.load(Ordering::Relaxed) != 0,
            owner: self.owner.load(Ordering::Relaxed),
            alert: self.alert.load(Ordering::Relaxed) as i32,
        }
    }

    /// 读取结果并释放槽位（只由等待者本人在看到 `SLOT_DONE` 后调用）。
    fn take_result(&self) -> Satisfied {
        let sat = Satisfied {
            index: self.index.load(Ordering::Relaxed),
            owner_dead: self.owner_dead.load(Ordering::Relaxed) != 0,
        };
        self.state.store(SLOT_FREE, Ordering::Release);
        sat
    }
}

#[cfg(test)]
mod tests {
    use crate::abi::{EventArgs, MutexArgs, SemArgs};
    use crate::arena::testing::TestArena;
    use crate::futex::{Clock, now_ns};

    use super::*;
    use std::sync::Arc;
    use std::time::Duration;

    fn args(objs: &[i32], timeout: u64, owner: u32, alert: i32) -> WaitArgs {
        WaitArgs {
            timeout,
            objs: objs.as_ptr() as u64,
            count: objs.len() as u32,
            index: u32::MAX,
            flags: 0,
            owner,
            alert: alert as u32,
            pad: 0,
        }
    }

    fn after_ms(ms: u64) -> u64 {
        now_ns(Clock::Monotonic) + ms * 1_000_000
    }

    fn wait_until_waiting(arena: &Arena) {
        while arena.active_waiters.load(Ordering::Relaxed) == 0 {
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    #[test]
    fn wait_any_returns_first_signaled_index() {
        let t = TestArena::new();
        let a = t.arena();
        let e1 = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let s = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
        let objs = [e1, s];
        let mut w = args(&objs, TIMEOUT_INFINITE, 1, 0);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, false) }, Ok(()));
        assert_eq!(w.index, 1);
        assert_eq!(a.sem_read(s).unwrap().count, 0);
    }

    #[test]
    fn wait_times_out() {
        let t = TestArena::new();
        let a = t.arena();
        let e = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let objs = [e];
        let mut w = args(&objs, after_ms(20), 1, 0);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, false) }, Err(abi::ETIMEDOUT));
        assert_eq!(a.active_waiters.load(Ordering::Relaxed), 0);
    }

    #[test]
    fn wait_all_is_atomic() {
        let t = TestArena::new();
        let a = t.arena();
        let m = a.create_mutex(MutexArgs { owner: 0, count: 0 }).unwrap();
        let s = a.create_sem(SemArgs { count: 0, max: 1 }).unwrap();
        let objs = [m, s];
        let mut w = args(&objs, after_ms(10), 5, 0);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, true) }, Err(abi::ETIMEDOUT));
        // 信号量未就绪时，互斥体不能被部分获取。
        assert_eq!(a.mutex_read(m).unwrap().0, MutexArgs { owner: 0, count: 0 });

        let dup = [m, m];
        let mut w = args(&dup, after_ms(10), 5, 0);
        // SAFETY: dup 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, true) }, Err(abi::EINVAL));
    }

    #[test]
    fn blocked_waiter_is_handed_off_by_signaler() {
        let t = Arc::new(TestArena::new());
        let a = t.arena();
        let m = a.create_mutex(MutexArgs { owner: 0, count: 0 }).unwrap();
        let s = a.create_sem(SemArgs { count: 0, max: 1 }).unwrap();

        let t2 = Arc::clone(&t);
        let waiter = std::thread::spawn(move || {
            let objs = [m, s];
            let mut w = args(&objs, TIMEOUT_INFINITE, 9, 0);
            // SAFETY: objs 在调用期间有效。
            let r = unsafe { t2.arena().wait(1, &mut w, true) };
            (r, w.index)
        });
        wait_until_waiting(a);
        a.sem_release(s, 1).unwrap();
        assert_eq!(waiter.join().unwrap(), (Ok(()), 0));
        assert_eq!(a.mutex_read(m).unwrap().0, MutexArgs { owner: 9, count: 1 });
        assert_eq!(a.sem_read(s).unwrap().count, 0);
    }

    #[test]
    fn pulse_wakes_registered_waiter() {
        let t = Arc::new(TestArena::new());
        let a = t.arena();
        let e = a.create_event(EventArgs { manual: 1, signaled: 0 }).unwrap();
        let t2 = Arc::clone(&t);
        let waiter = std::thread::spawn(move || {
            let objs = [e];
            let mut w = args(&objs, TIMEOUT_INFINITE, 1, 0);
            // SAFETY: objs 在调用期间有效。
            unsafe { t2.arena().wait(0, &mut w, false) }
        });
        wait_until_waiting(a);
        assert_eq!(a.event_pulse(e), Ok(false));
        assert_eq!(waiter.join().unwrap(), Ok(()));
        assert_eq!(a.event_read(e).unwrap().signaled, 0);
    }

    #[test]
    fn abandoned_mutex_and_alert() {
        let t = TestArena::new();
        let a = t.arena();
        let m = a.create_mutex(MutexArgs { owner: 3, count: 1 }).unwrap();
        a.mutex_kill(m, 3).unwrap();
        let objs = [m];
        let mut w = args(&objs, TIMEOUT_INFINITE, 4, 0);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, false) }, Err(abi::EOWNERDEAD));
        assert_eq!(w.index, 0);

        let e = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let alert = a.create_event(EventArgs { manual: 0, signaled: 1 }).unwrap();
        let objs = [e];
        let mut w = args(&objs, TIMEOUT_INFINITE, 4, alert);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, false) }, Ok(()));
        assert_eq!(w.index, 1, "alert 唤醒时 index == count");

        let objs = [m];
        let mut w = args(&objs, TIMEOUT_INFINITE, 0, 0);
        // SAFETY: objs 在调用期间有效。
        assert_eq!(unsafe { a.wait(0, &mut w, false) }, Err(abi::EINVAL), "等待互斥体需要 owner");
    }

    #[test]
    fn cleanup_removes_dead_client_waiters() {
        let t = Arc::new(TestArena::new());
        let a = t.arena();
        let e = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let t2 = Arc::clone(&t);
        let waiter = std::thread::spawn(move || {
            let objs = [e];
            let mut w = args(&objs, after_ms(200), 1, 0);
            // SAFETY: objs 在调用期间有效。
            unsafe { t2.arena().wait(7, &mut w, false) }
        });
        wait_until_waiting(a);
        a.cleanup_client(7).unwrap();
        assert_eq!(a.active_waiters.load(Ordering::Relaxed), 0);
        // 槽位被回收后，信号不会再交给已死亡的客户端。
        a.event_set(e).unwrap();
        assert_eq!(a.event_read(e).unwrap().signaled, 1);
        // 测试线程实际仍存活：它会在超时后看到槽位已空闲并返回。
        let _ = waiter.join();
    }
}
