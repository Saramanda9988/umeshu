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

struct RenderTarget {
    uint8_t* data;
    size_t bytes;
    uint32_t width, height, pitch;
    bool bgra;
};

template<typename Texture>
RenderTarget target(Texture& t, uint32_t pitch, bool bgra) {
    return {t.pixels.data(), t.pixels.size(), t.desc.width, t.desc.height, pitch, bgra};
}

inline RenderTarget target(ColorTexture& t) {
    return target(t, t.row_pitch, t.desc.format == 87 /* DXGI_FORMAT_B8G8R8A8_UNORM */);
}

struct ColorVertex {
    float sx, sy;
    float r, g, b, a;
};

// The state tracker decodes vertices, fixed-function transforms and resource
// bindings. A renderer receives screen-space vertices and linear RGBA colors.
// CPU-visible mirrors are coherent again when the command returns.
class Renderer {
public:
    virtual ~Renderer() = default;
    virtual const char* name() const = 0;
    virtual void clear(RenderTarget dst, const float* rgba, uint32_t x, uint32_t y,
                       uint32_t width, uint32_t height) = 0;
    virtual void draw(RenderTarget dst, const ColorVertex* vertices, size_t count) = 0;
    virtual void copy(RenderTarget dst, RenderTarget src) = 0;
    virtual void present(RenderTarget src, uint64_t hwnd, std::shared_ptr<void>& owner) = 0;
};

struct TriangleBatch {
    Renderer* renderer;
    std::vector<ColorVertex> vertices;
    explicit TriangleBatch(Renderer* r) : renderer(r) {}
    void submit(RenderTarget dst) {
        if (!vertices.empty()) renderer->draw(dst, vertices.data(), vertices.size());
    }
};

} // namespace umeshu::dxmt_native
