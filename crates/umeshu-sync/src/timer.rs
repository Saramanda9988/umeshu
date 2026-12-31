//! Waitable timers. Only the scheduling owner may replace a deadline.
//! Signal consumption is shared by both owners and follows Wine's reset rules.

use crate::abi::{self, TIMER_HIGH_RESOLUTION, TIMER_MANUAL_RESET, TimerArgs, TimerInfo};
use crate::arena::Arena;
use crate::futex::{Clock, now_ns};
use crate::object::{ObjState, ObjectSlot};

const SIGNALED: u32 = 1;
const LOCAL_ARMED: u32 = 2;
const SERVER_OWNER: u32 = 4;
const STANDARD_MIN_NS: u64 = 1_000_000;

/// Align a non-high-resolution relative waitable timer to the first whole
/// monotonic millisecond at or after `now + delay`, matching Windows' 1 ms
/// system clock interrupt grid under `timeBeginPeriod(1)`.
pub(crate) fn align_standard_deadline(now: u64, delay: u64) -> u64 {
    let target = now.saturating_add(delay);
    let rem = target % STANDARD_MIN_NS;
    if rem == 0 {
        target
    } else {
        target.saturating_add(STANDARD_MIN_NS - rem)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Owner {
    LocalIdle,
    LocalArmed(u64),
    ServerOwned,
}

/// Logical timer state. Only the encoded integer fields live in shared memory.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Timer {
    pub(crate) manual: bool,
    high_resolution: bool,
    pub(crate) signaled: bool,
    owner: Owner,
}

impl Timer {
    pub(crate) fn decode(options: u32, state: u32, deadline: u64) -> Self {
        Self {
            manual: options & TIMER_MANUAL_RESET != 0,
            high_resolution: options & TIMER_HIGH_RESOLUTION != 0,
            signaled: state & SIGNALED != 0,
            owner: match state & (LOCAL_ARMED | SERVER_OWNER) {
                LOCAL_ARMED => Owner::LocalArmed(deadline),
                SERVER_OWNER => Owner::ServerOwned,
                _ => Owner::LocalIdle,
            },
        }
    }

    pub(crate) fn encode(self) -> (u32, u32, u64) {
        let options = (u32::from(self.manual) * TIMER_MANUAL_RESET)
            | (u32::from(self.high_resolution) * TIMER_HIGH_RESOLUTION);
        let (state, deadline) = match self.owner {
            Owner::LocalIdle => (0, 0),
            Owner::LocalArmed(ns) => (LOCAL_ARMED, ns),
            Owner::ServerOwned => (SERVER_OWNER, 0),
        };
        (options, state | u32::from(self.signaled), deadline)
    }

    pub(crate) fn deadline(self) -> Option<u64> {
        match self.owner {
            Owner::LocalArmed(ns) => Some(ns),
            _ => None,
        }
    }

    fn snapshot(self, now: u64) -> TimerInfo {
        TimerInfo {
            remaining_ns: self.deadline().unwrap_or(0).saturating_sub(now),
            signaled: self.signaled.into(),
            armed: (self.owner != Owner::LocalIdle).into(),
            local_armed: self.deadline().is_some().into(),
            server_owned: (self.owner == Owner::ServerOwned).into(),
            manual: self.manual.into(),
            high_resolution: self.high_resolution.into(),
        }
    }

    fn apply(&mut self, op: Operation, now: u64) {
        // Wine preserves a pending auto-reset signal when replacing a schedule.
        if self.manual && matches!(op, Operation::Set(_) | Operation::Claim { .. }) {
            self.signaled = false;
        }
        if matches!(op, Operation::Set(0) | Operation::Signal { .. }) {
            self.signaled = true;
        }
        self.owner = match op {
            Operation::Set(0) | Operation::Cancel => Owner::LocalIdle,
            Operation::Set(delay) => {
                let deadline = if self.high_resolution {
                    now.saturating_add(delay)
                } else {
                    align_standard_deadline(now, delay)
                };
                Owner::LocalArmed(deadline)
            }
            Operation::Claim { armed } | Operation::Signal { periodic: armed } => {
                if armed {
                    Owner::ServerOwned
                } else {
                    Owner::LocalIdle
                }
            }
            Operation::Query => self.owner,
        };
    }
}

/// Publish an elapsed one-shot exactly once under the object's lock.
pub(crate) fn materialize_timer_locked(slot: &ObjectSlot, now: u64) -> Option<Timer> {
    let ObjState::Timer(mut timer) = slot.load()? else {
        return None;
    };
    if timer.deadline().is_some_and(|deadline| now >= deadline) {
        timer.owner = Owner::LocalIdle;
        timer.signaled = true;
        slot.store(ObjState::Timer(timer));
    }
    Some(timer)
}

#[derive(Clone, Copy)]
enum Operation {
    Set(u64),
    Claim { armed: bool },
    Signal { periodic: bool },
    Cancel,
    Query,
}

impl Arena {
    /// Create an idle, unsignaled timer.
    pub fn create_timer(&self, args: TimerArgs) -> Result<i32, i32> {
        if args.flags & !(TIMER_MANUAL_RESET | TIMER_HIGH_RESOLUTION) != 0 {
            return Err(abi::EINVAL);
        }
        self.create(ObjState::Timer(Timer::decode(args.flags, 0, 0)))
    }

    /// Arm a relative one-shot, returning the previous signal.
    pub fn timer_set(&self, handle: i32, rel_ns: u64) -> Result<bool, i32> {
        self.timer_op(handle, false, Operation::Set(rel_ns))
            .map(|info| info.signaled != 0)
    }

    /// Cancel local scheduling without consuming a pending signal.
    pub fn timer_cancel(&self, handle: i32) -> Result<bool, i32> {
        self.timer_op(handle, false, Operation::Cancel)
            .map(|info| info.signaled != 0)
    }

    /// Query local scheduling or return EAGAIN for a server deadline.
    pub fn timer_query(&self, handle: i32) -> Result<TimerInfo, i32> {
        self.timer_op(handle, false, Operation::Query)
    }

    /// Replace the current schedule with a server timeout or an idle timer.
    pub fn timer_server_claim(&self, handle: i32, armed: bool) -> Result<bool, i32> {
        self.timer_op(handle, true, Operation::Claim { armed })
            .map(|info| info.signaled != 0)
    }

    /// Publish a server expiration, retaining ownership for periodic timers.
    pub fn timer_server_signal(&self, handle: i32, periodic: bool) -> Result<(), i32> {
        self.timer_op(handle, true, Operation::Signal { periodic })
            .map(|_| ())
    }

    /// Cancel either schedule and return the previous signal.
    pub fn timer_server_cancel(&self, handle: i32) -> Result<bool, i32> {
        self.timer_op(handle, true, Operation::Cancel)
            .map(|info| info.signaled != 0)
    }

    /// Query either owner under the shared slot lock.
    pub fn timer_server_query(&self, handle: i32) -> Result<TimerInfo, i32> {
        self.timer_op(handle, true, Operation::Query)
    }

    fn timer_op(&self, handle: i32, server: bool, op: Operation) -> Result<TimerInfo, i32> {
        let (idx, _) = Self::decode_handle(handle)?;
        let slot = &self.objects[idx];
        // Registration also holds the slot lock. Drop it before escalating to
        // the arena, then revalidate the generation and sample the clock anew.
        let _arena;
        let mut guard = slot.lock.lock();
        if slot.waiter_count() != 0 {
            drop(guard);
            _arena = self.lock.lock();
            guard = slot.lock.lock();
        }

        let read_locked = || {
            self.slot_locked(handle)?;
            let now = now_ns(Clock::Monotonic);
            let timer = materialize_timer_locked(slot, now).ok_or(abi::EINVAL)?;
            if !server && timer.owner == Owner::ServerOwned {
                return Err(abi::EAGAIN);
            }
            Ok((timer, now))
        };
        let (mut timer, mut now) = read_locked()?;
        if timer.signaled && slot.waiter_count() != 0 {
            // Give registered waits the old signal before a manual reset.
            drop(guard);
            if timer.manual && matches!(op, Operation::Set(_) | Operation::Claim { .. }) {
                self.wake_pulse_waiters(handle);
            } else {
                self.wake_waiters();
            }
            guard = slot.lock.lock();
            // The last handoff may have enabled a concurrent slot-only update.
            (timer, now) = read_locked()?;
        }
        let previous = timer.snapshot(now);
        if !matches!(op, Operation::Query) {
            timer.apply(op, now);
            slot.store(ObjState::Timer(timer));
            let waiting = slot.waiter_count() != 0;
            drop(guard);
            if waiting {
                if timer.signaled {
                    self.wake_waiters();
                }
                self.recheck_timer_waiters(handle);
            }
        }
        Ok(previous)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::arena::testing::TestArena;
    use std::time::Duration;

    #[test]
    fn stored_deadline_obeys_resolution_and_saturates() {
        let t = TestArena::new();
        let a = t.arena();
        for flags in [0, TIMER_HIGH_RESOLUTION] {
            let h = a.create_timer(TimerArgs { flags }).unwrap();
            let (idx, _) = Arena::decode_handle(h).unwrap();
            let before = now_ns(Clock::Monotonic);
            assert_eq!(a.timer_set(h, 500_000), Ok(false));
            let after = now_ns(Clock::Monotonic);
            let _g = a.objects[idx].lock.lock();
            let (_, ObjState::Timer(timer)) = a.state_locked(h).unwrap() else {
                panic!()
            };
            let deadline = timer.deadline().unwrap();
            if flags & TIMER_HIGH_RESOLUTION != 0 {
                assert!((before + 500_000..=after + 500_000).contains(&deadline));
            } else {
                assert_eq!(deadline % STANDARD_MIN_NS, 0);
                let low = align_standard_deadline(before, 500_000);
                let high = align_standard_deadline(after, 500_000);
                assert!((low..=high).contains(&deadline));
            }
            let mut exact = timer;
            exact.apply(Operation::Set(500_000), 123);
            if flags & TIMER_HIGH_RESOLUTION != 0 {
                assert_eq!(exact.deadline(), Some(123 + 500_000));
            } else {
                // 123 + 500_000 = 500_123 -> rounds up to first whole ms (1_000_000).
                assert_eq!(exact.deadline(), Some(1_000_000));
                // 600_000 + 500_000 = 1_100_000 -> rounds up to 2_000_000 (0.5..1.5 ms, mean 1.0 ms).
                exact.apply(Operation::Set(500_000), 600_000);
                assert_eq!(exact.deadline(), Some(2_000_000));
                // Exact millisecond landing stays on that tick.
                exact.apply(Operation::Set(500_000), 5_500_000);
                assert_eq!(exact.deadline(), Some(6_000_000));
                // Concurrent timers landing within the same ms coalesce onto the same tick.
                let mut peer = timer;
                exact.apply(Operation::Set(500_000), 10_600_000);
                peer.apply(Operation::Set(1_000_000), 10_200_000);
                assert_eq!(exact.deadline(), Some(12_000_000));
                assert_eq!(peer.deadline(), Some(12_000_000));
            }
            exact.apply(Operation::Set(u64::MAX), 123);
            assert_eq!(exact.deadline(), Some(u64::MAX));
            exact.apply(Operation::Set(1_000_000), u64::MAX - 10);
            assert_eq!(exact.deadline(), Some(u64::MAX));
        }
    }

    #[test]
    fn query_and_cancel_settle_deadlines_without_consuming() {
        let t = TestArena::new();
        let a = t.arena();
        let h = a.create_timer(TimerArgs::default()).unwrap();
        a.timer_set(h, 500_000_000).unwrap();
        let info = a.timer_query(h).unwrap();
        assert_eq!((info.armed, info.local_armed, info.server_owned), (1, 1, 0));
        assert!((1..=500_000_000 + STANDARD_MIN_NS).contains(&info.remaining_ns));
        assert_eq!(a.timer_cancel(h), Ok(false));
        assert_eq!(a.timer_query(h), Ok(TimerInfo::default()));
        a.timer_set(h, 1).unwrap();
        std::thread::sleep(Duration::from_millis(3));
        assert_eq!(a.timer_cancel(h), Ok(true));
        assert_eq!(a.timer_query(h).unwrap().signaled, 1);
        assert_eq!(a.timer_set(h, 500_000_000), Ok(true));
        assert_eq!(a.timer_query(h).unwrap().signaled, 1);
    }

    #[test]
    fn server_ownership_and_reset_modes() {
        let t = TestArena::new();
        let a = t.arena();
        for flags in [0, TIMER_MANUAL_RESET] {
            let h = a.create_timer(TimerArgs { flags }).unwrap();
            a.timer_set(h, 1).unwrap();
            std::thread::sleep(Duration::from_millis(3));
            assert_eq!(a.timer_server_claim(h, true), Ok(true));
            let info = a.timer_server_query(h).unwrap();
            assert_eq!(info.signaled, u32::from(flags == 0));
            assert_eq!((info.armed, info.local_armed, info.server_owned), (1, 0, 1));
            assert_eq!(a.timer_set(h, 0), Err(abi::EAGAIN));
            assert_eq!(a.timer_cancel(h), Err(abi::EAGAIN));
            assert_eq!(a.timer_query(h), Err(abi::EAGAIN));
            a.timer_server_signal(h, true).unwrap();
            assert_eq!(a.timer_query(h), Err(abi::EAGAIN));
            assert_eq!(a.timer_server_cancel(h), Ok(true));
            assert_eq!(a.timer_query(h).unwrap().armed, 0);
            a.timer_server_claim(h, true).unwrap();
            a.timer_server_signal(h, false).unwrap();
            assert_eq!(a.timer_query(h).unwrap().signaled, 1);
            assert_eq!(a.timer_set(h, 500_000_000), Ok(true));
            assert_eq!(a.timer_server_query(h).unwrap().local_armed, 1);
            assert_eq!(a.timer_server_cancel(h), Ok(flags == 0));
        }
    }

    #[test]
    fn ffi_validation_and_handoff() {
        use crate::*;
        let t = TestArena::new();
        let arena = core::ptr::from_ref(t.arena()).cast_mut();
        let mut info = TimerInfo::default();
        let mut prev = 42;
        // SAFETY: The arena, options and outputs stay live. Null arguments test validation.
        unsafe {
            assert_eq!(
                umeshu_ntsync_create_timer(arena, &TimerArgs { flags: 4 }),
                abi::EINVAL
            );
            let h = umeshu_ntsync_create_timer(arena, &TimerArgs { flags: 3 });
            assert!(h > 0);
            assert_eq!(
                umeshu_ntsync_timer_query(arena, h, core::ptr::null_mut()),
                abi::EINVAL
            );
            assert_eq!(umeshu_ntsync_timer_set(arena, h, 0, &mut prev), abi::OK);
            assert_eq!(prev, 0);
            assert_eq!(umeshu_ntsync_timer_query(arena, h, &mut info), abi::OK);
            assert_eq!(
                (info.manual, info.high_resolution, info.signaled),
                (1, 1, 1)
            );
            assert_eq!(
                umeshu_ntsync_timer_server_claim(arena, h, 1, &mut prev),
                abi::OK
            );
            assert_eq!(prev, 1);
            assert_eq!(umeshu_ntsync_timer_cancel(arena, h, &mut prev), abi::EAGAIN);
            assert_eq!(prev, 1);
            assert_eq!(umeshu_ntsync_timer_server_signal(arena, h, 1), abi::OK);
            assert_eq!(
                umeshu_ntsync_timer_server_query(arena, h, &mut info),
                abi::OK
            );
            assert_eq!((info.server_owned, info.signaled), (1, 1));
            assert_eq!(
                umeshu_ntsync_timer_server_cancel(arena, h, core::ptr::null_mut()),
                abi::OK
            );
            assert_eq!(umeshu_ntsync_timer_cancel(arena, h, &mut prev), abi::OK);
        }
        let event = t.arena().create_event(EventArgs::default()).unwrap();
        assert_eq!(t.arena().timer_set(event, 0), Err(abi::EINVAL));
    }
}
