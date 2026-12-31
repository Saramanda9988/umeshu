#pragma once
#include "backend_iface.hpp"
#include "umeshu_dxmt_d3d11_defs.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <strings.h>

namespace umeshu::dxmt_native {

struct ColorLayout {
    std::vector<umeshu_d3d11_input_element_desc_t> elements;
};

struct ColorInput {
    uint32_t position = 0, color = UINT32_MAX;
    bool packed = false;

    ColorInput(const ColorLayout* layout, uint32_t stride) {
        if (!layout) {
            if (stride >= 28) color = stride >= 32 ? 16 : 12;
            return;
        }
        uint32_t next = 0;
        for (const auto& e : layout->elements) {
            if (e.input_slot || e.semantic_index) continue;
            const uint32_t offset = e.aligned_byte_offset == UINT32_MAX ? next : e.aligned_byte_offset;
            uint32_t bytes;
            switch (e.format) {
                case UMESHU_DXGI_FORMAT_R32G32_FLOAT: bytes = 8; break;
                case UMESHU_DXGI_FORMAT_R32G32B32_FLOAT: bytes = 12; break;
                case UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT: bytes = 16; break;
                case UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM: bytes = 4; break;
                default: continue;
            }
            if (offset > stride || bytes > stride - offset) continue;
            next = offset + bytes;
            if (!strncasecmp(e.semantic_name, "POSITION", 9) && bytes >= 8) position = offset;
            if (!strncasecmp(e.semantic_name, "COLOR", 6) && (bytes == 16 || bytes == 4)) {
                color = offset;
                packed = bytes == 4;
            }
        }
    }
};

inline uint8_t floatToUnorm8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(std::lround(v * 255.0f));
}

inline float edgeFunc(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

template<typename Viewport>
void colorTriangle(TriangleBatch& batch, ColorTexture* rt, const Viewport& vp,
                   const ColorInput& input, const uint8_t* const vertices[3]) {
    struct Vert { float x, y, r, g, b, a; };
    Vert v[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        std::memcpy(&v[i].x, vertices[i] + input.position, 8);
        if (input.color == UINT32_MAX) {
            v[i].r = v[i].a = 1;
        } else if (input.packed) {
            const uint8_t* c = vertices[i] + input.color;
            v[i].r = c[0] / 255.f; v[i].g = c[1] / 255.f;
            v[i].b = c[2] / 255.f; v[i].a = c[3] / 255.f;
        } else {
            std::memcpy(&v[i].r, vertices[i] + input.color, 16);
        }
    }

    const float vp_w = vp.width > 0.0f ? vp.width : static_cast<float>(rt->desc.width);
    const float vp_h = vp.height > 0.0f ? vp.height : static_cast<float>(rt->desc.height);
    const float vp_x = vp.top_left_x;
    const float vp_y = vp.top_left_y;

    float sx[3], sy[3];
    for (int i = 0; i < 3; i++) {
        sx[i] = vp_x + (v[i].x * 0.5f + 0.5f) * vp_w;
        sy[i] = vp_y + (0.5f - v[i].y * 0.5f) * vp_h;
        if (!(std::fabs(sx[i]) < 1e9f && std::fabs(sy[i]) < 1e9f)) return;
    }

    if (batch.renderer) {
        for (int i = 0; i < 3; ++i)
            batch.vertices.push_back({sx[i], sy[i], v[i].r, v[i].g, v[i].b, v[i].a});
        return;
    }

    float area = edgeFunc(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
    if (std::fabs(area) < 1e-6f) {
        return;
    }
    const bool flip = area < 0.0f;
    if (flip) {
        area = -area;
    }

    const int min_x = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]}))));
    const int max_x = std::min(static_cast<int>(rt->desc.width) - 1,
                               static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
    const int min_y = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]}))));
    const int max_y = std::min(static_cast<int>(rt->desc.height) - 1,
                               static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));

    const bool bgra = rt->desc.format == UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM;
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            float w0 = edgeFunc(sx[1], sy[1], sx[2], sy[2], px, py);
            float w1 = edgeFunc(sx[2], sy[2], sx[0], sy[0], px, py);
            float w2 = edgeFunc(sx[0], sy[0], sx[1], sy[1], px, py);
            if (flip) {
                w0 = -w0; w1 = -w1; w2 = -w2;
            }
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                const float inv = 1.0f / area;
                const float l0 = w0 * inv;
                const float l1 = w1 * inv;
                const float l2 = w2 * inv;
                const uint8_t r = floatToUnorm8(l0 * v[0].r + l1 * v[1].r + l2 * v[2].r);
                const uint8_t g = floatToUnorm8(l0 * v[0].g + l1 * v[1].g + l2 * v[2].g);
                const uint8_t b = floatToUnorm8(l0 * v[0].b + l1 * v[1].b + l2 * v[2].b);
                const uint8_t a = floatToUnorm8(l0 * v[0].a + l1 * v[1].a + l2 * v[2].a);
                uint8_t* dst = rt->pixels.data() + static_cast<size_t>(y) * rt->row_pitch + static_cast<size_t>(x) * 4u;
                if (bgra) {
                    dst[0] = b; dst[1] = g; dst[2] = r; dst[3] = a;
                } else {
                    dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
                }
            }
        }
    }
}

template<typename Buffer, typename Pipeline, typename Viewport>
HRESULT drawColors(Renderer* renderer, ColorTexture* rt, const Pipeline& state,
                   const Viewport& vp, const umeshu_d3d11_ctx_draw_params_t& p, bool indexed) {
    if (!rt || rt->row_pitch != uint64_t(rt->desc.width) * 4 || rt->dc_outstanding)
        return E_INVALIDARG;
    const auto& vb = static_cast<Buffer*>(state.vb[0]->ptr)->data;
    const auto* ib = indexed && state.ib ? static_cast<Buffer*>(state.ib->ptr) : nullptr;
    if (indexed && !ib) return E_INVALIDARG;
    const uint32_t stride = state.vb_stride[0];
    const uint32_t step = state.ib_format == UMESHU_DXGI_FORMAT_R16_UINT ? 2 : 4;
    if (stride < 8 || state.vb_offset[0] > vb.size()) return E_INVALIDARG;
    const size_t available = (vb.size() - state.vb_offset[0]) / stride;
    const ColorInput input(state.input_layout ? static_cast<ColorLayout*>(state.input_layout->ptr) : nullptr, stride);
    TriangleBatch batch(renderer);
    for (uint64_t i = 0; i + 2 < p.count; i += 3) {
        const uint8_t* vertices[3];
        for (unsigned k = 0; k < 3; ++k) {
            int64_t index = p.start_location + i + k;
            if (ib) {
                const size_t offset = state.ib_offset + index * step;
                if (offset + step > ib->data.size()) return E_INVALIDARG;
                uint32_t element = 0;
                std::memcpy(&element, ib->data.data() + offset, step);
                index = int64_t(element) + p.base_vertex_location;
            }
            if (index < 0 || uint64_t(index) >= available) return E_INVALIDARG;
            vertices[k] = vb.data() + state.vb_offset[0] + index * stride;
        }
        colorTriangle(batch, rt, vp, input, vertices);
    }
    batch.submit(target(*rt));
    return S_OK;
}

} // namespace umeshu::dxmt_native
