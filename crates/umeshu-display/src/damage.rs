//! 将 GPU 分块差分结果转换为超分辨率计算范围与各输出槽位的拷贝范围。

use crate::bypass::UpscalerBypassController;
pub use crate::regions::MAX_DAMAGE_RECTS;
use crate::regions::Regions;
use crate::{DisplayEffects, DisplayStyle};
use umeshu_profile::UpscalerMode;

/// 正方形分块的边长，单位为输入像素。
pub const TILE_SIZE: u32 = 8;
/// Effective filter ID for the bilinear HD video pass.
pub const UPSCALER_BILINEAR: u32 = 3;
/// 输出缓冲池的最少槽位数。
pub const MIN_OUTPUT_SLOTS: usize = 2;
/// 输出缓冲池的最多槽位数。
pub const MAX_OUTPUT_SLOTS: usize = 8;
/// 脏块占比超过此千分数时进行整帧计算。
pub const DEFAULT_FULL_FRAME_THRESHOLD_PERMILLE: u32 = 650;

/// 以左上角为原点的像素矩形，右边界和下边界均为开区间端点。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(C)]
pub struct PixelRect {
    /// 左边界。
    pub x: u32,
    /// 上边界。
    pub y: u32,
    /// 像素宽度。
    pub width: u32,
    /// 像素高度。
    pub height: u32,
}

impl PixelRect {
    /// 任一边长度为零时矩形为空。
    #[must_use]
    pub const fn is_empty(self) -> bool {
        self.width == 0 || self.height == 0
    }

    /// 覆盖整幅图像的矩形。
    #[must_use]
    pub const fn full(width: u32, height: u32) -> Self {
        Self {
            x: 0,
            y: 0,
            width,
            height,
        }
    }

    pub(crate) fn from_edges(x: u32, y: u32, right: u32, bottom: u32) -> Self {
        if x >= right || y >= bottom {
            return Self::default();
        }
        Self {
            x,
            y,
            width: right - x,
            height: bottom - y,
        }
    }

    pub(crate) fn right(self) -> u32 {
        self.x.saturating_add(self.width)
    }

    pub(crate) fn bottom(self) -> u32 {
        self.y.saturating_add(self.height)
    }

    /// 返回覆盖两个矩形的最小矩形，忽略空矩形。
    #[must_use]
    pub fn union(self, other: Self) -> Self {
        if self.is_empty() {
            return other;
        }
        if other.is_empty() {
            return self;
        }
        Self::from_edges(
            self.x.min(other.x),
            self.y.min(other.y),
            self.right().max(other.right()),
            self.bottom().max(other.bottom()),
        )
    }

    /// 向四周扩展指定像素数，再裁剪到图像边界。
    #[must_use]
    pub fn expand(self, radius_px: u32, max_w: u32, max_h: u32) -> Self {
        if self.is_empty() {
            return Self::default();
        }
        Self::from_edges(
            self.x.saturating_sub(radius_px),
            self.y.saturating_sub(radius_px),
            self.right().saturating_add(radius_px).min(max_w),
            self.bottom().saturating_add(radius_px).min(max_h),
        )
    }

    /// 将输入矩形等比放大并裁剪到输出边界。
    #[must_use]
    pub fn scale(self, factor: u32, max_w: u32, max_h: u32) -> Self {
        Self::from_edges(
            self.x.saturating_mul(factor),
            self.y.saturating_mul(factor),
            self.right().saturating_mul(factor).min(max_w),
            self.bottom().saturating_mul(factor).min(max_h),
        )
    }
}

/// 输入图像的分块网格，边缘允许部分分块。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TileGrid {
    /// 内容宽度，单位为像素。
    pub width: u32,
    /// 内容高度，单位为像素。
    pub height: u32,
    /// 分块列数。
    pub cols: u32,
    /// 分块行数。
    pub rows: u32,
}

impl TileGrid {
    /// 按内容尺寸构造网格。
    #[must_use]
    pub const fn new(width: u32, height: u32) -> Self {
        Self {
            width,
            height,
            cols: width.div_ceil(TILE_SIZE),
            rows: height.div_ceil(TILE_SIZE),
        }
    }

    /// 网格中的分块总数，超出 u32 范围时取最大值。
    #[must_use]
    pub const fn total_tiles(&self) -> u32 {
        self.cols.saturating_mul(self.rows)
    }

    /// 每块占一位时所需的 32 位整数个数。
    #[must_use]
    pub const fn bitmap_words(&self) -> u32 {
        self.total_tiles().div_ceil(32)
    }

    /// 将含首尾分块的包围盒换算为像素矩形，并裁剪到内容边界。
    #[must_use]
    pub fn tile_bbox_to_pixel_rect(
        &self,
        min_tx: u32,
        min_ty: u32,
        max_tx: u32,
        max_ty: u32,
    ) -> PixelRect {
        PixelRect::from_edges(
            min_tx.saturating_mul(TILE_SIZE),
            min_ty.saturating_mul(TILE_SIZE),
            max_tx
                .saturating_add(1)
                .saturating_mul(TILE_SIZE)
                .min(self.width),
            max_ty
                .saturating_add(1)
                .saturating_mul(TILE_SIZE)
                .min(self.height),
        )
    }

    fn damage(
        &self,
        dirty_tiles: u32,
        min_tx: u32,
        min_ty: u32,
        max_tx: u32,
        max_ty: u32,
    ) -> PixelRect {
        if dirty_tiles == 0 {
            return PixelRect::default();
        }
        let rect = self.tile_bbox_to_pixel_rect(min_tx, min_ty, max_tx, max_ty);
        // 差分报告有变化却缺少有效坐标时，保守地刷新整帧。
        if dirty_tiles >= self.total_tiles() || rect.is_empty() {
            PixelRect::full(self.width, self.height)
        } else {
            rect
        }
    }
}

/// 宿主对当前帧的处理方式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum DispatchAction {
    /// 跳过计算与提交。
    #[default]
    Skip = 0,
    /// 按局部变化计算，必要时补拷历史变化。
    Incremental = 1,
    /// 整帧计算或整帧呈现。
    FullFrame = 2,
}

/// 一次分块差分对应的计算与提交计划。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(C)]
pub struct FrameDecision {
    /// 本帧的处理方式。
    pub action: DispatchAction,
    /// 轮转槽位编号，跳帧时保留下一次提交的编号。
    pub output_slot: u32,
    /// 输出倍率。
    pub scale_factor: u32,
    /// 分块计算需要扩展的圈数。
    pub expand_radius_tiles: u32,
    /// 本次差分报告的脏块数。
    pub dirty_tiles: u32,
    /// 内容分块总数。
    pub total_tiles: u32,
    /// 合并丢帧变化后的输入区域。
    pub input_damage: PixelRect,
    /// 按感受野扩展后的输入区域。
    pub expanded_input_damage: PixelRect,
    /// 从保留画布拷贝到目标槽位的输出区域，包含该槽位的历史变化。
    pub output_copy_rect: PixelRect,
    /// 提交给合成器的本帧输出变化区域。
    pub output_damage_rect: PixelRect,
}

/// Bitmap-based plan with exact tile coverage and bounded output regions.
#[derive(Debug, Clone, Copy)]
pub struct FramePlan {
    /// Legacy decision, including bounding boxes.
    pub decision: FrameDecision,
    /// Number of tiles after expansion, before rectangle coalescing or forced refresh.
    pub active_tiles: u32,
    damage: Regions,
    copies: Regions,
}

impl FramePlan {
    /// Changed regions for the compositor.
    pub fn output_damage_rects(&self) -> &[PixelRect] {
        self.damage.as_slice()
    }
    /// Regions to copy from the retained canvas to the selected output slot.
    pub fn output_copy_rects(&self) -> &[PixelRect] {
        self.copies.as_slice()
    }
}

/// 跟踪器生命周期内的帧统计。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(C)]
pub struct DamageStats {
    /// 跳过的静止帧数。
    pub deduplicated_frames: u64,
    /// 增量处理帧数。
    pub incremental_frames: u64,
    /// 整帧处理帧数。
    pub full_frames: u64,
    /// 最近一次差分报告的脏块数。
    pub last_dirty_tiles: u32,
    /// 最近一帧的分块总数。
    pub last_total_tiles: u32,
}

#[derive(Debug, Clone, Copy, Default)]
struct OutputSlot {
    debt: Regions,
    full_dirty: bool,
}

impl OutputSlot {
    const INVALID: Self = Self {
        debt: Regions::EMPTY,
        full_dirty: true,
    };
}

/// 按提交顺序轮转输出槽位，跟踪各槽位自上次使用以来累积的变化。
#[derive(Debug)]
pub struct OutputPoolDamageTracker {
    grid: TileGrid,
    upscaler: UpscalerMode,
    effects: DisplayEffects,
    dedup_enabled: bool,
    retained_output: bool,
    retained_valid: bool,
    slots: Vec<OutputSlot>,
    next_slot: usize,
    pending_dropped_damage: Regions,
    pending_full: bool,
    bypass: UpscalerBypassController,
    damage: Regions,
    copies: Regions,
    stats: DamageStats,
}

impl OutputPoolDamageTracker {
    /// 创建缓冲池，槽位数限制在 2 到 8 之间。首次规划前调用 `reconfigure`。
    #[must_use]
    pub fn new(slot_count: usize) -> Self {
        Self {
            grid: TileGrid::new(0, 0),
            upscaler: UpscalerMode::Off,
            effects: DisplayEffects::default(),
            dedup_enabled: false,
            retained_output: false,
            retained_valid: false,
            slots: vec![OutputSlot::INVALID; slot_count.clamp(MIN_OUTPUT_SLOTS, MAX_OUTPUT_SLOTS)],
            next_slot: 0,
            pending_dropped_damage: Regions::default(),
            pending_full: false,
            bypass: UpscalerBypassController::default(),
            damage: Regions::default(),
            copies: Regions::default(),
            stats: DamageStats::default(),
        }
    }

    /// 更新内容尺寸与滤镜。零尺寸返回 false 并保留原配置。
    pub fn reconfigure(
        &mut self,
        content_w: u32,
        content_h: u32,
        upscaler: UpscalerMode,
        dedup_enabled: bool,
    ) -> bool {
        if content_w == 0 || content_h == 0 {
            return false;
        }
        let grid = TileGrid::new(content_w, content_h);
        if self.grid != grid || self.upscaler != upscaler {
            self.grid = grid;
            self.upscaler = upscaler;
            self.bypass.reset(self.bypass_eligible());
            self.invalidate_all();
        }
        self.dedup_enabled = dedup_enabled;
        true
    }

    /// 切换滤镜时强制下一帧完整重算。
    pub fn set_upscaler(&mut self, mode: UpscalerMode) {
        if self.upscaler != mode {
            self.upscaler = mode;
            self.bypass.reset(self.bypass_eligible());
            self.invalidate_all();
        }
    }

    /// Invalidate all output history when either pass changes, even at 1x.
    pub fn set_effects(&mut self, effects: DisplayEffects) {
        if self.effects != effects {
            self.effects = effects;
            self.invalidate_all();
        }
    }

    /// Request a retained canvas for an external pass such as the damage overlay.
    /// Scaling and built-in effects already retain their output.
    pub fn set_retained_output(&mut self, enabled: bool) {
        if self.retained_output != enabled {
            self.retained_output = enabled;
            self.invalidate_all();
        }
    }

    fn has_retained_output(&self) -> bool {
        self.upscaler != UpscalerMode::Off
            || self.effects.dedither
            || self.effects.style != DisplayStyle::None
            || self.retained_output
    }

    /// 设置是否跳过静止帧。
    pub fn set_dedup_enabled(&mut self, enabled: bool) {
        self.dedup_enabled = enabled;
    }

    /// 使保留画布和所有输出槽位失效，适用于表面重建或视口变化。
    pub fn invalidate_all(&mut self) {
        self.bypass.break_streak();
        self.retained_valid = false;
        self.slots.fill(OutputSlot::INVALID);
        self.pending_dropped_damage = Regions::default();
        self.pending_full = false;
        self.damage = Regions::default();
        self.copies = Regions::default();
    }

    /// 当前输出像素尺寸。
    #[must_use]
    pub fn output_size(&self) -> (u32, u32) {
        let scale = self.upscaler.scale_factor();
        (
            self.grid.width.saturating_mul(scale),
            self.grid.height.saturating_mul(scale),
        )
    }

    /// 返回累计统计快照。
    #[must_use]
    pub fn stats(&self) -> DamageStats {
        self.stats
    }

    /// 将被丢弃帧的输入变化并入下一次提交，分块坐标含首尾。
    pub fn record_dropped_frame(
        &mut self,
        dirty_tiles: u32,
        min_tx: u32,
        min_ty: u32,
        max_tx: u32,
        max_ty: u32,
    ) {
        if dirty_tiles > 0 {
            let rect = self
                .grid
                .damage(dirty_tiles, min_tx, min_ty, max_tx, max_ty);
            self.pending_dropped_damage.include(rect);
            self.pending_full |= dirty_tiles >= self.grid.total_tiles()
                || self
                    .grid
                    .tile_bbox_to_pixel_rect(min_tx, min_ty, max_tx, max_ty)
                    .is_empty();
        }
    }

    /// 规划一帧并更新槽位状态。分块坐标含首尾，零脏块时忽略坐标。
    /// 如果提交失败，调用方应调用 `invalidate_all` 重新同步画布。
    #[must_use]
    pub fn plan_frame(
        &mut self,
        dirty_tiles: u32,
        min_tx: u32,
        min_ty: u32,
        max_tx: u32,
        max_ty: u32,
    ) -> FrameDecision {
        let input = self
            .grid
            .damage(dirty_tiles, min_tx, min_ty, max_tx, max_ty);
        let invalid_bounds = dirty_tiles > 0
            && self
                .grid
                .tile_bbox_to_pixel_rect(min_tx, min_ty, max_tx, max_ty)
                .is_empty();
        self.observe(dirty_tiles);
        let expanded =
            Regions::one(input.expand(self.radius_px(), self.grid.width, self.grid.height));
        // A filled tile rectangle is the only shape recoverable from this
        // legacy summary. For sparse summaries use the measured lower bound.
        let tile_area = |r: PixelRect| {
            u64::from(r.width.div_ceil(TILE_SIZE)) * u64::from(r.height.div_ceil(TILE_SIZE))
        };
        let active = if tile_area(input) == u64::from(dirty_tiles) {
            let r = input.expand(
                self.radius_px().div_ceil(TILE_SIZE) * TILE_SIZE,
                self.grid.width,
                self.grid.height,
            );
            tile_area(r).min(u64::from(u32::MAX)) as u32
        } else {
            dirty_tiles
        };
        self.finish_frame(dirty_tiles, active, input, expanded, invalid_bounds)
    }

    fn bypass_eligible(&self) -> bool {
        self.upscaler != UpscalerMode::Off && (self.grid.width >= 1280 || self.grid.height >= 720)
    }

    /// Effective filter for this frame (3 denotes bilinear).
    pub fn effective_upscaler(&self) -> u32 {
        if self.bypass.active {
            UPSCALER_BILINEAR
        } else {
            self.upscaler.to_raw()
        }
    }

    /// Mark the start or end of video playback. Transitions invalidate every slot.
    pub fn set_video_hint(&mut self, enabled: bool) {
        let old = self.bypass.active;
        self.bypass.hint(enabled, self.bypass_eligible());
        if self.bypass.active != old {
            self.invalidate_all();
        }
    }

    fn radius_px(&self) -> u32 {
        let scale_radius = if self.bypass.active {
            1
        } else {
            self.upscaler.receptive_field_px()
        };
        // The checkerboard test confirms repetition two pixels away.
        // Even Anime4K plus this extra support fits a single 8x8 halo.
        scale_radius + if self.effects.dedither { 2 } else { 0 }
    }

    fn observe(&mut self, dirty: u32) {
        if self
            .bypass
            .observe(self.bypass_eligible(), dirty, self.grid.total_tiles())
        {
            self.invalidate_all();
        }
    }

    /// Plan a full refresh when no comparison was made. Unknown coverage
    /// interrupts the video detector's streak without counting as a video frame.
    pub fn plan_full_refresh(&mut self) -> FrameDecision {
        self.bypass.break_streak();
        let total = self.grid.total_tiles();
        let full = PixelRect::full(self.grid.width, self.grid.height);
        self.finish_frame(total, total, full, Regions::one(full), true)
    }

    /// Plan from raw row-major tile bits, least significant bit first.
    /// Invalid lengths and unrepresentable grids leave the tracker untouched.
    pub fn plan_bitmap(&mut self, bits: &[u32]) -> Option<FramePlan> {
        let total = self.grid.cols.checked_mul(self.grid.rows)?;
        if total == 0 || bits.len() != self.grid.bitmap_words() as usize {
            return None;
        }
        // Both the configured heavy filters and bilinear cover one neighbouring tile.
        let damage = self
            .grid
            .bitmap_damage(bits, self.radius_px().div_ceil(TILE_SIZE));
        self.observe(damage.dirty);
        let decision = self.finish_frame(
            damage.dirty,
            damage.active,
            damage.input,
            damage.expanded,
            false,
        );
        Some(FramePlan {
            decision,
            active_tiles: damage.active,
            damage: self.damage,
            copies: self.copies,
        })
    }

    /// Output-space rectangles for the most recently planned presentation.
    pub fn output_damage_rects(&self) -> &[PixelRect] {
        self.damage.as_slice()
    }

    /// Output-space rectangles to copy into the selected slot, including its debt.
    pub fn output_copy_rects(&self) -> &[PixelRect] {
        self.copies.as_slice()
    }

    fn finish_frame(
        &mut self,
        dirty_tiles: u32,
        active_tiles: u32,
        input: PixelRect,
        mut expanded: Regions,
        invalid_bounds: bool,
    ) -> FrameDecision {
        self.damage = Regions::default();
        self.copies = Regions::default();
        let total_tiles = self.grid.total_tiles();
        self.stats.last_dirty_tiles = dirty_tiles;
        self.stats.last_total_tiles = total_tiles;
        let mut decision = FrameDecision {
            output_slot: self.next_slot as u32,
            scale_factor: self.upscaler.scale_factor(),
            expand_radius_tiles: self.radius_px().div_ceil(TILE_SIZE),
            dirty_tiles,
            total_tiles,
            ..Default::default()
        };
        let unchanged = dirty_tiles == 0 && self.pending_dropped_damage.as_slice().is_empty();
        if self.retained_valid && unchanged && self.dedup_enabled {
            self.stats.deduplicated_frames += 1;
            return decision;
        }

        let slot_idx = self.next_slot;
        self.next_slot = (self.next_slot + 1) % self.slots.len();
        let full_input = PixelRect::full(self.grid.width, self.grid.height);
        let (out_w, out_h) = self.output_size();
        let full_output = PixelRect::full(out_w, out_h);
        let pending = std::mem::take(&mut self.pending_dropped_damage);
        let force_full = std::mem::take(&mut self.pending_full) || invalid_bounds;
        if !self.retained_valid || (unchanged && !self.has_retained_output()) {
            // 首帧的所有槽位均需完整拷贝。静止画面直通时仅需提交当前槽位。
            self.retained_valid = true;
            self.slots[slot_idx] = OutputSlot::default();
            self.stats.full_frames += 1;
            decision.action = DispatchAction::FullFrame;
            decision.input_damage = full_input;
            decision.expanded_input_damage = full_input;
            decision.output_copy_rect = full_output;
            decision.output_damage_rect = full_output;
            self.damage = Regions::one(full_output);
            self.copies = self.damage;
            return decision;
        }

        decision.input_damage = input.union(pending.bounds());
        for &r in pending.as_slice() {
            expanded.include(r.expand(self.radius_px(), self.grid.width, self.grid.height));
        }
        decision.expanded_input_damage = expanded.bounds();
        if force_full
            || u64::from(active_tiles) * 1000
                > u64::from(total_tiles) * u64::from(DEFAULT_FULL_FRAME_THRESHOLD_PERMILLE)
        {
            decision.action = DispatchAction::FullFrame;
            self.stats.full_frames += 1;
        } else {
            decision.action = DispatchAction::Incremental;
            self.stats.incremental_frames += 1;
        }
        for &r in expanded.as_slice() {
            self.damage
                .add(r.scale(decision.scale_factor, out_w, out_h));
        }
        for slot in self.slots.iter_mut().filter(|s| !s.full_dirty) {
            for &r in self.damage.as_slice() {
                slot.debt.include(r);
            }
        }
        let slot = std::mem::take(&mut self.slots[slot_idx]);
        self.copies = if slot.full_dirty {
            Regions::one(full_output)
        } else {
            slot.debt
        };
        // Legacy clients use the full damage bound when initializing a slot.
        // Region-aware clients can initialize it and present only the frame change.
        decision.output_damage_rect = if slot.full_dirty {
            full_output
        } else {
            self.damage.bounds()
        };
        decision.output_copy_rect = self.copies.bounds();
        decision
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rect(x: u32, y: u32, width: u32, height: u32) -> PixelRect {
        PixelRect {
            x,
            y,
            width,
            height,
        }
    }

    fn tracker(slots: usize, mode: UpscalerMode, dedup: bool) -> OutputPoolDamageTracker {
        let mut tracker = OutputPoolDamageTracker::new(slots);
        assert!(tracker.reconfigure(80, 80, mode, dedup));
        tracker
    }

    #[test]
    fn grid_clips_partial_tiles_and_handles_invalid_bounds() {
        let grid = TileGrid::new(65, 25);
        assert_eq!((grid.cols, grid.rows), (9, 4));
        assert_eq!((grid.total_tiles(), grid.bitmap_words()), (36, 2));
        assert_eq!(grid.tile_bbox_to_pixel_rect(8, 3, 8, 3), rect(64, 24, 1, 1));
        assert_eq!(
            grid.tile_bbox_to_pixel_rect(7, 2, u32::MAX, 12),
            rect(56, 16, 9, 9)
        );
        assert!(grid.tile_bbox_to_pixel_rect(1, 1, 0, 1).is_empty());
        assert!(grid.tile_bbox_to_pixel_rect(9, 0, 9, 1).is_empty());
        assert_eq!(TileGrid::new(0, 8).bitmap_words(), 0);
        assert_eq!(TileGrid::new(u32::MAX, u32::MAX).total_tiles(), u32::MAX);
    }

    #[test]
    fn rect_operations_preserve_empty_and_saturate_at_edges() {
        let empty = rect(40, 30, 0, 8);
        let r = rect(1, 2, 8, 8);
        assert_eq!(empty.union(r), r);
        assert_eq!(r.union(empty), r);
        assert!(empty.expand(6, 80, 80).is_empty());
        assert!(r.scale(0, 80, 80).is_empty());
        assert_eq!(r.expand(6, 11, 20), PixelRect::full(11, 16));
        assert_eq!(r.scale(2, 10, 15), rect(2, 4, 8, 11));
        let edge = rect(u32::MAX - 1, 0, 8, 2);
        assert_eq!(edge.union(r), rect(1, 0, u32::MAX - 1, 10));
        assert!(edge.scale(2, u32::MAX, 80).is_empty());
        assert_eq!(edge.expand(u32::MAX, 80, 80), PixelRect::full(80, 80));
    }

    #[test]
    fn first_frame_is_full_and_skips_preserve_slot_and_metadata() {
        let mut t = tracker(4, UpscalerMode::Fsr1, true);
        let first = t.plan_frame(0, 0, 0, 0, 0);
        assert_eq!(
            first,
            FrameDecision {
                action: DispatchAction::FullFrame,
                output_slot: 0,
                scale_factor: 2,
                expand_radius_tiles: 1,
                dirty_tiles: 0,
                total_tiles: 100,
                input_damage: PixelRect::full(80, 80),
                expanded_input_damage: PixelRect::full(80, 80),
                output_copy_rect: PixelRect::full(160, 160),
                output_damage_rect: PixelRect::full(160, 160),
            }
        );
        let skipped = t.plan_frame(0, u32::MAX, u32::MAX, 0, 0);
        assert_eq!(
            skipped,
            FrameDecision {
                action: DispatchAction::Skip,
                output_slot: 1,
                scale_factor: 2,
                expand_radius_tiles: 1,
                total_tiles: 100,
                ..Default::default()
            }
        );
        let next = t.plan_frame(1, 1, 1, 1, 1);
        assert_eq!(next.output_slot, 1);
        assert_eq!(next.action, DispatchAction::Incremental);
        assert_eq!(next.output_copy_rect, first.output_copy_rect);
        assert_eq!(next.output_damage_rect, first.output_damage_rect);
        assert_eq!(
            t.stats(),
            DamageStats {
                deduplicated_frames: 1,
                incremental_frames: 1,
                full_frames: 1,
                last_dirty_tiles: 1,
                last_total_tiles: 100,
            }
        );
    }

    #[test]
    fn static_without_dedup_presents_full_pass_through_or_only_copies_debt() {
        let mut t = tracker(0, UpscalerMode::Off, false);
        for slot in [0, 1, 0] {
            let d = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!((d.output_slot, d.action), (slot, DispatchAction::FullFrame));
            assert_eq!(d.output_copy_rect, PixelRect::full(80, 80));
            assert_eq!(d.output_damage_rect, d.output_copy_rect);
        }
        assert_eq!(t.stats().full_frames, 3);

        let mut t = tracker(2, UpscalerMode::Fsr1, false);
        let first = t.plan_frame(0, 0, 0, 0, 0);
        let cold = t.plan_frame(0, 0, 0, 0, 0);
        assert_eq!(cold.action, DispatchAction::Incremental);
        assert_eq!(cold.output_damage_rect, first.output_damage_rect);
        assert_eq!(cold.output_copy_rect, first.output_copy_rect);
        let changed = t.plan_frame(1, 2, 3, 2, 3);
        assert_eq!(changed.input_damage, rect(16, 24, 8, 8));
        assert_eq!(changed.expanded_input_damage, rect(14, 22, 12, 12));
        assert_eq!(changed.output_damage_rect, rect(28, 44, 24, 24));
        let stale = t.plan_frame(0, 0, 0, 0, 0);
        assert_eq!(stale.action, DispatchAction::Incremental);
        assert!(stale.input_damage.is_empty());
        assert!(stale.expanded_input_damage.is_empty());
        assert_eq!(stale.output_copy_rect, changed.output_damage_rect);
        assert!(stale.output_damage_rect.is_empty());
        let current = t.plan_frame(0, 0, 0, 0, 0);
        assert!(current.output_copy_rect.is_empty());
        assert!(current.output_damage_rect.is_empty());
        assert_eq!(t.stats().incremental_frames, 4);
        assert_eq!(t.stats().deduplicated_frames, 0);
    }

    #[test]
    fn static_native_effects_only_copy_outstanding_slot_damage() {
        for (dedither, style, overlay) in [
            (true, DisplayStyle::None, false),
            (false, DisplayStyle::Lcd, false),
            (false, DisplayStyle::None, true),
        ] {
            let mut t = tracker(2, UpscalerMode::Off, false);
            t.set_effects(DisplayEffects { dedither, style });
            t.set_retained_output(overlay);
            let first = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!(first.action, DispatchAction::FullFrame);
            let cold = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!(cold.action, DispatchAction::Incremental);
            assert!(t.output_damage_rects().is_empty());
            assert_eq!(cold.output_copy_rect, first.output_copy_rect);

            let changed = t.plan_frame(1, 2, 3, 2, 3);
            assert!(!changed.output_damage_rect.is_empty());
            t.set_retained_output(overlay);
            let stale = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!(stale.action, DispatchAction::Incremental);
            assert!(stale.input_damage.is_empty() && stale.output_damage_rect.is_empty());
            assert!(t.output_damage_rects().is_empty());
            assert_eq!(t.output_copy_rects(), &[changed.output_damage_rect]);
            let current = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!(current.action, DispatchAction::Incremental);
            assert!(t.output_damage_rects().is_empty() && t.output_copy_rects().is_empty());
        }
    }

    #[test]
    fn anime_expands_in_input_pixels_and_clips_before_scaling() {
        let mut t = tracker(2, UpscalerMode::Anime4kFast, false);
        assert!(t.reconfigure(81, 77, UpscalerMode::Anime4kFast, false));
        for _ in 0..2 {
            let _ = t.plan_frame(0, 0, 0, 0, 0);
        }
        let d = t.plan_frame(1, 10, 9, 10, 9);
        assert_eq!(d.input_damage, rect(80, 72, 1, 5));
        assert_eq!(d.expanded_input_damage, rect(74, 66, 7, 11));
        assert_eq!(d.output_damage_rect, rect(148, 132, 14, 22));
        assert_eq!(d.output_copy_rect, d.output_damage_rect);
    }

    #[test]
    fn four_slots_accumulate_only_changes_since_their_last_copy() {
        let mut t = tracker(4, UpscalerMode::Off, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        for i in 1..=8 {
            let d = t.plan_frame(1, i, 2, i, 2);
            assert_eq!(d.output_slot, i % 4);
            assert_eq!(d.action, DispatchAction::Incremental);
            if i < 4 {
                assert_eq!(d.output_copy_rect, PixelRect::full(80, 80));
                assert_eq!(d.output_damage_rect, d.output_copy_rect);
            } else {
                assert_eq!(d.output_copy_rect, rect((i - 3) * 8, 16, 32, 8));
                assert_eq!(d.output_damage_rect, rect(i * 8, 16, 8, 8));
            }
        }
    }

    #[test]
    fn full_dispatch_uses_strict_tile_threshold() {
        let mut t = tracker(2, UpscalerMode::Off, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        assert_eq!(
            t.plan_frame(65, 0, 0, 9, 6).action,
            DispatchAction::Incremental
        );
        let above = t.plan_frame(66, 0, 0, 9, 6);
        assert_eq!(above.action, DispatchAction::FullFrame);
        assert_eq!(above.output_damage_rect, PixelRect::full(80, 56));
        assert_eq!(
            t.plan_frame(2, 0, 0, 9, 9).action,
            DispatchAction::Incremental
        );
        assert_eq!(t.stats().full_frames, 2);
        assert!(t.reconfigure(82, 82, UpscalerMode::Fsr1, true));
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        let d = t.plan_frame(2, 0, 0, 9, 9);
        assert_eq!(d.input_damage, PixelRect::full(80, 80));
        assert_eq!(d.action, DispatchAction::Incremental);
    }

    #[test]
    fn only_resize_filter_change_or_explicit_invalidation_forces_refresh() {
        let mut t = tracker(2, UpscalerMode::Off, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        assert!(!t.reconfigure(0, 50, UpscalerMode::Fsr1, false));
        assert!(!t.reconfigure(50, 0, UpscalerMode::Fsr1, false));
        assert_eq!(t.output_size(), (80, 80));
        t.set_upscaler(UpscalerMode::Off);
        assert_eq!(t.plan_frame(0, 0, 0, 0, 0).action, DispatchAction::Skip);
        assert!(t.reconfigure(50, 60, UpscalerMode::Off, true));
        assert_eq!(
            t.plan_frame(0, 0, 0, 0, 0).output_copy_rect,
            PixelRect::full(50, 60)
        );
        t.set_upscaler(UpscalerMode::Fsr1);
        assert_eq!(t.output_size(), (100, 120));
        assert_eq!(
            t.plan_frame(0, 0, 0, 0, 0).action,
            DispatchAction::FullFrame
        );
        assert!(t.reconfigure(50, 60, UpscalerMode::Anime4kFast, true));
        assert_eq!(
            t.plan_frame(0, 0, 0, 0, 0).action,
            DispatchAction::FullFrame
        );
        assert!(t.reconfigure(50, 60, UpscalerMode::Anime4kFast, false));
        assert_eq!(
            t.plan_frame(0, 0, 0, 0, 0).action,
            DispatchAction::Incremental
        );
        t.set_dedup_enabled(true);
        t.record_dropped_frame(1, 0, 0, 0, 0);
        t.invalidate_all();
        assert_eq!(
            t.plan_frame(0, 0, 0, 0, 0).action,
            DispatchAction::FullFrame
        );
        assert_eq!(t.plan_frame(0, 0, 0, 0, 0).action, DispatchAction::Skip);
        assert_eq!(
            t.plan_frame(1, 1, 1, 1, 1).output_copy_rect,
            PixelRect::full(100, 120)
        );
    }

    #[test]
    fn mailbox_coalesces_dropped_damage_once_even_on_static_frames() {
        let mut t = tracker(2, UpscalerMode::Fsr1, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        t.record_dropped_frame(1, 1, 1, 1, 1);
        t.record_dropped_frame(0, 0, 0, 9, 9);
        t.record_dropped_frame(1, 3, 4, 3, 4);
        let d = t.plan_frame(0, 0, 0, 0, 0);
        assert_eq!(d.action, DispatchAction::Incremental);
        assert_eq!(d.dirty_tiles, 0);
        assert_eq!(d.input_damage, rect(8, 8, 24, 32));
        assert_eq!(d.expanded_input_damage, rect(6, 6, 28, 36));
        assert_eq!(t.plan_frame(0, 0, 0, 0, 0).action, DispatchAction::Skip);
        t.record_dropped_frame(1, 4, 4, 4, 4);
        let d = t.plan_frame(1, 5, 5, 5, 5);
        assert_eq!(d.input_damage, rect(32, 32, 16, 16));
        assert_eq!(d.output_damage_rect, rect(60, 60, 40, 40));
        assert_eq!(d.output_copy_rect, rect(12, 12, 88, 88));
        for (count, min, max) in [(100, 0, 0), (1, 15, 16), (2, 9, 2)] {
            t.record_dropped_frame(count, min, min, max, max);
            assert_eq!(
                t.plan_frame(0, 0, 0, 0, 0).action,
                DispatchAction::FullFrame
            );
        }
    }
    fn bitmap(grid: TileGrid, coords: &[(u32, u32)]) -> Vec<u32> {
        let mut bits = vec![0; grid.bitmap_words() as usize];
        for &(x, y) in coords {
            let bit = y * grid.cols + x;
            bits[(bit / 32) as usize] |= 1 << (bit % 32);
        }
        bits
    }

    #[test]
    fn diagonal_tiles_stay_sparse_and_slot_copies_include_only_outstanding_changes() {
        let mut t = tracker(2, UpscalerMode::Fsr1, false);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        let corners = bitmap(t.grid, &[(0, 0), (9, 9)]);
        let frame = t.plan_bitmap(&corners).unwrap();
        assert_eq!(frame.decision.action, DispatchAction::Incremental);
        assert_eq!((frame.decision.dirty_tiles, frame.active_tiles), (2, 8));
        assert_eq!(
            frame.output_damage_rects(),
            &[rect(0, 0, 32, 32), rect(128, 128, 32, 32)]
        );
        assert_eq!(frame.output_copy_rects(), &[PixelRect::full(160, 160)]);
        let middle = t.plan_bitmap(&bitmap(t.grid, &[(5, 5)])).unwrap();
        assert_eq!(middle.output_damage_rects(), &[rect(64, 64, 48, 48)]);
        assert_eq!(middle.output_copy_rects().len(), 3);
        for &r in frame.output_damage_rects() {
            assert!(middle.output_copy_rects().contains(&r));
        }
        let empty = t.plan_bitmap(&bitmap(t.grid, &[])).unwrap();
        assert!(empty.output_damage_rects().is_empty());
        assert_eq!(empty.output_copy_rects(), middle.output_damage_rects());
    }

    #[test]
    fn expanded_tile_coverage_controls_dispatch_independently_of_rectangles() {
        let mut t = tracker(2, UpscalerMode::Anime4kFast, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        let points: Vec<_> = (1..10)
            .step_by(3)
            .flat_map(|y| (1..10).step_by(3).map(move |x| (x, y)))
            .collect();
        let p = t.plan_bitmap(&bitmap(t.grid, &points)).unwrap();
        assert_eq!((p.decision.dirty_tiles, p.active_tiles), (9, 81));
        assert_eq!(p.decision.action, DispatchAction::FullFrame);
        assert_eq!(p.output_damage_rects(), &[rect(0, 0, 144, 144)]);
    }

    #[test]
    fn bitmap_runs_clip_padding_and_coalesce_by_extra_area() {
        let mut t = tracker(2, UpscalerMode::Off, true);
        t.reconfigure(323, 19, UpscalerMode::Off, true);
        let _ = t.plan_frame(0, 0, 0, 0, 0);
        let mut points = vec![
            (0, 0),
            (2, 0),
            (7, 0),
            (12, 0),
            (17, 0),
            (22, 0),
            (27, 0),
            (32, 0),
            (40, 0),
        ];
        points.extend([(40, 1), (40, 2)]);
        let mut bits = bitmap(t.grid, &points);
        *bits.last_mut().unwrap() |= u32::MAX << (t.grid.total_tiles() % 32);
        let p = t.plan_bitmap(&bits).unwrap();
        assert_eq!(p.active_tiles, 11);
        let regions = p.output_damage_rects();
        assert_eq!(regions.len(), 8);
        assert!(regions.contains(&rect(0, 0, 24, 8)));
        assert!(regions.contains(&rect(320, 0, 3, 19)));
        for &(x, y) in &points {
            assert_eq!(
                regions
                    .iter()
                    .filter(|r| r.x <= 8 * x
                        && 8 * x < r.right()
                        && r.y <= 8 * y
                        && 8 * y < r.bottom())
                    .count(),
                1
            );
        }
    }

    #[test]
    fn hd_bypass_counts_consecutive_raw_frames_and_refreshes_on_both_transitions() {
        for (width, height, mode) in [
            (1280, 480, UpscalerMode::Fsr1),
            (640, 720, UpscalerMode::Anime4kFast),
        ] {
            let mut t = OutputPoolDamageTracker::new(2);
            t.reconfigure(width, height, mode, true);
            let total = t.grid.total_tiles();
            let _ = t.plan_frame(0, 0, 0, 0, 0);
            for _ in 0..8 {
                assert_eq!(t.plan_frame(0, 0, 0, 0, 0).action, DispatchAction::Skip);
            }
            // A single below-threshold frame breaks the high streak.
            let high = total * 80 / 100;
            let low = total * 35 / 100;
            for dirty in [high, high, high - 1, high, high] {
                let _ = t.plan_frame(dirty, 0, 0, t.grid.cols - 1, t.grid.rows - 1);
                assert_eq!(t.effective_upscaler(), mode.to_raw());
            }
            let entered = t.plan_frame(high, 0, 0, t.grid.cols - 1, t.grid.rows - 1);
            assert_eq!(entered.action, DispatchAction::FullFrame);
            assert_eq!(t.effective_upscaler(), 3);
            assert_eq!(t.output_size(), (2 * width, 2 * height));
            for dirty in [low, low, low, low, low, low + 1, low, low, low, low, low] {
                let _ = t.plan_frame(dirty, 0, 0, t.grid.cols - 1, t.grid.rows - 1);
                assert_eq!(t.effective_upscaler(), 3);
            }
            let restored = t.plan_frame(0, 0, 0, 0, 0);
            assert_eq!(restored.action, DispatchAction::FullFrame);
            assert_eq!(
                restored.output_copy_rect,
                PixelRect::full(2 * width, 2 * height)
            );
            assert_eq!(t.effective_upscaler(), mode.to_raw());
            assert_eq!(t.plan_frame(0, 0, 0, 0, 0).action, DispatchAction::Skip);
            t.set_video_hint(true);
            assert_eq!(
                t.plan_frame(0, 0, 0, 0, 0).action,
                DispatchAction::FullFrame
            );
            assert_eq!(t.effective_upscaler(), 3);
            t.set_video_hint(false);
            assert_eq!(
                t.plan_frame(0, 0, 0, 0, 0).action,
                DispatchAction::FullFrame
            );
            assert_eq!(t.effective_upscaler(), mode.to_raw());
        }
    }

    #[test]
    fn sd_transitions_and_hd_passthrough_keep_configured_filter() {
        for (w, h, mode) in [
            (640, 480, UpscalerMode::Fsr1),
            (1280, 720, UpscalerMode::Off),
        ] {
            let mut t = OutputPoolDamageTracker::new(2);
            t.reconfigure(w, h, mode, true);
            t.set_video_hint(true);
            for _ in 0..8 {
                let _ = t.plan_frame(t.grid.total_tiles(), 0, 0, t.grid.cols - 1, t.grid.rows - 1);
                assert_eq!(t.effective_upscaler(), mode.to_raw());
            }
        }
    }
}
