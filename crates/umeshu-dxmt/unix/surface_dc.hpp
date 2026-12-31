#pragma once
#include "umeshu_dxmt_abi.h"
#include <cstring>

namespace umeshu::dxmt_native {

inline bool validDib(const umeshu_dxmt_dib_t& dib, uint32_t width, uint32_t height) {
    return dib.bits && width && height && width <= 16384 && height <= 16384 &&
           dib.width == width && dib.height == height &&
           dib.bits <= UINTPTR_MAX - size_t(width) * height * 4;
}

struct DibRect {
    uint32_t l, t, r, b;
    bool init(const umeshu_dxgi_surface_dc_params_t& p, const umeshu_dxmt_dib_t& dib) {
        *this = {0, 0, dib.width, dib.height};
        if (p.has_dirty_rect) {
            l = p.dirty_rect[0]; t = p.dirty_rect[1];
            r = p.dirty_rect[2]; b = p.dirty_rect[3];
        }
        return l <= r && r <= dib.width && t <= b && b <= dib.height;
    }
};

inline void copyDib(const umeshu_dxmt_dib_t& dib, void* pixels, uint32_t pitch,
                    bool acquire, DibRect area) {
    for (uint32_t y = area.t; y < area.b; ++y) {
        auto* guest = reinterpret_cast<uint8_t*>(dib.bits) + (size_t(y) * dib.width + area.l) * 4;
        auto* host = static_cast<uint8_t*>(pixels) + size_t(y) * pitch + area.l * 4;
        std::memcpy(acquire ? guest : host, acquire ? host : guest, (area.r - area.l) * 4);
    }
}

} // namespace umeshu::dxmt_native
