//! Hysteresis for HD video, measured on raw input changes before filter expansion.

#[derive(Default, Debug)]
pub(crate) struct UpscalerBypassController {
    pub active: bool,
    video_hint: bool,
    high: u8,
    low: u8,
}

impl UpscalerBypassController {
    pub fn reset(&mut self, eligible: bool) {
        self.active = eligible && self.video_hint;
        self.break_streak();
    }

    pub fn break_streak(&mut self) {
        self.high = 0;
        self.low = 0;
    }

    pub fn hint(&mut self, enabled: bool, eligible: bool) {
        if enabled == self.video_hint && (enabled || !self.active) {
            return;
        }
        self.video_hint = enabled;
        self.reset(eligible);
    }

    pub fn observe(&mut self, eligible: bool, dirty: u32, total: u32) -> bool {
        if !eligible || total == 0 {
            return false;
        }
        let coverage = u64::from(dirty) * 100;
        let total = u64::from(total);
        let was_active = self.active;
        if self.active {
            self.low = if coverage <= total * 35 {
                self.low + 1
            } else {
                0
            };
            if self.low == 6 {
                self.active = false;
                self.low = 0;
            }
        } else {
            self.high = if coverage >= total * 80 {
                self.high + 1
            } else {
                0
            };
            if self.high == 3 {
                self.active = true;
                self.high = 0;
            }
        }
        self.active != was_active
    }
}
