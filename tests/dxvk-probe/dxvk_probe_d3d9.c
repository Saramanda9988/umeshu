/*
 * dxvk_probe_d3d9.c — Standalone x86/x64 Windows PE probe for comparing
 * standard x86 DXVK with the native ARM64 Direct3D 9 backend in
 * crates/umeshu-dxvk/unix/.
 *
 * Uses fixed-function D3DFVF_XYZRHW | D3DFVF_DIFFUSE triangle rendering so
 * there is zero d3dx9 / shader compiler dependency, and outputs deterministic
 * JSON matching dxvk_probe_d3d11.c.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "arm64ec.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../crates/umeshu-dxvk/include/umeshu_dxvk_d3d9_defs.h"

typedef struct ProbeD3D9Vertex {
    float x, y, z, rhw;
    UMESHU_D3DCOLOR diffuse;
} ProbeD3D9Vertex;

typedef UmeshuIDirect3D9* (WINAPI *pfn_direct3d_create9_t)(UINT);

static uint32_t fnv1a_rows(const uint8_t* pixels, int32_t pitch, uint32_t width, uint32_t height) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* row = pixels + (size_t)y * (size_t)pitch;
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

static void sanitize_ascii(const char* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c >= 32 && c < 127 && c != '"' && c != '\\') ? (char)c : '?';
    }
    dst[i] = '\0';
}

int main(void) {
    const UINT width = 64u;
    const UINT height = 64u;
    int created = 0;
    int released = 0;
    int exit_code = 1;

    HMODULE d3d9_mod = LoadLibraryA("d3d9.dll");
    HMODULE bridge_mod = GetModuleHandleA("dxvk_native.dll");

    HRESULT hr_d3d9 = E_FAIL;
    HRESULT hr_ident = E_FAIL;
    HRESULT hr_caps = E_FAIL;
    HRESULT hr_device = E_FAIL;
    HRESULT hr_vb = E_FAIL;
    HRESULT hr_lock_vb = E_FAIL;
    HRESULT hr_backbuf = E_FAIL;
    HRESULT hr_offscreen = E_FAIL;
    HRESULT hr_begin = E_FAIL;
    HRESULT hr_clear = E_FAIL;
    HRESULT hr_draw = E_FAIL;
    HRESULT hr_end = E_FAIL;
    HRESULT hr_rtdata = E_FAIL;
    HRESULT hr_lock_read = E_FAIL;
    HRESULT hr_tss = E_FAIL, hr_sampler = E_FAIL, hr_hidden = E_FAIL;
    UmeshuIDirect3DTexture9* mip = NULL;
    UINT levels = 0;
    HRESULT hr_present1 = E_FAIL;
    HRESULT hr_reset = E_FAIL;
    HRESULT hr_present2 = E_FAIL;

    char adapter_name[128] = "";
    UINT vendor_id = 0, device_id = 0;
    uint32_t checksum = 0;
    uint8_t corner_rgba[4] = {0, 0, 0, 0};
    uint8_t center_rgba[4] = {0, 0, 0, 0};
    const char* error_stage = "none";

    HWND hwnd = NULL;
    UmeshuIDirect3D9* d3d9 = NULL;
    UmeshuIDirect3DDevice9* device = NULL;
    UmeshuIDirect3DVertexBuffer9* vb = NULL;
#ifdef PROBE_D3D9_INDEXED
    UmeshuIDirect3DIndexBuffer9* ib = NULL;
    HRESULT hr_ib = E_FAIL, hr_lock_ib = E_FAIL, hr_set_ib = E_FAIL;
#endif
    UmeshuIDirect3DSurface9* backbuffer = NULL;
    UmeshuIDirect3DSurface9* offscreen = NULL;

    if (!d3d9_mod) {
        error_stage = "load_dll";
        goto report;
    }

    pfn_direct3d_create9_t fn_create9 =
        (pfn_direct3d_create9_t)(void*)GetProcAddress(d3d9_mod, "Direct3DCreate9");
    if (!fn_create9) {
        error_stage = "get_proc_address";
        goto report;
    }

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = probe_wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "UmeshuDxvkProbeD3D9";
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(
        0, wc.lpszClassName, "Umeshu DXVK D3D9 Probe",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        (int)width, (int)height, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        error_stage = "create_window";
        goto report;
    }

    d3d9 = fn_create9(UMESHU_D3D_SDK_VERSION);
    if (!d3d9) {
        error_stage = "Direct3DCreate9";
        goto report;
    }
    hr_d3d9 = UMESHU_D3D_OK;
    created++;

    UMESHU_D3DADAPTER_IDENTIFIER9 ident;
    memset(&ident, 0, sizeof(ident));
    hr_ident = d3d9->lpVtbl->GetAdapterIdentifier(d3d9, UMESHU_D3DADAPTER_DEFAULT, 0, &ident);
    if (SUCCEEDED(hr_ident)) {
        sanitize_ascii(ident.Description, adapter_name, sizeof(adapter_name));
        vendor_id = ident.VendorId;
        device_id = ident.DeviceId;
    }

    UMESHU_D3DCAPS9 caps;
    memset(&caps, 0, sizeof(caps));
    hr_caps = d3d9->lpVtbl->GetDeviceCaps(d3d9, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3DDEVTYPE_HAL, &caps);
    if (FAILED(hr_caps)) { error_stage = "GetDeviceCaps"; goto report; }

    UMESHU_D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = width;
    pp.BackBufferHeight = height;
    pp.BackBufferFormat = UMESHU_D3DFMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = UMESHU_D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    pp.PresentationInterval = UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE;

    hr_device = d3d9->lpVtbl->CreateDevice(
        d3d9, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3DDEVTYPE_HAL,
        hwnd, UMESHU_D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    if (FAILED(hr_device) || !device) {
        error_stage = "CreateDevice";
        goto report;
    }
    created++;

    /* D3DTSS_COLOROP = 1, D3DTOP_SELECTARG1 = 2, D3DSAMP_MAGFILTER = 5. */
    DWORD state = 0;
    if (FAILED(device->lpVtbl->SetTextureStageState(device, 1, 1, 2))) {
        error_stage = "SetTextureStageState";
        goto report;
    }
    hr_tss = device->lpVtbl->GetTextureStageState(device, 1, 1, &state);
    if (FAILED(hr_tss) || state != 2 || FAILED(device->lpVtbl->SetTextureStageState(device, 1, 1, 1))) {
        error_stage = "GetTextureStageState";
        goto report;
    }
    if (FAILED(device->lpVtbl->SetSamplerState(device, 0, 5, UMESHU_D3DTEXF_LINEAR))) {
        error_stage = "SetSamplerState";
        goto report;
    }
    state = 0;
    hr_sampler = device->lpVtbl->GetSamplerState(device, 0, 5, &state);
    if (FAILED(hr_sampler) || state != UMESHU_D3DTEXF_LINEAR) {
        error_stage = "GetSamplerState";
        goto report;
    }
    if (FAILED(device->lpVtbl->CreateTexture(device, 4, 4, 0, UMESHU_D3DUSAGE_AUTOGENMIPMAP,
            UMESHU_D3DFMT_A8R8G8B8, UMESHU_D3DPOOL_MANAGED, &mip, NULL)) || !mip) {
        error_stage = "CreateTexture(AUTOGENMIPMAP)";
        goto report;
    }
    created++;
    levels = mip->lpVtbl->GetLevelCount(mip);
    UMESHU_D3DLOCKED_RECT lock;
    if (levels != 1 || FAILED(mip->lpVtbl->SetAutoGenFilterType(mip, UMESHU_D3DTEXF_POINT)) ||
        mip->lpVtbl->GetAutoGenFilterType(mip) != UMESHU_D3DTEXF_POINT ||
        FAILED(mip->lpVtbl->LockRect(mip, 0, &lock, NULL, 0))) {
        error_stage = "AUTOGENMIPMAP level 0";
        goto report;
    }
    if (lock.pBits && lock.Pitch >= 16) memset(lock.pBits, 0x68, 4u * (unsigned)lock.Pitch);
    if (FAILED(mip->lpVtbl->UnlockRect(mip, 0)) || !lock.pBits || lock.Pitch < 16) {
        error_stage = "UnlockRect(level 0)";
        goto report;
    }
    mip->lpVtbl->GenerateMipSubLevels(mip);
    hr_hidden = mip->lpVtbl->LockRect(mip, 1, &lock, NULL, UMESHU_D3DLOCK_READONLY);
    if (hr_hidden != UMESHU_D3DERR_INVALIDCALL) {
        if (SUCCEEDED(hr_hidden)) mip->lpVtbl->UnlockRect(mip, 1);
        error_stage = "AUTOGENMIPMAP hidden level";
        goto report;
    }
    mip->lpVtbl->Release(mip); mip = NULL; released++;

    const DWORD fvf = UMESHU_D3DFVF_XYZRHW | UMESHU_D3DFVF_DIFFUSE;
    hr_vb = device->lpVtbl->CreateVertexBuffer(
        device, (UINT)(sizeof(ProbeD3D9Vertex) * 3u),
        UMESHU_D3DUSAGE_WRITEONLY, fvf, UMESHU_D3DPOOL_MANAGED, &vb, NULL);
    if (FAILED(hr_vb) || !vb) { error_stage = "CreateVertexBuffer"; goto report; }
    created++;

    void* vb_data = NULL;
    hr_lock_vb = vb->lpVtbl->Lock(vb, 0, (UINT)(sizeof(ProbeD3D9Vertex) * 3u), &vb_data, 0);
    if (FAILED(hr_lock_vb) || !vb_data) { error_stage = "Lock(VB)"; goto report; }
    {
        const ProbeD3D9Vertex verts[3] = {
            { 32.0f,  6.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255, 255,   0,   0) },
            { 58.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255,   0, 255,   0) },
            {  6.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255,   0,   0, 255) },
        };
        memcpy(vb_data, verts, sizeof(verts));
    }
    if (FAILED(vb->lpVtbl->Unlock(vb))) { error_stage = "Unlock(VB)"; goto report; }

#ifdef PROBE_D3D9_INDEXED
    /* Skip an unused element so Lock's byte offset and DrawIndexedPrimitive's
     * element offset are both nonzero. The same triangle must be read back. */
    const uint16_t indices[] = {0, 1, 2};
    void* ib_data = NULL;
    hr_ib = device->lpVtbl->CreateIndexBuffer(
        device, sizeof(indices) + sizeof(uint16_t), UMESHU_D3DUSAGE_WRITEONLY,
        UMESHU_D3DFMT_INDEX16, UMESHU_D3DPOOL_MANAGED, &ib, NULL);
    if (FAILED(hr_ib) || !ib) { error_stage = "CreateIndexBuffer"; goto report; }
    created++;
    hr_lock_ib = ib->lpVtbl->Lock(ib, sizeof(uint16_t), sizeof(indices), &ib_data, 0);
    if (FAILED(hr_lock_ib) || !ib_data) { error_stage = "Lock(IB)"; goto report; }
    memcpy(ib_data, indices, sizeof(indices));
    if (FAILED(ib->lpVtbl->Unlock(ib))) { error_stage = "Unlock(IB)"; goto report; }
#endif

    hr_backbuf = device->lpVtbl->GetBackBuffer(device, 0, 0, UMESHU_D3DBACKBUFFER_TYPE_MONO, &backbuffer);
    if (FAILED(hr_backbuf) || !backbuffer) { error_stage = "GetBackBuffer"; goto report; }
    created++;

    hr_offscreen = device->lpVtbl->CreateOffscreenPlainSurface(
        device, width, height, UMESHU_D3DFMT_A8R8G8B8, UMESHU_D3DPOOL_SYSTEMMEM, &offscreen, NULL);
    if (FAILED(hr_offscreen) || !offscreen) { error_stage = "CreateOffscreenPlainSurface"; goto report; }
    created++;

    device->lpVtbl->SetRenderState(device, UMESHU_D3DRS_LIGHTING, FALSE);
    device->lpVtbl->SetRenderState(device, UMESHU_D3DRS_CULLMODE, UMESHU_D3DCULL_NONE);
    device->lpVtbl->SetRenderState(device, UMESHU_D3DRS_ZENABLE, FALSE);

    hr_begin = device->lpVtbl->BeginScene(device);
    if (FAILED(hr_begin)) { error_stage = "BeginScene"; goto report; }

    hr_clear = device->lpVtbl->Clear(device, 0, NULL, UMESHU_D3DCLEAR_TARGET, UMESHU_D3DCOLOR_ARGB(255, 26, 51, 77), 1.0f, 0);
    if (FAILED(hr_clear)) { error_stage = "Clear"; goto report; }

    device->lpVtbl->SetFVF(device, fvf);
    if (FAILED(device->lpVtbl->SetStreamSource(device, 0, vb, 0, sizeof(ProbeD3D9Vertex)))) {
        error_stage = "SetStreamSource";
        goto report;
    }
#ifdef PROBE_D3D9_INDEXED
    hr_set_ib = device->lpVtbl->SetIndices(device, ib);
    if (FAILED(hr_set_ib)) { error_stage = "SetIndices"; goto report; }
    hr_draw = device->lpVtbl->DrawIndexedPrimitive(device, UMESHU_D3DPT_TRIANGLELIST, 0, 0, 3, 1, 1);
    if (FAILED(hr_draw)) { error_stage = "DrawIndexedPrimitive"; goto report; }
    if (FAILED(device->lpVtbl->SetIndices(device, NULL))) { error_stage = "UnbindIndices"; goto report; }
#else
    hr_draw = device->lpVtbl->DrawPrimitive(device, UMESHU_D3DPT_TRIANGLELIST, 0, 1);
    if (FAILED(hr_draw)) { error_stage = "DrawPrimitive"; goto report; }
#endif

    hr_end = device->lpVtbl->EndScene(device);
    if (FAILED(hr_end)) { error_stage = "EndScene"; goto report; }

    hr_rtdata = device->lpVtbl->GetRenderTargetData(device, backbuffer, offscreen);
    if (FAILED(hr_rtdata)) { error_stage = "GetRenderTargetData"; goto report; }

    {
        UMESHU_D3DLOCKED_RECT lr;
        memset(&lr, 0, sizeof(lr));
        hr_lock_read = offscreen->lpVtbl->LockRect(offscreen, &lr, NULL, UMESHU_D3DLOCK_READONLY);
        if (FAILED(hr_lock_read) || !lr.pBits) { error_stage = "LockRect(READ)"; goto report; }
        const uint8_t* pixels = (const uint8_t*)lr.pBits;
        checksum = fnv1a_rows(pixels, lr.Pitch, width, height);
        /* A8R8G8B8 memory layout is BGRA -> report RGBA */
        corner_rgba[0] = pixels[2]; corner_rgba[1] = pixels[1]; corner_rgba[2] = pixels[0]; corner_rgba[3] = pixels[3];
        const uint8_t* c = pixels + (size_t)(height / 2u) * (size_t)lr.Pitch + (size_t)(width / 2u) * 4u;
        center_rgba[0] = c[2]; center_rgba[1] = c[1]; center_rgba[2] = c[0]; center_rgba[3] = c[3];
        offscreen->lpVtbl->UnlockRect(offscreen);
    }

    hr_present1 = device->lpVtbl->Present(device, NULL, NULL, NULL, NULL);
    if (FAILED(hr_present1)) { error_stage = "Present(1)"; goto report; }

    /* Release backbuffer before Reset (required by D3D9) */
    backbuffer->lpVtbl->Release(backbuffer); backbuffer = NULL; released++;

    pp.BackBufferWidth = 128u;
    pp.BackBufferHeight = 96u;
    hr_reset = device->lpVtbl->Reset(device, &pp);
    if (FAILED(hr_reset)) { error_stage = "Reset"; goto report; }

    hr_present2 = device->lpVtbl->Present(device, NULL, NULL, NULL, NULL);
    if (FAILED(hr_present2)) { error_stage = "Present(2)"; goto report; }

    exit_code = 0;

report:
    if (mip) { mip->lpVtbl->Release(mip); released++; }
    if (!bridge_mod) bridge_mod = GetModuleHandleA("dxvk_native.dll");
    if (offscreen)  { offscreen->lpVtbl->Release(offscreen); released++; }
    if (backbuffer) { backbuffer->lpVtbl->Release(backbuffer); released++; }
#ifdef PROBE_D3D9_INDEXED
    if (ib)         { ib->lpVtbl->Release(ib); released++; }
#endif
    if (vb)         { vb->lpVtbl->Release(vb); released++; }
    if (device)     { device->lpVtbl->Release(device); released++; }
    if (d3d9)       { d3d9->lpVtbl->Release(d3d9); released++; }
    if (hwnd)       { DestroyWindow(hwnd); }

    printf(
        "{\n"
        "  \"probe\": \"dxvk_probe_d3d9\",\n"
        "  \"arch\": \"%s\",\n"
        "  \"ok\": %s,\n"
        "  \"error_stage\": \"%s\",\n"
        "  \"dlls\": {\"d3d9\": %s, \"dxvk_native_bridge\": %s, \"d3d_arm64ec\": %s},\n"
        "  \"adapter\": {\"name\": \"%s\", \"vendor_id\": \"0x%04x\", \"device_id\": \"0x%04x\"},\n"
        "  \"hresults\": {\n"
        "    \"Direct3DCreate9\": \"0x%08x\",\n"
        "    \"GetAdapterIdentifier\": \"0x%08x\",\n"
        "    \"GetDeviceCaps\": \"0x%08x\",\n"
        "    \"CreateDevice\": \"0x%08x\",\n"
        "    \"CreateVertexBuffer\": \"0x%08x\",\n"
        "    \"LockVB\": \"0x%08x\",\n"
        "    \"GetBackBuffer\": \"0x%08x\",\n"
        "    \"CreateOffscreenPlainSurface\": \"0x%08x\",\n"
        "    \"BeginScene\": \"0x%08x\",\n"
        "    \"Clear\": \"0x%08x\",\n"
#ifdef PROBE_D3D9_INDEXED
        "    \"CreateIndexBuffer\": \"0x%08x\",\n"
        "    \"LockIB\": \"0x%08x\",\n"
        "    \"SetIndices\": \"0x%08x\",\n"
        "    \"DrawIndexedPrimitive\": \"0x%08x\",\n"
#else
        "    \"DrawPrimitive\": \"0x%08x\",\n"
#endif
        "    \"EndScene\": \"0x%08x\",\n"
        "    \"GetRenderTargetData\": \"0x%08x\",\n"
        "    \"LockRead\": \"0x%08x\",\n"
        "    \"GetTextureStageState\": \"0x%08x\",\n"
        "    \"GetSamplerState\": \"0x%08x\",\n"
        "    \"LockHiddenMip\": \"0x%08x\",\n"
        "    \"Present1\": \"0x%08x\",\n"
        "    \"Reset\": \"0x%08x\",\n"
        "    \"Present2\": \"0x%08x\"\n"
        "  },\n"
        "  \"readback\": {\n"
        "    \"width\": %u, \"height\": %u,\n"
        "    \"autogen_levels\": %u,\n"
        "    \"fnv1a_32\": \"0x%08x\",\n"
        "    \"corner_rgba\": [%u, %u, %u, %u],\n"
        "    \"center_rgba\": [%u, %u, %u, %u]\n"
        "  },\n"
        "  \"resources\": {\"created\": %d, \"released\": %d}\n"
        "}\n",
        (sizeof(void*) == 4 ? "x86" : "x64"),
        (exit_code == 0 ? "true" : "false"),
        error_stage,
        d3d9_mod ? "true" : "false",
        bridge_mod ? "true" : "false", probe_arm64ec(d3d9_mod),
        adapter_name, vendor_id, device_id,
        (unsigned)hr_d3d9, (unsigned)hr_ident, (unsigned)hr_caps, (unsigned)hr_device,
        (unsigned)hr_vb, (unsigned)hr_lock_vb, (unsigned)hr_backbuf, (unsigned)hr_offscreen,
        (unsigned)hr_begin, (unsigned)hr_clear,
#ifdef PROBE_D3D9_INDEXED
        (unsigned)hr_ib, (unsigned)hr_lock_ib, (unsigned)hr_set_ib,
#endif
        (unsigned)hr_draw, (unsigned)hr_end,
        (unsigned)hr_rtdata, (unsigned)hr_lock_read,
        (unsigned)hr_tss, (unsigned)hr_sampler, (unsigned)hr_hidden,
        (unsigned)hr_present1, (unsigned)hr_reset, (unsigned)hr_present2,
        width, height, levels, checksum,
        corner_rgba[0], corner_rgba[1], corner_rgba[2], corner_rgba[3],
        center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
        created, released);
    return exit_code;
}
