#pragma once

#include "umeshu_display.h"

#include <android/hardware_buffer.h>
#include <atomic>
#include <memory>

namespace umeshu_host {

enum class PresentAction { FallbackPassthrough, Skip, PresentOriginal, PresentOutputAhb };

// The transaction replacing this buffer supplies its compositor release fence.
// Callbacks can outlive both the session and its pool.
struct OutputRelease {
    static constexpr int pending = -2;
    std::atomic<int> fd{pending};
    ~OutputRelease();
};

struct PresentOutcome {
    PresentAction action = PresentAction::FallbackPassthrough;
    AHardwareBuffer *output_ahb = nullptr; // Borrowed until the next presenter call.
    uint32_t output_w = 0, output_h = 0;
    umeshu_display_rect damage_rect{};
    int release_fence_fd = -1; // Caller transfers to SurfaceControl or closes.
    std::shared_ptr<OutputRelease> release;
};

// All calls are serialized by Session::render_mutex.
class HostVulkanPresenter {
public:
    HostVulkanPresenter();
    ~HostVulkanPresenter();
    void reset();
    void invalidate(bool discard_input = false);
    void set_upscaler_mode(uint32_t mode);
    void set_damage_overlay(bool enabled);
    void set_dedup_enabled(bool enabled);
    bool available() const { return available_; }
    bool has_retained_input() const;
    umeshu_display_stats stats() const;

    // Consumes acquire_fence_fd on every outcome except FallbackPassthrough.
    PresentOutcome process_frame(uint32_t slot_index, uint32_t generation, AHardwareBuffer *ahb,
                                 uint32_t width, uint32_t height, int acquire_fence_fd);
    PresentOutcome process_rgba_frame(const uint8_t *rgba_pixels, uint32_t width, uint32_t height,
                                      uint32_t stride_pixels, const umeshu_display_rect *dirty_rects,
                                      uint32_t dirty_count);
    PresentOutcome reprocess_retained_frame();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool available_ = false;
    umeshu_display_stats final_stats_{};
};

} // namespace umeshu_host
