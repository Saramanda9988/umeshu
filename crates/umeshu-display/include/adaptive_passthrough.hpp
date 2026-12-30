#pragma once

#include "umeshu_display.h"

namespace umeshu_display {

// Per input stream. Only measured, unfiltered frames can establish a
// continuous non-skip streak; bypassing avoids running tile-diff when nothing
// is being deduplicated. A forced bypass (e.g. a Vulkan video hint) lasts
// until the policy changes.
class AdaptivePassthrough {
public:
    enum class Mode { Disabled, Adaptive, Forced };

    void reset() { *this = {}; }

    // Call before comparing the input. Discard the reference on entry and on
    // the last bypassed frame so the next probe starts with a full refresh.
    template<class Discard>
    bool begin(Mode mode, Discard discard) {
        if (mode != mode_) {
            reset();
            mode_ = mode;
            if (mode == Mode::Forced) discard();
        }
        if (mode == Mode::Forced) return true;
        if (changed_streak_ < kChangedThreshold) return false;
        if (bypassed_ == 0) discard();
        if (++bypassed_ == kReprobeInterval) {
            discard();
            reset();
        }
        return true;
    }

    // A forced full refresh reports all tiles dirty even without a comparison.
    void observe(const umeshu_display_decision &plan, bool measured) {
        if (mode_ != Mode::Adaptive) return;
        const bool changed = measured && plan.action != UMESHU_DISPLAY_ACTION_SKIP &&
            plan.dirty_tiles > 0;
        changed_streak_ = changed ? changed_streak_ + 1 : 0;
    }

private:
    static constexpr uint32_t kChangedThreshold = 8;
    static constexpr uint32_t kReprobeInterval = 30;
    Mode mode_ = Mode::Disabled;
    uint32_t changed_streak_ = 0;
    uint32_t bypassed_ = 0;
};

} // namespace umeshu_display
