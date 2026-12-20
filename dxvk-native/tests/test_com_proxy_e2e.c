/*
 * End-to-end host test exercising the REAL COM proxy DLL code
 * (dxgi_proxy.c + d3d11_proxy.c + proxy_common.c) over the ARM64 Unix
 * dispatcher (unix_dispatch.cpp + handle_table.hpp + backend_mock.cpp).
 *
 * Covers Stage 1 + Stage 2 from dxvk-arm64-native-backend.md:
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

int main(void) {
    setenv("UMESHU_DXVK_NATIVE_BACKEND", "mock", 1);
    setenv("UMESHU_DXVK_FORCE_BOUNCE", "1", 1);

    /* 1. Ping backend info */
    umeshu_dxvk_ping_info_params_t ping;
    memset(&ping, 0, sizeof(ping));
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_PING_INFO, &ping, (uint32_t)sizeof(ping));
    assert(hr == S_OK);
    assert(ping.backend_type == UMESHU_DXVK_BACKEND_MOCK);

    /* 2. DXGI factory + adapter + output enumeration */
    UmeshuIDXGIFactory1* factory = NULL;
    hr = CreateDXGIFactory1(&UMESHU_IID_IDXGIFactory1, (void**)&factory);
    assert(hr == S_OK && factory != NULL);

    UmeshuIDXGIAdapter1* adapter = NULL;
    hr = factory->lpVtbl->EnumAdapters1(factory, 0, &adapter);
    assert(hr == S_OK && adapter != NULL);

    UmeshuIDXGIAdapter1* missing = NULL;
    assert(factory->lpVtbl->EnumAdapters1(factory, 1, &missing) == DXGI_ERROR_NOT_FOUND);
    assert(missing == NULL);

    UMESHU_DXGI_ADAPTER_DESC1 adesc;
    memset(&adesc, 0, sizeof(adesc));
    hr = adapter->lpVtbl->GetDesc1(adapter, &adesc);
    assert(hr == S_OK && adesc.VendorId == 0x5143u);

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
    assert(unk->lpVtbl->Release(unk) == 1);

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

    umeshu_dxvk_stats_params_t stats;
    memset(&stats, 0, sizeof(stats));
    assert(umeshu_proxy_call(UMESHU_DXVK_OP_GET_STATS, &stats, (uint32_t)sizeof(stats)) == S_OK);
    assert(stats.live_handles == 0);
    assert(stats.created_total == stats.destroyed_total);
    assert(stats.map_bounce_count >= 2);
    assert(stats.present_count == 2);
    assert(stats.draw_count == 2);

    printf("test_com_proxy_e2e: OK (checksum=0x%08x, center_rgba=%u,%u,%u,%u, created=%llu, destroyed=%llu, bounce_maps=%llu)\n",
           checksum, center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
           (unsigned long long)stats.created_total,
           (unsigned long long)stats.destroyed_total,
           (unsigned long long)stats.map_bounce_count);
    return 0;
}
