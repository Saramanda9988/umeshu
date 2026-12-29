#pragma once

#include "umeshu_display.h"

namespace umeshu_display {

// Per input stream. Only measured, unfiltered frames can establish coverage.
// A forced bypass (e.g. a Vulkan video hint) lasts until the policy changes.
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
        if (high_coverage_ < kChangedThreshold) return false;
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
        const bool high = measured && plan.action != UMESHU_DISPLAY_ACTION_SKIP &&
            plan.dirty_tiles > 0 && (plan.action == UMESHU_DISPLAY_ACTION_FULL_FRAME ||
                                     uint64_t(plan.dirty_tiles) * 2 >= plan.total_tiles);
        high_coverage_ = high ? high_coverage_ + 1 : 0;
    }

private:
    static constexpr uint32_t kChangedThreshold = 8;
    static constexpr uint32_t kReprobeInterval = 30;
    Mode mode_ = Mode::Disabled;
    uint32_t high_coverage_ = 0;
    uint32_t bypassed_ = 0;
};

} // namespace umeshu_display
