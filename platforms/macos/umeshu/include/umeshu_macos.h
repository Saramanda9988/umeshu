#ifndef UMESHU_MACOS_H
#define UMESHU_MACOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "umeshu_host.h"
#include "umeshu_display.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_MAC_API __attribute__((visibility("default")))
typedef struct UmeshuMacHost UmeshuMacHost;

struct umeshu_macos_stats {
    uint64_t presented_frames;
    uint64_t deduplicated_frames;
    uint64_t incremental_frames;
    uint64_t full_frames;
    uint32_t content_width, content_height;
    uint32_t last_dirty_tiles, last_total_tiles;
    uint32_t metal_active;
};

struct umeshu_macos_capture_info {
    uint64_t frame;
    uint32_t width;
    uint32_t height;
    uint32_t generation;
};

/* Keep the C API's existing unspecified nullability independent of AppKit. */
#ifdef __OBJC__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#endif
UMESHU_MAC_API UmeshuMacHost *umeshu_macos_host_new(uint32_t content_w, uint32_t content_h);
/* Stop external callers first. Free on the main thread when using an AppKit view. */
UMESHU_MAC_API void umeshu_macos_host_free(UmeshuMacHost *host);
/* Main thread. Transfer the retained result to ARC with __bridge_transfer. */
UMESHU_MAC_API void *umeshu_macos_host_create_view(UmeshuMacHost *host, double width_pt, double height_pt);
/* The host retains this CALayer and controls its frame, filters and contents.
 * Attach, setters, mapping and stats return 1 on success, 0 for invalid arguments.
 * Viewport and pointer coordinates are in backing pixels from the top left.
 * out_rect4 is optional and receives x, y, width, height. Fill (3) can
 * return negative offsets and enables clipping on the containing layer. */
UMESHU_MAC_API int32_t umeshu_macos_host_attach_layer(UmeshuMacHost *host, void *ca_layer);
UMESHU_MAC_API int32_t umeshu_macos_host_set_view_size(UmeshuMacHost *host, uint32_t view_w_px,
    uint32_t view_h_px, double backing_scale, int32_t *out_rect4);
UMESHU_MAC_API int32_t umeshu_macos_host_set_scaling_mode(UmeshuMacHost *host, uint32_t mode,
    int32_t *out_rect4);
UMESHU_MAC_API int32_t umeshu_macos_host_set_upscaler_mode(UmeshuMacHost *host, uint32_t mode);
/* Effects default to 0 and UMESHU_DISPLAY_STYLE_NONE. Enable de-dithering
 * with 1. Changing either setting redraws the retained input if available. */
UMESHU_MAC_API int32_t umeshu_macos_host_set_dedither_enabled(UmeshuMacHost *host, int32_t enabled);
UMESHU_MAC_API int32_t umeshu_macos_host_set_display_style(UmeshuMacHost *host, uint32_t style);
/* HD playback may temporarily use bilinear 2x. The configured mode is preserved. */
UMESHU_MAC_API int32_t umeshu_macos_host_set_video_hint(UmeshuMacHost *host, int32_t active);
UMESHU_MAC_API uint32_t umeshu_macos_host_get_effective_upscaler(const UmeshuMacHost *host);
UMESHU_MAC_API int32_t umeshu_macos_host_set_damage_overlay(UmeshuMacHost *host, int32_t enabled);
UMESHU_MAC_API int32_t umeshu_macos_host_set_dedup_enabled(UmeshuMacHost *host, int32_t enabled);
UMESHU_MAC_API int32_t umeshu_macos_host_map_pointer(const UmeshuMacHost *host, float view_x_px,
    float view_y_px, int32_t *out_cx, int32_t *out_cy);

/* Synchronous. Supply a complete, immutable frame until return. Rectangles are
 * optional hints. Returns 1 on presentation, 0 on skip, negative errno on error. */
UMESHU_MAC_API int32_t umeshu_macos_host_present_rgba(UmeshuMacHost *host, const uint8_t *rgba_pixels,
    uint32_t width, uint32_t height, uint32_t stride_pixels,
    const struct umeshu_dirty_rect *dirty_rects, uint32_t dirty_count);
UMESHU_MAC_API int32_t umeshu_macos_host_present_iosurface(UmeshuMacHost *host, uint32_t io_surface_id,
    uint32_t width, uint32_t height, const struct umeshu_dirty_rect *dirty_rects, uint32_t dirty_count);

/* Socket operations and config writes return 0 on success or negative errno. */
UMESHU_MAC_API int32_t umeshu_macos_resolve_display_plan(
    uint32_t screen_width_px, uint32_t screen_height_px, uint32_t screen_refresh_mhz,
    uint32_t virtual_width, uint32_t virtual_height,
    uint32_t *out_virtual_width, uint32_t *out_virtual_height, uint32_t *out_max_refresh_mhz);
UMESHU_MAC_API int32_t umeshu_macos_host_start_socket(UmeshuMacHost *host, const char *socket_path,
    uint32_t display_w, uint32_t display_h, uint32_t max_refresh_mhz);
UMESHU_MAC_API void umeshu_macos_host_stop_socket(UmeshuMacHost *host);
/* Pass NULL to clear. Changes are reported on the caller or socket worker
 * thread without host locks. The callback may query fastForwardHeld or call
 * release_held_inputs. Keep context alive until in-flight callbacks return.
 * Stop the socket from outside the worker thread. */
UMESHU_MAC_API void umeshu_macos_host_set_fast_forward_callback(UmeshuMacHost *host,
    void (*callback)(void *context, int32_t held), void *context);
/* Optional observer for manual view inputs (mouse, keyboard, fast-forward and
 * held-key releases). Pass NULL to disable. Called without host locks. */
UMESHU_MAC_API void umeshu_macos_host_set_input_callback(UmeshuMacHost *host,
    void (*callback)(void *context, uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value),
    void *context);
/* Synchronously release view keys and fast-forward from any thread. */
UMESHU_MAC_API void umeshu_macos_host_release_held_inputs(UmeshuMacHost *host);
UMESHU_MAC_API int32_t umeshu_macos_host_send_input(UmeshuMacHost *host, uint8_t kind,
    int32_t x, int32_t y, uint32_t code, int32_t value);
/* Strict delivery for automation. Returns 0 when written to a window's
 * transport, -ENOTCONN without a recipient, -EAGAIN during background or
 * shutdown, or another negative errno. Confirm the outcome separately. */
UMESHU_MAC_API int32_t umeshu_macos_host_send_input_checked(UmeshuMacHost *host, uint8_t kind,
    int32_t x, int32_t y, uint32_t code, int32_t value);
/* For paired automation events, set *recipient_pid to zero for the press.
 * Successful delivery records its process. Reuse this value for release to
 * reject delivery to another process after a window handoff. */
UMESHU_MAC_API int32_t umeshu_macos_host_send_input_for_process(UmeshuMacHost *host, uint8_t kind,
    int32_t x, int32_t y, uint32_t code, int32_t value, uint32_t *recipient_pid);
UMESHU_MAC_API int32_t umeshu_macos_host_send_lifecycle(UmeshuMacHost *host, uint32_t command, uint32_t epoch);
UMESHU_MAC_API int32_t umeshu_macos_host_get_stats(const UmeshuMacHost *host, struct umeshu_macos_stats *out_stats);
UMESHU_MAC_API uint32_t umeshu_macos_host_get_generation(const UmeshuMacHost *host);
/* On-demand capture of the current composited frame (including visible popups).
 * Zero capture work occurs unless called. Pass NULL out_rgba to query dimensions.
 * Returns 0 on success, -ENOENT if no frame has been presented, -ENOSPC if
 * capacity is too small, or negative errno on failure. */
UMESHU_MAC_API int32_t umeshu_macos_host_capture_rgba(const UmeshuMacHost *host,
    uint8_t *out_rgba, size_t capacity, struct umeshu_macos_capture_info *out_info);
/* On-demand atomic PNG capture of the current composited frame to path.
 * Returns 0 on success, -ENOENT if no frame has been presented, or negative errno. */
UMESHU_MAC_API int32_t umeshu_macos_host_capture_png(const UmeshuMacHost *host,
    const char *path, struct umeshu_macos_capture_info *out_info);
UMESHU_MAC_API int32_t umeshu_macos_write_display_config(const char *path, uint32_t upscaler_mode,
    int32_t dedup_enabled, int32_t damage_overlay);
UMESHU_MAC_API int32_t umeshu_macos_write_display_config_ex(const char *path, uint32_t upscaler_mode,
    int32_t dedup_enabled, int32_t damage_overlay, int32_t dedither_enabled, uint32_t display_style);

#ifdef __cplusplus
}
#endif

#ifdef __OBJC__
#pragma clang diagnostic pop
#import <AppKit/AppKit.h>
UMESHU_MAC_API
@interface UmeshuMetalView : NSView
/* Shares VK_CONTROL with both physical Control keys. */
@property(nonatomic) BOOL fastForwardHeld;
/* Independent of the C callback. Runs synchronously on the main thread for
 * main-thread changes, asynchronously on the main queue otherwise. */
@property(nonatomic, copy, nullable) void (^onFastForwardChanged)(BOOL held);
- (void)releaseHeldInputs;
@end
#endif
#undef UMESHU_MAC_API

#ifdef UMESHU_MACOS_INTERNAL
#include <atomic>
#include <memory>
#include <mutex>

struct Compositor;
struct HostServer;
struct UmeshuMacHost {
    // Outlive display so its destructor can detach the view.
    std::mutex callback_mutex;
    void (*_Nullable fast_forward_callback)(void *_Nullable, int32_t) = nullptr;
    void *_Nullable fast_forward_context = nullptr;
    void (*_Nullable input_callback)(void *_Nullable, uint8_t, int32_t, int32_t, uint32_t, int32_t) = nullptr;
    void *_Nullable input_context = nullptr;
    void (^_Nullable fast_forward_view)(BOOL) = nil;
    std::unique_ptr<Compositor> display;
    std::mutex socket_mutex;
    std::shared_ptr<HostServer> server;
    std::atomic<uint32_t> generation{0};
    static constexpr uint16_t fastButton = 128;
    void key(uint16_t source, uint8_t vk, bool down, bool repeat = false, bool toggle = false);
    bool fastForwardHeld();
    void notifyFastForward(bool held);
    void notifyInput(uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value);
    void resize_content(uint32_t w, uint32_t h);
};
#endif

#endif /* UMESHU_MACOS_H */
