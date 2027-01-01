// Host-only loader fixture. No graphics results come from this library.
#include "metal_wsi.hpp"
#include <cassert>
#include <cstdint>
#include <cstdlib>

#if __has_include("../../../upstream/wine/dlls/winemac.drv/umeshu_macdrv_metal.h")
#include <cstddef>
#include <type_traits>
#define umeshu_macdrv_metal_api_v1 WineMetalApi
#define umeshu_macdrv_metal_v1 wine_metal_declaration
#include "../../../upstream/wine/dlls/winemac.drv/umeshu_macdrv_metal.h"
#undef umeshu_macdrv_metal_v1
#undef umeshu_macdrv_metal_api_v1
using DxmtMetalApi = umeshu_macdrv_metal_api_v1;
static_assert(sizeof(WineMetalApi) == sizeof(DxmtMetalApi));
#define CHECK_FIELD(field) \
    static_assert(offsetof(WineMetalApi, field) == offsetof(DxmtMetalApi, field)); \
    static_assert(std::is_same_v<decltype(WineMetalApi::field), decltype(DxmtMetalApi::field)>)
CHECK_FIELD(version);
CHECK_FIELD(struct_size);
CHECK_FIELD(acquire_surface);
CHECK_FIELD(release_surface);
CHECK_FIELD(get_metal_layer);
CHECK_FIELD(resize_surface);
CHECK_FIELD(get_client_size);
#undef CHECK_FIELD
#endif

namespace {
DxmtUmeshuWsiCallbacks table{};
int surface, layer;
unsigned references;
void* acquire(void* hwnd, void* device, void** out) {
    assert(hwnd == reinterpret_cast<void*>(42) && device);
    ++references;
    *out = nullptr; // exercise the separate layer getter
    return &surface;
}
void release(void* token) {
    assert(token == &surface && references == 1);
    --references;
}
void* getLayer(void* token) { return token == &surface ? &layer : nullptr; }
unsigned resizes;
int resize(void* token, uint32_t w, uint32_t h) {
    assert(token == &surface && w == 640 && h == 480);
    ++resizes;
    return 0;
}
int size(void* hwnd, uint32_t* w, uint32_t* h) {
    *w = 320;
    *h = 200;
    return hwnd == reinterpret_cast<void*>(42) ? 0 : -1;
}
}

extern "C" {
extern const umeshu_macdrv_metal_api_v1 umeshu_macdrv_metal_v1 = {
    1, sizeof(umeshu_macdrv_metal_api_v1), acquire, release, getLayer, resize, size
};
void dxmt_umeshu_wsi_set_callbacks(const DxmtUmeshuWsiCallbacks* cb) {
    assert(cb && cb->version == 1 && cb->struct_size == sizeof(*cb));
    table = *cb;
}
int32_t CreateDXGIFactory1(const void*, void**) { return -1; }
int32_t D3D11CreateDevice(void*, unsigned, void*, unsigned, const unsigned*, unsigned, unsigned,
                          void**, unsigned*, void**) { return -1; }
int32_t D3D11CreateDeviceAndSwapChain(void*, unsigned, void*, unsigned, const unsigned*, unsigned,
                                      unsigned, const void*, void**, void**, unsigned*, void**) { return -1; }
void* Direct3DCreate8(unsigned) { return nullptr; }
void* Direct3DCreate9(unsigned) { return nullptr; }
int32_t Direct3DCreate9Ex(unsigned, void**) { return -1; }
int32_t D3D10CoreCreateDevice(void* factory, void* adapter, unsigned flags, unsigned level, void** device) {
    assert(factory && adapter && factory != adapter && flags == 4);
    assert(level == 0xa100 && device && !*device);
    assert(table.is_window && table.is_window(42) && !table.is_window(43));
    uint32_t w = 0, h = 0, hz = 0;
    table.get_display_mode(&w, &h, &hz);
    assert(w && h && hz);
    table.get_window_size(42, &w, &h);
    assert(w == 320 && h == 200);
    void* output = nullptr;
    void* token = table.create_metal_surface(42, device, &output);
    assert(token && output == &layer && references == 1);
    table.resize_window(42, 640, 480);
    table.destroy_metal_surface(token);
    assert(resizes == 1 && !references);
    setenv("UMESHU_MACOS_PRESENT", "host", 1);
    setenv("UMESHU_HOST_SOCKET", "/tmp/umeshu-dxmt-fixture-host.sock", 1);
    output = &layer;
    assert(!table.create_metal_surface(42, device, &output) && !output && !references);
    assert(table.is_window(42));
    unsetenv("UMESHU_MACOS_PRESENT");
    unsetenv("UMESHU_HOST_SOCKET");
    return -1234; // a distinct HRESULT propagated by the bridge
}
}
