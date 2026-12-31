//! Single and multiple object waits. The arena lock serializes registration,
//! notification and cancellation. All objects of a WaitAll are checked and
//! acquired under the same ordered set of locks.
//!
//! For consumable objects a notifier first requests a recheck. If the kernel
//! dequeued a sleeper it can hand off immediately. Otherwise the running
//! waiter competes for the still available objects. Transient signals such
//! as PulseEvent must be delivered before the notifier clears them.

use core::sync::atomic::{AtomicU32, Ordering};

use crate::abi::{self, MAX_WAIT_COUNT, TIMEOUT_INFINITE, WAIT_REALTIME, WaitArgs};
use crate::arena::Arena;
use crate::futex::{self, Clock};
use crate::timer::materialize_timer_locked;

const SLOT_FREE: u32 = 0;
const SLOT_WAITING: u32 = 1;
const SLOT_DONE: u32 = 2;
const SLOT_RECHECK: u32 = 3;
const PHASE_MASK: u32 = 3;

// Only forced cleanup can recycle a slot while its waiter still has a
// reference. Advance the upper bits of the existing v4 futex word then,
// so a late wake or result claim cannot consume a subsequent registration.
#[derive(Clone, Copy)]
struct Registration {
    idx: usize,
    epoch: u32,
}

/// Preserve each absolute deadline in its original clock domain.
#[derive(Clone, Copy)]
struct Deadline {
    at: Option<u64>,
    clock: Clock,
}

impl Deadline {
    fn expired(self) -> bool {
        self.at.is_some_and(|at| futex::now_ns(self.clock) >= at)
    }

    fn earliest(self, timer: Option<u64>) -> Self {
        let Some(at) = timer else { return self };
        if let Some(caller) = self.at {
            let caller_first = match self.clock {
                Clock::Monotonic => caller <= at,
                Clock::Realtime => {
                    caller.saturating_sub(futex::now_ns(self.clock))
                        <= at.saturating_sub(futex::now_ns(Clock::Monotonic))
                }
            };
            if caller_first {
                return self;
            }
        }
        Self {
            at: Some(at),
            clock: Clock::Monotonic,
        }
    }
}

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

impl Request {
    fn selected(&self, index: usize) -> &[i32] {
        if index == self.count {
            core::slice::from_ref(&self.alert)
        } else if self.all {
            &self.objs[..self.count]
        } else {
            &self.objs[index..=index]
        }
    }
}

/// 等待成功的结果。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Satisfied {
    /// 被满足的对象下标；等于对象个数时表示被 alert 唤醒。
    pub index: u32,
    /// 获取的是被遗弃的互斥体。
    pub owner_dead: bool,
}

/// 按槽位下标升序并去重地锁住一次等待请求涉及的全部对象槽（仅在持有 `Arena.lock` 时使用）。
struct MultiSlotGuard<'a> {
    arena: &'a Arena,
    indices: [usize; MAX_WAIT_COUNT + 1],
    locked: usize,
}

impl<'a> MultiSlotGuard<'a> {
    /// 严格解析并锁定请求中的所有对象槽与可选 alert 槽；遇到非法句柄立即返回 `EBADF`。
    fn lock_request(arena: &'a Arena, req: &Request, dead_pid: Option<u32>) -> Result<Self, i32> {
        let mut indices = [0usize; MAX_WAIT_COUNT + 1];
        let mut len = 0usize;
        for &h in &req.objs[..req.count] {
            let (idx, _) = Arena::decode_handle(h)?;
            indices[len] = idx;
            len += 1;
        }
        if req.alert != 0 {
            let (idx, _) = Arena::decode_handle(req.alert)?;
            indices[len] = idx;
            len += 1;
        }
        Ok(Self::lock_sorted_unique(arena, indices, len, dead_pid))
    }

    /// 宽容锁定已登记等待请求中的槽位（忽略非法值，用于唤醒与清理路径）。
    fn lock_request_lenient(arena: &'a Arena, req: &Request, dead_pid: Option<u32>) -> Self {
        let mut indices = [0usize; MAX_WAIT_COUNT + 1];
        let mut len = 0usize;
        for &h in &req.objs[..req.count] {
            if let Ok((idx, _)) = Arena::decode_handle(h) {
                indices[len] = idx;
                len += 1;
            }
        }
        if req.alert != 0
            && let Ok((idx, _)) = Arena::decode_handle(req.alert)
        {
            indices[len] = idx;
            len += 1;
        }
        Self::lock_sorted_unique(arena, indices, len, dead_pid)
    }

    fn lock_sorted_unique(
        arena: &'a Arena,
        mut indices: [usize; MAX_WAIT_COUNT + 1],
        len: usize,
        dead_pid: Option<u32>,
    ) -> Self {
        // 小数组插入排序（len <= 65），零堆分配。
        for i in 1..len {
            let key = indices[i];
            let mut j = i;
            while j > 0 && indices[j - 1] > key {
                indices[j] = indices[j - 1];
                j -= 1;
            }
            indices[j] = key;
        }
        // 原地去重，防止同一槽位被重复加锁（如 WaitAny 传入重复句柄或过期句柄与新句柄同槽）。
        let mut unique = 0usize;
        for i in 0..len {
            if unique == 0 || indices[i] != indices[unique - 1] {
                indices[unique] = indices[i];
                unique += 1;
            }
        }
        let mut guard = Self {
            arena,
            indices,
            locked: 0,
        };
        for i in 0..unique {
            arena.objects[guard.indices[i]].lock.lock_raw(dead_pid);
            guard.locked = i + 1;
        }
        guard
    }
}

impl Drop for MultiSlotGuard<'_> {
    fn drop(&mut self) {
        for i in (0..self.locked).rev() {
            self.arena.objects[self.indices[i]].lock.unlock_raw();
        }
    }
}

impl Arena {
    // All request slots are locked. Sample once, and only for timer waits.
    fn timers_locked(&self, req: &Request) -> Option<u64> {
        let mut now = None;
        req.objs[..req.count]
            .iter()
            .filter_map(|&handle| {
                let slot = self.slot_locked(handle).ok()?;
                if !slot.is_timer() {
                    return None;
                }
                let sample = *now.get_or_insert_with(|| futex::now_ns(Clock::Monotonic));
                materialize_timer_locked(slot, sample)?.deadline()
            })
            .min()
    }

    // Selection is read-only. No cancellation or failed WaitAll ever has
    // a partially acquired set to unwind. The alert has lowest priority.
    fn select_locked(&self, req: &Request) -> Option<usize> {
        let ready = |&h: &i32| {
            self.state_locked(h)
                .is_ok_and(|(_, s)| s.is_signaled(req.owner))
        };
        let mut objs = req.objs[..req.count].iter();
        let index = if req.all {
            objs.all(ready).then_some(0)
        } else {
            objs.position(ready)
        };
        index.or_else(|| (req.alert != 0 && ready(&req.alert)).then_some(req.count))
    }

    // The same MultiSlotGuard must cover selection and acquisition. WaitAll
    // rejects duplicates, so acquiring one object cannot invalidate another.
    fn acquire_locked(&self, req: &Request, index: usize) -> Satisfied {
        let mut owner_dead = false;
        for &h in req.selected(index) {
            if let Ok((slot, mut state)) = self.state_locked(h) {
                owner_dead |= state.acquire(req.owner);
                slot.store(state);
            }
        }
        Satisfied {
            index: index as u32,
            owner_dead,
        }
    }

    fn try_satisfy_locked(&self, req: &Request) -> Option<Satisfied> {
        self.select_locked(req).map(|i| self.acquire_locked(req, i))
    }

    /// 登记等待者占用的位图与每个被监听对象的 waiter_count（调用方须持有 `Arena.lock` 及对应对象锁）。
    fn register_waiter_locked(&self, slot_idx: usize, client: u32, req: &Request) -> Registration {
        let slot = &self.waiters[slot_idx];
        slot.store_request(client, req);
        let epoch = slot.state.load(Ordering::Relaxed) & !PHASE_MASK;
        slot.state.store(epoch | SLOT_WAITING, Ordering::Release);
        let word = slot_idx / 64;
        let bit = 1u64 << (slot_idx % 64);
        let prev = self.waiter_mask[word].load(Ordering::Relaxed);
        self.waiter_mask[word].store(prev | bit, Ordering::Relaxed);
        self.active_waiters.fetch_add(1, Ordering::Relaxed);
        for &h in &req.objs[..req.count] {
            if let Ok(obj) = self.slot_locked(h) {
                obj.inc_waiters();
            }
        }
        if req.alert != 0
            && let Ok(obj) = self.slot_locked(req.alert)
        {
            obj.inc_waiters();
        }
        Registration { idx: slot_idx, epoch }
    }

    /// 解除等待者的位图占位与每个被监听对象的 waiter_count（调用方须持有 `Arena.lock` 及对应对象锁）。
    fn unregister_waiter_locked(&self, slot_idx: usize, req: &Request) {
        let word = slot_idx / 64;
        let bit = 1u64 << (slot_idx % 64);
        let prev = self.waiter_mask[word].load(Ordering::Relaxed);
        self.waiter_mask[word].store(prev & !bit, Ordering::Relaxed);
        self.active_waiters.fetch_sub(1, Ordering::Relaxed);
        for &h in &req.objs[..req.count] {
            if let Ok(obj) = self.slot_locked(h) {
                obj.dec_waiters();
            }
        }
        if req.alert != 0
            && let Ok(obj) = self.slot_locked(req.alert)
        {
            obj.dec_waiters();
        }
    }

    // Iterate the registration bitmap under Arena.lock. A visitor may
    // unregister the current entry without invalidating the local bit mask.
    fn visit_waiters(&self, mut visit: impl FnMut(usize, &WaiterSlot)) {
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
                visit(slot_idx, w);
            }
        }
    }

    /// Mark a deadline change even if the waiter has yet to enter futex_wait.
    pub(crate) fn recheck_timer_waiters(&self, handle: i32) {
        self.visit_waiters(|_, w| {
            let state = w.state.load(Ordering::Relaxed);
            if state & PHASE_MASK == SLOT_WAITING {
                let req = w.load_request();
                if req.objs[..req.count].contains(&handle) {
                    w.request_recheck(state, futex::wake_one);
                }
            }
        });
    }

    pub(crate) fn wake_waiters(&self) {
        self.notify_waiters(None, futex::wake_one);
    }

    /// Deliver a pulse or a manual timer signal before it is reset.
    pub(crate) fn wake_pulse_waiters(&self, handle: i32) {
        self.notify_waiters(Some(handle), futex::wake_one);
    }

    fn notify_waiters(&self, transient: Option<i32>, wake: impl Fn(&AtomicU32) -> bool) {
        use crate::object::ObjState;
        self.visit_waiters(|slot_idx, w| {
            let state = w.state.load(Ordering::Relaxed);
            if !matches!(state & PHASE_MASK, SLOT_WAITING | SLOT_RECHECK) {
                return;
            }
            let req = w.load_request();
            let slots = MultiSlotGuard::lock_request_lenient(self, &req, None);
            self.timers_locked(&req);
            let Some(index) = self.select_locked(&req) else {
                return;
            };
            let selected = req.selected(index);
            let pulse = transient.filter(|h| selected.contains(h));
            let consumable = selected.iter().any(|&h| match self.state_locked(h) {
                Ok((_, ObjState::Event { manual, .. })) => !manual,
                Ok((_, ObjState::Timer(timer))) => !timer.manual,
                _ => true,
            });

            // Publish RECHECK *before* FUTEX_WAKE. A waiter off the queue
            // (including one inside Wine's suspend handler) cannot sleep on
            // the old word. Leave its objects for the next eligible waiter.
            // A dequeued thread must acquire Arena.lock before retrying.
            // Dequeue only proves presence at this instant. Wine alone
            // knows whether a later suspension or termination is pending.
            let needs_receiver = pulse.is_none() && consumable;
            if needs_receiver && !w.request_recheck(state, &wake) {
                return;
            }
            let sat = self.acquire_locked(&req, index);
            self.unregister_waiter_locked(slot_idx, &req);
            if let Some(h) = pulse {
                // Exclude the transient signal from dead-client restitution.
                // The slot is off the bitmap and only cleanup reads it now.
                if index == req.count {
                    w.alert.store(0, Ordering::Relaxed);
                } else if let Some(i) = req.objs[..req.count].iter().position(|&obj| obj == h) {
                    w.objs[i].store(0, Ordering::Relaxed);
                }
            }
            w.index.store(sat.index, Ordering::Relaxed);
            w.owner_dead
                .store(u32::from(sat.owner_dead), Ordering::Relaxed);
            w.state
                .store((state & !PHASE_MASK) | SLOT_DONE, Ordering::Release);
            drop(slots);
            if !needs_receiver {
                futex::wake(&w.state, 1);
            }
        });
    }

    // Only unclaimed results can be returned. Match handle generations,
    // preserve newer signals, and abandon all recursion of a dead owner.
    fn return_grant_locked(&self, req: &Request, index: usize) -> bool {
        use crate::object::{self, ObjState};
        let mut returned = false;
        for &h in req.selected(index) {
            let Ok((slot, mut state)) = self.state_locked(h) else {
                continue;
            };
            match &mut state {
                ObjState::Mutex { .. } => {
                    if object::mutex_kill(&mut state, req.owner).is_err() {
                        continue;
                    }
                }
                ObjState::Sem { count, max } if *count < *max => *count += 1,
                ObjState::Event {
                    manual: false,
                    signaled,
                } => *signaled = true,
                ObjState::Timer(timer) if !timer.manual => timer.signaled = true,
                _ => continue,
            }
            slot.store(state);
            returned = true;
        }
        returned
    }

    /// Remove a dead client's registrations under Arena.lock. A concurrent
    /// result claim and forced cleanup compete for exactly one DONE word.
    pub(crate) fn remove_client_waiters(&self, client: u32, dead_pid: Option<u32>) -> bool {
        let mut returned = false;
        for (slot_idx, w) in self.waiters.iter().enumerate() {
            let state = w.state.load(Ordering::Acquire);
            if state & PHASE_MASK == SLOT_FREE || w.client.load(Ordering::Relaxed) != client {
                continue;
            }
            let next = (state | PHASE_MASK).wrapping_add(1);
            if w.state
                .compare_exchange(state, next, Ordering::AcqRel, Ordering::Acquire)
                .is_err()
            {
                continue; // The waiter already claimed the result.
            }
            let req = w.load_request();
            let _slots = MultiSlotGuard::lock_request_lenient(self, &req, dead_pid);
            if state & PHASE_MASK == SLOT_DONE {
                let index = w.index.load(Ordering::Relaxed) as usize;
                if index <= req.count {
                    returned |= self.return_grant_locked(&req, index);
                }
            } else {
                self.unregister_waiter_locked(slot_idx, &req);
            }
            futex::wake(&w.state, 1);
        }
        returned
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

    /// 校验请求中的句柄与 owner（调用方须已锁住 `req` 涉及的全部对象槽）。
    fn validate_request_locked(&self, req: &Request) -> Result<(), i32> {
        for &h in &req.objs[..req.count] {
            let (_, s) = self.state_locked(h)?;
            if s.is_mutex() && req.owner == 0 {
                return Err(abi::EINVAL);
            }
        }
        if req.alert != 0 {
            match self.state_locked(req.alert)?.1 {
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
        let deadline = Deadline {
            at: (args.timeout != TIMEOUT_INFINITE).then_some(args.timeout),
            clock,
        };

        // 单对象无 alert 快路径：仅锁本对象，不触碰 Arena.lock。
        if req.count == 1 && req.alert == 0 {
            let (idx, generation) = Self::decode_handle(req.objs[0])?;
            let obj = &self.objects[idx];
            let _og = obj.lock.lock();
            if !obj.matches(generation) {
                return Err(abi::EBADF);
            }
            let mut state = if obj.is_timer() {
                let timer = materialize_timer_locked(obj, futex::now_ns(Clock::Monotonic))
                    .ok_or(abi::EBADF)?;
                crate::object::ObjState::Timer(timer)
            } else {
                obj.load().ok_or(abi::EBADF)?
            };
            if state.is_mutex() && req.owner == 0 {
                return Err(abi::EINVAL);
            }
            if state.is_signaled(req.owner) {
                let owner_dead = state.acquire(req.owner);
                obj.store(state);
                return finish(
                    args,
                    Satisfied {
                        index: 0,
                        owner_dead,
                    },
                );
            }
            if deadline.expired() {
                return Err(abi::ETIMEDOUT);
            }
        }

        // 慢路径：需要睡眠登记，或是多对象 / alertable 等待。
        let (registration, sleep) = {
            let _g = self.lock.lock();
            let _slots = MultiSlotGuard::lock_request(self, &req, None)?;
            self.validate_request_locked(&req)?;
            let timer = self.timers_locked(&req);
            if let Some(sat) = self.try_satisfy_locked(&req) {
                return finish(args, sat);
            }
            if deadline.expired() {
                return Err(abi::ETIMEDOUT);
            }
            let slot_idx = self
                .waiters
                .iter()
                .position(|w| w.state.load(Ordering::Acquire) & PHASE_MASK == SLOT_FREE)
                .ok_or(abi::ENOMEM)?;
            let registration = self.register_waiter_locked(slot_idx, client, &req);
            (registration, deadline.earliest(timer))
        };

        finish(args, self.wait_registered(registration, &req, deadline, sleep)?)
    }

    fn wait_registered(
        &self,
        registration: Registration,
        req: &Request,
        deadline: Deadline,
        sleep: Deadline,
    ) -> Result<Satisfied, i32> {
        self.wait_registered_with(registration, req, deadline, sleep, futex::wait)
    }

    fn wait_registered_with(
        &self,
        registration: Registration,
        req: &Request,
        deadline: Deadline,
        mut sleep: Deadline,
        mut park: impl FnMut(&AtomicU32, u32, Option<u64>, Clock) -> futex::WaitOutcome,
    ) -> Result<Satisfied, i32> {
        let Registration { idx, epoch } = registration;
        let slot = &self.waiters[idx];
        let waiting = epoch | SLOT_WAITING;
        loop {
            if slot.state.load(Ordering::Acquire) == waiting {
                // EINTR, timeout and a changed futex word all require the
                // same arbitration. Wine ABI v2 does not retry -EINTR.
                park(&slot.state, waiting, sleep.at, sleep.clock);
            }
            if let Some(result) = slot.completed(epoch) {
                return result;
            }
            let _g = self.lock.lock();
            if let Some(result) = slot.completed(epoch) {
                return result;
            }
            let _slots = MultiSlotGuard::lock_request_lenient(self, req, None);
            let timer = self.timers_locked(req);
            let result = self.try_satisfy_locked(req);
            if result.is_some() || deadline.expired() {
                self.unregister_waiter_locked(idx, req);
                slot.state.store(epoch | SLOT_FREE, Ordering::Release);
                return result.ok_or(abi::ETIMEDOUT);
            }
            sleep = deadline.earliest(timer);
            slot.state.store(waiting, Ordering::Release);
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

    fn request_recheck(&self, state: u32, wake: impl FnOnce(&AtomicU32) -> bool) -> bool {
        if state & PHASE_MASK == SLOT_RECHECK {
            return false;
        }
        self.state
            .store((state & !PHASE_MASK) | SLOT_RECHECK, Ordering::Release);
        wake(&self.state)
    }

    fn completed(&self, epoch: u32) -> Option<Result<Satisfied, i32>> {
        let state = self.state.load(Ordering::Acquire);
        if state & !PHASE_MASK != epoch || state & PHASE_MASK == SLOT_FREE {
            return Some(Err(abi::ETIMEDOUT));
        }
        if state & PHASE_MASK != SLOT_DONE {
            return None;
        }
        let sat = Satisfied {
            index: self.index.load(Ordering::Relaxed),
            owner_dead: self.owner_dead.load(Ordering::Relaxed) != 0,
        };
        Some(
            self.state
                .compare_exchange(
                    state,
                    epoch | SLOT_FREE,
                    Ordering::AcqRel,
                    Ordering::Acquire,
                )
                .map(|_| sat)
                .map_err(|_| abi::ETIMEDOUT),
        )
    }
}

#[cfg(test)]
mod tests {
    use crate::abi::{EventArgs, MutexArgs, SemArgs, TIMER_MANUAL_RESET, TimerArgs};
    use crate::arena::testing::TestArena;
    use crate::futex::{Clock, now_ns};

    use super::*;
    use std::sync::Arc;
    use std::time::Duration;

    pub(super) fn args(objs: &[i32], timeout: u64, owner: u32, alert: i32) -> WaitArgs {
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

    pub(super) fn after_ms(ms: u64) -> u64 {
        now_ns(Clock::Monotonic) + ms * 1_000_000
    }

    fn wait_until_waiting(arena: &Arena) {
        while arena.active_waiters.load(Ordering::Relaxed) == 0 {
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    fn wait_for(
        a: &Arena,
        objs: &[i32],
        timeout: u64,
        all: bool,
        alert: i32,
        flags: u32,
    ) -> Result<u32, i32> {
        let mut w = args(objs, timeout, 1, alert);
        w.flags = flags;
        // SAFETY: objs lives throughout the wait and supplies exactly w.count handles.
        unsafe { a.wait(0, &mut w, all) }.map(|()| w.index)
    }

    #[test]
    fn timer_poll_and_blocking_reset_modes() {
        let t = TestArena::new();
        let a = t.arena();
        for flags in [0, TIMER_MANUAL_RESET] {
            let h = a.create_timer(TimerArgs { flags }).unwrap();
            let poll = || wait_for(a, &[h], 0, false, 0, 0);
            let next = if flags == 0 {
                Err(abi::ETIMEDOUT)
            } else {
                Ok(0)
            };
            assert_eq!(poll(), Err(abi::ETIMEDOUT));
            a.timer_set(h, 0).unwrap();
            assert_eq!(poll(), Ok(0));
            assert_eq!(poll(), next);
            let start = now_ns(Clock::Monotonic);
            a.timer_set(h, 500_000).unwrap();
            assert_eq!(wait_for(a, &[h], after_ms(500), false, 0, 0), Ok(0));
            assert!(
                now_ns(Clock::Monotonic) >= crate::timer::align_standard_deadline(start, 500_000)
            );
            assert_eq!(poll(), next);
            a.timer_set(h, 1_000_000).unwrap();
            std::thread::sleep(Duration::from_millis(3));
            let _arena = a.lock.lock();
            assert_eq!(poll(), Ok(0));
            assert_eq!(poll(), next);
        }
    }

    #[test]
    fn idle_and_long_timer_rearmed_while_blocked() {
        for initial in [None, Some(500_000_000)] {
            let t = TestArena::new();
            let a = t.arena();
            let h = a.create_timer(TimerArgs::default()).unwrap();
            if let Some(ns) = initial {
                a.timer_set(h, ns).unwrap();
            }
            std::thread::scope(|scope| {
                let waiter = scope.spawn(|| wait_for(a, &[h], after_ms(1500), false, 0, 0));
                wait_until_waiting(a);
                let start = now_ns(Clock::Monotonic);
                a.timer_set(h, 5_000_000).unwrap();
                assert_eq!(waiter.join().unwrap(), Ok(0));
                assert!((5_000_000..400_000_000).contains(&(now_ns(Clock::Monotonic) - start)));
            });
        }
    }

    // Register before releasing the arena to control the race just before futex_wait.
    fn register_timer(a: &Arena, h: i32) -> (Registration, Request) {
        let objs = [h];
        // SAFETY: objs is valid while parse_request copies the handle.
        let req = unsafe { a.parse_request(&args(&objs, TIMEOUT_INFINITE, 1, 0), false) }.unwrap();
        let _guard = a.lock.lock();
        let _slots = MultiSlotGuard::lock_request(a, &req, None).unwrap();
        (a.register_waiter_locked(0, 7, &req), req)
    }

    #[test]
    fn cancel_and_extension_replace_short_sleep() {
        for cancel in [true, false] {
            let t = TestArena::new();
            let a = t.arena();
            let h = a.create_timer(TimerArgs::default()).unwrap();
            let (registration, req) = register_timer(a, h);
            let ready = &std::sync::Barrier::new(2);
            let req = &req;
            let (tx, rx) = std::sync::mpsc::channel();
            std::thread::scope(|scope| {
                let waiter = scope.spawn(move || {
                    ready.wait();
                    let caller = rx.recv().unwrap();
                    a.wait_registered(registration, req, caller, caller)
                });
                ready.wait();
                let caller = Deadline {
                    at: Some(after_ms(220)),
                    clock: Clock::Monotonic,
                };
                tx.send(caller).unwrap();
                a.timer_set(h, 100_000_000).unwrap();
                while a.waiters[0].state.load(Ordering::Acquire) == SLOT_RECHECK
                    && !caller.expired()
                {
                    std::thread::yield_now();
                }
                if cancel {
                    assert_eq!(a.timer_cancel(h), Ok(false));
                } else {
                    assert_eq!(a.timer_set(h, 1_000_000_000), Ok(false));
                }
                assert_eq!(waiter.join().unwrap(), Err(abi::ETIMEDOUT));
                assert!(caller.expired());
            });
        }
    }

    #[test]
    fn timer_wait_all_any_alert_and_realtime() {
        let t = TestArena::new();
        let a = t.arena();
        let slow = a.create_timer(TimerArgs::default()).unwrap();
        let fast = a.create_timer(TimerArgs::default()).unwrap();
        let e = a.create_event(EventArgs::default()).unwrap();
        a.timer_set(slow, 500_000_000).unwrap();
        a.timer_set(fast, 3_000_000).unwrap();
        let realtime = || now_ns(Clock::Realtime) + 100_000_000;
        assert_eq!(
            wait_for(a, &[slow, fast], realtime(), false, 0, WAIT_REALTIME),
            Ok(1)
        );
        a.event_set(e).unwrap();
        a.timer_set(fast, 3_000_000).unwrap();
        assert_eq!(wait_for(a, &[fast, e], after_ms(100), true, 0, 0), Ok(0));
        assert_eq!(a.event_read(e).unwrap().signaled, 0);
        std::thread::scope(|scope| {
            let waiter = scope.spawn(|| wait_for(a, &[slow], after_ms(1000), false, e, 0));
            wait_until_waiting(a);
            a.event_set(e).unwrap();
            assert_eq!(waiter.join().unwrap(), Ok(1));
        });
        let short = now_ns(Clock::Realtime) + 2_000_000;
        assert_eq!(
            wait_for(a, &[slow], short, false, 0, WAIT_REALTIME),
            Err(abi::ETIMEDOUT)
        );
        assert_eq!(a.timer_query(slow).unwrap().local_armed, 1);
    }

    #[test]
    fn expired_timer_handed_off_before_manual_reset_and_server_signal() {
        let t = TestArena::new();
        let a = t.arena();
        let h = a
            .create_timer(TimerArgs {
                flags: TIMER_MANUAL_RESET,
            })
            .unwrap();
        register_timer(a, h);
        a.timer_set(h, 1_000_000).unwrap();
        assert_eq!(a.waiters[0].state.load(Ordering::Acquire), SLOT_RECHECK);
        std::thread::sleep(Duration::from_millis(3));
        assert_eq!(a.timer_server_claim(h, true), Ok(true));
        assert_eq!(a.waiters[0].state.load(Ordering::Acquire), SLOT_DONE);
        assert_eq!(a.waiters[0].completed(0).unwrap().unwrap().index, 0);
        assert_eq!(a.timer_server_query(h).unwrap().signaled, 0);
        register_timer(a, h);
        a.timer_server_signal(h, false).unwrap();
        assert_eq!(a.waiters[0].state.load(Ordering::Acquire), SLOT_DONE);
        assert_eq!(a.waiters[0].completed(0).unwrap().unwrap().index, 0);
        assert_eq!(a.timer_query(h).unwrap().signaled, 1);
    }

    #[test]
    fn cleanup_unregisters_pending_timer_rechecks() {
        let t = TestArena::new();
        let a = t.arena();
        let h = a.create_timer(TimerArgs::default()).unwrap();
        for state in [SLOT_WAITING, SLOT_RECHECK] {
            register_timer(a, h);
            if state == SLOT_RECHECK {
                a.timer_set(h, 500_000_000).unwrap();
            }
            assert_eq!(a.waiters[0].state.load(Ordering::Acquire) & PHASE_MASK, state);
            a.cleanup_client(7).unwrap();
            assert_eq!(a.waiters[0].state.load(Ordering::Acquire) & PHASE_MASK, SLOT_FREE);
            assert_eq!(a.active_waiters.load(Ordering::Relaxed), 0);
            assert_eq!(a.waiter_mask[0].load(Ordering::Relaxed), 0);
            let obj = &a.objects[Arena::decode_handle(h).unwrap().0];
            let _guard = obj.lock.lock();
            assert_eq!(obj.waiter_count(), 0);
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
    fn delayed_waiter_keeps_abandoned_mutex_after_deadline() {
        // SAFETY: Arena 全部字段均为原子整数，零值表示空槽。此静态存储仅供本测试使用。
        static ARENA: Arena = unsafe { core::mem::zeroed() };
        let event = ARENA.create_event(EventArgs::default()).unwrap();
        let mutex = ARENA.create_mutex(MutexArgs { owner: 3, count: 1 }).unwrap();
        let objs = [event, mutex];
        let mut w = args(&objs, TIMEOUT_INFINITE, 4, 0);
        // SAFETY: objs 在解析期间包含两个有效的 i32，长度与 w.count 相同。
        let req = unsafe { ARENA.parse_request(&w, false) }.unwrap();
        let registration = {
            let _guard = ARENA.lock.lock();
            let _slots = MultiSlotGuard::lock_request(&ARENA, &req, None).unwrap();
            ARENA.register_waiter_locked(0, 0, &req)
        };

        // The waiter is outside futex. On resume the abandoned mutex
        // still takes priority over the elapsed deadline.
        ARENA.mutex_kill(mutex, 3).unwrap();
        let expired = Deadline {
            at: Some(0),
            clock: Clock::Monotonic,
        };
        let result = ARENA.wait_registered(registration, &req, expired, expired).unwrap();
        assert_eq!(finish(&mut w, result), Err(abi::EOWNERDEAD));
        assert_eq!(w.index, 1);
        assert_eq!(ARENA.mutex_read(mutex).unwrap().0, MutexArgs { owner: 4, count: 1 });
        assert_eq!(ARENA.active_waiters.load(Ordering::Relaxed), 0);
        assert_eq!(ARENA.waiters[0].state.load(Ordering::Acquire), SLOT_FREE);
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
        assert_eq!(waiter.join().unwrap(), Err(abi::ETIMEDOUT));
    }

    #[test]
    fn single_object_fast_path_bypasses_arena_lock() {
        let t = Arc::new(TestArena::new());
        let a = t.arena();
        let ev = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let sem = a.create_sem(SemArgs { count: 1, max: 4 }).unwrap();
        let mtx = a.create_mutex(MutexArgs { owner: 0, count: 0 }).unwrap();

        // 人为持住 Arena.lock：若任何单对象快路径触碰 Arena.lock，子线程将永远阻塞。
        let arena_guard = a.lock.lock();

        let t2 = Arc::clone(&t);
        let worker = std::thread::spawn(move || {
            let a = t2.arena();
            a.acquire_client_ref(ev, 1).unwrap();
            assert_eq!(a.event_set(ev), Ok(false));
            assert_eq!(a.event_read(ev).unwrap().signaled, 1);

            // 立即命中的单对象 wait 走对象级锁快路径。
            let ev_objs = [ev];
            let mut w = args(&ev_objs, TIMEOUT_INFINITE, 11, 0);
            // SAFETY: ev_objs 在调用期间有效。
            assert_eq!(unsafe { a.wait(1, &mut w, false) }, Ok(()));
            assert_eq!(w.index, 0);

            // 超时为 0 的单对象轮询也走对象级锁快路径。
            let mut w_poll = args(&ev_objs, 0, 11, 0);
            // SAFETY: ev_objs 在调用期间有效。
            assert_eq!(unsafe { a.wait(1, &mut w_poll, false) }, Err(abi::ETIMEDOUT));

            assert_eq!(a.event_pulse(ev), Ok(false));
            assert_eq!(a.event_reset(ev), Ok(false));
            assert_eq!(a.sem_release(sem, 1), Ok(1));
            assert_eq!(a.sem_read(sem).unwrap().count, 2);

            let mtx_objs = [mtx];
            let mut wm = args(&mtx_objs, TIMEOUT_INFINITE, 22, 0);
            // SAFETY: mtx_objs 在调用期间有效。
            assert_eq!(unsafe { a.wait(1, &mut wm, false) }, Ok(()));
            assert_eq!(a.mutex_read(mtx).unwrap().0, MutexArgs { owner: 22, count: 1 });
            assert_eq!(a.mutex_unlock(mtx, 22), Ok(1));

            a.release_client_ref(ev, 1).unwrap();
        });

        worker.join().expect("单对象快路径不应阻塞在 Arena.lock 上");
        drop(arena_guard);
    }

    #[test]
    fn cleanup_client_recovers_dead_per_object_lock() {
        let t = TestArena::new();
        let a = t.arena();
        let dead_pid = 0x7fff_4321;
        a.client_bind(5, dead_pid).unwrap();
        let ev = a.create_event(EventArgs { manual: 1, signaled: 0 }).unwrap();
        a.acquire_client_ref(ev, 5).unwrap();

        let (idx, _) = Arena::decode_handle(ev).unwrap();
        a.objects[idx].lock.force_lock_as(dead_pid);

        a.cleanup_client(5).unwrap();
        // 清理后对象锁已恢复，后续操作正常完成。
        assert_eq!(a.event_set(ev), Ok(false));
        assert_eq!(a.event_read(ev).unwrap().signaled, 1);
    }

    #[test]
    fn concurrent_wait_all_and_single_object_stress() {
        let t = Arc::new(TestArena::new());
        let a = t.arena();
        let e1 = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let e2 = a.create_event(EventArgs { manual: 0, signaled: 0 }).unwrap();
        let e3 = a.create_event(EventArgs { manual: 1, signaled: 0 }).unwrap();

        let done = Arc::new(core::sync::atomic::AtomicBool::new(false));
        let mut threads = Vec::new();

        // 两个单对象高频置位/复位线程（并行抢不同对象锁）。
        for &(target, tid) in &[(e1, 1u32), (e2, 2u32)] {
            let t_cl = Arc::clone(&t);
            let done_cl = Arc::clone(&done);
            threads.push(std::thread::spawn(move || {
                let a = t_cl.arena();
                let mut i = 0u32;
                while !done_cl.load(Ordering::Relaxed) {
                    let _ = a.event_set(target);
                    if i.is_multiple_of(7) {
                        let _ = a.event_read(target);
                    }
                    if i.is_multiple_of(13) {
                        let _ = a.event_set(e3);
                        let _ = a.event_reset(e3);
                    }
                    i = i.wrapping_add(1);
                    if i.is_multiple_of(32) {
                        std::thread::yield_now();
                    }
                }
                let _ = a.event_set(target);
                let _ = tid;
            }));
        }

        // 两个并发 WaitAll / WaitAny 消费者线程。
        let t_all = Arc::clone(&t);
        let all_worker = std::thread::spawn(move || {
            let a = t_all.arena();
            let objs = [e2, e1]; // 故意倒序传入，测试 MultiSlotGuard 排序去重。
            for _ in 0..80 {
                let mut w = args(&objs, after_ms(50), 10, 0);
                // SAFETY: objs 在调用期间有效。
                let res = unsafe { a.wait(0, &mut w, true) };
                assert!(matches!(res, Ok(()) | Err(abi::ETIMEDOUT)), "unexpected {res:?}");
            }
        });

        let t_any = Arc::clone(&t);
        let any_worker = std::thread::spawn(move || {
            let a = t_any.arena();
            let objs = [e1, e3, e1]; // WaitAny 允许重复句柄，测试 MultiSlotGuard 去重不自死锁。
            for _ in 0..80 {
                let mut w = args(&objs, after_ms(50), 11, 0);
                // SAFETY: objs 在调用期间有效。
                let res = unsafe { a.wait(1, &mut w, false) };
                assert!(matches!(res, Ok(()) | Err(abi::ETIMEDOUT)), "unexpected {res:?}");
            }
        });

        all_worker.join().unwrap();
        any_worker.join().unwrap();
        done.store(true, Ordering::Relaxed);
        for th in threads {
            th.join().unwrap();
        }

        assert_eq!(a.active_waiters.load(Ordering::Relaxed), 0);
        for h in [e1, e2, e3] {
            let (idx, _) = Arena::decode_handle(h).unwrap();
            let _g = a.objects[idx].lock.lock();
            assert_eq!(a.objects[idx].waiter_count(), 0);
        }
    }
}

#[cfg(test)]
mod handoff;
