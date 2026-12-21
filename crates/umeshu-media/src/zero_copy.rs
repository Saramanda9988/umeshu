//! Platform-independent zero-copy `AHardwareBuffer` lease table and accounting.
//!
//! Tracks live frame leases handed across the C ABI using a fixed-capacity slot array
//! and a 64-bit `release_token` encoding `(generation << 32) | slot_index`.
//! Rejects invalid, stale, and double releases without allocating on the hot path.

/// Default fixed capacity of [`AhbLeaseTable`] slots.
pub const AHB_LEASE_CAPACITY: usize = 8;

/// Error returned when acquiring or releasing a slot in [`AhbLeaseTable`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LeaseError {
    /// All slots are currently leased out (apply backpressure / return `TRY_AGAIN`).
    Full,
    /// Token is zero, carries a zero generation, or references an out-of-range slot.
    InvalidToken,
    /// Slot is currently empty (token was already released or drained).
    DoubleRelease,
    /// Slot is currently occupied by a newer generation than the token.
    StaleToken,
}

/// Snapshot of zero-copy lease activity for diagnostics and tests.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct ZeroCopyStats {
    /// Number of currently live leased frames awaiting release.
    pub active_leases: usize,
    /// Total frames successfully acquired into lease slots.
    pub acquired_frames: u64,
    /// Total frames explicitly released with a valid token.
    pub released_frames: u64,
    /// Total frames reclaimed via `drain_all` (on `flush` or `Drop`).
    pub drained_frames: u64,
    /// Total release attempts rejected as invalid, stale, or duplicate.
    pub rejected_releases: u64,
    /// Total acquire attempts rejected because all slots were occupied.
    pub backpressure_hits: u64,
}

#[derive(Debug)]
struct LeaseSlot<T> {
    generation: u32,
    value: Option<T>,
}

/// Fixed-capacity lease table mapping generational 64-bit tokens to owned frame handles.
///
/// The token encoding is `(generation as u64) << 32 | (slot_index as u64)`, where
/// `generation` is always non-zero. Releasing or draining a slot advances its
/// generation (wrapping from `u32::MAX` to `1`) so old tokens can never alias a
/// newly acquired frame.
pub struct AhbLeaseTable<T, const N: usize = AHB_LEASE_CAPACITY> {
    slots: [LeaseSlot<T>; N],
    stats: ZeroCopyStats,
}

impl<T, const N: usize> AhbLeaseTable<T, N> {
    /// Create an empty lease table with `N` slots and non-zero initial generations.
    #[must_use]
    pub fn new() -> Self {
        Self {
            slots: core::array::from_fn(|_| LeaseSlot {
                generation: 1,
                value: None,
            }),
            stats: ZeroCopyStats::default(),
        }
    }

    /// Return the fixed slot capacity `N`.
    #[must_use]
    pub const fn capacity(&self) -> usize {
        N
    }

    /// Return the number of currently active leases.
    #[must_use]
    pub const fn active_count(&self) -> usize {
        self.stats.active_leases
    }

    /// Return whether every slot is currently leased out.
    #[must_use]
    pub const fn is_full(&self) -> bool {
        self.stats.active_leases >= N
    }

    /// Return a copy of the table's accounting counters.
    #[must_use]
    pub const fn stats(&self) -> ZeroCopyStats {
        self.stats
    }

    /// Acquire a free slot for `value`, returning its generational `release_token`.
    ///
    /// If all slots are occupied, increments `backpressure_hits` and returns
    /// `Err((LeaseError::Full, value))` so the caller can reclaim `value` safely.
    pub fn acquire_slot(&mut self, value: T) -> Result<u64, (LeaseError, T)> {
        let Some((index, slot)) = self
            .slots
            .iter_mut()
            .enumerate()
            .find(|(_, slot)| slot.value.is_none())
        else {
            self.stats.backpressure_hits = self.stats.backpressure_hits.saturating_add(1);
            return Err((LeaseError::Full, value));
        };
        let generation = slot.generation;
        slot.value = Some(value);
        self.stats.active_leases += 1;
        self.stats.acquired_frames = self.stats.acquired_frames.saturating_add(1);
        Ok(encode_token(index as u32, generation))
    }

    /// Release the lease identified by `token` and return its owned value.
    ///
    /// Rejects zero/out-of-range tokens, already-released slots, and stale generations.
    pub fn release_slot(&mut self, token: u64) -> Result<T, LeaseError> {
        let Some((index, generation)) = decode_token::<N>(token) else {
            self.stats.rejected_releases = self.stats.rejected_releases.saturating_add(1);
            return Err(LeaseError::InvalidToken);
        };
        let slot = &mut self.slots[index];
        if slot.value.is_none() {
            self.stats.rejected_releases = self.stats.rejected_releases.saturating_add(1);
            return Err(LeaseError::DoubleRelease);
        }
        if slot.generation != generation {
            self.stats.rejected_releases = self.stats.rejected_releases.saturating_add(1);
            return Err(LeaseError::StaleToken);
        }
        let value = slot.value.take().expect("checked occupied above");
        slot.generation = next_generation(slot.generation);
        self.stats.active_leases -= 1;
        self.stats.released_frames = self.stats.released_frames.saturating_add(1);
        Ok(value)
    }

    /// Borrow the leased value for `token` if it is currently valid and occupied.
    #[must_use]
    pub fn get(&self, token: u64) -> Option<&T> {
        let (index, generation) = decode_token::<N>(token)?;
        let slot = &self.slots[index];
        if slot.generation == generation {
            slot.value.as_ref()
        } else {
            None
        }
    }

    /// Reclaim every active lease, advancing slot generations so all prior tokens become stale.
    ///
    /// Invokes `on_release` once per live resource and returns the number of reclaimed entries.
    pub fn drain_all<F>(&mut self, mut on_release: F) -> usize
    where
        F: FnMut(T),
    {
        let mut drained = 0usize;
        for slot in &mut self.slots {
            if let Some(value) = slot.value.take() {
                slot.generation = next_generation(slot.generation);
                drained += 1;
                on_release(value);
            }
        }
        self.stats.active_leases = 0;
        self.stats.drained_frames = self.stats.drained_frames.saturating_add(drained as u64);
        drained
    }
}

impl<T, const N: usize> Default for AhbLeaseTable<T, N> {
    fn default() -> Self {
        Self::new()
    }
}

#[inline]
const fn encode_token(slot_index: u32, generation: u32) -> u64 {
    ((generation as u64) << 32) | (slot_index as u64)
}

#[inline]
const fn decode_token<const N: usize>(token: u64) -> Option<(usize, u32)> {
    let generation = (token >> 32) as u32;
    let index = (token & 0xffff_ffff) as usize;
    if generation == 0 || index >= N {
        return None;
    }
    Some((index, generation))
}

#[inline]
const fn next_generation(current: u32) -> u32 {
    let next = current.wrapping_add(1);
    if next == 0 { 1 } else { next }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encode_decode_and_invalid_tokens() {
        let mut table: AhbLeaseTable<u32, 4> = AhbLeaseTable::new();
        assert_eq!(table.capacity(), 4);
        assert_eq!(table.active_count(), 0);
        assert!(!table.is_full());

        assert_eq!(table.release_slot(0), Err(LeaseError::InvalidToken));
        // Zero generation with valid slot index.
        assert_eq!(table.release_slot(1), Err(LeaseError::InvalidToken));
        // Out-of-range slot index with non-zero generation.
        assert_eq!(table.release_slot((1u64 << 32) | 4), Err(LeaseError::InvalidToken));
        assert_eq!(table.release_slot((1u64 << 32) | 99), Err(LeaseError::InvalidToken));

        assert_eq!(table.stats().rejected_releases, 4);
    }

    #[test]
    fn double_release_stale_generation_and_backpressure() {
        let mut table: AhbLeaseTable<u32, 2> = AhbLeaseTable::new();
        let t0 = table.acquire_slot(10).expect("slot 0");
        let t1 = table.acquire_slot(20).expect("slot 1");
        assert!(table.is_full());
        assert_eq!(table.get(t0), Some(&10));
        assert_eq!(table.get(t1), Some(&20));

        // Full table triggers backpressure and returns the rejected resource.
        assert_eq!(table.acquire_slot(30), Err((LeaseError::Full, 30)));
        assert_eq!(table.stats().backpressure_hits, 1);

        // Release slot 0, then reject double release.
        assert_eq!(table.release_slot(t0), Ok(10));
        assert_eq!(table.release_slot(t0), Err(LeaseError::DoubleRelease));
        assert_eq!(table.get(t0), None);

        // Re-acquire slot 0: old token is now stale while new token works.
        let t0_new = table.acquire_slot(30).expect("reuse slot 0");
        assert_ne!(t0, t0_new);
        assert_eq!(table.release_slot(t0), Err(LeaseError::StaleToken));
        assert_eq!(table.get(t0_new), Some(&30));
        assert_eq!(table.release_slot(t0_new), Ok(30));
        assert_eq!(table.release_slot(t1), Ok(20));

        let stats = table.stats();
        assert_eq!(stats.active_leases, 0);
        assert_eq!(stats.acquired_frames, 3);
        assert_eq!(stats.released_frames, 3);
        assert_eq!(stats.rejected_releases, 2);
        assert_eq!(stats.backpressure_hits, 1);
    }

    #[test]
    fn drain_all_reclaims_active_and_invalidates_tokens() {
        let mut table: AhbLeaseTable<u32, 4> = AhbLeaseTable::new();
        let t0 = table.acquire_slot(100).unwrap();
        let t1 = table.acquire_slot(200).unwrap();
        let _ = table.release_slot(t0).unwrap();
        let t2 = table.acquire_slot(300).unwrap();

        let mut reclaimed = Vec::new();
        let count = table.drain_all(|v| reclaimed.push(v));
        assert_eq!(count, 2);
        reclaimed.sort_unstable();
        assert_eq!(reclaimed, vec![200, 300]);
        assert_eq!(table.active_count(), 0);
        assert_eq!(table.stats().drained_frames, 2);

        // Old tokens remain invalid after drain, even once slots are re-occupied.
        assert_eq!(table.release_slot(t1), Err(LeaseError::DoubleRelease));
        assert_eq!(table.release_slot(t2), Err(LeaseError::DoubleRelease));
        let _ = table.acquire_slot(400).unwrap();
        let _ = table.acquire_slot(500).unwrap();
        assert_eq!(table.release_slot(t1), Err(LeaseError::StaleToken));
        assert_eq!(table.release_slot(t2), Err(LeaseError::StaleToken));
    }

    #[test]
    fn generation_wrap_skips_zero() {
        assert_eq!(next_generation(1), 2);
        assert_eq!(next_generation(u32::MAX - 1), u32::MAX);
        assert_eq!(next_generation(u32::MAX), 1);
    }
}
