#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "damage_regions.hpp"

#include <memory>

namespace umeshu_display {

// Borrows the device and records into the caller's command buffers. Serialize
// frames and wait for outstanding work before reconfiguration or destruction.
// The caller owns queue submission, external image ownership and presentation.
class VkDisplayCore {
public:
    VkDisplayCore();
    ~VkDisplayCore();
    VkDisplayCore(const VkDisplayCore &) = delete;
    VkDisplayCore &operator=(const VkDisplayCore &) = delete;

    bool init(VkDevice device, PFN_vkGetDeviceProcAddr gdpa,
              const VkPhysicalDeviceMemoryProperties &mem_props,
              const VkPhysicalDeviceLimits &limits, uint32_t pool_slots);
    void destroy();

    void set_upscaler_mode(uint32_t mode);
    void set_effects(bool dedither, uint32_t style);
    void set_damage_overlay(bool enabled);
    void set_dedup_enabled(bool enabled);
    void set_video_hint(bool active);
    void invalidate(bool discard_input = false);
    bool has_retained_input() const;
    // Before importing a live frame, bypass comparison and rendering when
    // eligible. Never call for paused redraws or explicit CPU damage.
    bool should_passthrough(uint32_t width, uint32_t height);
    bool can_run_diff() const;
    bool outputs_need_recreate() const;
    void clear_outputs_dirty();
    bool needs_output_pool() const;
    uint32_t upscaler_mode() const;
    bool damage_overlay() const;
    uint32_t width() const;
    uint32_t height() const;
    uint32_t out_width() const;
    uint32_t out_height() const;
    umeshu_display_stats stats() const;

    // Configure after init and after size, filter or overlay changes. A rebuild
    // also invalidates external output slots. Dedup changes apply immediately.
    bool configure(uint32_t width, uint32_t height, bool *out_resized = nullptr,
                   bool *out_outputs_rebuilt = nullptr);

    // Reset after the previous frame completes, including on forced refresh.
    // Sample current_view in GENERAL. Wait for diff completion before planning.
    void reset_diff_state();
    void record_tile_diff(VkCommandBuffer cmd, VkImageView current_view);
    umeshu_display_decision plan_from_diff(bool ran_diff);

    // GPU-only alternative for configured 2x filters. Sample and copy current
    // in GENERAL. Acquire output for transfer writes. Initializes on first use,
    // then dispatches only active tiles and copies the entire retained canvas
    // to the caller's slot. No CPU skip statistics or coverage readback; video
    // hints can select bilinear. Complete the previous frame before recording
    // (shared scratch and descriptor sets). Recreate the core after abandoning
    // recorded transitions. Returns false before recording on invalid setup.
    bool recordDiffAndUpscaleSinglePass(VkCommandBuffer cmd, VkImage current, VkImageView current_view,
                                        VkImage output, VkImageView output_view, VkImageLayout &output_layout);

    // Rectangles from the latest CPU plan, before caller overrides or HUD
    // borders. Both planners retain up to eight disjoint rectangles.
    // Returns required count, copying only if the entire set fits.
    size_t plan_output_rects(bool slot_copy, umeshu_display_rect *out, size_t capacity) const;

    DamageRegions plan_regions(bool slot_copy) const;
    DamageRegions plan_input_regions(const umeshu_display_decision &decision) const;

    // Alternative to reset/diff/plan for complete CPU frames with explicit
    // damage. Zero rectangles means the entire frame may have changed.
    umeshu_display_decision plan_from_dirty_rects(const umeshu_display_rect *rects, uint32_t rect_count);
    void record_upload_prev_input(VkCommandBuffer cmd, VkBuffer staging_buf, VkDeviceSize staging_offset,
                                  uint32_t buffer_row_length, const umeshu_display_rect &rect);

    // On skipped frames, omit the remaining commands. Otherwise update the
    // retained input before rendering. Invalidate with discard_input on failure.
    // Source images must be transfer-readable. Outputs are acquired for transfer writes.
    void record_update_prev_input(VkCommandBuffer cmd, VkImage current_img,
                                  VkImageLayout current_layout, const umeshu_display_rect &rect);
    void record_update_prev_input(VkCommandBuffer cmd, VkImage current_img,
                                  VkImageLayout current_layout, const DamageRegions &regions);
    // The caller supplies the actual acquired image's copy debt and previous
    // overlay. Returns presentation damage including any erased borders.
    DamageRegions record_render_to_output(VkCommandBuffer cmd, VkImage output_img, VkImageView output_view,
                                          VkImageLayout &output_layout, const umeshu_display_decision &decision,
                                          DamageRegions copies, DamageRegions &slot_overlay,
                                          VkExtent2D granularity = {});
    void record_copy_retained_input(VkCommandBuffer cmd, VkImage dst_img, VkImageLayout dst_layout);

    // The caller owns the allocation, including when importing external memory.
    bool allocate_memory(VkDeviceMemory &memory, VkDeviceSize size, uint32_t bits,
                         VkMemoryPropertyFlags flags, const void *chain = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace umeshu_display
