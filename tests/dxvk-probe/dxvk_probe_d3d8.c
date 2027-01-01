/*
 * dxvk_probe_d3d8.c — Standalone x86/x64 Windows PE probe for comparing
 * standard x86 DXVK with the native ARM64 Direct3D 8 backend in
 * crates/umeshu-dxvk/unix/.
 *
 * Outputs deterministic JSON matching the structure of dxvk_probe_d3d11.c:
 *   1. DLL load results (d3d8.dll, optional dxvk_native.dll)
 *   2. Adapter identifier & device caps
 *   3. API HRESULTs
 *   4. Fixed-function D3DFVF_XYZRHW | D3DFVF_DIFFUSE triangle + stateblock test
 *   5. GPU readback pixel checksum (FNV-1a) + corner/center RGBA samples
 *   6. Present + Reset + second Present
 *   7. Resource creation and COM release counts
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "arm64ec.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../crates/umeshu-dxvk/include/umeshu_dxvk_d3d8_defs.h"

typedef struct ProbeD3D8Vertex {
    float x, y, z, rhw;
    UMESHU_D3DCOLOR8 diffuse;
} ProbeD3D8Vertex;

typedef UmeshuIDirect3D8* (WINAPI *pfn_direct3d_create8_t)(UINT);

static uint32_t fnv1a_rows(const uint8_t* pixels, uint32_t pitch, uint32_t width, uint32_t height) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* row = pixels + (size_t)y * pitch;
        for (uint32_t x = 0; x < width * 4u; x++) {
            h ^= row[x];
            h *= 16777619u;
        }
    }
    return h;
}

static LRESULT CALLBACK probe_d3d8_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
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

    HMODULE d3d8_mod = LoadLibraryA("d3d8.dll");
    HMODULE bridge_mod = GetModuleHandleA("dxvk_native.dll");

    HRESULT hr_ident = E_FAIL;
    HRESULT hr_caps = E_FAIL;
    HRESULT hr_device = E_FAIL;
    HRESULT hr_vb = E_FAIL;
    HRESULT hr_lock_vb = E_FAIL;
    HRESULT hr_stateblock = E_FAIL;
    HRESULT hr_draw = E_FAIL;
    HRESULT hr_backbuf = E_FAIL;
    HRESULT hr_img_surf = E_FAIL;
    HRESULT hr_copy_rects = E_FAIL;
    HRESULT hr_lock_read = E_FAIL;
    HRESULT hr_raster = E_FAIL, hr_front = E_FAIL;
    unsigned raster_phases = 0;
    uint32_t front_checksum = 0;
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
    UmeshuIDirect3D8* d3d8 = NULL;
    UmeshuIDirect3DDevice8* dev = NULL;
    UmeshuIDirect3DVertexBuffer8* vb = NULL;
    UmeshuIDirect3DSurface8* backbuf = NULL;
    UmeshuIDirect3DSurface8* readback = NULL;
    DWORD sb_tok = 0;

    if (!d3d8_mod) {
        error_stage = "load_dll";
        goto report;
    }

    pfn_direct3d_create8_t fn_create8 =
        (pfn_direct3d_create8_t)(void*)GetProcAddress(d3d8_mod, "Direct3DCreate8");
    if (!fn_create8) {
        error_stage = "get_proc_address";
        goto report;
    }

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = probe_d3d8_wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "UmeshuDxvkProbeD3D8";
    RegisterClassA(&wc);
    /* Windowed GetFrontBuffer uses desktop coordinates. Give the 64x64
     * readback surface the exact client extent at screen origin so a
     * title bar or the default window position cannot clip the image. */
    hwnd = CreateWindowExA(
        0, wc.lpszClassName, "Umeshu DXVK D3D8 Probe",
        WS_POPUP, 0, 0,
        (int)width, (int)height, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        error_stage = "create_window";
        goto report;
    }
    RECT client;
    POINT origin = {0, 0};
    if (!GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin) ||
        origin.x != 0 || origin.y != 0 || client.left != 0 || client.top != 0 ||
        client.right != (LONG)width || client.bottom != (LONG)height) {
        error_stage = "client_geometry";
        goto report;
    }

    d3d8 = fn_create8(UMESHU_D3D8_SDK_VERSION);
    if (!d3d8) {
        error_stage = "Direct3DCreate8";
        goto report;
    }
    created++;

    UMESHU_D3DADAPTER_IDENTIFIER8 ident;
    memset(&ident, 0, sizeof(ident));
    hr_ident = d3d8->lpVtbl->GetAdapterIdentifier(d3d8, UMESHU_D3DADAPTER_DEFAULT, 0, &ident);
    if (SUCCEEDED(hr_ident)) {
        sanitize_ascii(ident.Description, adapter_name, sizeof(adapter_name));
        vendor_id = ident.VendorId;
        device_id = ident.DeviceId;
    }

    UMESHU_D3DCAPS8 caps;
    memset(&caps, 0, sizeof(caps));
    hr_caps = d3d8->lpVtbl->GetDeviceCaps(d3d8, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3D8_DEVTYPE_HAL, &caps);

    UMESHU_D3DPRESENT_PARAMETERS8 pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = width;
    pp.BackBufferHeight = height;
    pp.BackBufferFormat = UMESHU_D3D8_FMT_A8R8G8B8;
    pp.BackBufferCount = 1u;
    pp.MultiSampleType = UMESHU_D3D8_MULTISAMPLE_NONE;
    pp.SwapEffect = UMESHU_D3D8_SWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = FALSE;
    pp.FullScreen_PresentationInterval = UMESHU_D3D8_PRESENT_INTERVAL_DEFAULT;

    hr_device = d3d8->lpVtbl->CreateDevice(
        d3d8, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3D8_DEVTYPE_HAL,
        hwnd, UMESHU_D3D8_CREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr_device) || !dev) {
        error_stage = "CreateDevice";
        goto report;
    }
    created++;

    UMESHU_D3DDISPLAYMODE8 mode;
    if (FAILED(dev->lpVtbl->GetDisplayMode(dev, &mode)) || !mode.Height) {
        error_stage = "GetDisplayMode";
        goto report;
    }
    DWORD start = GetTickCount();
    do {
        UMESHU_D3DRASTER_STATUS8 status;
        hr_raster = dev->lpVtbl->GetRasterStatus(dev, &status);
        if (FAILED(hr_raster) || (status.InVBlank ? status.ScanLine != 0 : status.ScanLine >= mode.Height)) {
            error_stage = "GetRasterStatus";
            goto report;
        }
        raster_phases |= status.InVBlank ? 1u : 2u;
    } while (raster_phases != 3 && GetTickCount() - start < 500);
    if (raster_phases != 3) {
        error_stage = "GetRasterStatus transition";
        goto report;
    }

    const DWORD kFvf = UMESHU_D3D8_FVF_XYZRHW | UMESHU_D3D8_FVF_DIFFUSE;
    hr_vb = dev->lpVtbl->CreateVertexBuffer(
        dev, (UINT)(sizeof(ProbeD3D8Vertex) * 3u),
        UMESHU_D3D8_USAGE_WRITEONLY | UMESHU_D3D8_USAGE_DYNAMIC,
        kFvf, UMESHU_D3D8_POOL_DEFAULT, &vb);
    if (FAILED(hr_vb) || !vb) {
        error_stage = "CreateVertexBuffer";
        goto report;
    }
    created++;

    BYTE* vb_ptr = NULL;
    hr_lock_vb = vb->lpVtbl->Lock(vb, 0, 0, &vb_ptr, UMESHU_D3D8_LOCK_DISCARD);
    if (FAILED(hr_lock_vb) || !vb_ptr) {
        error_stage = "Lock(VB)";
        goto report;
    }
    {
        const ProbeD3D8Vertex verts[3] = {
            { 32.0f,  6.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255, 255,   0,   0) },
            { 58.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255,   0, 255,   0) },
            {  6.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255,   0,   0, 255) },
        };
        memcpy(vb_ptr, verts, sizeof(verts));
    }
    vb->lpVtbl->Unlock(vb);

    dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_NONE);
    dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_LIGHTING, FALSE);
    dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_ZENABLE, FALSE);

    hr_stateblock = dev->lpVtbl->CreateStateBlock(dev, UMESHU_D3D8_SBT_ALL, &sb_tok);
    if (SUCCEEDED(hr_stateblock) && sb_tok != 0) {
        dev->lpVtbl->CaptureStateBlock(dev, sb_tok);
        dev->lpVtbl->ApplyStateBlock(dev, sb_tok);
        dev->lpVtbl->DeleteStateBlock(dev, sb_tok);
        sb_tok = 0;
    }

    dev->lpVtbl->BeginScene(dev);
    dev->lpVtbl->Clear(dev, 0, NULL, UMESHU_D3D8_CLEAR_TARGET, UMESHU_D3D8_COLOR_ARGB(255, 26, 51, 77), 1.0f, 0);
    dev->lpVtbl->SetVertexShader(dev, kFvf);
    dev->lpVtbl->SetStreamSource(dev, 0, vb, sizeof(ProbeD3D8Vertex));
    hr_draw = dev->lpVtbl->DrawPrimitive(dev, UMESHU_D3D8_PT_TRIANGLELIST, 0, 1);
    dev->lpVtbl->EndScene(dev);
    if (FAILED(hr_draw)) {
        error_stage = "DrawPrimitive";
        goto report;
    }

    hr_backbuf = dev->lpVtbl->GetBackBuffer(dev, 0, UMESHU_D3D8_BACKBUFFER_TYPE_MONO, &backbuf);
    if (FAILED(hr_backbuf) || !backbuf) {
        error_stage = "GetBackBuffer";
        goto report;
    }
    created++;

    hr_img_surf = dev->lpVtbl->CreateImageSurface(dev, width, height, UMESHU_D3D8_FMT_A8R8G8B8, &readback);
    if (FAILED(hr_img_surf) || !readback) {
        error_stage = "CreateImageSurface";
        goto report;
    }
    created++;

    hr_copy_rects = dev->lpVtbl->CopyRects(dev, backbuf, NULL, 0, readback, NULL);
    if (FAILED(hr_copy_rects)) {
        error_stage = "CopyRects";
        goto report;
    }

    {
        UMESHU_D3DLOCKED_RECT8 lr;
        memset(&lr, 0, sizeof(lr));
        hr_lock_read = readback->lpVtbl->LockRect(readback, &lr, NULL, UMESHU_D3D8_LOCK_READONLY);
        if (FAILED(hr_lock_read) || !lr.pBits) {
            error_stage = "LockRect(READ)";
            goto report;
        }
        const uint8_t* px = (const uint8_t*)lr.pBits;
        checksum = fnv1a_rows(px, (uint32_t)lr.Pitch, width, height);
        corner_rgba[0] = px[2]; corner_rgba[1] = px[1]; corner_rgba[2] = px[0]; corner_rgba[3] = px[3];
        const uint8_t* ctr = px + (size_t)(height / 2u) * (size_t)lr.Pitch + (size_t)(width / 2u) * 4u;
        center_rgba[0] = ctr[2]; center_rgba[1] = ctr[1]; center_rgba[2] = ctr[0]; center_rgba[3] = ctr[3];
        readback->lpVtbl->UnlockRect(readback);
    }

    hr_present1 = dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL);
    if (FAILED(hr_present1)) {
        error_stage = "Present(1)";
        goto report;
    }

    /* Use a fresh destination so a successful no-op cannot reuse CopyRects data. */
    readback->lpVtbl->Release(readback); readback = NULL; released++;
    hr_img_surf = dev->lpVtbl->CreateImageSurface(dev, width, height, UMESHU_D3D8_FMT_A8R8G8B8, &readback);
    if (FAILED(hr_img_surf) || !readback) {
        error_stage = "CreateImageSurface(front)";
        goto report;
    }
    created++;
    hr_front = dev->lpVtbl->GetFrontBuffer(dev, readback);
    if (FAILED(hr_front)) {
        error_stage = "GetFrontBuffer";
        goto report;
    }
    UMESHU_D3DLOCKED_RECT8 front;
    if (FAILED(readback->lpVtbl->LockRect(readback, &front, NULL, UMESHU_D3D8_LOCK_READONLY))) {
        error_stage = "LockRect(front)";
        goto report;
    }
    if (front.pBits && front.Pitch >= (int)(width * 4))
        front_checksum = fnv1a_rows(front.pBits, (uint32_t)front.Pitch, width, height);
    if (FAILED(readback->lpVtbl->UnlockRect(readback)) || !front_checksum || front_checksum != checksum) {
        error_stage = "GetFrontBuffer pixels";
        goto report;
    }

    /* Release D3DPOOL_DEFAULT resources (backbuf + dynamic VB) before Reset */
    readback->lpVtbl->Release(readback); readback = NULL; released++;
    backbuf->lpVtbl->Release(backbuf); backbuf = NULL; released++;
    vb->lpVtbl->Release(vb); vb = NULL; released++;

    pp.BackBufferWidth = 128u;
    pp.BackBufferHeight = 96u;
    hr_reset = dev->lpVtbl->Reset(dev, &pp);
    if (FAILED(hr_reset)) {
        error_stage = "Reset";
        goto report;
    }

    hr_present2 = dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL);
    if (FAILED(hr_present2)) {
        error_stage = "Present(2)";
        goto report;
    }

    exit_code = 0;

report:
    if (!bridge_mod) bridge_mod = GetModuleHandleA("dxvk_native.dll");
    if (sb_tok && dev) { dev->lpVtbl->DeleteStateBlock(dev, sb_tok); }
    if (readback) { readback->lpVtbl->Release(readback); released++; }
    if (backbuf)  { backbuf->lpVtbl->Release(backbuf); released++; }
    if (vb)       { vb->lpVtbl->Release(vb); released++; }
    if (dev)      { dev->lpVtbl->Release(dev); released++; }
    if (d3d8)     { d3d8->lpVtbl->Release(d3d8); released++; }
    if (hwnd)     { DestroyWindow(hwnd); }

    printf(
        "{\n"
        "  \"probe\": \"dxvk_probe_d3d8\",\n"
        "  \"arch\": \"%s\",\n"
        "  \"ok\": %s,\n"
        "  \"error_stage\": \"%s\",\n"
        "  \"dlls\": {\"d3d8\": %s, \"dxvk_native_bridge\": %s, \"d3d_arm64ec\": %s},\n"
        "  \"adapter\": {\"name\": \"%s\", \"vendor_id\": \"0x%04x\", \"device_id\": \"0x%04x\"},\n"
        "  \"hresults\": {\n"
        "    \"GetAdapterIdentifier\": \"0x%08x\",\n"
        "    \"GetDeviceCaps\": \"0x%08x\",\n"
        "    \"CreateDevice\": \"0x%08x\",\n"
        "    \"CreateVertexBuffer\": \"0x%08x\",\n"
        "    \"LockVB\": \"0x%08x\",\n"
        "    \"StateBlock\": \"0x%08x\",\n"
        "    \"DrawPrimitive\": \"0x%08x\",\n"
        "    \"GetBackBuffer\": \"0x%08x\",\n"
        "    \"CreateImageSurface\": \"0x%08x\",\n"
        "    \"CopyRects\": \"0x%08x\",\n"
        "    \"LockRead\": \"0x%08x\",\n"
        "    \"GetRasterStatus\": \"0x%08x\",\n"
        "    \"GetFrontBuffer\": \"0x%08x\",\n"
        "    \"Present1\": \"0x%08x\",\n"
        "    \"Reset\": \"0x%08x\",\n"
        "    \"Present2\": \"0x%08x\"\n"
        "  },\n"
        "  \"readback\": {\n"
        "    \"width\": %u, \"height\": %u,\n"
        "    \"raster_phases\": %u, \"front_fnv1a_32\": \"0x%08x\",\n"
        "    \"fnv1a_32\": \"0x%08x\",\n"
        "    \"corner_rgba\": [%u, %u, %u, %u],\n"
        "    \"center_rgba\": [%u, %u, %u, %u]\n"
        "  },\n"
        "  \"resources\": {\"created\": %d, \"released\": %d}\n"
        "}\n",
        (sizeof(void*) == 4 ? "x86" : "x64"),
        (exit_code == 0 ? "true" : "false"),
        error_stage,
        d3d8_mod ? "true" : "false",
        bridge_mod ? "true" : "false", probe_arm64ec(d3d8_mod),
        adapter_name, vendor_id, device_id,
        (unsigned)hr_ident, (unsigned)hr_caps, (unsigned)hr_device,
        (unsigned)hr_vb, (unsigned)hr_lock_vb, (unsigned)hr_stateblock,
        (unsigned)hr_draw, (unsigned)hr_backbuf, (unsigned)hr_img_surf,
        (unsigned)hr_copy_rects, (unsigned)hr_lock_read,
        (unsigned)hr_raster, (unsigned)hr_front,
        (unsigned)hr_present1, (unsigned)hr_reset, (unsigned)hr_present2,
        width, height, raster_phases, front_checksum, checksum,
        corner_rgba[0], corner_rgba[1], corner_rgba[2], corner_rgba[3],
        center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
        created, released);
    return exit_code;
}
