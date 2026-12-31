#pragma once

#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d11_defs.h"

namespace umeshu::dxvk_native {

inline bool validPresentRect(const umeshu_d3d11_rect_t& r) {
    return r.left >= 0 && r.top >= 0 && r.left < r.right && r.top < r.bottom;
}

inline bool validPresent(const umeshu_dxgi_swapchain_present_params_t& p) {
    if (p.dirty_count > UMESHU_DXVK_MAX_DIRTY_RECTS || (!p.present1 && (p.dirty_count || p.has_scroll)))
        return false;
    for (uint32_t i = 0; i < p.dirty_count; ++i)
        if (!validPresentRect(p.dirty[i])) return false;
    return !p.has_scroll || validPresentRect(p.scroll);
}

struct NativeDirtyRegion {
    RGNDATAHEADER header;
    RECT rect;

    const RGNDATA* pack(const umeshu_d3d_dirty_region_t& dirty) {
        if (!dirty.present || !validPresentRect(dirty.bounds)) return nullptr;
        const auto& r = dirty.bounds;
        rect = {r.left, r.top, r.right, r.bottom};
        header = {sizeof(header), 1, 1, sizeof(rect), rect};
        return reinterpret_cast<const RGNDATA*>(this);
    }
};
static_assert(offsetof(NativeDirtyRegion, rect) == offsetof(RGNDATA, Buffer));

} // namespace umeshu::dxvk_native
