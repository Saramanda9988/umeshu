#pragma once
#include "umeshu_dxmt_abi.h"
#include "../../umeshu-guest/include/umeshu_guest_bridge.hpp"
#include <cstring>

namespace umeshu::dxmt_native {

inline bool validDib(const umeshu_dxmt_dib_t& dib, uint32_t width, uint32_t height) {
    return dib.bits && width && height && width <= 16384 && height <= 16384 &&
           dib.width == width && dib.height == height &&
           dib.bits <= UINTPTR_MAX - size_t(width) * height * 4;
}

inline bool resolveDibBits(
    const umeshu::guest::BridgeContext& ctx,
    const umeshu_dxmt_dib_t& dib,
    uint32_t width,
    uint32_t height,
    bool write_access,
    uint8_t** out_host)
{
    if (!out_host || !dib.bits || !width || !height || width > 16384u || height > 16384u ||
        dib.width != width || dib.height != height) {
        return false;
    }
    const uint64_t bytes = uint64_t(width) * height * 4u;
    void* host = nullptr;
    if (!umeshu::guest::decodeGuestSpan(ctx, dib.bits, bytes, write_access, &host)) {
        return false;
    }
    *out_host = static_cast<uint8_t*>(host);
    return true;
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

inline void copyDibHost(uint8_t* dib_host, uint32_t dib_width, void* pixels, uint32_t pitch,
                        bool acquire, DibRect area) {
    for (uint32_t y = area.t; y < area.b; ++y) {
        auto* guest = dib_host + (size_t(y) * dib_width + area.l) * 4;
        auto* host = static_cast<uint8_t*>(pixels) + size_t(y) * pitch + area.l * 4;
        std::memcpy(acquire ? guest : host, acquire ? host : guest, (area.r - area.l) * 4);
    }
}

inline void copyDib(const umeshu_dxmt_dib_t& dib, void* pixels, uint32_t pitch,
                    bool acquire, DibRect area) {
    copyDibHost(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(dib.bits)),
                dib.width, pixels, pitch, acquire, area);
}

} // namespace umeshu::dxmt_native
