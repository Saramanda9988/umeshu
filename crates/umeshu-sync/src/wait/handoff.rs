//! Deterministic scheduling between registration, sleep and result collection.

use super::tests::{after_ms, args};
use super::*;
use crate::abi::{EventArgs, MutexArgs, SemArgs, TIMER_HIGH_RESOLUTION, TimerArgs};
use crate::arena::testing::TestArena;
use crate::futex::WaitOutcome;
use std::sync::Barrier;
use std::thread;

const EXPIRED: Deadline = Deadline {
    at: Some(0),
    clock: Clock::Monotonic,
};

fn register(
    a: &Arena,
    idx: usize,
    owner: u32,
    handles: &[i32],
    all: bool,
) -> (Registration, Request) {
    let mut req = Request {
        objs: [0; MAX_WAIT_COUNT],
        count: handles.len(),
        all,
        owner,
        alert: 0,
    };
    req.objs[..handles.len()].copy_from_slice(handles);
    let _arena = a.lock.lock();
    let _objects = MultiSlotGuard::lock_request(a, &req, None).unwrap();
    a.validate_request_locked(&req).unwrap();
    (a.register_waiter_locked(idx, owner, &req), req)
}

#[test]
fn interrupted_wait_all_leaves_resources_for_running_waiter() {
    let t = TestArena::new();
    let a = t.arena();
    let m = a.create_mutex(MutexArgs { owner: 9, count: 1 }).unwrap();
    let s = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
    let e = a
        .create_event(EventArgs {
            manual: 0,
            signaled: 1,
        })
        .unwrap();
    let (first, req) = register(a, 0, 1, &[m, s, e], true);
    let second = register(a, 1, 2, &[e, s, m], true);
    let result = a.wait_registered_with(first, &req, EXPIRED, EXPIRED, |_, _, _, _| {
        // Model a suspended thread outside the kernel sleep queue. A peer
        // can run to completion before the signal handler returns.
        a.mutex_unlock(m, 9).unwrap();
        assert_eq!(a.mutex_read(m).unwrap().0, MutexArgs::default());
        assert_eq!(a.sem_read(s).unwrap().count, 1);
        assert_eq!(a.event_read(e).unwrap().signaled, 1);
        assert_eq!(a.waiters[1].state.load(Ordering::Acquire), SLOT_RECHECK);
        assert_eq!(
            a.wait_registered(second.0, &second.1, EXPIRED, EXPIRED)
                .unwrap()
                .index,
            0
        );
        WaitOutcome::Interrupted
    });
    assert_eq!(result, Err(abi::ETIMEDOUT));
    assert_eq!(a.mutex_unlock(m, 2), Ok(1));
    assert_eq!(a.sem_read(s).unwrap().count, 0);
    assert_eq!(a.event_read(e).unwrap().signaled, 0);
}

#[test]
fn dead_client_returns_unclaimed_wait_all_and_abandons_mutex() {
    let t = TestArena::new();
    let a = t.arena();
    let m = a.create_mutex(MutexArgs { owner: 1, count: 2 }).unwrap();
    let s = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
    let e = a
        .create_event(EventArgs {
            manual: 0,
            signaled: 1,
        })
        .unwrap();
    let pulse = a.create_event(EventArgs::default()).unwrap();
    register(a, 0, 1, &[s, m, e, pulse], true);
    let second = register(a, 1, 2, &[m, e, s], true);
    a.event_pulse(pulse).unwrap();
    assert_eq!(a.waiters[0].state.load(Ordering::Acquire), SLOT_DONE);
    assert_eq!(a.mutex_read(m).unwrap().0.count, 3);
    a.cleanup_client(1).unwrap();
    assert_eq!(a.event_read(pulse).unwrap().signaled, 0);
    assert_eq!(a.waiters[1].state.load(Ordering::Acquire), SLOT_RECHECK);
    let result = a
        .wait_registered(second.0, &second.1, EXPIRED, EXPIRED)
        .unwrap();
    assert!(result.owner_dead);
    assert_eq!(a.mutex_unlock(m, 2), Ok(1));
    assert_eq!(a.sem_read(s).unwrap().count, 0);
    assert_eq!(a.event_read(e).unwrap().signaled, 0);
}

fn assert_idle(a: &Arena, handles: &[i32]) {
    let _arena = a.lock.lock();
    assert_eq!(a.active_waiters.load(Ordering::Relaxed), 0);
    assert!(
        a.waiter_mask
            .iter()
            .all(|word| word.load(Ordering::Relaxed) == 0)
    );
    assert!(
        a.waiters
            .iter()
            .all(|w| w.state.load(Ordering::Relaxed) & PHASE_MASK == SLOT_FREE)
    );
    for &h in handles {
        let obj = &a.objects[Arena::decode_handle(h).unwrap().0];
        let _guard = obj.lock.lock();
        assert_eq!(obj.waiter_count(), 0);
    }
}

// Exercise the positive FUTEX_WAKE branch even on polling hosts. The
// registration is prepared with ready objects to model a concurrent release.
fn dequeue_one(a: &Arena) {
    let _arena = a.lock.lock();
    a.notify_waiters(None, |word| {
        assert_eq!(word.load(Ordering::Acquire) & PHASE_MASK, SLOT_RECHECK);
        true
    });
}

#[test]
fn eintr_retries_original_deadline_and_preserves_abandoned_wait_any() {
    let t = TestArena::new();
    let a = t.arena();
    let e = a.create_event(EventArgs::default()).unwrap();
    let m = a.create_mutex(MutexArgs { owner: 8, count: 1 }).unwrap();
    a.mutex_kill(m, 8).unwrap();
    let (reg, req) = register(a, 0, 1, &[e, m], false);
    let sat = a
        .wait_registered_with(reg, &req, EXPIRED, EXPIRED, |_, _, _, _| {
            dequeue_one(a);
            assert_eq!(a.mutex_read(m).unwrap().0.owner, 1);
            WaitOutcome::Interrupted
        })
        .unwrap();
    let mut output = WaitArgs::default();
    assert_eq!(finish(&mut output, sat), Err(abi::EOWNERDEAD));
    assert_eq!(output.index, 1);
    a.cleanup_client(1).unwrap();
    assert_eq!(a.mutex_unlock(m, 1), Ok(1));

    let (reg, req) = register(a, 0, 2, &[e], false);
    let deadline = Deadline {
        at: Some(after_ms(5000)),
        clock: Clock::Monotonic,
    };
    let mut sleeps = 0;
    let sat = a
        .wait_registered_with(reg, &req, deadline, deadline, |_, _, at, clock| {
            assert_eq!((at, clock), (deadline.at, deadline.clock));
            sleeps += 1;
            if sleeps == 2 {
                a.event_set(e).unwrap();
            }
            WaitOutcome::Interrupted
        })
        .unwrap();
    assert_eq!((sleeps, sat.index), (2, 0));
    assert_eq!(a.event_read(e).unwrap().signaled, 0);
    assert_idle(a, &[e, m]);
}

#[test]
fn canceled_slot_cannot_claim_reused_slot_or_consume_twice() {
    let t = TestArena::new();
    let a = t.arena();
    let e = a.create_event(EventArgs::default()).unwrap();
    let s = a.create_sem(SemArgs { count: 1, max: 2 }).unwrap();
    for _ in 0..32 {
        let (old, old_req) = register(a, 0, 1, &[e, s, s], false);
        dequeue_one(a);
        assert_eq!(a.sem_read(s).unwrap().count, 0);
        a.cleanup_client(1).unwrap();
        assert_eq!(a.sem_read(s).unwrap().count, 1);
        let (new, new_req) = register(a, 0, 1, &[e, s], false);
        dequeue_one(a);
        assert_eq!(
            a.wait_registered(old, &old_req, EXPIRED, EXPIRED),
            Err(abi::ETIMEDOUT)
        );
        assert_eq!(
            a.wait_registered(new, &new_req, EXPIRED, EXPIRED)
                .unwrap()
                .index,
            1
        );
        assert_eq!(a.sem_release(s, 1), Ok(0));
    }
    assert_idle(a, &[e, s]);
}

#[test]
fn timeout_and_alert_leave_incomplete_wait_all_untouched() {
    let t = TestArena::new();
    let a = t.arena();
    let m = a.create_mutex(MutexArgs { owner: 9, count: 2 }).unwrap();
    let s = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
    let e = a.create_event(EventArgs::default()).unwrap();
    let alert = a.create_event(EventArgs::default()).unwrap();
    a.mutex_kill(m, 9).unwrap();
    let handles = [m, s, e];
    let mut w = args(&handles, 0, 1, alert);
    // SAFETY: handles supplies all three entries and remains live for each wait.
    unsafe {
        assert_eq!(a.wait(0, &mut w, true), Err(abi::ETIMEDOUT));
        a.event_set(alert).unwrap();
        assert_eq!(a.wait(0, &mut w, true), Ok(()));
        assert_eq!(w.index, 3);
        assert_eq!(a.mutex_read(m).unwrap(), (MutexArgs::default(), true));
        assert_eq!(a.sem_read(s).unwrap().count, 1);
        a.event_set(e).unwrap();
        assert_eq!(a.wait(0, &mut w, true), Err(abi::EOWNERDEAD));
    }
    assert_eq!(w.index, 0);
    assert_eq!(a.mutex_unlock(m, 1), Ok(1));
    assert_eq!(a.sem_read(s).unwrap().count, 0);
    assert_eq!(a.event_read(e).unwrap().signaled, 0);
    assert_idle(a, &[m, s, e, alert]);
}

#[test]
fn cleanup_racing_claim_has_exactly_one_consumer() {
    let t = TestArena::new();
    let a = t.arena();
    let s = a.create_sem(SemArgs { count: 1, max: 2 }).unwrap();
    let e = a
        .create_event(EventArgs {
            manual: 0,
            signaled: 1,
        })
        .unwrap();
    let sync = Barrier::new(2);
    for _ in 0..128 {
        let (reg, req) = register(a, 0, 1, &[s, e], true);
        dequeue_one(a);
        let result = thread::scope(|scope| {
            scope.spawn(|| {
                sync.wait();
                a.cleanup_client(1).unwrap();
            });
            sync.wait();
            a.wait_registered(reg, &req, EXPIRED, EXPIRED)
        });
        let remaining = match result {
            Ok(_) => 0,
            Err(abi::ETIMEDOUT) => 1,
            Err(err) => panic!("unexpected status {err}"),
        };
        assert_eq!(a.sem_read(s).unwrap().count, remaining);
        assert_eq!(a.event_read(e).unwrap().signaled, remaining);
        if remaining == 0 {
            a.sem_release(s, 1).unwrap();
            a.event_set(e).unwrap();
        }
    }
    assert_idle(a, &[s, e]);
}

#[test]
fn mixed_wait_any_all_contention_and_abandonment() {
    let t = TestArena::new();
    let a = t.arena();
    let m = a.create_mutex(MutexArgs::default()).unwrap();
    let s = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
    let auto = a
        .create_event(EventArgs {
            manual: 0,
            signaled: 1,
        })
        .unwrap();
    let manual = a
        .create_event(EventArgs {
            manual: 1,
            signaled: 1,
        })
        .unwrap();
    let start = Barrier::new(8);
    let abandoned = AtomicU32::new(0);
    let inside = AtomicU32::new(0);
    thread::scope(|scope| {
        for owner in 1..=8 {
            let (start, abandoned, inside) = (&start, &abandoned, &inside);
            scope.spawn(move || {
                start.wait();
                for turn in 0..256 {
                    let all = (turn + owner) % 2 == 0;
                    let handles = if all {
                        [manual, auto, s, m]
                    } else {
                        [m, s, auto, manual]
                    };
                    let mut w = args(&handles, after_ms(5000), owner, 0);
                    // SAFETY: w references the live, fixed-size array for this iteration.
                    let result = unsafe { a.wait(owner, &mut w, all) };
                    if result == Err(abi::EOWNERDEAD) {
                        assert_eq!(w.index, 0);
                        abandoned.fetch_add(1, Ordering::Relaxed);
                    } else {
                        result.unwrap();
                    }
                    if all || w.index == 0 {
                        assert_eq!(inside.fetch_add(1, Ordering::SeqCst), 0);
                        assert_eq!(a.mutex_read(m).unwrap().0, MutexArgs { owner, count: 1 });
                        if all {
                            assert_eq!(a.sem_read(s).unwrap().count, 0);
                            assert_eq!(a.event_read(auto).unwrap().signaled, 0);
                        }
                        assert_eq!(inside.fetch_sub(1, Ordering::SeqCst), 1);
                        if all && turn % 32 <= 1 {
                            a.mutex_kill(m, owner).unwrap();
                        } else {
                            assert_eq!(a.mutex_unlock(m, owner), Ok(1));
                        }
                    }
                    if all || w.index == 1 {
                        assert_eq!(a.sem_release(s, 1), Ok(0));
                    }
                    if all || w.index == 2 {
                        assert_eq!(a.event_set(auto), Ok(false));
                    }
                }
            });
        }
    });
    let (mutex, pending) = a.mutex_read(m).unwrap();
    assert_eq!(mutex, MutexArgs::default());
    assert_eq!(abandoned.load(Ordering::Relaxed) + u32::from(pending), 64);
    assert_eq!(a.sem_read(s).unwrap().count, 1);
    assert_eq!(a.event_read(auto).unwrap().signaled, 1);
    assert_eq!(a.event_read(manual).unwrap().signaled, 1);
    assert_idle(a, &[m, s, auto, manual]);
}

#[test]
fn timer_recheck_survives_concurrent_rearm_before_sleep() {
    let t = TestArena::new();
    let a = t.arena();
    for flags in [0, TIMER_HIGH_RESOLUTION] {
        let timer = a.create_timer(TimerArgs { flags }).unwrap();
        let (reg, req) = register(a, 0, 1, &[timer], false);
        let caller = Deadline {
            at: Some(after_ms(5000)),
            clock: Clock::Monotonic,
        };
        thread::scope(|scope| {
            let worker = scope.spawn(|| {
                for _ in 0..128 {
                    a.timer_set(timer, 60_000_000_000).unwrap();
                    a.timer_cancel(timer).unwrap();
                }
                let before = futex::now_ns(Clock::Monotonic);
                a.timer_set(timer, 123_456).unwrap();
                let after = futex::now_ns(Clock::Monotonic);
                (before, after)
            });
            let (before, after) = worker.join().unwrap();
            assert_eq!(a.waiters[0].state.load(Ordering::Acquire), SLOT_RECHECK);
            let deadline = {
                let slot = &a.objects[Arena::decode_handle(timer).unwrap().0];
                let _guard = slot.lock.lock();
                let crate::object::ObjState::Timer(timer) = slot.load().unwrap() else {
                    panic!()
                };
                timer.deadline().unwrap()
            };
            if flags == 0 {
                assert_eq!(deadline % 1_000_000, 0);
                assert!((before + 123_456..after + 1_123_456).contains(&deadline));
            } else {
                assert!((before + 123_456..=after + 123_456).contains(&deadline));
            }
            let result =
                a.wait_registered_with(reg, &req, caller, caller, |word, value, at, clock| {
                    assert_eq!(at, Some(deadline));
                    futex::wait(word, value, at, clock)
                });
            assert_eq!(result.unwrap().index, 0);
            assert!(futex::now_ns(Clock::Monotonic) >= deadline);
        });
        assert_eq!(a.timer_query(timer).unwrap().signaled, 0);
        assert_idle(a, &[timer]);
    }
}

#[test]
fn alternating_mutex_handoffs_report_each_abandonment_once() {
    let t = TestArena::new();
    let a = t.arena();
    let m = a.create_mutex(MutexArgs { owner: 1, count: 1 }).unwrap();
    let off = a.create_event(EventArgs::default()).unwrap();
    let on = a
        .create_event(EventArgs {
            manual: 1,
            signaled: 1,
        })
        .unwrap();
    let release = |owner, abandon| {
        let limit = after_ms(5000);
        while a.active_waiters.load(Ordering::Acquire) == 0 {
            assert!(futex::now_ns(Clock::Monotonic) < limit);
            thread::yield_now();
        }
        if abandon {
            a.mutex_kill(m, owner).unwrap();
        } else {
            assert_eq!(a.mutex_unlock(m, owner), Ok(1));
        }
        // RECHECK leaves the mutex available until the peer actually runs.
        // Do not let the releasing thread race its own next acquisition.
        while a.mutex_read(m).unwrap().0.owner != 3 - owner {
            assert!(futex::now_ns(Clock::Monotonic) < limit);
            thread::yield_now();
        }
    };
    let acquire = |owner, abandoned| {
        let all = owner == 1;
        let handles = [if all { on } else { off }, m];
        let mut w = args(&handles, after_ms(5000), owner, 0);
        // SAFETY: Both handles are readable until the wait returns.
        let result = unsafe { a.wait(owner, &mut w, all) };
        assert_eq!(
            result,
            if abandoned {
                Err(abi::EOWNERDEAD)
            } else {
                Ok(())
            }
        );
        assert_eq!(w.index, u32::from(!all));
        assert_eq!(
            a.mutex_read(m).unwrap(),
            (MutexArgs { owner, count: 1 }, false)
        );
    };
    thread::scope(|scope| {
        scope.spawn(|| {
            for i in 0..256 {
                acquire(2, i % 8 == 0);
                release(2, i % 16 == 0);
            }
        });
        for i in 0..256 {
            release(1, i % 8 == 0);
            acquire(1, i % 16 == 0);
        }
    });
    assert_eq!(a.mutex_unlock(m, 1), Ok(1));
    assert_idle(a, &[m, off, on]);
}

#[test]
fn concurrent_timer_rechecks_wake_all_sleepers() {
    let t = TestArena::new();
    let a = t.arena();
    for resolution in [0, TIMER_HIGH_RESOLUTION] {
        let h = a
            .create_timer(TimerArgs {
                flags: resolution | abi::TIMER_MANUAL_RESET,
            })
            .unwrap();
        let deadline = after_ms(5000);
        thread::scope(|scope| {
            for owner in 1..=8 {
                scope.spawn(move || {
                    let handles = [h];
                    let mut w = args(&handles, deadline, owner, 0);
                    // SAFETY: handles stays live until the wait returns.
                    assert_eq!(unsafe { a.wait(owner, &mut w, false) }, Ok(()));
                    assert_eq!(w.index, 0);
                });
            }
            while a.active_waiters.load(Ordering::Acquire) != 8 {
                assert!(futex::now_ns(Clock::Monotonic) < deadline);
                thread::yield_now();
            }
            for _ in 0..64 {
                a.timer_set(h, 60_000_000_000).unwrap();
                a.timer_cancel(h).unwrap();
            }
            let start = futex::now_ns(Clock::Monotonic);
            a.timer_set(h, 100_001).unwrap();
            let earliest = if resolution == 0 {
                crate::timer::align_standard_deadline(start, 100_001)
            } else {
                start + 100_001
            };
            while a.active_waiters.load(Ordering::Acquire) != 0 {
                assert!(futex::now_ns(Clock::Monotonic) < deadline);
                thread::yield_now();
            }
            assert!(futex::now_ns(Clock::Monotonic) >= earliest);
        });
        assert_eq!(a.timer_query(h).unwrap().signaled, 1);
        assert_idle(a, &[h]);
    }
}

#[test]
fn arena_v4_waiter_layout() {
    assert_eq!(core::mem::size_of::<WaiterSlot>(), 288);
    assert_eq!(core::mem::offset_of!(WaiterSlot, state), 0);
    assert_eq!(core::mem::offset_of!(WaiterSlot, objs), 32);
    assert_eq!(crate::arena::ARENA_SIZE, 2_900_192);
}

#[test]
fn cleanup_preserves_new_timer_schedule_and_semaphore_limit() {
    let t = TestArena::new();
    let a = t.arena();
    let timer = a.create_timer(TimerArgs::default()).unwrap();
    let sem = a.create_sem(SemArgs { count: 1, max: 1 }).unwrap();
    let auto = a.create_event(EventArgs::default()).unwrap();
    a.timer_set(timer, 0).unwrap();
    a.event_set(auto).unwrap();
    register(a, 0, 1, &[timer, sem, auto], true);
    dequeue_one(a);
    assert_eq!(a.timer_set(timer, 60_000_000_000), Ok(false));
    assert_eq!(a.sem_release(sem, 1), Ok(0));
    assert_eq!(a.event_set(auto), Ok(false));
    a.cleanup_client(1).unwrap();
    let info = a.timer_query(timer).unwrap();
    assert_eq!((info.local_armed, info.signaled), (1, 1));
    assert_eq!(a.sem_read(sem).unwrap().count, 1);
    assert_eq!(a.event_read(auto).unwrap().signaled, 1);
    assert_idle(a, &[timer, sem, auto]);
}
