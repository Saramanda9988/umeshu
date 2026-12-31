/*
 * End-to-end host test exercising the REAL COM proxy DLL code
 * (dxgi_proxy.c + d3d11_proxy.c + proxy_common.c) over the ARM64 Unix
 * dispatcher (unix_dispatch.cpp + handle_table.hpp + backend_mock.cpp).
 *
 * Coverage:
 *   - CreateDXGIFactory1 + EnumAdapters1 + GetDesc1 + EnumOutputs
 *   - D3D11CreateDeviceAndSwapChain
 *   - Dynamic vertex buffer + Map/Unmap (forced bounce buffer path!)
 *   - Vertex/Pixel shader + InputLayout + Rasterizer/Blend/Depth/Sampler states
 *   - Backbuffer GetBuffer + CreateRenderTargetView + ClearRenderTargetView
 *   - Draw triangle + CopyResource to staging texture + Map(READ) + pixel
 *     checksum & center/corner pixel verification
 *   - Event Query Begin/End/GetData
 *   - Deferred context + CommandList Finish/Execute
 *   - Present + ResizeBuffers + second frame
 *   - Reverse-order COM Release + zero-leak handle table check
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include "proxy_common.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct TriangleVertex {
    float x, y, z;
    float r, g, b, a;
} TriangleVertex;

static uint32_t fnv1a_32(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

_Static_assert(sizeof(UmeshuID3D11Device1Vtbl) == 50 * sizeof(void*), "Device1 slots");
_Static_assert(offsetof(UmeshuID3D11Device1Vtbl, GetImmediateContext1) == sizeof(UmeshuID3D11DeviceVtbl), "Device1 prefix");
_Static_assert(offsetof(UmeshuID3D11Device1Vtbl, CreateDeviceContextState) == 47 * sizeof(void*), "CreateDeviceContextState");
_Static_assert(sizeof(UmeshuID3D11DeviceContext1Vtbl) == 134 * sizeof(void*), "Context1 slots");
_Static_assert(offsetof(UmeshuID3D11DeviceContext1Vtbl, SwapDeviceContextState) == 131 * sizeof(void*), "SwapDeviceContextState");
_Static_assert(sizeof(UmeshuIDXGISurfaceVtbl) == 11 * sizeof(void*), "Surface slots");
_Static_assert(sizeof(UmeshuIDXGISurface1Vtbl) == 13 * sizeof(void*), "Surface1 slots");
_Static_assert(offsetof(UmeshuIDXGISurface1Vtbl, GetDesc) == 8 * sizeof(void*), "surface desc");
_Static_assert(offsetof(UmeshuIDXGISurface1Vtbl, GetDC) == 11 * sizeof(void*), "surface DC");
_Static_assert(sizeof(UMESHU_DXGI_SURFACE_DESC) == 20, "DXGI surface desc");
_Static_assert(offsetof(UMESHU_DXGI_MAPPED_RECT, pBits) == sizeof(void*), "mapped bits");

static int32_t check_present1(void* params) {
    umeshu_dxgi_swapchain_present_params_t* p = params;
    assert(p->hdr.opcode == UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT && p->present1);
    assert(p->dirty_count == 2 && p->dirty[0].left == 1 && p->dirty[1].bottom == 39);
    assert(p->has_scroll && p->scroll.right == 20 && p->scroll_x == -1 && p->scroll_y == 2);
    return umeshu_dxmt_native_dispatch(params);
}

static void test_direct2d_interop(UmeshuID3D11Device* device, UmeshuIDXGISwapChain* swapchain) {
    umeshu_dxmt_call_header_t truncated = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_DXGI_SURFACE_MAP, &truncated, sizeof(truncated)) == E_INVALIDARG);
    UmeshuIDXGISurface1* back = NULL;
    assert(swapchain->lpVtbl->GetBuffer(swapchain, 0, &UMESHU_IID_IDXGISurface1, (void**)&back) == S_OK);
    UMESHU_DXGI_SURFACE_DESC desc;
    assert(back->lpVtbl->GetDesc(back, &desc) == S_OK);
    assert(desc.Width && desc.Height && desc.SampleDesc.Count == 1);
    UmeshuIDXGIDevice1* dxgi = NULL;
    assert(back->lpVtbl->GetDevice(back, &UMESHU_IID_IDXGIDevice, (void**)&dxgi) == S_OK);
    UmeshuID3D11Device1* dev = NULL;
    assert(dxgi->lpVtbl->QueryInterface(dxgi, &UMESHU_IID_ID3D11Device1, (void**)&dev) == S_OK);
    assert(dev == device);
    dxgi->lpVtbl->Release(dxgi);
    UmeshuIUnknown* parent = NULL;
    assert(back->lpVtbl->GetParent(back, &UMESHU_IID_IUnknown, (void**)&parent) == S_OK);
    assert((void*)parent == (void*)device);
    parent->lpVtbl->Release(parent);
    UmeshuID3D11Texture2D* tex = NULL;
    assert(back->lpVtbl->QueryInterface(back, &UMESHU_IID_ID3D11Texture2D, (void**)&tex) == S_OK);
    UmeshuIDXGISurface* surface = NULL;
    assert(tex->lpVtbl->QueryInterface(tex, &UMESHU_IID_IDXGISurface, (void**)&surface) == S_OK);
    assert(surface == back);
    UmeshuIUnknown* identity = NULL;
    assert(surface->lpVtbl->QueryInterface(surface, &UMESHU_IID_IUnknown, (void**)&identity) == S_OK);
    assert((void*)identity == (void*)tex);
    identity->lpVtbl->Release(identity);
    tex->lpVtbl->Release(tex);
    surface->lpVtbl->Release(surface);
    HDC dc = NULL;
    assert(back->lpVtbl->GetDC(back, FALSE, &dc) == DXGI_ERROR_INVALID_CALL && !dc);
    assert(back->lpVtbl->Release(back) == 0);

    UINT level = UMESHU_D3D_FEATURE_LEVEL_10_0, chosen = 0;
    UmeshuID3DDeviceContextState *state = NULL, *previous = NULL;
    assert(dev->lpVtbl->CreateDeviceContextState(dev, 0, &level, 1, UMESHU_D3D11_SDK_VERSION,
        &UMESHU_IID_ID3D11Device1, &chosen, &state) == S_OK);
    assert(chosen == level && state);
    UmeshuID3D11DeviceContext1* ctx = NULL;
    dev->lpVtbl->GetImmediateContext1(dev, &ctx);
    assert(ctx);
    UmeshuID3D11DeviceContext1* same = NULL;
    assert(ctx->lpVtbl->QueryInterface(ctx, &UMESHU_IID_ID3D11DeviceContext1, (void**)&same) == S_OK && same == ctx);
    same->lpVtbl->Release(same);
    UMESHU_D3D11_VIEWPORT viewport = {0, 0, 55, 44, 0, 1};
    ctx->lpVtbl->RSSetViewports(ctx, 1, &viewport);
    ctx->lpVtbl->SwapDeviceContextState(ctx, state, &previous);
    assert(previous);
    typedef void (UMESHU_STDCALL *GetViewports)(UmeshuID3D11DeviceContext*, UINT*, UMESHU_D3D11_VIEWPORT*);
    GetViewports get_viewports = (GetViewports)ctx->lpVtbl->_reserved_getters[87 - 64];
    UINT count = 1;
    get_viewports(ctx, &count, NULL);
    assert(count == 0);
    UmeshuID3DDeviceContextState* returned = NULL;
    ctx->lpVtbl->SwapDeviceContextState(ctx, previous, &returned);
    assert(returned == state);
    returned->lpVtbl->Release(returned);
    count = 1;
    UMESHU_D3D11_VIEWPORT restored;
    get_viewports(ctx, &count, &restored);
    assert(count == 1 && restored.Width == 55 && restored.Height == 44);
    previous->lpVtbl->Release(previous);
    state->lpVtbl->Release(state);
    ctx->lpVtbl->Release(ctx);
    assert(dev->lpVtbl->CreateDeferredContext1(dev, 0, &ctx) == S_OK && ctx);
    ctx->lpVtbl->Release(ctx);
    void* unsupported = device;
    assert(dev->lpVtbl->CreateBlendState1(dev, NULL, &unsupported) == E_NOTIMPL && !unsupported);

    UMESHU_D3D11_TEXTURE2D_DESC td = {0};
    td.Width = 128;
    td.Height = 32;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage = UMESHU_D3D11_USAGE_STAGING;
    td.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ | UMESHU_D3D11_CPU_ACCESS_WRITE;
    assert(dev->lpVtbl->CreateTexture2D(dev, &td, NULL, &tex) == S_OK);
    assert(tex->lpVtbl->QueryInterface(tex, &UMESHU_IID_IDXGISurface1, (void**)&surface) == S_OK);
    const umeshu_dxmt_handle_t handle = umeshu_proxy_get_handle(tex, UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
    assert(tex->lpVtbl->Release(tex) == 1);
    UMESHU_DXGI_MAPPED_RECT mapped, duplicate;
    assert(surface->lpVtbl->Map(surface, &mapped, 0) == DXGI_ERROR_INVALID_CALL);
    assert(surface->lpVtbl->Map(surface, &mapped, UMESHU_DXGI_MAP_WRITE) == S_OK);
    assert(mapped.Pitch == 512 && mapped.pBits);
    assert(surface->lpVtbl->Map(surface, &duplicate, UMESHU_DXGI_MAP_READ) == DXGI_ERROR_INVALID_CALL);
    memset(mapped.pBits, 0x61, mapped.Pitch * td.Height);
    assert(surface->lpVtbl->Unmap(surface) == S_OK);
    assert(surface->lpVtbl->Unmap(surface) == DXGI_ERROR_INVALID_CALL);
    umeshu_bounce_release_for_resource(handle);
    assert(surface->lpVtbl->Map(surface, &mapped, UMESHU_DXGI_MAP_READ) == S_OK);
    assert(mapped.pBits[0] == 0x61 && mapped.pBits[mapped.Pitch * td.Height - 1] == 0x61);
    assert(surface->lpVtbl->Unmap(surface) == S_OK);
    assert(surface->lpVtbl->Release(surface) == 0);

    td.Usage = UMESHU_D3D11_USAGE_DEFAULT;
    td.CPUAccessFlags = 0;
    td.BindFlags = UMESHU_D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = UMESHU_D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    assert(dev->lpVtbl->CreateTexture2D(dev, &td, NULL, &tex) == S_OK);
    assert(tex->lpVtbl->QueryInterface(tex, &UMESHU_IID_IDXGISurface1, (void**)&surface) == S_OK);
    assert(surface->lpVtbl->GetDC(surface, TRUE, &dc) == S_OK && dc);
    ((uint32_t*)dc)[0] = ((uint32_t*)dc)[10] = 0xff123456u;
    assert(surface->lpVtbl->GetDC(surface, TRUE, &dc) == DXGI_ERROR_INVALID_CALL && !dc);
    RECT dirty = {0, 0, 10, 10};
    assert(surface->lpVtbl->ReleaseDC(surface, &dirty) == S_OK);
    assert(surface->lpVtbl->ReleaseDC(surface, NULL) == DXGI_ERROR_INVALID_CALL);
    assert(surface->lpVtbl->GetDC(surface, FALSE, &dc) == S_OK);
    assert(((uint32_t*)dc)[0] == 0xff123456u && ((uint32_t*)dc)[10] == 0);
    assert(surface->lpVtbl->ReleaseDC(surface, NULL) == S_OK);
    surface->lpVtbl->Release(surface);
    tex->lpVtbl->Release(tex);
    td.MiscFlags = 0;
    td.MipLevels = 2;
    assert(dev->lpVtbl->CreateTexture2D(dev, &td, NULL, &tex) == S_OK);
    assert(tex->lpVtbl->QueryInterface(tex, &UMESHU_IID_IDXGISurface, (void**)&surface) == E_NOINTERFACE && !surface);
    tex->lpVtbl->Release(tex);
    dev->lpVtbl->Release(dev);
}

#include "render_test.h"

int RENDER_TEST(void) {
    setenv("UMESHU_DXMT_NATIVE_BACKEND", TEST_BACKEND, 1);
    setenv("UMESHU_DXMT_FORCE_BOUNCE", "1", 1);
    umeshu_dxmt_stats_params_t before = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &before, sizeof(before)) == S_OK);

    /* 1. Ping backend info */
    umeshu_dxmt_ping_info_params_t ping;
    memset(&ping, 0, sizeof(ping));
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_PING_INFO, &ping, (uint32_t)sizeof(ping));
    assert(hr == S_OK);
    assert(ping.backend_type == TEST_BACKEND_ID);

    /* 2. DXGI factory + adapter + output enumeration */
    UmeshuIDXGIFactory1* factory = NULL;
    hr = CreateDXGIFactory1(&UMESHU_IID_IDXGIFactory1, (void**)&factory);
    assert(hr == S_OK && factory != NULL);

    UmeshuIDXGIAdapter1* adapter = NULL;
    hr = factory->lpVtbl->EnumAdapters1(factory, 0, &adapter);
    assert(hr == S_OK && adapter != NULL);

    UmeshuID3D11Device* core = NULL;
    const UINT level = UMESHU_D3D_FEATURE_LEVEL_11_0;
    assert(D3D11CoreCreateDevice(factory, adapter, 0, &level, 1, &core) == S_OK && core);
    assert(core->lpVtbl->GetFeatureLevel(core) == level);
    assert(core->lpVtbl->Release(core) == 0);

    UmeshuIDXGIAdapter1* missing = NULL;
    assert(factory->lpVtbl->EnumAdapters1(factory, 1, &missing) == DXGI_ERROR_NOT_FOUND);
    assert(missing == NULL);

    UMESHU_DXGI_ADAPTER_DESC1 adesc;
    memset(&adesc, 0, sizeof(adesc));
    hr = adapter->lpVtbl->GetDesc1(adapter, &adesc);
    assert(hr == S_OK && adesc.VendorId == (TEST_BACKEND_ID == UMESHU_DXMT_BACKEND_METAL_DIRECT ? 0x106bu : 0x5143u));

    UmeshuIDXGIOutput* output = NULL;
    hr = adapter->lpVtbl->EnumOutputs(adapter, 0, &output);
    assert(hr == S_OK && output != NULL);
    UMESHU_DXGI_OUTPUT_DESC odesc;
    assert(output->lpVtbl->GetDesc(output, &odesc) == S_OK);
    assert(odesc.DesktopCoordinates.right == 1280 && odesc.DesktopCoordinates.bottom == 720);
    assert(output->lpVtbl->Release(output) == 0);

    /* 3. Create D3D11 device + immediate context + swapchain */
    const UINT width = 64;
    const UINT height = 64;
    UMESHU_DXGI_SWAP_CHAIN_DESC scd;
    memset(&scd, 0, sizeof(scd));
    scd.BufferDesc.Width = width;
    scd.BufferDesc.Height = height;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferDesc.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.OutputWindow = (HWND)(uintptr_t)0x1234;
    scd.Windowed = TRUE;
    scd.SwapEffect = UMESHU_DXGI_SWAP_EFFECT_DISCARD;

    const UINT levels[] = { UMESHU_D3D_FEATURE_LEVEL_11_0, UMESHU_D3D_FEATURE_LEVEL_10_0 };
    UINT chosen_fl = 0;
    UmeshuIDXGISwapChain* swapchain = NULL;
    UmeshuID3D11Device* device = NULL;
    UmeshuID3D11DeviceContext* ctx = NULL;
    hr = D3D11CreateDeviceAndSwapChain(
        adapter, UMESHU_D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
        levels, 2, UMESHU_D3D11_SDK_VERSION,
        &scd, &swapchain, &device, &chosen_fl, &ctx);
    assert(hr == S_OK && swapchain && device && ctx);
    assert(chosen_fl == UMESHU_D3D_FEATURE_LEVEL_11_0);
    assert(device->lpVtbl->GetFeatureLevel(device) == UMESHU_D3D_FEATURE_LEVEL_11_0);

    /* Verify QueryInterface & AddRef/Release refcounting */
    UmeshuIUnknown* unk = NULL;
    assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_IUnknown, (void**)&unk) == S_OK);
    assert(unk->lpVtbl->Release(unk) == 3); /* device, immediate context and swapchain */

    test_direct2d_interop(device, swapchain);

    /* 4. Create dynamic vertex buffer and upload triangle via Map/Unmap bounce buffer */
    UMESHU_D3D11_BUFFER_DESC vbd;
    memset(&vbd, 0, sizeof(vbd));
    vbd.ByteWidth = (UINT)(sizeof(TriangleVertex) * 3);
    vbd.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = UMESHU_D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;

    UmeshuID3D11Buffer* vb = NULL;
    assert(device->lpVtbl->CreateBuffer(device, &vbd, NULL, &vb) == S_OK && vb != NULL);

    UMESHU_D3D11_MAPPED_SUBRESOURCE mapped_vb;
    assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)vb, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &mapped_vb) == S_OK);
    assert(mapped_vb.pData != NULL);
    const TriangleVertex verts[3] = {
        {  0.0f,  0.8f, 0.0f,  1.0f, 0.0f, 0.0f, 1.0f }, /* top: red */
        {  0.8f, -0.8f, 0.0f,  0.0f, 1.0f, 0.0f, 1.0f }, /* bottom-right: green */
        { -0.8f, -0.8f, 0.0f,  0.0f, 0.0f, 1.0f, 1.0f }, /* bottom-left: blue */
    };
    memcpy(mapped_vb.pData, verts, sizeof(verts));
    ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)vb, 0);

    /* 5. Create shaders, input layout, and pipeline states */
    const uint8_t dummy_vs[16] = { 'D','X','B','C', 1,2,3,4, 5,6,7,8, 9,10,11,12 };
    const uint8_t dummy_ps[16] = { 'D','X','B','C', 4,3,2,1, 8,7,6,5, 12,11,10,9 };
    UmeshuID3D11VertexShader* vs = NULL;
    UmeshuID3D11PixelShader* ps = NULL;
    assert(device->lpVtbl->CreateVertexShader(device, dummy_vs, sizeof(dummy_vs), NULL, &vs) == S_OK);
    assert(device->lpVtbl->CreatePixelShader(device, dummy_ps, sizeof(dummy_ps), NULL, &ps) == S_OK);

    const UMESHU_D3D11_INPUT_ELEMENT_DESC elems[2] = {
        { "POSITION", 0, UMESHU_DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, 0, 0 },
        { "COLOR",    0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, 0, 0 },
    };
    UmeshuID3D11InputLayout* layout = NULL;
    assert(device->lpVtbl->CreateInputLayout(device, elems, 2, dummy_vs, sizeof(dummy_vs), &layout) == S_OK);

    UMESHU_D3D11_RASTERIZER_DESC rdesc;
    memset(&rdesc, 0, sizeof(rdesc));
    rdesc.FillMode = 3; rdesc.CullMode = 1; rdesc.DepthClipEnable = TRUE;
    UmeshuID3D11RasterizerState* rs = NULL;
    assert(device->lpVtbl->CreateRasterizerState(device, &rdesc, &rs) == S_OK);

    UMESHU_D3D11_BLEND_DESC bdesc;
    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.RenderTarget[0].RenderTargetWriteMask = 0x0F;
    UmeshuID3D11BlendState* bs = NULL;
    assert(device->lpVtbl->CreateBlendState(device, &bdesc, &bs) == S_OK);

    /* 6. Backbuffer -> RTV -> Clear -> Draw triangle */
    UmeshuID3D11Texture2D* backbuffer = NULL;
    assert(swapchain->lpVtbl->GetBuffer(swapchain, 0, &UMESHU_IID_ID3D11Texture2D, (void**)&backbuffer) == S_OK);
    assert(backbuffer != NULL);

    UMESHU_D3D11_TEXTURE2D_DESC bb_desc;
    backbuffer->lpVtbl->GetDesc(backbuffer, &bb_desc);
    assert(bb_desc.Width == width && bb_desc.Height == height);

    UmeshuID3D11RenderTargetView* rtv = NULL;
    assert(device->lpVtbl->CreateRenderTargetView(device, (UmeshuID3D11Resource*)backbuffer, NULL, &rtv) == S_OK);

    const FLOAT clear_color[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, clear_color);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ctx->lpVtbl->OMSetBlendState(ctx, bs, NULL, 0xFFFFFFFFu);
    ctx->lpVtbl->RSSetState(ctx, rs);

    const UMESHU_D3D11_VIEWPORT vp = { 0.0f, 0.0f, (FLOAT)width, (FLOAT)height, 0.0f, 1.0f };
    ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
    ctx->lpVtbl->IASetInputLayout(ctx, layout);
    const UINT stride = sizeof(TriangleVertex);
    const UINT offset = 0;
    ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &offset);
    ctx->lpVtbl->IASetPrimitiveTopology(ctx, UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->lpVtbl->VSSetShader(ctx, vs, NULL, 0);
    ctx->lpVtbl->PSSetShader(ctx, ps, NULL, 0);
    ctx->lpVtbl->Draw(ctx, 3, 0);

    /* 7. Readback via staging texture + Map(READ) + pixel checksum */
    UMESHU_D3D11_TEXTURE2D_DESC st_desc;
    memset(&st_desc, 0, sizeof(st_desc));
    st_desc.Width = width;
    st_desc.Height = height;
    st_desc.MipLevels = 1;
    st_desc.ArraySize = 1;
    st_desc.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    st_desc.SampleDesc.Count = 1;
    st_desc.Usage = UMESHU_D3D11_USAGE_STAGING;
    st_desc.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;

    UmeshuID3D11Texture2D* staging = NULL;
    assert(device->lpVtbl->CreateTexture2D(device, &st_desc, NULL, &staging) == S_OK);
    ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)staging, (UmeshuID3D11Resource*)backbuffer);

    UMESHU_D3D11_MAPPED_SUBRESOURCE mapped_tex;
    assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)staging, 0, UMESHU_D3D11_MAP_READ, 0, &mapped_tex) == S_OK);
    assert(mapped_tex.pData != NULL && mapped_tex.RowPitch == width * 4u);

    const uint8_t* pixels = (const uint8_t*)mapped_tex.pData;
    /* Top-left corner (0,0) must equal clear color (~26, 51, 77, 255) */
    assert(pixels[0] >= 24 && pixels[0] <= 27);
    assert(pixels[1] >= 50 && pixels[1] <= 52);
    assert(pixels[2] >= 75 && pixels[2] <= 78);
    assert(pixels[3] == 255);

    /* Center pixel (32, 32) is inside the RGB triangle -> clearly differs from clear color */
    const uint8_t* center = pixels + (32u * mapped_tex.RowPitch) + (32u * 4u);
    const uint8_t center_rgba[4] = { center[0], center[1], center[2], center[3] };
    assert(center_rgba[0] > 70 && center_rgba[1] > 40 && center_rgba[2] > 40 && center_rgba[3] == 255);

#ifdef METAL_TEST
    const uint8_t corner_rgba[] = {pixels[0], pixels[1], pixels[2], pixels[3]};
#endif
    const uint32_t checksum = fnv1a_32(pixels, (size_t)mapped_tex.RowPitch * height);
    ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)staging, 0);

    /* 8. Event Query & Deferred Context CommandList */
    UMESHU_D3D11_QUERY_DESC qd = { UMESHU_D3D11_QUERY_EVENT, 0 };
    UmeshuID3D11Query* query = NULL;
    assert(device->lpVtbl->CreateQuery(device, &qd, &query) == S_OK);
    ctx->lpVtbl->End(ctx, query);
    BOOL query_done = FALSE;
    assert(ctx->lpVtbl->GetData(ctx, query, &query_done, sizeof(query_done), 0) == S_OK);
    assert(query_done == TRUE);

    UmeshuID3D11DeviceContext* def_ctx = NULL;
    assert(device->lpVtbl->CreateDeferredContext(device, 0, &def_ctx) == S_OK);
    def_ctx->lpVtbl->Draw(def_ctx, 3, 0);
    UmeshuID3D11CommandList* cmdlist = NULL;
    assert(def_ctx->lpVtbl->FinishCommandList(def_ctx, FALSE, &cmdlist) == S_OK && cmdlist != NULL);
    ctx->lpVtbl->ExecuteCommandList(ctx, cmdlist, FALSE);

    /* 9. Present + ResizeBuffers + second Present */
    assert(swapchain->lpVtbl->Present(swapchain, 0, 0) == S_OK);
    UINT present_cnt = 0;
    assert(swapchain->lpVtbl->GetLastPresentCount(swapchain, &present_cnt) == S_OK && present_cnt == 1);

    /* Release RTV & backbuffer before ResizeBuffers (required by D3D11) */
    assert(rtv->lpVtbl->Release(rtv) == 0);
    assert(backbuffer->lpVtbl->Release(backbuffer) == 0);

    assert(swapchain->lpVtbl->ResizeBuffers(swapchain, 2, 128, 96, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0) == S_OK);
    UMESHU_DXGI_SWAP_CHAIN_DESC scd_after;
    assert(swapchain->lpVtbl->GetDesc(swapchain, &scd_after) == S_OK);
    assert(scd_after.BufferDesc.Width == 128 && scd_after.BufferDesc.Height == 96);
    assert(swapchain->lpVtbl->Present(swapchain, 0, 0) == S_OK);

    /* 9b. Unity 2020.3+ DXGI 1.2 + D3D11 init & resource roundtrip */
    {
        /* Device -> QI(IDXGIDevice1) -> GetAdapter -> GetParent(IDXGIFactory2) */
        UmeshuIDXGIDevice1* dxgi_dev = NULL;
        assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_IDXGIDevice1, (void**)&dxgi_dev) == S_OK);
        assert(dxgi_dev != NULL);
        assert(dxgi_dev->lpVtbl->SetMaximumFrameLatency(dxgi_dev, 2) == S_OK);
        UINT lat = 0;
        assert(dxgi_dev->lpVtbl->GetMaximumFrameLatency(dxgi_dev, &lat) == S_OK && lat == 2);

        UmeshuIDXGIAdapter1* dev_adapter = NULL;
        assert(dxgi_dev->lpVtbl->GetAdapter(dxgi_dev, &dev_adapter) == S_OK && dev_adapter != NULL);

        UmeshuIDXGIFactory2* factory2 = NULL;
        assert(dev_adapter->lpVtbl->GetParent(dev_adapter, &UMESHU_IID_IDXGIFactory2, (void**)&factory2) == S_OK);
        assert(factory2 != NULL);
        assert(factory2->lpVtbl->IsWindowedStereoEnabled(factory2) == FALSE);

        /* Output display mode list & closest match */
        UmeshuIDXGIOutput* out0 = NULL;
        assert(dev_adapter->lpVtbl->EnumOutputs(dev_adapter, 0, &out0) == S_OK && out0 != NULL);
        UINT mode_count = 0;
        assert(out0->lpVtbl->GetDisplayModeList(out0, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0, &mode_count, NULL) == S_OK);
        assert(mode_count >= 1);
        UMESHU_DXGI_MODE_DESC modes[8];
        UINT cap = mode_count > 8 ? 8 : mode_count;
        assert(out0->lpVtbl->GetDisplayModeList(out0, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0, &cap, modes) == S_OK);
        assert(cap >= 1 && modes[0].Width > 0 && modes[0].Height > 0);
        UMESHU_DXGI_MODE_DESC req_mode, matched_mode;
        memset(&req_mode, 0, sizeof(req_mode));
        req_mode.Width = 1280; req_mode.Height = 720; req_mode.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        assert(out0->lpVtbl->FindClosestMatchingMode(out0, &req_mode, &matched_mode, device) == S_OK);
        assert(matched_mode.Width == 1280 && matched_mode.Height == 720);

        /* CreateSwapChainForHwnd passing IDXGIDevice1* (tests tear-off unwrap) */
        UMESHU_DXGI_SWAP_CHAIN_DESC1 scd1;
        memset(&scd1, 0, sizeof(scd1));
        scd1.Width = 128; scd1.Height = 128;
        scd1.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        scd1.SampleDesc.Count = 1;
        scd1.BufferUsage = UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd1.BufferCount = 2;
        scd1.SwapEffect = UMESHU_DXGI_SWAP_EFFECT_DISCARD;
        UmeshuIDXGISwapChain1* sc1 = NULL;
        assert(factory2->lpVtbl->CreateSwapChainForHwnd(
            factory2, dxgi_dev, (HWND)(uintptr_t)0x5678, &scd1, NULL, NULL, &sc1) == S_OK);
        assert(sc1 != NULL);
        UMESHU_DXGI_SWAP_CHAIN_DESC1 got_scd1;
        assert(sc1->lpVtbl->GetDesc1(sc1, &got_scd1) == S_OK);
        assert(got_scd1.Width == 128 && got_scd1.Height == 128);
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, NULL) == S_OK);
        RECT rects[] = {{1, 2, 20, 21}, {21, 25, 40, 39}};
        POINT delta = {-1, 2};
        UMESHU_DXGI_PRESENT_PARAMETERS args = {0};
        args.DirtyRectsCount = 2;
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == E_INVALIDARG);
        args.pDirtyRects = (const RECT*)(uintptr_t)(UINTPTR_MAX - 4);
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == E_INVALIDARG);
        args.pDirtyRects = rects;
        rects[0].right = 0;
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == E_INVALIDARG);
        rects[0].right = 20;
        args.DirtyRectsCount = UINT32_MAX;
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == E_INVALIDARG);
        args.DirtyRectsCount = 2;
        args.pScrollRect = rects;
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == E_INVALIDARG);
        args.pScrollOffset = &delta;
        umeshu_test_dispatch = check_present1;
        assert(sc1->lpVtbl->Present1(sc1, 0, 0, &args) == S_OK);
        umeshu_test_dispatch = NULL;
        UmeshuIDXGIOutput* cont_out = NULL;
        assert(sc1->lpVtbl->GetContainingOutput(sc1, &cont_out) == S_OK && cont_out != NULL);

        /* CheckFeatureSupport(FORMAT_SUPPORT) + CheckMultisampleQualityLevels */
        struct { UINT fmt; UINT sup; } feat_fmt = { UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0 };
        assert(device->lpVtbl->CheckFeatureSupport(device, 2u, &feat_fmt, sizeof(feat_fmt)) == S_OK);
        assert(feat_fmt.fmt == UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM && feat_fmt.sup != 0);
        UINT ms_q = 0;
        assert(device->lpVtbl->CheckMultisampleQualityLevels(device, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 4u, &ms_q) == S_OK);
        assert(ms_q >= 1u);

        /* Texture1D, Texture3D, UAV, ComputeShader, Multithread, DrawIndexedInstanced */
        UMESHU_D3D11_TEXTURE1D_DESC t1d;
        memset(&t1d, 0, sizeof(t1d));
        t1d.Width = 16; t1d.MipLevels = 1; t1d.ArraySize = 1;
        t1d.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM; t1d.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        UmeshuID3D11Texture1D* tex1d = NULL;
        assert(device->lpVtbl->CreateTexture1D(device, &t1d, NULL, (void**)&tex1d) == S_OK && tex1d != NULL);
        UINT dim = 0;
        tex1d->lpVtbl->GetType(tex1d, &dim);
        assert(dim == UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE1D);

        UMESHU_D3D11_TEXTURE3D_DESC t3d;
        memset(&t3d, 0, sizeof(t3d));
        t3d.Width = 4; t3d.Height = 4; t3d.Depth = 4; t3d.MipLevels = 1;
        t3d.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM; t3d.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        UmeshuID3D11Texture3D* tex3d = NULL;
        assert(device->lpVtbl->CreateTexture3D(device, &t3d, NULL, (void**)&tex3d) == S_OK && tex3d != NULL);
        tex3d->lpVtbl->GetType(tex3d, &dim);
        assert(dim == UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE3D);

        UmeshuID3D11UnorderedAccessView* uav = NULL;
        assert(device->lpVtbl->CreateUnorderedAccessView(device, (UmeshuID3D11Resource*)tex3d, NULL, (void**)&uav) == S_OK && uav != NULL);
        UmeshuID3D11Resource* uav_res = NULL;
        uav->lpVtbl->GetResource(uav, &uav_res);
        assert(uav_res == (UmeshuID3D11Resource*)tex3d);
        uav_res->lpVtbl->Release(uav_res);

        static const uint8_t kCsBytes[8] = { 'D','X','B','C', 5,6,7,8 };
        void* cs = NULL;
        assert(device->lpVtbl->CreateComputeShader(device, kCsBytes, sizeof(kCsBytes), NULL, &cs) == S_OK && cs != NULL);
        ctx->lpVtbl->CSSetShader(ctx, cs, NULL, 0);
        ctx->lpVtbl->CSSetUnorderedAccessViews(ctx, 0, 1, (void* const*)&uav, NULL);
        ctx->lpVtbl->Dispatch(ctx, 1, 1, 1);
        ctx->lpVtbl->DrawIndexedInstanced(ctx, 3, 1, 0, 0, 0);

        UmeshuID3D11Multithread* mt = NULL;
        assert(ctx->lpVtbl->QueryInterface(ctx, &UMESHU_IID_ID3D11Multithread, (void**)&mt) == S_OK && mt != NULL);
        assert(mt->lpVtbl->SetMultithreadProtected(mt, TRUE) == FALSE);
        assert(mt->lpVtbl->GetMultithreadProtected(mt) == TRUE);

        assert(mt->lpVtbl->Release(mt) >= 1);
        assert(((UmeshuIUnknown*)cs)->lpVtbl->Release((UmeshuIUnknown*)cs) == 0);
        assert(uav->lpVtbl->Release(uav) == 0);
        assert(tex3d->lpVtbl->Release(tex3d) == 0);
        assert(tex1d->lpVtbl->Release(tex1d) == 0);
        assert(cont_out->lpVtbl->Release(cont_out) == 0);
        assert(sc1->lpVtbl->Release(sc1) == 0);
        assert(out0->lpVtbl->Release(out0) == 0);
        assert(factory2->lpVtbl->Release(factory2) == 0);
        assert(dev_adapter->lpVtbl->Release(dev_adapter) == 0);
        assert(dxgi_dev->lpVtbl->Release(dxgi_dev) >= 1);
    }

    /* 9c. IDXGIResource + cross-device OpenSharedResource roundtrip (Unity video path) */
    {
        UmeshuID3D11Device* vid_dev = NULL;
        UmeshuID3D11DeviceContext* vid_ctx = NULL;
        UINT vid_fl = 0;
        assert(D3D11CreateDevice(
            NULL, UMESHU_D3D_DRIVER_TYPE_HARDWARE, NULL, 0x820u,
            NULL, 0, UMESHU_D3D11_SDK_VERSION,
            &vid_dev, &vid_fl, &vid_ctx) == S_OK);
        assert(vid_dev != NULL && vid_ctx != NULL);

        UMESHU_D3D11_TEXTURE2D_DESC shared_td;
        memset(&shared_td, 0, sizeof(shared_td));
        shared_td.Width = 4; shared_td.Height = 4; shared_td.MipLevels = 1; shared_td.ArraySize = 1;
        shared_td.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        shared_td.SampleDesc.Count = 1;
        shared_td.Usage = UMESHU_D3D11_USAGE_DEFAULT;
        shared_td.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        shared_td.MiscFlags = UMESHU_D3D11_RESOURCE_MISC_SHARED;

        uint32_t init_pixels[16];
        for (int i = 0; i < 16; i++) init_pixels[i] = 0xFF112233u + (uint32_t)i;
        UMESHU_D3D11_SUBRESOURCE_DATA init_data = { init_pixels, 16u, 64u };
        UmeshuID3D11Texture2D* shared_tex = NULL;
        assert(vid_dev->lpVtbl->CreateTexture2D(vid_dev, &shared_td, &init_data, &shared_tex) == S_OK && shared_tex != NULL);

        /* QI(IDXGIResource) -> GetSharedHandle / GetUsage / GetDevice / EvictionPriority */
        UmeshuIDXGIResource* dxgi_res = NULL;
        assert(shared_tex->lpVtbl->QueryInterface(shared_tex, &UMESHU_IID_IDXGIResource, (void**)&dxgi_res) == S_OK && dxgi_res != NULL);
        HANDLE h_shared = NULL;
        assert(dxgi_res->lpVtbl->GetSharedHandle(dxgi_res, &h_shared) == S_OK && h_shared != NULL);
        UINT usage = 0;
        assert(dxgi_res->lpVtbl->GetUsage(dxgi_res, &usage) == S_OK && (usage & UMESHU_DXGI_USAGE_SHADER_INPUT) != 0);
        assert(dxgi_res->lpVtbl->SetEvictionPriority(dxgi_res, 0x78000000u) == S_OK);
        UINT prio = 0;
        assert(dxgi_res->lpVtbl->GetEvictionPriority(dxgi_res, &prio) == S_OK && prio == 0x78000000u);
        UmeshuID3D11Device* owner_dev_check = NULL;
        assert(dxgi_res->lpVtbl->GetDevice(dxgi_res, &UMESHU_IID_ID3D11Device, (void**)&owner_dev_check) == S_OK);
        assert(owner_dev_check == vid_dev);
        owner_dev_check->lpVtbl->Release(owner_dev_check);

        /* Render device opens shared resource as IDXGIResource, then QIs to ID3D11Texture2D */
        UmeshuIDXGIResource* opened_dxgi = NULL;
        assert(device->lpVtbl->OpenSharedResource(device, h_shared, &UMESHU_IID_IDXGIResource, (void**)&opened_dxgi) == S_OK && opened_dxgi != NULL);
        UmeshuID3D11Texture2D* opened_tex = NULL;
        assert(opened_dxgi->lpVtbl->QueryInterface(opened_dxgi, &UMESHU_IID_ID3D11Texture2D, (void**)&opened_tex) == S_OK && opened_tex != NULL);
        UMESHU_D3D11_TEXTURE2D_DESC opened_desc;
        memset(&opened_desc, 0, sizeof(opened_desc));
        opened_tex->lpVtbl->GetDesc(opened_tex, &opened_desc);
        assert(opened_desc.Width == 4 && opened_desc.Height == 4 && opened_desc.Format == UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM);

        /* Verify shared texture pixels are visible on render device via CopyResource -> staging Map */
        UMESHU_D3D11_TEXTURE2D_DESC rb_td = shared_td;
        rb_td.Usage = UMESHU_D3D11_USAGE_STAGING;
        rb_td.BindFlags = 0;
        rb_td.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        rb_td.MiscFlags = 0;
        UmeshuID3D11Texture2D* rb_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &rb_td, NULL, &rb_tex) == S_OK && rb_tex != NULL);
        ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)rb_tex, (UmeshuID3D11Resource*)opened_tex);
        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
        memset(&mapped, 0, sizeof(mapped));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)rb_tex, 0, UMESHU_D3D11_MAP_READ, 0, &mapped) == S_OK);
        assert(((const uint32_t*)mapped.pData)[0] == 0xFF112233u);
        assert(((const uint32_t*)mapped.pData)[15] == 0xFF112233u + 15u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)rb_tex, 0);

        /* Staging bounce Map(MAP_WRITE) -> Unmap -> CopyResource -> shared texture (video frame upload) */
        UMESHU_D3D11_TEXTURE2D_DESC upload_td = shared_td;
        upload_td.Usage = UMESHU_D3D11_USAGE_STAGING;
        upload_td.BindFlags = 0;
        upload_td.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE | UMESHU_D3D11_CPU_ACCESS_READ;
        upload_td.MiscFlags = 0;
        UmeshuID3D11Texture2D* vid_staging = NULL;
        assert(vid_dev->lpVtbl->CreateTexture2D(vid_dev, &upload_td, NULL, &vid_staging) == S_OK && vid_staging != NULL);

        memset(&mapped, 0, sizeof(mapped));
        assert(vid_ctx->lpVtbl->Map(vid_ctx, (UmeshuID3D11Resource*)vid_staging, 0, UMESHU_D3D11_MAP_WRITE, 0, &mapped) == S_OK);
        assert(mapped.pData != NULL);
        for (int i = 0; i < 16; i++) ((uint32_t*)mapped.pData)[i] = 0xFF445566u + (uint32_t)i;
        vid_ctx->lpVtbl->Unmap(vid_ctx, (UmeshuID3D11Resource*)vid_staging, 0);
        vid_ctx->lpVtbl->CopyResource(vid_ctx, (UmeshuID3D11Resource*)shared_tex, (UmeshuID3D11Resource*)vid_staging);

        ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)rb_tex, (UmeshuID3D11Resource*)opened_tex);
        memset(&mapped, 0, sizeof(mapped));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)rb_tex, 0, UMESHU_D3D11_MAP_READ, 0, &mapped) == S_OK);
        assert(((const uint32_t*)mapped.pData)[0] == 0xFF445566u);
        assert(((const uint32_t*)mapped.pData)[15] == 0xFF445566u + 15u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)rb_tex, 0);

        /* Bind shared mirror SRV across >16 slots (chunked 128-slot path), then release PE texture & SRV
         * while still bound on the context, push a new video frame, and draw. */
        UmeshuID3D11ShaderResourceView* mirror_srv = NULL;
        assert(device->lpVtbl->CreateShaderResourceView(
            device, (UmeshuID3D11Resource*)opened_tex, NULL, &mirror_srv) == S_OK && mirror_srv != NULL);

        UmeshuID3D11ShaderResourceView* wide_srvs[24];
        memset(wide_srvs, 0, sizeof(wide_srvs));
        wide_srvs[0] = mirror_srv;
        wide_srvs[20] = mirror_srv;
        ctx->lpVtbl->PSSetShaderResources(ctx, 0, 24, wide_srvs);
        ctx->lpVtbl->VSSetShaderResources(ctx, 0, 24, (void* const*)wide_srvs);
        ctx->lpVtbl->GSSetShaderResources(ctx, 0, 24, (void* const*)wide_srvs);
        ctx->lpVtbl->HSSetShaderResources(ctx, 0, 24, (void* const*)wide_srvs);
        ctx->lpVtbl->DSSetShaderResources(ctx, 0, 24, (void* const*)wide_srvs);
        ctx->lpVtbl->CSSetShaderResources(ctx, 0, 24, (void* const*)wide_srvs);
        /* Boundary check: startSlot=120, count=16 -> clamped to 128 */
        ctx->lpVtbl->PSSetShaderResources(ctx, 120, 16, wide_srvs);

        /* Record deferred command list using mirror SRV at slot > 16, draw, then unbind before FinishCommandList */
        UmeshuID3D11DeviceContext* video_def_ctx = NULL;
        assert(device->lpVtbl->CreateDeferredContext(device, 0, &video_def_ctx) == S_OK && video_def_ctx != NULL);
        video_def_ctx->lpVtbl->PSSetShaderResources(video_def_ctx, 0, 24, wide_srvs);
        video_def_ctx->lpVtbl->Draw(video_def_ctx, 3, 0);
        video_def_ctx->lpVtbl->PSSetShaderResources(video_def_ctx, 0, 128, NULL);
        UmeshuID3D11CommandList* video_cl = NULL;
        assert(video_def_ctx->lpVtbl->FinishCommandList(video_def_ctx, FALSE, &video_cl) == S_OK && video_cl != NULL);

        /* Release PE SRV and PE opened texture handles while still bound in immediate ctx & command list */
        assert(mirror_srv->lpVtbl->Release(mirror_srv) == 0);
        assert(opened_tex->lpVtbl->Release(opened_tex) >= 1);
        assert(opened_dxgi->lpVtbl->Release(opened_dxgi) == 0);

        /* Upload another frame to source shared texture, then Draw + ExecuteCommandList */
        memset(&mapped, 0, sizeof(mapped));
        assert(vid_ctx->lpVtbl->Map(vid_ctx, (UmeshuID3D11Resource*)vid_staging, 0, UMESHU_D3D11_MAP_WRITE, 0, &mapped) == S_OK);
        for (int i = 0; i < 16; i++) ((uint32_t*)mapped.pData)[i] = 0xFF778899u + (uint32_t)i;
        vid_ctx->lpVtbl->Unmap(vid_ctx, (UmeshuID3D11Resource*)vid_staging, 0);
        vid_ctx->lpVtbl->CopyResource(vid_ctx, (UmeshuID3D11Resource*)shared_tex, (UmeshuID3D11Resource*)vid_staging);

        ctx->lpVtbl->Draw(ctx, 3, 0);
        ctx->lpVtbl->ExecuteCommandList(ctx, video_cl, FALSE);
        ctx->lpVtbl->PSSetShaderResources(ctx, 0, 128, NULL);
        ctx->lpVtbl->ClearState(ctx);

        assert(video_cl->lpVtbl->Release(video_cl) == 0);
        assert(video_def_ctx->lpVtbl->Release(video_def_ctx) == 0);
        assert(vid_staging->lpVtbl->Release(vid_staging) == 0);
        assert(rb_tex->lpVtbl->Release(rb_tex) == 0);
        assert(dxgi_res->lpVtbl->Release(dxgi_res) >= 1);
        assert(shared_tex->lpVtbl->Release(shared_tex) == 0);
        assert(vid_ctx->lpVtbl->Release(vid_ctx) == 0);
        assert(vid_dev->lpVtbl->Release(vid_dev) == 0);
    }

    /* 9d. WRITE_DISCARD + consecutive WRITE_NO_OVERWRITE bounce preservation (same slot + across draw), 1bpp formats, MipLevels == 0 */
    {
        /* Dynamic buffer: WRITE_DISCARD [0..64) then consecutive WRITE_NO_OVERWRITE slices across a Draw */
        UMESHU_D3D11_BUFFER_DESC dyn_bd;
        memset(&dyn_bd, 0, sizeof(dyn_bd));
        dyn_bd.ByteWidth = 256u;
        dyn_bd.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
        dyn_bd.BindFlags = UMESHU_D3D11_BIND_VERTEX_BUFFER;
        dyn_bd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
        UmeshuID3D11Buffer* dyn_vb = NULL;
        assert(device->lpVtbl->CreateBuffer(device, &dyn_bd, NULL, &dyn_vb) == S_OK && dyn_vb != NULL);

        UMESHU_D3D11_MAPPED_SUBRESOURCE dm;
        memset(&dm, 0, sizeof(dm));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)dyn_vb, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &dm) == S_OK);
        assert(dm.pData != NULL);
        void* first_bounce_ptr = dm.pData;
        memset(dm.pData, 0xA5, 64u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_vb, 0);

        memset(&dm, 0, sizeof(dm));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)dyn_vb, 0, UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE, 0, &dm) == S_OK);
        assert(dm.pData == first_bounce_ptr);
        for (size_t i = 0; i < 64u; i++) assert(((const uint8_t*)dm.pData)[i] == 0xA5u);
        memset((uint8_t*)dm.pData + 64u, 0x5A, 64u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_vb, 0);

        /* Interleaved draw between consecutive WRITE_NO_OVERWRITE maps on the same bounce slot */
        ctx->lpVtbl->Draw(ctx, 3, 0);

        memset(&dm, 0, sizeof(dm));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)dyn_vb, 0, UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE, 0, &dm) == S_OK);
        assert(dm.pData == first_bounce_ptr);
        for (size_t i = 0; i < 64u; i++) assert(((const uint8_t*)dm.pData)[i] == 0xA5u);
        for (size_t i = 64u; i < 128u; i++) assert(((const uint8_t*)dm.pData)[i] == 0x5Au);
        memset((uint8_t*)dm.pData + 128u, 0x3C, 64u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_vb, 0);

        memset(&dm, 0, sizeof(dm));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)dyn_vb, 0, UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE, 0, &dm) == S_OK);
        assert(dm.pData == first_bounce_ptr);
        memset((uint8_t*)dm.pData + 192u, 0xC3, 64u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_vb, 0);

        UMESHU_D3D11_BUFFER_DESC rb_bd = dyn_bd;
        rb_bd.Usage = UMESHU_D3D11_USAGE_STAGING;
        rb_bd.BindFlags = 0;
        rb_bd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        UmeshuID3D11Buffer* rb_vb = NULL;
        assert(device->lpVtbl->CreateBuffer(device, &rb_bd, NULL, &rb_vb) == S_OK && rb_vb != NULL);
        ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)rb_vb, (UmeshuID3D11Resource*)dyn_vb);

        memset(&dm, 0, sizeof(dm));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)rb_vb, 0, UMESHU_D3D11_MAP_READ, 0, &dm) == S_OK);
        const uint8_t* check = (const uint8_t*)dm.pData;
        for (size_t i = 0; i < 64u; i++) assert(check[i] == 0xA5u);
        for (size_t i = 64u; i < 128u; i++) assert(check[i] == 0x5Au);
        for (size_t i = 128u; i < 192u; i++) assert(check[i] == 0x3Cu);
        for (size_t i = 192u; i < 256u; i++) assert(check[i] == 0xC3u);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)rb_vb, 0);

        assert(rb_vb->lpVtbl->Release(rb_vb) == 0);
        assert(dyn_vb->lpVtbl->Release(dyn_vb) == 0);

        /* A8_UNORM (65) and R8_UNORM (61) font-atlas textures & RESOURCE_GET_INFO */
        const UINT fmts_1bpp[2] = { 65u, 61u };
        for (int fi = 0; fi < 2; fi++) {
            UMESHU_D3D11_TEXTURE2D_DESC td1;
            memset(&td1, 0, sizeof(td1));
            td1.Width = 16u; td1.Height = 8u; td1.MipLevels = 1u; td1.ArraySize = 1u;
            td1.Format = fmts_1bpp[fi];
            td1.SampleDesc.Count = 1u;
            td1.Usage = UMESHU_D3D11_USAGE_DEFAULT;
            td1.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
            UmeshuID3D11Texture2D* tex1 = NULL;
            assert(device->lpVtbl->CreateTexture2D(device, &td1, NULL, &tex1) == S_OK && tex1 != NULL);

            umeshu_d3d11_resource_info_params_t info;
            memset(&info, 0, sizeof(info));
            info.resource = umeshu_proxy_get_handle(tex1, UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
            assert(info.resource != UMESHU_DXMT_HANDLE_INVALID);
            assert(umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO, &info, (uint32_t)sizeof(info)) == S_OK);
            assert(info.resource_kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
            assert(info.texture2d_desc.format == fmts_1bpp[fi]);
            assert(info.texture2d_desc.width == 16u && info.texture2d_desc.height == 8u);
            if (ping.backend_type == UMESHU_DXMT_BACKEND_DXMT_NATIVE) {
                assert(info.mapped_byte_size == 16u * 8u);
            } else {
                assert(info.mapped_byte_size >= 16u * 8u);
            }
            assert(tex1->lpVtbl->Release(tex1) == 0);
        }

        /* CreateTexture2D with MipLevels == 0 and full mip chain pInit != NULL */
        uint32_t mip0[16], mip1[4], mip2[1];
        for (int i = 0; i < 16; i++) mip0[i] = 0xFF00AA00u + (uint32_t)i;
        for (int i = 0; i < 4; i++) mip1[i] = 0xFF00BB00u + (uint32_t)i;
        mip2[0] = 0xFF00CC00u;
        const UMESHU_D3D11_SUBRESOURCE_DATA mip_init[3] = {
            { mip0, 16u, 64u },
            { mip1,  8u, 16u },
            { mip2,  4u,  4u },
        };
        UMESHU_D3D11_TEXTURE2D_DESC mip_td;
        memset(&mip_td, 0, sizeof(mip_td));
        mip_td.Width = 4u; mip_td.Height = 4u; mip_td.MipLevels = 0u; mip_td.ArraySize = 1u;
        mip_td.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        mip_td.SampleDesc.Count = 1u;
        mip_td.Usage = UMESHU_D3D11_USAGE_DEFAULT;
        mip_td.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        UmeshuID3D11Texture2D* mip_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &mip_td, mip_init, &mip_tex) == S_OK && mip_tex != NULL);
        assert(mip_tex->lpVtbl->Release(mip_tex) == 0);
    }

    /* 9e. Unity ReadPixels sequence: OMGetRenderTargets / OMGetRenderTargetsAndUAVs / RSGetViewports / RSGetScissorRects */
    {
        UMESHU_D3D11_TEXTURE2D_DESC rt_td;
        memset(&rt_td, 0, sizeof(rt_td));
        rt_td.Width = 8u; rt_td.Height = 8u; rt_td.MipLevels = 1u; rt_td.ArraySize = 1u;
        rt_td.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        rt_td.SampleDesc.Count = 1u;
        rt_td.Usage = UMESHU_D3D11_USAGE_DEFAULT;
        rt_td.BindFlags = UMESHU_D3D11_BIND_RENDER_TARGET | UMESHU_D3D11_BIND_SHADER_RESOURCE;
        UmeshuID3D11Texture2D* rt_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &rt_td, NULL, &rt_tex) == S_OK && rt_tex != NULL);
        UmeshuID3D11RenderTargetView* rt_view = NULL;
        assert(device->lpVtbl->CreateRenderTargetView(device, (UmeshuID3D11Resource*)rt_tex, NULL, &rt_view) == S_OK && rt_view != NULL);

        UMESHU_D3D11_TEXTURE2D_DESC ds_td = rt_td;
        ds_td.Format = 45u; /* DXGI_FORMAT_D24_UNORM_S8_UINT */
        ds_td.BindFlags = UMESHU_D3D11_BIND_DEPTH_STENCIL;
        UmeshuID3D11Texture2D* ds_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &ds_td, NULL, &ds_tex) == S_OK && ds_tex != NULL);
        UmeshuID3D11DepthStencilView* ds_view = NULL;
        assert(device->lpVtbl->CreateDepthStencilView(device, (UmeshuID3D11Resource*)ds_tex, NULL, &ds_view) == S_OK && ds_view != NULL);

        UMESHU_D3D11_TEXTURE2D_DESC uav_td = rt_td;
        uav_td.BindFlags = UMESHU_D3D11_BIND_UNORDERED_ACCESS;
        UmeshuID3D11Texture2D* uav_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &uav_td, NULL, &uav_tex) == S_OK && uav_tex != NULL);
        UmeshuID3D11UnorderedAccessView* om_uav = NULL;
        assert(device->lpVtbl->CreateUnorderedAccessView(device, (UmeshuID3D11Resource*)uav_tex, NULL, (void**)&om_uav) == S_OK && om_uav != NULL);

        const FLOAT thumb_color[4] = { 0.5f, 0.25f, 0.75f, 1.0f };
        ctx->lpVtbl->ClearRenderTargetView(ctx, rt_view, thumb_color);
        ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rt_view, ds_view);

        /* Unity GfxDeviceD3D11::ReadbackImage calls OMGetRenderTargets(1, &got_rtv, NULL)
         * -> GetResource -> GetType -> GetDesc -> CopySubresourceRegion -> Map(READ). */
        typedef void (UMESHU_STDCALL *PFN_OMGetRenderTargets)(UmeshuID3D11DeviceContext*, UINT, void**, void**);
        typedef void (UMESHU_STDCALL *PFN_OMGetRenderTargetsAndUAVs)(UmeshuID3D11DeviceContext*, UINT, void**, void**, UINT, UINT, void**);
        typedef void (UMESHU_STDCALL *PFN_RSGetViewports)(UmeshuID3D11DeviceContext*, UINT*, UMESHU_D3D11_VIEWPORT*);
        typedef void (UMESHU_STDCALL *PFN_RSGetScissorRects)(UmeshuID3D11DeviceContext*, UINT*, RECT*);
        PFN_OMGetRenderTargets fn_om_get_rtvs = (PFN_OMGetRenderTargets)ctx->lpVtbl->_reserved_getters[81 - 64];
        PFN_OMGetRenderTargetsAndUAVs fn_om_get_rtvs_uavs = (PFN_OMGetRenderTargetsAndUAVs)ctx->lpVtbl->_reserved_getters[82 - 64];
        PFN_RSGetViewports fn_rs_get_vps = (PFN_RSGetViewports)ctx->lpVtbl->_reserved_getters[87 - 64];
        PFN_RSGetScissorRects fn_rs_get_scissors = (PFN_RSGetScissorRects)ctx->lpVtbl->_reserved_getters[88 - 64];

        void* got_rtvs[2] = { (void*)0x1, (void*)0x1 };
        void* got_dsv = (void*)0x1;
        fn_om_get_rtvs(ctx, 2, got_rtvs, &got_dsv);
        assert(got_rtvs[0] == (void*)rt_view);
        assert(got_rtvs[1] == NULL);
        assert(got_dsv == (void*)ds_view);

        UmeshuID3D11RenderTargetView* queried_rtv = (UmeshuID3D11RenderTargetView*)got_rtvs[0];
        UmeshuID3D11Resource* queried_res = NULL;
        queried_rtv->lpVtbl->GetResource(queried_rtv, &queried_res);
        assert(queried_res == (UmeshuID3D11Resource*)rt_tex);
        UINT rdim = 0;
        queried_res->lpVtbl->GetType(queried_res, &rdim);
        assert(rdim == UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE2D);

        UmeshuID3D11Texture2D* queried_tex = (UmeshuID3D11Texture2D*)queried_res;
        UMESHU_D3D11_TEXTURE2D_DESC qdesc;
        memset(&qdesc, 0, sizeof(qdesc));
        queried_tex->lpVtbl->GetDesc(queried_tex, &qdesc);
        assert(qdesc.Width == 8u && qdesc.Height == 8u && qdesc.Format == UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM);

        UMESHU_D3D11_TEXTURE2D_DESC st_rt = qdesc;
        st_rt.Usage = UMESHU_D3D11_USAGE_STAGING;
        st_rt.BindFlags = 0;
        st_rt.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        UmeshuID3D11Texture2D* st_rt_tex = NULL;
        assert(device->lpVtbl->CreateTexture2D(device, &st_rt, NULL, &st_rt_tex) == S_OK && st_rt_tex != NULL);
        ctx->lpVtbl->CopySubresourceRegion(ctx, (UmeshuID3D11Resource*)st_rt_tex, 0, 0, 0, 0, queried_res, 0, NULL);

        UMESHU_D3D11_MAPPED_SUBRESOURCE rb_map;
        memset(&rb_map, 0, sizeof(rb_map));
        assert(ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)st_rt_tex, 0, UMESHU_D3D11_MAP_READ, 0, &rb_map) == S_OK);
        const uint8_t* px = (const uint8_t*)rb_map.pData;
        assert(px[0] >= 126 && px[0] <= 129);
        assert(px[1] >= 62 && px[1] <= 65);
        assert(px[2] >= 190 && px[2] <= 193);
        assert(px[3] == 255);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)st_rt_tex, 0);

        queried_res->lpVtbl->Release(queried_res);
        queried_rtv->lpVtbl->Release(queried_rtv);
        ((UmeshuID3D11DepthStencilView*)got_dsv)->lpVtbl->Release((UmeshuID3D11DepthStencilView*)got_dsv);
        assert(st_rt_tex->lpVtbl->Release(st_rt_tex) == 0);

        /* OMSetRenderTargetsAndUnorderedAccessViews with KEEP sentinel (0xFFFFFFFFu) */
        void* uav_bind[1] = { om_uav };
        ctx->lpVtbl->OMSetRenderTargetsAndUnorderedAccessViews(
            ctx, 0xFFFFFFFFu, NULL, NULL, 1u, 1u, uav_bind, NULL);
        void* got_rtv1 = NULL;
        void* got_dsv1 = NULL;
        void* got_uavs[2] = { (void*)0x1, (void*)0x1 };
        fn_om_get_rtvs_uavs(ctx, 1, &got_rtv1, &got_dsv1, 1u, 2u, got_uavs);
        assert(got_rtv1 == (void*)rt_view);
        assert(got_dsv1 == (void*)ds_view);
        assert(got_uavs[0] == (void*)om_uav);
        assert(got_uavs[1] == NULL);
        ((UmeshuIUnknown*)got_rtv1)->lpVtbl->Release((UmeshuIUnknown*)got_rtv1);
        ((UmeshuIUnknown*)got_dsv1)->lpVtbl->Release((UmeshuIUnknown*)got_dsv1);
        ((UmeshuIUnknown*)got_uavs[0])->lpVtbl->Release((UmeshuIUnknown*)got_uavs[0]);

        /* RSGetViewports & RSGetScissorRects (count query + array copy + zero padding) */
        const UMESHU_D3D11_VIEWPORT vps[2] = {
            { 1.0f, 2.0f, 100.0f, 200.0f, 0.0f, 1.0f },
            { 3.0f, 4.0f, 300.0f, 400.0f, 0.25f, 0.75f },
        };
        ctx->lpVtbl->RSSetViewports(ctx, 2, vps);
        UINT vp_n = 0;
        fn_rs_get_vps(ctx, &vp_n, NULL);
        assert(vp_n == 2u);
        UMESHU_D3D11_VIEWPORT got_vps[3];
        memset(got_vps, 0xFF, sizeof(got_vps));
        vp_n = 3u;
        fn_rs_get_vps(ctx, &vp_n, got_vps);
        assert(vp_n == 2u);
        assert(got_vps[0].Width == 100.0f && got_vps[1].Height == 400.0f && got_vps[2].Width == 0.0f);

        const RECT scs[1] = { { 10, 20, 300, 400 } };
        ctx->lpVtbl->RSSetScissorRects(ctx, 1, scs);
        UINT sc_n = 0;
        fn_rs_get_scissors(ctx, &sc_n, NULL);
        assert(sc_n == 1u);
        RECT got_scs[2];
        memset(got_scs, 0xFF, sizeof(got_scs));
        sc_n = 2u;
        fn_rs_get_scissors(ctx, &sc_n, got_scs);
        assert(sc_n == 1u);
        assert(got_scs[0].left == 10 && got_scs[0].bottom == 400 && got_scs[1].left == 0);

        /* ClearState releases all context-held OM views and resets RS arrays */
        ctx->lpVtbl->ClearState(ctx);
        vp_n = 99u; fn_rs_get_vps(ctx, &vp_n, NULL); assert(vp_n == 0u);
        sc_n = 99u; fn_rs_get_scissors(ctx, &sc_n, NULL); assert(sc_n == 0u);
        got_rtv1 = (void*)0x1; got_dsv1 = (void*)0x1;
        fn_om_get_rtvs(ctx, 1, &got_rtv1, &got_dsv1);
        assert(got_rtv1 == NULL && got_dsv1 == NULL);

        assert(om_uav->lpVtbl->Release(om_uav) == 0);
        assert(uav_tex->lpVtbl->Release(uav_tex) == 0);
        assert(ds_view->lpVtbl->Release(ds_view) == 0);
        assert(ds_tex->lpVtbl->Release(ds_tex) == 0);
        assert(rt_view->lpVtbl->Release(rt_view) == 0);
        assert(rt_tex->lpVtbl->Release(rt_tex) == 0);
    }

    /* 10. Reverse-order COM release and leak verification */
    assert(cmdlist->lpVtbl->Release(cmdlist) == 0);
    assert(def_ctx->lpVtbl->Release(def_ctx) == 0);
    assert(query->lpVtbl->Release(query) == 0);
    assert(staging->lpVtbl->Release(staging) == 0);
    assert(bs->lpVtbl->Release(bs) == 0);
    assert(rs->lpVtbl->Release(rs) == 0);
    assert(layout->lpVtbl->Release(layout) == 0);
    assert(ps->lpVtbl->Release(ps) == 0);
    assert(vs->lpVtbl->Release(vs) == 0);
    assert(vb->lpVtbl->Release(vb) == 0);
    assert(swapchain->lpVtbl->Release(swapchain) == 0);
    assert(ctx->lpVtbl->Release(ctx) == 0);
    assert(device->lpVtbl->Release(device) == 0);
    assert(adapter->lpVtbl->Release(adapter) == 0);
    assert(factory->lpVtbl->Release(factory) == 0);

    umeshu_dxmt_stats_params_t stats;
    memset(&stats, 0, sizeof(stats));
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &stats, (uint32_t)sizeof(stats)) == S_OK);
    stats.draw_count -= before.draw_count;
    stats.present_count -= before.present_count;
    stats.map_bounce_count -= before.map_bounce_count;
    assert(stats.live_handles == 0);
    assert(stats.created_total == stats.destroyed_total);
    assert(stats.map_bounce_count >= 2);
    assert(stats.present_count == 4);
    assert(stats.draw_count == 6);

    /* Guard critical COM vtable slot indices against silent drift */
    assert(offsetof(UmeshuIDXGIResourceVtbl, GetDevice) == 7u * sizeof(void*));
    assert(offsetof(UmeshuIDXGIResourceVtbl, GetSharedHandle) == 8u * sizeof(void*));
    assert(offsetof(UmeshuIDXGIResourceVtbl, GetEvictionPriority) == 11u * sizeof(void*));
    assert(sizeof(UmeshuIDXGIResourceVtbl) == 12u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceVtbl, OpenSharedResource) == 28u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceVtbl, GetExceptionMode) == 42u * sizeof(void*));
    assert(sizeof(UmeshuID3D11DeviceVtbl) == 43u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, SetResourceMinLOD) == 55u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, GetResourceMinLOD) == 56u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, ResolveSubresource) == 57u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, CSSetConstantBuffers) == 71u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, ClearState) == 110u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, Flush) == 111u * sizeof(void*));
    assert(offsetof(UmeshuID3D11DeviceContextVtbl, FinishCommandList) == 114u * sizeof(void*));
    assert(sizeof(UmeshuID3D11DeviceContextVtbl) == 115u * sizeof(void*));

#ifdef METAL_TEST
    record_metal_frame(checksum, corner_rgba, center_rgba);
#else
    assert(checksum == 0xf3a88b69u);
    printf("test_com_proxy_e2e: OK (checksum=0x%08x, center_rgba=%u,%u,%u,%u, created=%llu, destroyed=%llu, bounce_maps=%llu)\n",
           checksum, center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
           (unsigned long long)stats.created_total,
           (unsigned long long)stats.destroyed_total,
           (unsigned long long)stats.map_bounce_count);
#endif
    return 0;
}
