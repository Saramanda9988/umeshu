//! C interface for incremental frame planning.

use crate::damage::{
    DamageStats, DispatchAction, FrameDecision, OutputPoolDamageTracker, TILE_SIZE,
};
use umeshu_profile::UpscalerMode;

/// 差分分块边长。
pub const UMESHU_DISPLAY_TILE_SIZE: u32 = TILE_SIZE;
/// 关闭超分辨率滤镜。
pub const UMESHU_DISPLAY_UPSCALER_OFF: u32 = UpscalerMode::Off.to_raw();
/// FSR 1.0 模式。
pub const UMESHU_DISPLAY_UPSCALER_FSR1: u32 = UpscalerMode::Fsr1.to_raw();
/// Anime4K 快速模式。
pub const UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST: u32 = UpscalerMode::Anime4kFast.to_raw();
/// 跳过静止帧。
pub const UMESHU_DISPLAY_ACTION_SKIP: u32 = DispatchAction::Skip as u32;
/// 增量处理。
pub const UMESHU_DISPLAY_ACTION_INCREMENTAL: u32 = DispatchAction::Incremental as u32;
/// 整帧处理。
pub const UMESHU_DISPLAY_ACTION_FULL_FRAME: u32 = DispatchAction::FullFrame as u32;

/// C 侧的输出槽位脏区跟踪器句柄。
pub struct UmeshuDisplayDamageTracker(OutputPoolDamageTracker);

/// 创建脏区跟踪器，槽位数限制在 2 到 8 之间。
///
/// # Safety
/// 调用方须同步访问句柄，并在使用结束后通过 `umeshu_display_damage_tracker_free` 释放一次。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_new(
    slot_count: u32,
) -> *mut UmeshuDisplayDamageTracker {
    let tracker = OutputPoolDamageTracker::new(slot_count as usize);
    Box::into_raw(Box::new(UmeshuDisplayDamageTracker(tracker)))
}

/// 释放跟踪器，允许传入空指针。
///
/// # Safety
/// 非空指针必须由创建函数返回，调用方须独占句柄且仅释放一次。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_free(
    tracker: *mut UmeshuDisplayDamageTracker,
) {
    if !tracker.is_null() {
        // SAFETY: 调用方交还由 Box::into_raw 转出的唯一句柄。
        drop(unsafe { Box::from_raw(tracker) });
    }
}

/// 更新内容尺寸、滤镜与静止帧策略。成功返回 1，参数无效返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_reconfigure(
    tracker: *mut UmeshuDisplayDamageTracker,
    content_w: u32,
    content_h: u32,
    upscaler_mode: u32,
    dedup_enabled: i32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(tracker) = (unsafe { tracker.as_mut() }) else {
        return 0;
    };
    let Some(mode) = UpscalerMode::from_raw(upscaler_mode) else {
        return 0;
    };
    i32::from(
        tracker
            .0
            .reconfigure(content_w, content_h, mode, dedup_enabled != 0),
    )
}

/// 切换滤镜。成功返回 1，参数无效返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_set_upscaler(
    tracker: *mut UmeshuDisplayDamageTracker,
    upscaler_mode: u32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(tracker) = (unsafe { tracker.as_mut() }) else {
        return 0;
    };
    let Some(mode) = UpscalerMode::from_raw(upscaler_mode) else {
        return 0;
    };
    tracker.0.set_upscaler(mode);
    1
}

/// 设置是否跳过静止帧。成功返回 1，空句柄返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_set_dedup(
    tracker: *mut UmeshuDisplayDamageTracker,
    dedup_enabled: i32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(tracker) = (unsafe { tracker.as_mut() }) else {
        return 0;
    };
    tracker.0.set_dedup_enabled(dedup_enabled != 0);
    1
}

/// 强制下一帧完整刷新。成功返回 1，空句柄返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_invalidate(
    tracker: *mut UmeshuDisplayDamageTracker,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(tracker) = (unsafe { tracker.as_mut() }) else {
        return 0;
    };
    tracker.0.invalidate_all();
    1
}

/// 输出当前像素尺寸。成功返回 1，参数无效或尚未配置返回 0。
///
/// # Safety
/// 非空句柄须有效且在调用期间保持只读。输出须指向独立、对齐、可写的整数或为空。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_output_size(
    tracker: *const UmeshuDisplayDamageTracker,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄在读取期间有效。
    let Some(tracker) = (unsafe { tracker.as_ref() }) else {
        return 0;
    };
    let (width, height) = tracker.0.output_size();
    if out_w.is_null() || out_h.is_null() || width == 0 || height == 0 {
        return 0;
    }
    // SAFETY: 两个输出均非空，调用方保证它们分别可写。
    unsafe {
        out_w.write(width);
        out_h.write(height);
    }
    1
}

/// 规划一帧并输出结果，跳帧也返回 1。参数无效或尚未配置返回 0。
///
/// # Safety
/// 非空句柄须有效且独占。非空输出须指向独立、对齐且可写的完整帧计划空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_plan_frame(
    tracker: *mut UmeshuDisplayDamageTracker,
    dirty_tiles: u32,
    min_tx: u32,
    min_ty: u32,
    max_tx: u32,
    max_ty: u32,
    out_decision: *mut FrameDecision,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(tracker) = (unsafe { tracker.as_mut() }) else {
        return 0;
    };
    if out_decision.is_null() || tracker.0.output_size() == (0, 0) {
        return 0;
    }
    let decision = tracker
        .0
        .plan_frame(dirty_tiles, min_tx, min_ty, max_tx, max_ty);
    // SAFETY: 输出非空，调用方保证帧计划空间完整可写。
    unsafe { out_decision.write(decision) };
    1
}

/// 输出累计统计。成功返回 1，参数无效返回 0。
///
/// # Safety
/// 非空句柄须有效且在调用期间保持只读。非空输出须指向独立、对齐且可写的完整统计空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_display_damage_tracker_get_stats(
    tracker: *const UmeshuDisplayDamageTracker,
    out_stats: *mut DamageStats,
) -> i32 {
    // SAFETY: 调用方保证非空句柄在读取期间有效。
    let Some(tracker) = (unsafe { tracker.as_ref() }) else {
        return 0;
    };
    if out_stats.is_null() {
        return 0;
    }
    // SAFETY: 输出非空，调用方保证统计空间完整可写。
    unsafe { out_stats.write(tracker.0.stats()) };
    1
}
