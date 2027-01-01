#pragma once

#include "umeshu_dxmt_abi.h"
#include <memory>
#include <vector>

namespace umeshu::dxmt_native {

// D3D10 and D3D11 views of a swap chain share the same pixel storage.
struct ColorTexture {
    bool dc_outstanding = false;
    umeshu_d3d11_texture2d_desc_t desc{};
    uint32_t row_pitch = 0;
    std::vector<uint8_t> pixels;
};

} // namespace umeshu::dxmt_native
