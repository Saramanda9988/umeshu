/*
 * End-to-end host test exercising the D3D10 / D3D10.1 COM proxy DLL code
 * (d3d10_proxy.c + d3d10core_proxy.c + dxgi_proxy.c + proxy_common.c) over the
 * ARM64 Unix dispatcher (unix_dispatch.cpp + backend_mock.cpp + backend_d3d10_mock.cpp).
 *
 * Coverage:
 *   - D3D10CoreGetVersion & D3D10CreateDeviceAndSwapChain (via dxgi + d3d10core)
 *   - ID3D10Device / ID3D10Device1 QueryInterface, GetFeatureLevel, CheckFormatSupport
 *   - Dynamic vertex buffer + ID3D10Buffer::Map/Unmap (forced bounce buffer path)
 *   - VS/PS shaders + InputLayout + Rasterizer/Blend/DepthStencil/Sampler states
 *   - SwapChain::GetBuffer(0, IID_ID3D10Texture2D) -> CreateRenderTargetView
 *   - ClearRenderTargetView + RSSetViewports + Draw triangle
 *   - Staging Texture2D + CopyResource + ID3D10Texture2D::Map(READ) pixel
 *     checksum & corner/center RGBA verification
 *   - ID3D10Query Begin/End/GetData/GetDataSize & Device::Flush
 *   - Present + ResizeBuffers + second Present
 *   - D3D10CreateDevice1 + ID3D10Device1::CreateBlendState1
 *   - Reverse-order COM Release + zero-leak handle table check (live_handles == 0)
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include "proxy_common.h"
#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d10_defs.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct TriangleVertex10 {
    float x, y, z;
    float r, g, b, a;
} TriangleVertex10;

static uint32_t fnv1a_32(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

#include "render_test.h"

int RENDER_TEST(void) {
    setenv("UMESHU_DXMT_NATIVE_BACKEND", TEST_BACKEND, 1);
    setenv("UMESHU_DXMT_FORCE_BOUNCE", "1", 1);
    umeshu_dxmt_stats_params_t before = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &before, sizeof(before)) == S_OK);

    /* 1. Ping backend info & verify D3D10CoreGetVersion */
    umeshu_dxmt_ping_info_params_t ping;
    memset(&ping, 0, sizeof(ping));
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_PING_INFO, &ping, (uint32_t)sizeof(ping));
    assert(hr == S_OK);
    assert(ping.backend_type == TEST_BACKEND_ID);
    assert(D3D10CoreGetVersion() == 0xa000100041770ull);

    /* 2. Create D3D10 device + swapchain via d3d10.dll -> dxgi.dll + d3d10core.dll */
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
    scd.OutputWindow = (HWND)(uintptr_t)0x2345;
    scd.Windowed = TRUE;
    scd.SwapEffect = UMESHU_DXGI_SWAP_EFFECT_DISCARD;

    UmeshuIDXGISwapChain* swapchain = NULL;
    UmeshuID3D10Device* device = NULL;
    hr = D3D10CreateDeviceAndSwapChain(
        NULL, UMESHU_D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
        UMESHU_D3D10_SDK_VERSION, &scd, &swapchain, &device);
    assert(hr == S_OK && swapchain != NULL && device != NULL);

    /* Verify ID3D10Device1 QI & GetFeatureLevel */
    UmeshuID3D10Device1* device1 = NULL;
    assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_ID3D10Device1, (void**)&device1) == S_OK);
    assert(device1 != NULL);
    assert(device1->lpVtbl->GetFeatureLevel(device1) == UMESHU_D3D10_FEATURE_LEVEL_10_0);
    assert(device1->lpVtbl->Release(device1) == 2); /* device and swapchain */

    /* D3D10, DXGI and D3D11 share a controlling IUnknown. */
    UmeshuIDXGIDevice1 *dxgi = NULL, *dxgi1 = NULL;
    UmeshuID3D11Device1 *dev11 = NULL, *dev11_1 = NULL;
    UmeshuIUnknown* identity = NULL;
    assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_IDXGIDevice, (void**)&dxgi) == S_OK);
    assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_IDXGIDevice1, (void**)&dxgi1) == S_OK);
    assert(dxgi1 == dxgi);
    UmeshuIDXGIAdapter1* parent = NULL;
    assert(dxgi->lpVtbl->GetAdapter(dxgi, &parent) == S_OK);
    parent->lpVtbl->Release(parent);
    assert(device->lpVtbl->QueryInterface(device, &UMESHU_IID_ID3D11Device, (void**)&dev11) == S_OK);
    assert(dxgi1->lpVtbl->QueryInterface(dxgi1, &UMESHU_IID_ID3D11Device1, (void**)&dev11_1) == S_OK);
    assert(dev11 == dev11_1 && dev11->lpVtbl->GetFeatureLevel(dev11) == UMESHU_D3D_FEATURE_LEVEL_10_0);
    assert(dev11->lpVtbl->QueryInterface(dev11, &UMESHU_IID_IUnknown, (void**)&identity) == S_OK);
    assert((void*)identity == (void*)device);
    identity->lpVtbl->Release(identity);
    UmeshuIDXGISurface* surface = NULL;
    assert(swapchain->lpVtbl->GetBuffer(swapchain, 0, &UMESHU_IID_IDXGISurface, (void**)&surface) == S_OK);
    UmeshuID3D11Resource* resource = NULL;
    assert(surface->lpVtbl->QueryInterface(surface, &UMESHU_IID_ID3D11Resource, (void**)&resource) == S_OK);
    UmeshuID3D11Device* owner = NULL;
    resource->lpVtbl->GetDevice(resource, &owner);
    assert(owner == dev11);
    owner->lpVtbl->Release(owner);
    resource->lpVtbl->Release(resource);
    surface->lpVtbl->Release(surface);
    dxgi1->lpVtbl->Release(dxgi1);
    dxgi->lpVtbl->Release(dxgi);
    dev11_1->lpVtbl->Release(dev11_1);
    assert(dev11->lpVtbl->Release(dev11) == 2);

    UINT fmt_support = 0;
    assert(device->lpVtbl->CheckFormatSupport(device, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, &fmt_support) == S_OK);
    assert(fmt_support != 0);

    /* 3. Dynamic vertex buffer + ID3D10Buffer::Map/Unmap (forced bounce buffer) */
    UMESHU_D3D10_BUFFER_DESC vbd;
    memset(&vbd, 0, sizeof(vbd));
    vbd.ByteWidth = (UINT)(sizeof(TriangleVertex10) * 3);
    vbd.Usage = UMESHU_D3D10_USAGE_DYNAMIC;
    vbd.BindFlags = UMESHU_D3D10_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = UMESHU_D3D10_CPU_ACCESS_WRITE;

    UmeshuID3D10Buffer* vb = NULL;
    assert(device->lpVtbl->CreateBuffer(device, &vbd, NULL, &vb) == S_OK && vb != NULL);

    void* mapped_vb = NULL;
    assert(vb->lpVtbl->Map(vb, UMESHU_D3D10_MAP_WRITE_DISCARD, 0, &mapped_vb) == S_OK);
    assert(mapped_vb != NULL);
    const TriangleVertex10 verts[3] = {
        {  0.0f,  0.8f, 0.0f,  1.0f, 0.0f, 0.0f, 1.0f }, /* top: red */
        {  0.8f, -0.8f, 0.0f,  0.0f, 1.0f, 0.0f, 1.0f }, /* bottom-right: green */
        { -0.8f, -0.8f, 0.0f,  0.0f, 0.0f, 1.0f, 1.0f }, /* bottom-left: blue */
    };
    memcpy(mapped_vb, verts, sizeof(verts));
    vb->lpVtbl->Unmap(vb);

    /* 4. Create shaders, input layout, and all pipeline states */
    const uint8_t dummy_vs[16] = { 'D','X','B','C', 1,2,3,4, 5,6,7,8, 9,10,11,12 };
    const uint8_t dummy_ps[16] = { 'D','X','B','C', 4,3,2,1, 8,7,6,5, 12,11,10,9 };
    UmeshuID3D10VertexShader* vs = NULL;
    UmeshuID3D10PixelShader* ps = NULL;
    assert(device->lpVtbl->CreateVertexShader(device, dummy_vs, sizeof(dummy_vs), &vs) == S_OK);
    assert(device->lpVtbl->CreatePixelShader(device, dummy_ps, sizeof(dummy_ps), &ps) == S_OK);

    const UMESHU_D3D10_INPUT_ELEMENT_DESC elems[2] = {
        { "POSITION", 0, UMESHU_DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, 0, 0 },
        { "COLOR",    0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, 0, 0 },
    };
    UmeshuID3D10InputLayout* layout = NULL;
    assert(device->lpVtbl->CreateInputLayout(device, elems, 2, dummy_vs, sizeof(dummy_vs), &layout) == S_OK);

    UMESHU_D3D10_RASTERIZER_DESC rdesc;
    memset(&rdesc, 0, sizeof(rdesc));
    rdesc.FillMode = 3; rdesc.CullMode = 1; rdesc.DepthClipEnable = TRUE;
    UmeshuID3D10RasterizerState* rs = NULL;
    assert(device->lpVtbl->CreateRasterizerState(device, &rdesc, &rs) == S_OK);

    UMESHU_D3D10_BLEND_DESC bdesc;
    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.SrcBlend = 2; bdesc.DestBlend = 1; bdesc.BlendOp = 1;
    bdesc.SrcBlendAlpha = 2; bdesc.DestBlendAlpha = 1; bdesc.BlendOpAlpha = 1;
    bdesc.RenderTargetWriteMask[0] = 0x0F;
    UmeshuID3D10BlendState* bs = NULL;
    assert(device->lpVtbl->CreateBlendState(device, &bdesc, &bs) == S_OK);

    UMESHU_D3D10_DEPTH_STENCIL_DESC ddesc;
    memset(&ddesc, 0, sizeof(ddesc));
    ddesc.DepthEnable = FALSE;
    ddesc.DepthWriteMask = 1;
    ddesc.DepthFunc = 2;
    UmeshuID3D10DepthStencilState* ds = NULL;
    assert(device->lpVtbl->CreateDepthStencilState(device, &ddesc, &ds) == S_OK);

    UMESHU_D3D10_SAMPLER_DESC sdesc;
    memset(&sdesc, 0, sizeof(sdesc));
    sdesc.Filter = 0x15;
    sdesc.AddressU = 3; sdesc.AddressV = 3; sdesc.AddressW = 3;
    sdesc.MaxLOD = 3.402823466e+38f;
    UmeshuID3D10SamplerState* smp = NULL;
    assert(device->lpVtbl->CreateSamplerState(device, &sdesc, &smp) == S_OK);

    /* 5. Backbuffer GetBuffer(IID_ID3D10Texture2D) -> RTV -> Clear -> Draw */
    UmeshuID3D10Texture2D* backbuffer = NULL;
    assert(swapchain->lpVtbl->GetBuffer(swapchain, 0, &UMESHU_IID_ID3D10Texture2D, (void**)&backbuffer) == S_OK);
    assert(backbuffer != NULL);

    UMESHU_D3D10_TEXTURE2D_DESC bb_desc;
    memset(&bb_desc, 0, sizeof(bb_desc));
    backbuffer->lpVtbl->GetDesc(backbuffer, &bb_desc);
    assert(bb_desc.Width == width && bb_desc.Height == height);

    UmeshuID3D10RenderTargetView* rtv = NULL;
    assert(device->lpVtbl->CreateRenderTargetView(device, (UmeshuID3D10Resource*)backbuffer, NULL, &rtv) == S_OK);

    const FLOAT clear_color[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
    device->lpVtbl->ClearRenderTargetView(device, rtv, clear_color);
    device->lpVtbl->OMSetRenderTargets(device, 1, &rtv, NULL);
    device->lpVtbl->OMSetBlendState(device, bs, NULL, 0xFFFFFFFFu);
    device->lpVtbl->OMSetDepthStencilState(device, ds, 0);
    device->lpVtbl->RSSetState(device, rs);

    const UMESHU_D3D10_VIEWPORT vp = { 0, 0, width, height, 0.0f, 1.0f };
    device->lpVtbl->RSSetViewports(device, 1, &vp);
    device->lpVtbl->IASetInputLayout(device, layout);
    const UINT stride = sizeof(TriangleVertex10);
    const UINT offset = 0;
    device->lpVtbl->IASetVertexBuffers(device, 0, 1, &vb, &stride, &offset);
    device->lpVtbl->IASetPrimitiveTopology(device, UMESHU_D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->lpVtbl->VSSetShader(device, vs);
    device->lpVtbl->PSSetShader(device, ps);
    device->lpVtbl->PSSetSamplers(device, 0, 1, &smp);
    device->lpVtbl->Draw(device, 3, 0);

    /* 6. Readback via staging Texture2D + CopyResource + Texture2D::Map(READ) */
    UMESHU_D3D10_TEXTURE2D_DESC st_desc;
    memset(&st_desc, 0, sizeof(st_desc));
    st_desc.Width = width;
    st_desc.Height = height;
    st_desc.MipLevels = 1;
    st_desc.ArraySize = 1;
    st_desc.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    st_desc.SampleDesc.Count = 1;
    st_desc.Usage = UMESHU_D3D10_USAGE_STAGING;
    st_desc.CPUAccessFlags = UMESHU_D3D10_CPU_ACCESS_READ;

    UmeshuID3D10Texture2D* staging = NULL;
    assert(device->lpVtbl->CreateTexture2D(device, &st_desc, NULL, &staging) == S_OK);
    device->lpVtbl->CopyResource(device, (UmeshuID3D10Resource*)staging, (UmeshuID3D10Resource*)backbuffer);

    UMESHU_D3D10_MAPPED_TEXTURE2D mapped_tex;
    memset(&mapped_tex, 0, sizeof(mapped_tex));
    assert(staging->lpVtbl->Map(staging, 0, UMESHU_D3D10_MAP_READ, 0, &mapped_tex) == S_OK);
    assert(mapped_tex.pData != NULL && mapped_tex.RowPitch == width * 4u);

    const uint8_t* pixels = (const uint8_t*)mapped_tex.pData;
    /* Top-left corner (0,0) equals clear color (~26, 51, 77, 255) */
    assert(pixels[0] >= 24 && pixels[0] <= 27);
    assert(pixels[1] >= 50 && pixels[1] <= 52);
    assert(pixels[2] >= 75 && pixels[2] <= 78);
    assert(pixels[3] == 255);

    /* Center pixel (32, 32) lies inside the RGB triangle */
    const uint8_t* center = pixels + (32u * mapped_tex.RowPitch) + (32u * 4u);
    const uint8_t center_rgba[4] = { center[0], center[1], center[2], center[3] };
    assert(center_rgba[0] > 70 && center_rgba[1] > 40 && center_rgba[2] > 40 && center_rgba[3] == 255);

#ifdef METAL_TEST
    const uint8_t corner_rgba[] = {pixels[0], pixels[1], pixels[2], pixels[3]};
#endif
    const uint32_t checksum = fnv1a_32(pixels, (size_t)mapped_tex.RowPitch * height);
    staging->lpVtbl->Unmap(staging, 0);

    /* 7. Event Query (End / GetData / GetDataSize) & Flush */
    UMESHU_D3D10_QUERY_DESC qd = { UMESHU_D3D10_QUERY_EVENT, 0 };
    UmeshuID3D10Query* query = NULL;
    assert(device->lpVtbl->CreateQuery(device, &qd, &query) == S_OK && query != NULL);
    assert(query->lpVtbl->GetDataSize(query) == sizeof(BOOL));
    query->lpVtbl->End(query);
    BOOL query_done = FALSE;
    assert(query->lpVtbl->GetData(query, &query_done, sizeof(query_done), 0) == S_OK);
    assert(query_done == TRUE);
    device->lpVtbl->Flush(device);

    /* 8. Present + ResizeBuffers + second Present */
    assert(swapchain->lpVtbl->Present(swapchain, 0, 0) == S_OK);
    UINT present_cnt = 0;
    assert(swapchain->lpVtbl->GetLastPresentCount(swapchain, &present_cnt) == S_OK && present_cnt == 1);

    /* Release RTV & backbuffer before ResizeBuffers */
    assert(rtv->lpVtbl->Release(rtv) == 0);
    assert(backbuffer->lpVtbl->Release(backbuffer) == 0);

    assert(swapchain->lpVtbl->ResizeBuffers(swapchain, 2, 128, 96, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0) == S_OK);
    UMESHU_DXGI_SWAP_CHAIN_DESC scd_after;
    assert(swapchain->lpVtbl->GetDesc(swapchain, &scd_after) == S_OK);
    assert(scd_after.BufferDesc.Width == 128 && scd_after.BufferDesc.Height == 96);
    assert(swapchain->lpVtbl->Present(swapchain, 0, 0) == S_OK);

    /* 9. Exercise D3D10.1 entry point (D3D10CreateDevice1 + CreateBlendState1) */
    UmeshuID3D10Device1* d10_1 = NULL;
    assert(D3D10CreateDevice1(
        NULL, UMESHU_D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
        UMESHU_D3D10_FEATURE_LEVEL_10_1, UMESHU_D3D10_1_SDK_VERSION, &d10_1) == S_OK);
    assert(d10_1 != NULL && d10_1->lpVtbl->GetFeatureLevel(d10_1) == UMESHU_D3D10_FEATURE_LEVEL_10_1);
    UMESHU_D3D10_BLEND_DESC1 bdesc1;
    memset(&bdesc1, 0, sizeof(bdesc1));
    bdesc1.RenderTarget[0].RenderTargetWriteMask = 0x0F;
    UmeshuID3D10BlendState1* bs1 = NULL;
    assert(d10_1->lpVtbl->CreateBlendState1(d10_1, &bdesc1, &bs1) == S_OK && bs1 != NULL);
    assert(bs1->lpVtbl->Release(bs1) == 0);
    assert(d10_1->lpVtbl->Release(d10_1) == 0);

    /* 10. Reverse-order COM release and leak verification */
    assert(query->lpVtbl->Release(query) == 0);
    assert(staging->lpVtbl->Release(staging) == 0);
    assert(smp->lpVtbl->Release(smp) == 0);
    assert(ds->lpVtbl->Release(ds) == 0);
    assert(bs->lpVtbl->Release(bs) == 0);
    assert(rs->lpVtbl->Release(rs) == 0);
    assert(layout->lpVtbl->Release(layout) == 0);
    assert(ps->lpVtbl->Release(ps) == 0);
    assert(vs->lpVtbl->Release(vs) == 0);
    assert(vb->lpVtbl->Release(vb) == 0);
    assert(swapchain->lpVtbl->Release(swapchain) == 0);
    assert(device->lpVtbl->Release(device) == 0);

    umeshu_dxmt_stats_params_t stats;
    memset(&stats, 0, sizeof(stats));
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &stats, (uint32_t)sizeof(stats)) == S_OK);
    stats.draw_count -= before.draw_count;
    stats.present_count -= before.present_count;
    stats.map_bounce_count -= before.map_bounce_count;
    assert(stats.live_handles == 0);
    assert(stats.created_total == stats.destroyed_total);
    assert(stats.map_bounce_count >= 2);
    assert(stats.present_count == 2);
    assert(stats.draw_count == 1);

#ifdef METAL_TEST
    record_metal_frame(checksum, corner_rgba, center_rgba);
#else
    assert(checksum == 0xf3a88b69u);
    printf("test_com_d3d10_e2e: OK (checksum=0x%08x, center_rgba=%u,%u,%u,%u, created=%llu, destroyed=%llu, bounce_maps=%llu)\n",
           checksum, center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
           (unsigned long long)stats.created_total,
           (unsigned long long)stats.destroyed_total,
           (unsigned long long)stats.map_bounce_count);
#endif
    return 0;
}
