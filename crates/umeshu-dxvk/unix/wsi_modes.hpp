#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace umeshu::dxvk_native {

// One virtual monitor, shared by DXGI and D3D9. The most recent mode
// change wins. Protected by the same lock as the windowed client sizes.
class FullscreenModes {
    struct Mode {
        uint64_t hwnd;
        uint32_t width, height, refresh;
    };
    std::vector<Mode> modes;

public:
    void set(uint64_t hwnd, uint32_t width, uint32_t height, uint32_t refresh) {
        auto it = std::find_if(modes.begin(), modes.end(), [hwnd](const Mode& m) { return m.hwnd == hwnd; });
        if (it != modes.end()) modes.erase(it);
        if (hwnd && width && height) modes.push_back({hwnd, width, height, refresh ? refresh : 60000u});
    }

    const Mode* current() const { return modes.empty() ? nullptr : &modes.back(); }

    const Mode* find(uint64_t hwnd) const {
        for (const auto& mode : modes)
            if (mode.hwnd == hwnd) return &mode;
        return nullptr;
    }
};

} // namespace umeshu::dxvk_native
