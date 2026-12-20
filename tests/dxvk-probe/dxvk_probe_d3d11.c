/*
 * dxvk_probe_d3d11.c — Standalone x86/x64 Windows PE probe for comparing
 * standard x86 DXVK vs Umeshu's ARM64 native DXVK backend.
 *
 * Implements the Stage 1 + Stage 2 verification scenario from
 * dxvk-arm64-native-backend.md and outputs deterministic JSON covering:
 *   1. DLL load results (dxgi.dll, d3d11.dll, optional dxvk_native.dll)
 *   2. API HRESULTs
 *   3. Adapter, device, feature level, and swapchain creation results
 *   4. GPU readback pixel checksum (FNV-1a) + corner/center RGBA samples
 *   5. Resource creation and COM release counts
 *   6. ResizeBuffers + second Present result
 *   7. Error diagnostics
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../dxvk-native/include/umeshu_dxvk_d3d11_defs.h"

typedef struct ProbeVertex {
    float x, y, z, w;
    float r, g, b, a;
} ProbeVertex;

/*
 * MD5-signed SM4.0 DXBC shaders (no d3dcompiler_47.dll dependency):
 *   VS: float4 main(float4 pos : POSITION, float4 col : COLOR) -> SV_Position, COLOR
 *   PS: float4 main(float4 pos : SV_Position, float4 col : COLOR) -> SV_Target0
 */
static const uint32_t kProbeVertexShaderDxbc[] = {
    0x43425844u, 0x8cc44d42u, 0x488825dau, 0x49d74492u, 0x54204b91u, 0x00000001u, 0x00000140u, 0x00000003u,
    0x0000002cu, 0x0000007cu, 0x000000d0u, 0x4e475349u, 0x00000048u, 0x00000002u, 0x00000008u, 0x00000038u,
    0x00000000u, 0x00000000u, 0x00000003u, 0x00000000u, 0x00000f0fu, 0x00000041u, 0x00000000u, 0x00000000u,
    0x00000003u, 0x00000001u, 0x00000f0fu, 0x49534f50u, 0x4e4f4954u, 0x4c4f4300u, 0xab00524fu, 0x4e47534fu,
    0x0000004cu, 0x00000002u, 0x00000008u, 0x00000038u, 0x00000000u, 0x00000001u, 0x00000003u, 0x00000000u,
    0x0000000fu, 0x00000044u, 0x00000000u, 0x00000000u, 0x00000003u, 0x00000001u, 0x0000000fu, 0x505f5653u,
    0x7469736fu, 0x006e6f69u, 0x4f4c4f43u, 0xabab0052u, 0x52444853u, 0x00000068u, 0x00010040u, 0x0000001au,
    0x0300005fu, 0x001010f2u, 0x00000000u, 0x0300005fu, 0x001010f2u, 0x00000001u, 0x04000067u, 0x001020f2u,
    0x00000000u, 0x00000001u, 0x03000065u, 0x001020f2u, 0x00000001u, 0x05000036u, 0x001020f2u, 0x00000000u,
    0x00101e46u, 0x00000000u, 0x05000036u, 0x001020f2u, 0x00000001u, 0x00101e46u, 0x00000001u, 0x0100003eu,
};

static const uint32_t kProbePixelShaderDxbc[] = {
    0x43425844u, 0x3afa3759u, 0xa63b7366u, 0xe6a1fc46u, 0x790097eau, 0x00000001u, 0x000000f4u, 0x00000003u,
    0x0000002cu, 0x00000080u, 0x000000b4u, 0x4e475349u, 0x0000004cu, 0x00000002u, 0x00000008u, 0x00000038u,
    0x00000000u, 0x00000001u, 0x00000003u, 0x00000000u, 0x0000000fu, 0x00000044u, 0x00000000u, 0x00000000u,
    0x00000003u, 0x00000001u, 0x00000f0fu, 0x505f5653u, 0x7469736fu, 0x006e6f69u, 0x4f4c4f43u, 0xabab0052u,
    0x4e47534fu, 0x0000002cu, 0x00000001u, 0x00000008u, 0x00000020u, 0x00000000u, 0x00000000u, 0x00000003u,
    0x00000000u, 0x0000000fu, 0x545f5653u, 0x65677261u, 0xabab0074u, 0x52444853u, 0x00000038u, 0x00000040u,
    0x0000000eu, 0x03001062u, 0x001010f2u, 0x00000001u, 0x03000065u, 0x001020f2u, 0x00000000u, 0x05000036u,
    0x001020f2u, 0x00000000u, 0x00101e46u, 0x00000001u, 0x0100003eu,
};

typedef HRESULT (WINAPI *pfn_create_dxgi_factory1_t)(UmeshuRefIID, void**);
typedef HRESULT (WINAPI *pfn_d3d11_create_dev_sc_t)(
    UmeshuIDXGIAdapter1*, UINT, HMODULE, UINT, const UINT*, UINT, UINT,
    const UMESHU_DXGI_SWAP_CHAIN_DESC*, UmeshuIDXGISwapChain**,
    UmeshuID3D11Device**, UINT*, UmeshuID3D11DeviceContext**);

static uint32_t fnv1a_rows(const uint8_t* pixels, uint32_t row_pitch, uint32_t width, uint32_t height) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* row = pixels + (size_t)y * row_pitch;
        for (uint32_t x = 0; x < width * 4u; x++) {
            h ^= row[x];
            h *= 16777619u;
        }
    }
    return h;
}

static LRESULT CALLBACK probe_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void utf16_to_ascii(const WCHAR* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap && src[i] != 0; i++) {
        WCHAR c = src[i];
        dst[i] = (c >= 32 && c < 127 && c != '"' && c != '\\') ? (char)c : '?';
    }
    dst[i] = '\0';
}

int main(void) {
    const UINT width = 64;
    const UINT height = 64;
    int created = 0;
    int released = 0;
    int exit_code = 1;

    HMODULE dxgi_mod = LoadLibraryA("dxgi.dll");
    HMODULE d3d11_mod = LoadLibraryA("d3d11.dll");
    HMODULE bridge_mod = GetModuleHandleA("dxvk_native.dll");

    HRESULT hr_factory = E_FAIL;
    HRESULT hr_adapter = E_FAIL;
    HRESULT hr_device = E_FAIL;
    HRESULT hr_vb = E_FAIL;
    HRESULT hr_vs = E_FAIL;
    HRESULT hr_ps = E_FAIL;
    HRESULT hr_layout = E_FAIL;
    HRESULT hr_backbuf = E_FAIL;
    HRESULT hr_rtv = E_FAIL;
    HRESULT hr_staging = E_FAIL;
    HRESULT hr_map_vb = E_FAIL;
    HRESULT hr_map_read = E_FAIL;
    HRESULT hr_present1 = E_FAIL;
    HRESULT hr_resize = E_FAIL;
    HRESULT hr_present2 = E_FAIL;

    char adapter_name[128] = "";
    UINT vendor_id = 0, device_id = 0, feature_level = 0;
    uint32_t checksum = 0;
    uint8_t corner_px[4] = {0, 0, 0, 0};
    uint8_t center_px[4] = {0, 0, 0, 0};
    const char* error_stage = "none";

    HWND hwnd = NULL;
    UmeshuIDXGIFactory1* factory = NULL;
    UmeshuIDXGIAdapter1* adapter = NULL;
    UmeshuIDXGISwapChain* swapchain = NULL;
    UmeshuID3D11Device* device = NULL;
    UmeshuID3D11DeviceContext* ctx = NULL;
    UmeshuID3D11Buffer* vb = NULL;
    UmeshuID3D11VertexShader* vs = NULL;
    UmeshuID3D11PixelShader* ps = NULL;
    UmeshuID3D11InputLayout* layout = NULL;
    UmeshuID3D11Texture2D* backbuffer = NULL;
    UmeshuID3D11RenderTargetView* rtv = NULL;
    UmeshuID3D11Texture2D* staging = NULL;

    if (!dxgi_mod || !d3d11_mod) {
        error_stage = "load_dll";
        goto report;
    }

    pfn_create_dxgi_factory1_t fn_factory =
        (pfn_create_dxgi_factory1_t)(void*)GetProcAddress(dxgi_mod, "CreateDXGIFactory1");
    pfn_d3d11_create_dev_sc_t fn_create_dev_sc =
        (pfn_d3d11_create_dev_sc_t)(void*)GetProcAddress(d3d11_mod, "D3D11CreateDeviceAndSwapChain");
    if (!fn_factory || !fn_create_dev_sc) {
        error_stage = "get_proc_address";
        goto report;
    }

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = probe_wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "UmeshuDxvkProbeD3D11";
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(
        0, wc.lpszClassName, "Umeshu DXVK D3D11 Probe",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        (int)width, (int)height, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        error_stage = "create_window";
        goto report;
    }

    hr_factory = fn_factory(&UMESHU_IID_IDXGIFactory1, (void**)&factory);
    if (FAILED(hr_factory) || !factory) { error_stage = "CreateDXGIFactory1"; goto report; }
    created++;

    hr_adapter = factory->lpVtbl->EnumAdapters1(factory, 0, &adapter);
    if (FAILED(hr_adapter) || !adapter) { error_stage = "EnumAdapters1"; goto report; }
    created++;

    UMESHU_DXGI_ADAPTER_DESC1 adesc;
    memset(&adesc, 0, sizeof(adesc));
    if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &adesc))) {
        utf16_to_ascii(adesc.Description, adapter_name, sizeof(adapter_name));
        vendor_id = adesc.VendorId;
        device_id = adesc.DeviceId;
    }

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
    scd.OutputWindow = hwnd;
    scd.Windowed = TRUE;
    scd.SwapEffect = UMESHU_DXGI_SWAP_EFFECT_DISCARD;

    const UINT levels[] = { UMESHU_D3D_FEATURE_LEVEL_11_0, UMESHU_D3D_FEATURE_LEVEL_10_1, UMESHU_D3D_FEATURE_LEVEL_10_0 };
    hr_device = fn_create_dev_sc(
        adapter, UMESHU_D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
        levels, 3, UMESHU_D3D11_SDK_VERSION,
        &scd, &swapchain, &device, &feature_level, &ctx);
    if (FAILED(hr_device) || !device || !ctx || !swapchain) {
        error_stage = "D3D11CreateDeviceAndSwapChain";
        goto report;
    }
    created += 3;

    /* Create dynamic vertex buffer and upload triangle via Map/Unmap */
    UMESHU_D3D11_BUFFER_DESC vbd;
    memset(&vbd, 0, sizeof(vbd));
    vbd.ByteWidth = (UINT)(sizeof(ProbeVertex) * 3);
    vbd.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = UMESHU_D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
    hr_vb = device->lpVtbl->CreateBuffer(device, &vbd, NULL, &vb);
    if (FAILED(hr_vb) || !vb) { error_stage = "CreateBuffer"; goto report; }
    created++;

    UMESHU_D3D11_MAPPED_SUBRESOURCE mapped_vb;
    hr_map_vb = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)vb, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &mapped_vb);
    if (FAILED(hr_map_vb) || !mapped_vb.pData) { error_stage = "Map(VB)"; goto report; }
    {
        const ProbeVertex verts[3] = {
            {  0.0f,  0.8f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 1.0f },
            {  0.8f, -0.8f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f, 1.0f },
            { -0.8f, -0.8f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f, 1.0f },
        };
        memcpy(mapped_vb.pData, verts, sizeof(verts));
    }
    ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)vb, 0);

    hr_vs = device->lpVtbl->CreateVertexShader(device, kProbeVertexShaderDxbc, sizeof(kProbeVertexShaderDxbc), NULL, &vs);
    if (FAILED(hr_vs) || !vs) { error_stage = "CreateVertexShader"; goto report; }
    created++;

    hr_ps = device->lpVtbl->CreatePixelShader(device, kProbePixelShaderDxbc, sizeof(kProbePixelShaderDxbc), NULL, &ps);
    if (FAILED(hr_ps) || !ps) { error_stage = "CreatePixelShader"; goto report; }
    created++;

    {
        const UMESHU_D3D11_INPUT_ELEMENT_DESC elems[2] = {
            { "POSITION", 0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  0, 0 },
            { "COLOR",    0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, 0, 0 },
        };
        hr_layout = device->lpVtbl->CreateInputLayout(
            device, elems, 2, kProbeVertexShaderDxbc, sizeof(kProbeVertexShaderDxbc), &layout);
    }
    if (FAILED(hr_layout) || !layout) { error_stage = "CreateInputLayout"; goto report; }
    created++;

    hr_backbuf = swapchain->lpVtbl->GetBuffer(swapchain, 0, &UMESHU_IID_ID3D11Texture2D, (void**)&backbuffer);
    if (FAILED(hr_backbuf) || !backbuffer) { error_stage = "GetBuffer"; goto report; }
    created++;

    hr_rtv = device->lpVtbl->CreateRenderTargetView(device, (UmeshuID3D11Resource*)backbuffer, NULL, &rtv);
    if (FAILED(hr_rtv) || !rtv) { error_stage = "CreateRenderTargetView"; goto report; }
    created++;

    /* Clear and draw colored triangle */
    {
        const FLOAT clear_rgba[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
        const UMESHU_D3D11_VIEWPORT vp = { 0.0f, 0.0f, (FLOAT)width, (FLOAT)height, 0.0f, 1.0f };
        const UINT stride = sizeof(ProbeVertex);
        const UINT offset = 0;

        ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, clear_rgba);
        ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
        ctx->lpVtbl->IASetInputLayout(ctx, layout);
        ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &offset);
        ctx->lpVtbl->IASetPrimitiveTopology(ctx, UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->lpVtbl->VSSetShader(ctx, vs, NULL, 0);
        ctx->lpVtbl->PSSetShader(ctx, ps, NULL, 0);
        ctx->lpVtbl->Draw(ctx, 3, 0);
    }

    /* GPU readback into staging texture */
    {
        UMESHU_D3D11_TEXTURE2D_DESC st;
        memset(&st, 0, sizeof(st));
        st.Width = width;
        st.Height = height;
        st.MipLevels = 1;
        st.ArraySize = 1;
        st.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        st.SampleDesc.Count = 1;
        st.Usage = UMESHU_D3D11_USAGE_STAGING;
        st.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        hr_staging = device->lpVtbl->CreateTexture2D(device, &st, NULL, &staging);
        if (FAILED(hr_staging) || !staging) { error_stage = "CreateTexture2D(staging)"; goto report; }
        created++;
    }
    ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)staging, (UmeshuID3D11Resource*)backbuffer);
    {
        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped_tex;
        hr_map_read = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)staging, 0, UMESHU_D3D11_MAP_READ, 0, &mapped_tex);
        if (FAILED(hr_map_read) || !mapped_tex.pData) { error_stage = "Map(READ)"; goto report; }
        const uint8_t* pixels = (const uint8_t*)mapped_tex.pData;
        checksum = fnv1a_rows(pixels, mapped_tex.RowPitch, width, height);
        memcpy(corner_px, pixels, 4);
        memcpy(center_px, pixels + (size_t)(height / 2) * mapped_tex.RowPitch + (size_t)(width / 2) * 4u, 4);
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)staging, 0);
    }

    hr_present1 = swapchain->lpVtbl->Present(swapchain, 0, 0);
    if (FAILED(hr_present1)) { error_stage = "Present(1)"; goto report; }

    /* Release backbuffer & RTV before ResizeBuffers */
    rtv->lpVtbl->Release(rtv); rtv = NULL; released++;
    backbuffer->lpVtbl->Release(backbuffer); backbuffer = NULL; released++;

    hr_resize = swapchain->lpVtbl->ResizeBuffers(swapchain, 2, 128, 96, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    if (FAILED(hr_resize)) { error_stage = "ResizeBuffers"; goto report; }

    hr_present2 = swapchain->lpVtbl->Present(swapchain, 0, 0);
    if (FAILED(hr_present2)) { error_stage = "Present(2)"; goto report; }

    exit_code = 0;

report:
    if (!bridge_mod) bridge_mod = GetModuleHandleA("dxvk_native.dll");
    if (staging)    { staging->lpVtbl->Release(staging); released++; }
    if (rtv)        { rtv->lpVtbl->Release(rtv); released++; }
    if (backbuffer) { backbuffer->lpVtbl->Release(backbuffer); released++; }
    if (layout)     { layout->lpVtbl->Release(layout); released++; }
    if (ps)         { ps->lpVtbl->Release(ps); released++; }
    if (vs)         { vs->lpVtbl->Release(vs); released++; }
    if (vb)         { vb->lpVtbl->Release(vb); released++; }
    if (swapchain)  { swapchain->lpVtbl->Release(swapchain); released++; }
    if (ctx)        { ctx->lpVtbl->Release(ctx); released++; }
    if (device)     { device->lpVtbl->Release(device); released++; }
    if (adapter)    { adapter->lpVtbl->Release(adapter); released++; }
    if (factory)    { factory->lpVtbl->Release(factory); released++; }
    if (hwnd)       { DestroyWindow(hwnd); }

    printf(
        "{\n"
        "  \"probe\": \"dxvk_probe_d3d11\",\n"
        "  \"arch\": \"%s\",\n"
        "  \"ok\": %s,\n"
        "  \"error_stage\": \"%s\",\n"
        "  \"dlls\": {\"dxgi\": %s, \"d3d11\": %s, \"dxvk_native_bridge\": %s},\n"
        "  \"adapter\": {\"name\": \"%s\", \"vendor_id\": \"0x%04x\", \"device_id\": \"0x%04x\"},\n"
        "  \"feature_level\": \"0x%04x\",\n"
        "  \"hresults\": {\n"
        "    \"CreateDXGIFactory1\": \"0x%08x\",\n"
        "    \"EnumAdapters1\": \"0x%08x\",\n"
        "    \"D3D11CreateDeviceAndSwapChain\": \"0x%08x\",\n"
        "    \"CreateBuffer\": \"0x%08x\",\n"
        "    \"MapVB\": \"0x%08x\",\n"
        "    \"CreateVertexShader\": \"0x%08x\",\n"
        "    \"CreatePixelShader\": \"0x%08x\",\n"
        "    \"CreateInputLayout\": \"0x%08x\",\n"
        "    \"GetBuffer\": \"0x%08x\",\n"
        "    \"CreateRenderTargetView\": \"0x%08x\",\n"
        "    \"CreateStaging\": \"0x%08x\",\n"
        "    \"MapRead\": \"0x%08x\",\n"
        "    \"Present1\": \"0x%08x\",\n"
        "    \"ResizeBuffers\": \"0x%08x\",\n"
        "    \"Present2\": \"0x%08x\"\n"
        "  },\n"
        "  \"readback\": {\n"
        "    \"width\": %u, \"height\": %u,\n"
        "    \"fnv1a_32\": \"0x%08x\",\n"
        "    \"corner_rgba\": [%u, %u, %u, %u],\n"
        "    \"center_rgba\": [%u, %u, %u, %u]\n"
        "  },\n"
        "  \"resources\": {\"created\": %d, \"released\": %d}\n"
        "}\n",
        (sizeof(void*) == 4 ? "x86" : "x64"),
        (exit_code == 0 ? "true" : "false"),
        error_stage,
        dxgi_mod ? "true" : "false",
        d3d11_mod ? "true" : "false",
        bridge_mod ? "true" : "false",
        adapter_name, vendor_id, device_id,
        feature_level,
        (unsigned)hr_factory, (unsigned)hr_adapter, (unsigned)hr_device,
        (unsigned)hr_vb, (unsigned)hr_map_vb, (unsigned)hr_vs, (unsigned)hr_ps,
        (unsigned)hr_layout, (unsigned)hr_backbuf, (unsigned)hr_rtv,
        (unsigned)hr_staging, (unsigned)hr_map_read,
        (unsigned)hr_present1, (unsigned)hr_resize, (unsigned)hr_present2,
        width, height, checksum,
        corner_px[0], corner_px[1], corner_px[2], corner_px[3],
        center_px[0], center_px[1], center_px[2], center_px[3],
        created, released);
    return exit_code;
}
