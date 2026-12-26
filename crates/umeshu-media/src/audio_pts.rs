//! Timestamp compensation for FFmpeg's one-packet WMA Lossless decode delay.

use crate::abi::MediaStatus;

const NO_PTS: i64 = i64::MIN;
const MAX_DELAY_100NS: i64 = 12_000_000;

// Integer states keep the public C storage valid for any initialized bit pattern.
const EMPTY: i64 = 0;
const FIRST_PACKET: i64 = 1;
const SECOND_PACKET: i64 = 2;
const PASSTHROUGH: i64 = 3;
const DELAYED: i64 = 4;

/// Caller-owned state for one WMA Lossless decoder, matching the C11 header.
/// Default initialization starts a new segment. Feed and drain in packet order.
#[repr(C)]
#[derive(Default)]
pub struct UmeshuMediaAudioPtsTracker {
    packets: [i64; 2],
    state: i64,
}

impl UmeshuMediaAudioPtsTracker {
    fn push(&mut self, pts: i64) {
        self.packets = [self.packets[1], pts];
        self.state = match self.state {
            EMPTY => FIRST_PACKET,
            FIRST_PACKET => SECOND_PACKET,
            // Three packets before the first output are ambiguous.
            SECOND_PACKET => PASSTHROUGH,
            state => state,
        };
    }

    fn correct(&mut self, pts: i64) -> i64 {
        let [previous, current] = self.packets;
        if self.state != PASSTHROUGH && self.state != DELAYED {
            self.state = if self.state == SECOND_PACKET
                && pts == current
                && previous != NO_PTS
                && previous < current
            {
                DELAYED
            } else {
                PASSTHROUGH
            };
        }
        if self.state != DELAYED || pts == NO_PTS || previous == NO_PTS || current == NO_PTS {
            return pts;
        }

        // Each frame produced by the same packet gets the same correction.
        // Recompute it per packet: a second of silence can precede a short packet.
        let delay = current.saturating_sub(previous).clamp(0, MAX_DELAY_100NS);
        pts.saturating_sub(delay).max(NO_PTS + 1)
    }
}

/// Initialize a tracker or forget all packet history after a decoder flush or seek.
///
/// # Safety
/// A non-null aligned pointer must designate exclusive writable tracker storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_audio_pts_flush(
    tracker: *mut UmeshuMediaAudioPtsTracker,
) -> i32 {
    if tracker.is_null() || !tracker.is_aligned() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: The caller supplies exclusive storage; write also initializes a fresh C tracker.
    unsafe { tracker.write(UmeshuMediaAudioPtsTracker::default()) };
    MediaStatus::Ok.as_i32()
}

/// Record the PTS of a packet accepted by the decoder, in 100 ns units.
/// Use `i64::MIN` for missing PTS and for the end-of-stream drain packet.
///
/// # Safety
/// A non-null aligned tracker must be initialized and exclusively accessible.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_audio_pts_push(
    tracker: *mut UmeshuMediaAudioPtsTracker,
    packet_pts_100ns: i64,
) -> i32 {
    if tracker.is_null() || !tracker.is_aligned() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: The caller guarantees exclusive access to the initialized tracker.
    unsafe { &mut *tracker }.push(packet_pts_100ns);
    MediaStatus::Ok.as_i32()
}

/// Correct one frame's PTS in place after decode, preserving missing timestamps.
///
/// # Safety
/// Non-null aligned pointers must designate initialized, writable storage exclusive to this call.
/// Overlapping storage returns an invalid-argument error.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_audio_pts_correct(
    tracker: *mut UmeshuMediaAudioPtsTracker,
    frame_pts_100ns: *mut i64,
) -> i32 {
    if tracker.is_null()
        || !tracker.is_aligned()
        || frame_pts_100ns.is_null()
        || !frame_pts_100ns.is_aligned()
        || (tracker.addr() < frame_pts_100ns.addr().saturating_add(size_of::<i64>())
            && frame_pts_100ns.addr()
                < tracker
                    .addr()
                    .saturating_add(size_of::<UmeshuMediaAudioPtsTracker>()))
    {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: The pointer checks exclude overlap and misalignment. The caller guarantees
    // that both storage regions are initialized and writable for this call.
    unsafe { *frame_pts_100ns = (*tracker).correct(*frame_pts_100ns) };
    MediaStatus::Ok.as_i32()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tracker_fields_match_the_c11_layout() {
        assert_eq!(std::mem::offset_of!(UmeshuMediaAudioPtsTracker, packets), 0);
        assert_eq!(std::mem::offset_of!(UmeshuMediaAudioPtsTracker, state), 16);
        assert_eq!(size_of::<UmeshuMediaAudioPtsTracker>(), 24);
    }

    #[test]
    fn corrects_each_packet_interval_and_preserves_frame_spacing() {
        let mut t = UmeshuMediaAudioPtsTracker::default();
        t.push(-100);
        t.push(11_999_900);
        assert_eq!(t.correct(11_999_900), -100);
        assert_eq!(t.correct(12_249_900), 249_900);
        t.push(12_499_900);
        assert_eq!(t.correct(12_499_900), 11_999_900);
        assert_eq!(t.correct(12_599_900), 12_099_900);
        // A decoder drain has no new packet PTS from which to infer a delay.
        t.push(NO_PTS);
        assert_eq!(t.correct(13_000_000), 13_000_000);
    }

    #[test]
    fn normal_and_ambiguous_streams_keep_their_timestamps() {
        for (packets, first_frame) in [
            (&[][..], 10),
            (&[10][..], 10),
            (&[10, 20][..], 10),
            (&[10, 20][..], 21),
            (&[10, 20, 30][..], 30),
            (&[10, 10][..], 10),
            (&[30, 20][..], 20),
            (&[NO_PTS, 20][..], 20),
            (&[10, NO_PTS][..], NO_PTS),
        ] {
            let mut t = UmeshuMediaAudioPtsTracker::default();
            for &pts in packets {
                t.push(pts);
            }
            assert_eq!(t.correct(first_frame), first_frame);
            t.push(100);
            assert_eq!(t.correct(100), 100);
        }
    }

    #[test]
    fn bounds_correction_handles_missing_pts_and_signed_limits() {
        let mut t = UmeshuMediaAudioPtsTracker::default();
        t.push(i64::MIN + 1);
        t.push(i64::MAX);
        assert_eq!(t.correct(i64::MAX), i64::MAX - MAX_DELAY_100NS);
        assert_eq!(t.correct(i64::MIN + 25), i64::MIN + 1);
        assert_eq!(t.correct(NO_PTS), NO_PTS);
        t.push(10);
        assert_eq!(t.correct(10), 10);
        t.push(NO_PTS);
        t.push(50);
        assert_eq!(t.correct(50), 50);
        t.push(60);
        assert_eq!(t.correct(60), 50);
    }
}
