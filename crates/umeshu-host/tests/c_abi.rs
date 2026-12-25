//! 宿主脏区跟踪器的 C 接口测试。

use std::ptr::{null, null_mut};
use umeshu_host::damage::{DamageStats, FrameDecision, PixelRect};
use umeshu_host::ffi::*;

#[test]
fn damage_tracker_plans_frames_and_reports_stats() {
    let mut d = FrameDecision::default();
    let mut stats = DamageStats::default();
    let (mut w, mut h) = (0, 0);
    // SAFETY: 句柄独占使用并释放一次，各输出变量独立且可写。
    unsafe {
        let t = umeshu_host_damage_tracker_new(2);
        assert!(!t.is_null());
        assert_eq!(
            umeshu_host_damage_tracker_reconfigure(t, 80, 48, UMESHU_UPSCALER_FSR1, 1),
            1
        );
        assert_eq!(umeshu_host_damage_tracker_output_size(t, &mut w, &mut h), 1);
        assert_eq!((w, h), (160, 96));
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DAMAGE_ACTION_FULL_FRAME);
        assert_eq!(d.output_copy_rect, PixelRect::full(w, h));
        assert_eq!(
            (d.output_slot, d.scale_factor, d.expand_radius_tiles),
            (0, 2, 1)
        );
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DAMAGE_ACTION_SKIP);
        assert!(d.output_copy_rect.is_empty());

        assert_eq!(umeshu_host_damage_tracker_set_dedup(t, 0), 1);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DAMAGE_ACTION_INCREMENTAL);
        assert_eq!(d.output_slot, 1);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 1, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.output_damage_rect, PixelRect::full(20, 20));
        assert_eq!(umeshu_host_damage_tracker_get_stats(t, &mut stats), 1);
        assert_eq!(
            stats,
            DamageStats {
                deduplicated_frames: 1,
                incremental_frames: 2,
                full_frames: 1,
                last_dirty_tiles: 1,
                last_total_tiles: 60,
            }
        );

        assert_eq!(
            umeshu_host_damage_tracker_set_upscaler(t, UMESHU_UPSCALER_ANIME4K_FAST),
            1
        );
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DAMAGE_ACTION_FULL_FRAME);
        assert_eq!(umeshu_host_damage_tracker_invalidate(t), 1);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DAMAGE_ACTION_FULL_FRAME);
        assert_eq!(
            umeshu_host_damage_tracker_set_upscaler(t, UMESHU_UPSCALER_OFF),
            1
        );
        assert_eq!(umeshu_host_damage_tracker_output_size(t, &mut w, &mut h), 1);
        assert_eq!((w, h), (80, 48));
        umeshu_host_damage_tracker_free(t);
    }
}

#[test]
fn damage_tracker_rejects_invalid_calls_without_advancing() {
    let mut d = FrameDecision::default();
    let mut stats = DamageStats::default();
    let (mut w, mut h) = (42, 43);
    // SAFETY: 仅传入空指针、独占的有效句柄或独立可写的输出变量。
    unsafe {
        umeshu_host_damage_tracker_free(null_mut());
        assert_eq!(
            umeshu_host_damage_tracker_reconfigure(null_mut(), 8, 8, 0, 1),
            0
        );
        assert_eq!(umeshu_host_damage_tracker_set_upscaler(null_mut(), 1), 0);
        assert_eq!(umeshu_host_damage_tracker_set_dedup(null_mut(), 1), 0);
        assert_eq!(umeshu_host_damage_tracker_invalidate(null_mut()), 0);
        assert_eq!(
            umeshu_host_damage_tracker_output_size(null(), &mut w, &mut h),
            0
        );
        assert_eq!(umeshu_host_damage_tracker_get_stats(null(), &mut stats), 0);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(null_mut(), 0, 0, 0, 0, 0, &mut d),
            0
        );

        let t = umeshu_host_damage_tracker_new(u32::MAX);
        assert_eq!(umeshu_host_damage_tracker_output_size(t, &mut w, &mut h), 0);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            0
        );
        assert_eq!(umeshu_host_damage_tracker_reconfigure(t, 80, 48, 0, 0), 1);
        assert_eq!(umeshu_host_damage_tracker_reconfigure(t, 0, 8, 1, 1), 0);
        assert_eq!(umeshu_host_damage_tracker_reconfigure(t, 8, 8, 3, 1), 0);
        assert_eq!(umeshu_host_damage_tracker_set_upscaler(t, u32::MAX), 0);
        assert_eq!(
            umeshu_host_damage_tracker_output_size(t, null_mut(), &mut h),
            0
        );
        assert_eq!(
            umeshu_host_damage_tracker_output_size(t, &mut w, null_mut()),
            0
        );
        assert_eq!((w, h), (42, 43));
        assert_eq!(umeshu_host_damage_tracker_get_stats(t, null_mut()), 0);
        assert_eq!(
            umeshu_host_damage_tracker_plan_frame(t, 1, 0, 0, 0, 0, null_mut()),
            0
        );
        assert_eq!(umeshu_host_damage_tracker_get_stats(t, &mut stats), 1);
        assert_eq!(stats, DamageStats::default());
        for i in 0..=8 {
            assert_eq!(
                umeshu_host_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
                1
            );
            assert_eq!(d.output_slot, i % 8);
            assert_eq!(d.output_copy_rect, PixelRect::full(80, 48));
        }
        umeshu_host_damage_tracker_free(t);
    }
}
