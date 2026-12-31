#pragma once

#include "umeshu_display.h"

#include <android/hardware_buffer.h>
#include <array>
#include <atomic>
#include <exception>
#include <memory>

namespace umeshu_host {

enum class PresentAction { FallbackPassthrough, Skip, PresentOriginal, PresentOutputAhb };

// The transaction replacing this buffer supplies its compositor release fence.
// Callbacks can outlive both the session and its pool.
struct OutputRelease {
    static constexpr int pending = -2;
    std::atomic<int> fd{pending};
    ~OutputRelease();
    // Nonblocking CPU reuse check. The callback publishes once and the
    // release object keeps the descriptor alive throughout the poll.
    bool ready() const;
};

struct PresenterDiagnostic {
    const char *phase = nullptr;
    const char *error_kind = nullptr;
    int vk_result = 0, sys_errno = 0;
    const char *message = nullptr;
    bool recovered = false;
};

struct PresentOutcome {
    PresentAction action = PresentAction::FallbackPassthrough;
    AHardwareBuffer *output_ahb = nullptr; // Borrowed until the next presenter call.
    uint32_t output_w = 0, output_h = 0;
    // No region means use Android's default full damage, never an empty region.
    std::array<umeshu_display_rect, UMESHU_DISPLAY_MAX_DAMAGE_RECTS> damage{};
    size_t damage_count = 0;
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
    // Returns an owned CPU-writable AHB for a popup, without vendor flags.
    AHardwareBuffer *allocate_popup(const AHardwareBuffer_Desc &desc);
    void set_video_hint(bool active);
    const PresenterDiagnostic &last_error() const { return last_error_; }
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
    void fail(const std::exception &error);
    PresenterDiagnostic last_error_{};
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool available_ = false;
    umeshu_display_stats final_stats_{};
};

} // namespace umeshu_host
