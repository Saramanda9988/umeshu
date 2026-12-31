#pragma once

#include "umeshu_protocol.h"
#include <algorithm>

namespace umeshu_host {

// Wine's HandleToULong zero-extends HWND. Some WSI callers sign-extend it.
inline uint64_t window_id(uint64_t id) {
    if ((id >> 32) == UINT32_MAX) id = uint32_t(id);
    return id ? id : 1;
}

// Only after resolving exact popup IDs, and only within one process:
// the driver may advertise primary 1 while WSI sends the real HWND.
inline bool same_primary(uint64_t a, uint64_t b) {
    return a == b || a == 1 || b == 1;
}

inline bool valid_damage(const umeshu_dirty_rect *rects, uint32_t count, uint32_t w, uint32_t h) {
    if (!rects || !count || count > UMESHU_MAX_DIRTY_RECTS) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &r = rects[i];
        if (!r.width || !r.height || r.x >= w || r.y >= h || r.width > w - r.x || r.height > h - r.y)
            return false;
    }
    return true;
}

// The socket worker owns registrations. Cancel the reference before replacing
// a slot or dropping a peer. A resumed frame seeds a fresh, complete canvas.
struct DeferredGdi {
    static constexpr int64_t kVulkanIdleYieldMs = 200;
    int fd = -1;
    umeshu_frame_present_payload frame{};

    static int remaining(int64_t last, int64_t now) {
        return last ? int(std::max<int64_t>(0, last + kVulkanIdleYieldMs - now)) : 0;
    }
    int timeout(int64_t last, int64_t now) const {
        return fd < 0 ? -1 : remaining(last, now);
    }
    void remember(int source, const umeshu_frame_present_payload &f) {
        fd = source;
        frame = f;
        frame.dirty_count = 0;
    }
    void cancel_slot(int source, const umeshu_buffer_register_payload &r) {
        if (fd == source && frame.window_id == r.window_id && frame.slot_index == r.slot_index) fd = -1;
    }
};

} // namespace umeshu_host
