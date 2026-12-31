#pragma once

#include <array>
#include <type_traits>
#include <cstring>
#include <unordered_map>

namespace umeshu::dxvk_native {

template<typename Status, typename Device>
HRESULT nativeClipState(Device* dev, umeshu_d3d_clip_params_t& p) {
    Status status{};
    switch (p.op) {
        case UMESHU_SET_CLIP_PLANE: return dev->lpVtbl->SetClipPlane(dev, p.index, p.plane);
        case UMESHU_GET_CLIP_PLANE: return dev->lpVtbl->GetClipPlane(dev, p.index, p.plane);
        case UMESHU_SET_CLIP_STATUS:
            status = {p.status[0], p.status[1]};
            return dev->lpVtbl->SetClipStatus(dev, &status);
        case UMESHU_GET_CLIP_STATUS: {
            HRESULT hr = dev->lpVtbl->GetClipStatus(dev, &status);
            p.status[0] = status.ClipUnion;
            p.status[1] = status.ClipIntersection;
            return hr;
        }
        default: return UMESHU_D3DERR_INVALIDCALL;
    }
}

struct MockClipState {
    float planes[6][4]{};
    uint32_t clip_union = 0, clip_intersection = 0;
    HRESULT apply(umeshu_d3d_clip_params_t& p) {
        auto& plane = planes[p.index < 6 ? p.index : 5];
        switch (p.op) {
            case UMESHU_SET_CLIP_PLANE: std::memcpy(plane, p.plane, sizeof(plane)); break;
            case UMESHU_GET_CLIP_PLANE: std::memcpy(p.plane, plane, sizeof(plane)); break;
            case UMESHU_SET_CLIP_STATUS:
                clip_union = p.status[0];
                clip_intersection = p.status[1];
                break;
            case UMESHU_GET_CLIP_STATUS:
                p.status[0] = clip_union;
                p.status[1] = clip_intersection;
                break;
            default: return UMESHU_D3DERR_INVALIDCALL;
        }
        return S_OK;
    }
};

template<typename Device, typename Gamma>
HRESULT nativeColorState(Device* dev, umeshu_d3d_color_params_t& p) {
    PALETTEENTRY palette[256];
    Gamma gamma;
    static_assert(sizeof(palette) == sizeof(p.data.palette) && sizeof(gamma) == sizeof(p.data.gamma));
    switch (p.op) {
        case UMESHU_SET_CURRENT_PALETTE: return dev->lpVtbl->SetCurrentTexturePalette(dev, p.index);
        case UMESHU_GET_CURRENT_PALETTE: return dev->lpVtbl->GetCurrentTexturePalette(dev, &p.index);
        case UMESHU_SET_PALETTE:
            std::memcpy(palette, p.data.palette, sizeof(palette));
            return dev->lpVtbl->SetPaletteEntries(dev, p.index, palette);
        case UMESHU_GET_PALETTE: {
            HRESULT hr = dev->lpVtbl->GetPaletteEntries(dev, p.index, palette);
            if (SUCCEEDED(hr)) std::memcpy(p.data.palette, palette, sizeof(palette));
            return hr;
        }
        case UMESHU_SET_GAMMA:
            std::memcpy(&gamma, p.data.gamma, sizeof(gamma));
            if constexpr (std::is_invocable_v<decltype(dev->lpVtbl->SetGammaRamp), Device*, UINT, DWORD, Gamma*>)
                dev->lpVtbl->SetGammaRamp(dev, p.index, p.flags, &gamma);
            else dev->lpVtbl->SetGammaRamp(dev, p.flags, &gamma);
            return S_OK;
        case UMESHU_GET_GAMMA:
            std::memset(&gamma, 0, sizeof(gamma));
            if constexpr (std::is_invocable_v<decltype(dev->lpVtbl->GetGammaRamp), Device*, UINT, Gamma*>)
                dev->lpVtbl->GetGammaRamp(dev, p.index, &gamma);
            else dev->lpVtbl->GetGammaRamp(dev, &gamma);
            std::memcpy(p.data.gamma, &gamma, sizeof(gamma));
            return S_OK;
        default: return UMESHU_D3DERR_INVALIDCALL;
    }
}

struct MockColorState {
    std::unordered_map<uint32_t, std::array<PALETTEENTRY, 256>> palettes;
    uint32_t current = 0;
    uint16_t gamma[3][256];

    MockColorState() {
        for (auto& channel : gamma)
            for (unsigned i = 0; i < 256; ++i) channel[i] = uint16_t(i * 257);
    }

    HRESULT apply(umeshu_d3d_color_params_t& p) {
        switch (p.op) {
            case UMESHU_SET_CURRENT_PALETTE: current = p.index; break;
            case UMESHU_GET_CURRENT_PALETTE: p.index = current; break;
            case UMESHU_SET_PALETTE:
                std::memcpy(palettes[p.index].data(), p.data.palette, sizeof(p.data.palette));
                break;
            case UMESHU_GET_PALETTE: {
                auto it = palettes.find(p.index);
                if (it == palettes.end()) return UMESHU_D3DERR_INVALIDCALL;
                std::memcpy(p.data.palette, it->second.data(), sizeof(p.data.palette));
                break;
            }
            case UMESHU_SET_GAMMA: std::memcpy(gamma, p.data.gamma, sizeof(gamma)); break;
            case UMESHU_GET_GAMMA: std::memcpy(p.data.gamma, gamma, sizeof(gamma)); break;
            default: return UMESHU_D3DERR_INVALIDCALL;
        }
        return S_OK;
    }
};

} // namespace umeshu::dxvk_native
