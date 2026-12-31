#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

/*
 * End-to-end host test exercising the REAL D3D8 COM proxy DLL code
 * (d3d8_proxy.c + proxy_common.c) over the ARM64 Unix dispatcher
 * (unix_dispatch.cpp + handle_table.hpp + backend_d3d8_mock.cpp).
 *
 * Coverage:
 *   - Direct3DCreate8 + GetAdapterIdentifier + GetDeviceCaps
 *   - CreateDevice (windowed 64x64 A8R8G8B8)
 *   - CreateVertexBuffer + Lock/Unlock with UMESHU_DXMT_FORCE_BOUNCE=1
 *   - SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE)
 *   - CreateStateBlock / CaptureStateBlock / ApplyStateBlock / DeleteStateBlock
 *   - BeginScene / Clear / DrawPrimitive / EndScene
 *   - GetBackBuffer + CreateImageSurface + CopyRects + LockRect pixel
 *     verification (corner & center + FNV-1a checksum)
 *   - Present + Reset (after releasing backbuffer) + second Present
 *   - Reverse-order Release + live_handles == 0
 */

#include "proxy_common.h"
#include "umeshu_dxmt_d3d8_abi.h"
#include "umeshu_dxmt_d3d8_defs.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include "d3d_cache_test.h"

typedef struct D3D8TestVertex {
    float x, y, z, rhw;
    UMESHU_D3DCOLOR8 diffuse;
} D3D8TestVertex;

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

static void set_scalars(UmeshuIDirect3DDevice8* dev, DWORD value, unsigned count) {
    EXPECT_CALLS(count, dev->lpVtbl->SetRenderState(dev, 7, value));
    EXPECT_CALLS(count, dev->lpVtbl->SetTextureStageState(dev, 7, 1, value));
    EXPECT_CALLS(count, dev->lpVtbl->SetVertexShader(dev, value));
}

static UmeshuIDirect3DDevice8* shared_device;
static UMESHU_D3DPRESENT_PARAMETERS8 reset_params;

static UmeshuIDirect3DSurface8* competing_buffer;
static DWORD shared_token;

static void apply_block(void) {
    assert(shared_device->lpVtbl->ApplyStateBlock(shared_device, shared_token) == S_OK);
}

static void fetch_buffer(void) {
    assert(shared_device->lpVtbl->GetBackBuffer(shared_device, 0, 0, &competing_buffer) == S_OK);
}

static void reset_device(void) {
    assert(shared_device->lpVtbl->Reset(shared_device, &reset_params) == S_OK);
}

static void test_device_cache(UmeshuIDirect3DDevice8* dev, UMESHU_D3DPRESENT_PARAMETERS8 pp) {
    umeshu_test_dispatch = count_dispatch;
    const uint64_t baseline = live_handles();
    UmeshuIDirect3DSurface8 *first, *again, *other, *fresh;
    UmeshuIDirect3DSwapChain8* sc;
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &first));
    for (unsigned i = 0; i < 1024; ++i) {
        EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &again));
        assert(again == first);
    }
    assert(live_handles() == baseline + 1);
    for (unsigned i = 1024; i; --i) assert(first->lpVtbl->Release(first) == i);
    assert(dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc) == S_OK);
    umeshu_test_dispatch = check_dirty_dispatch;
    assert(sc->lpVtbl->Present(sc, NULL, NULL, NULL, (const RGNDATA*)&test_region) == S_OK);
    umeshu_test_dispatch = count_dispatch;
    EXPECT_CALLS(1, sc->lpVtbl->GetBackBuffer(sc, 0, 0, &other));
    EXPECT_CALLS(0, sc->lpVtbl->GetBackBuffer(sc, 0, 0, &again));
    assert(other != first && again == other && live_handles() == baseline + 3);
    assert(again->lpVtbl->Release(again) == 1);

    set_scalars(dev, 2, 1);
    set_scalars(dev, 2, 0);
    DWORD handle;
    const DWORD decl[] = {0x20000000, 0x40020000, 0xffffffff};
    assert(dev->lpVtbl->CreateVertexShader(dev, decl, NULL, &handle, 0) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->SetVertexShader(dev, handle));
    EXPECT_CALLS(0, dev->lpVtbl->SetVertexShader(dev, handle));
    EXPECT_CALLS(1, dev->lpVtbl->DeleteVertexShader(dev, handle));
    fail_opcode = UMESHU_DXMT_OP_D3D8_DEV_SET_VERTEX_SHADER;
    assert(dev->lpVtbl->SetVertexShader(dev, handle) == E_FAIL);
    fail_opcode = 0;
    set_scalars(dev, 4, 1);
    assert(dev->lpVtbl->BeginStateBlock(dev) == S_OK);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 2, 1);
    DWORD token, shader;
    assert(dev->lpVtbl->EndStateBlock(dev, &token) == S_OK);
    assert(dev->lpVtbl->GetVertexShader(dev, &shader) == S_OK && shader == 4);
    set_scalars(dev, 4, 1);
    assert(dev->lpVtbl->ApplyStateBlock(dev, token) == S_OK);
    assert(dev->lpVtbl->GetVertexShader(dev, &shader) == S_OK && shader == 2);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 4, 0);
    shared_device = dev;
    shared_token = token;
    after_dispatch = apply_block;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 3));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 3));
    assert(dev->lpVtbl->DeleteStateBlock(dev, token) == S_OK);
    set_scalars(dev, 4, 1);
    fail_opcode = UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_STATE;
    assert(dev->lpVtbl->SetRenderState(dev, 7, 1) == E_FAIL);
    fail_opcode = UMESHU_DXMT_OP_D3D8_DEV_RESET;
    assert(dev->lpVtbl->Reset(dev, &pp) == E_FAIL);
    fail_opcode = 0;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 4));
    EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &again));
    assert(again == first && again->lpVtbl->Release(again) == 1);
    assert(dev->lpVtbl->Reset(dev, &pp) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &fresh));
    assert(fresh != first && first->lpVtbl->Release(first) == 0);
    EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &again));
    assert(fresh == again && again->lpVtbl->Release(again) == 1);
    assert(fresh->lpVtbl->Release(fresh) == 0);
    EXPECT_CALLS(1, sc->lpVtbl->GetBackBuffer(sc, 0, 0, &fresh));
    assert(fresh != other && other->lpVtbl->Release(other) == 0);
    assert(sc->lpVtbl->Release(sc) == 0);
    assert(fresh->lpVtbl->Release(fresh) == 0);
    assert(live_handles() == baseline);

    set_scalars(dev, 4, 1);
    set_scalars(dev, 4, 0);
    EXPECT_CALLS(1, dev->lpVtbl->SetTextureStageState(dev, 8, 1, 2));
    EXPECT_CALLS(1, dev->lpVtbl->SetTextureStageState(dev, 8, 1, 2));
    /* Backend finished the setter, but its reply arrives after Reset. */
    reset_params = pp;
    after_dispatch = reset_device;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));

    /* A second miss wins publication. The losing handle is released once. */
    after_dispatch = fetch_buffer;
    EXPECT_CALLS(2, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &again));
    assert(again == competing_buffer && live_handles() == baseline + 1);
    assert(competing_buffer->lpVtbl->Release(competing_buffer) == 1);
    assert(again->lpVtbl->Release(again) == 0);
    /* A reply from before Reset must never populate the new generation. */
    after_dispatch = reset_device;
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &first));
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, &fresh));
    assert(first != fresh && first->lpVtbl->Release(first) == 0);
    assert(fresh->lpVtbl->Release(fresh) == 0);
    assert(live_handles() == baseline);
    umeshu_test_dispatch = NULL;
}

static void test_fixed_function(UmeshuIDirect3DDevice8* dev) {
    UMESHU_D3DMATERIAL8 mat = {0};
    mat.Power = 7.0f;
    assert(dev->lpVtbl->SetMaterial(dev, &mat) == S_OK);
    mat.Power = 0;
    assert(dev->lpVtbl->GetMaterial(dev, &mat) == S_OK && mat.Power == 7.0f);
    UMESHU_D3DLIGHT8 light = {0};
    light.Type = 3;
    light.Direction.z = 1;
    assert(dev->lpVtbl->SetLight(dev, 2, &light) == S_OK);
    light.Type = 0;
    assert(dev->lpVtbl->GetLight(dev, 2, &light) == S_OK && light.Type == 3);
    BOOL enabled;
    assert(dev->lpVtbl->LightEnable(dev, 2, TRUE) == S_OK);
    assert(dev->lpVtbl->GetLightEnable(dev, 2, &enabled) == S_OK && enabled == 128);
    FLOAT plane[4] = {0, 1, 0, 2}, actual[4];
    assert(dev->lpVtbl->SetClipPlane(dev, 1, plane) == S_OK);
    assert(dev->lpVtbl->GetClipPlane(dev, 1, actual) == S_OK && !memcmp(plane, actual, sizeof(plane)));
    UMESHU_D3DCLIPSTATUS8 status = {7, 2}, result_status;
    assert(dev->lpVtbl->SetClipStatus(dev, &status) == S_OK);
    assert(dev->lpVtbl->GetClipStatus(dev, &result_status) == S_OK);
    assert(result_status.ClipUnion == 7 && result_status.ClipIntersection == 2);
    PALETTEENTRY in[256] = {{0}}, out[256];
    in[255].peBlue = 123;
    in[0].peFlags = 99;
    assert(dev->lpVtbl->SetPaletteEntries(dev, 3, NULL) == UMESHU_D3DERR_INVALIDCALL);
    assert(dev->lpVtbl->GetPaletteEntries(dev, 3, out) == UMESHU_D3DERR_INVALIDCALL);
    assert(dev->lpVtbl->SetPaletteEntries(dev, 3, in) == S_OK);
    assert(dev->lpVtbl->SetCurrentTexturePalette(dev, 3) == S_OK);
    UINT current;
    assert(dev->lpVtbl->GetCurrentTexturePalette(dev, &current) == S_OK && current == 3);
    assert(dev->lpVtbl->GetCurrentTexturePalette(dev, NULL) == UMESHU_D3DERR_INVALIDCALL);
    assert(dev->lpVtbl->GetPaletteEntries(dev, 3, out) == S_OK && !memcmp(in, out, sizeof(in)));
    UMESHU_D3DGAMMARAMP8 ramp, result;
    dev->lpVtbl->GetGammaRamp(dev, &ramp);
    assert(ramp.blue[255] == 65535 && ramp.green[0] == 0);
    ramp.red[100] += 1;
    dev->lpVtbl->SetGammaRamp(dev, 0, &ramp);
    dev->lpVtbl->GetGammaRamp(dev, &result);
    assert(!memcmp(&result, &ramp, sizeof(ramp)));
}

#include "render_test.h"

int RENDER_TEST(void) {
    setenv("UMESHU_DXMT_NATIVE_BACKEND", TEST_BACKEND, 1);
    setenv("UMESHU_DXMT_FORCE_BOUNCE", "1", 1);
    umeshu_dxmt_stats_params_t before = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &before, sizeof(before)) == S_OK);

    /* 1. Direct3DCreate8 + adapter & caps queries */
    UmeshuIDirect3D8* d3d8 = Direct3DCreate8(UMESHU_D3D8_SDK_VERSION);
    assert(d3d8 != NULL);
    assert(d3d8->lpVtbl->GetAdapterCount(d3d8) == 1u);

    UMESHU_D3DADAPTER_IDENTIFIER8 ident;
    memset(&ident, 0, sizeof(ident));
    assert(d3d8->lpVtbl->GetAdapterIdentifier(d3d8, UMESHU_D3DADAPTER_DEFAULT, 0, &ident) == S_OK);
    assert(ident.VendorId == (TEST_BACKEND_ID == UMESHU_DXMT_BACKEND_METAL_DIRECT ? 0x106bu : 0x5143u));
    assert(ident.Description[0] != '\0');

    UMESHU_D3DCAPS8 caps;
    memset(&caps, 0, sizeof(caps));
    assert(d3d8->lpVtbl->GetDeviceCaps(d3d8, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3D8_DEVTYPE_HAL, &caps) == S_OK);
    assert(caps.MaxTextureWidth >= 1024u);
    assert(caps.MaxStreams >= 1u);

    UMESHU_D3DDISPLAYMODE8 dmode;
    memset(&dmode, 0, sizeof(dmode));
    assert(d3d8->lpVtbl->GetAdapterDisplayMode(d3d8, UMESHU_D3DADAPTER_DEFAULT, &dmode) == S_OK);
    assert(dmode.Width > 0 && dmode.Height > 0);

    /* 2. CreateDevice */
    const UINT width = 64u;
    const UINT height = 64u;
    UMESHU_D3DPRESENT_PARAMETERS8 pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = width;
    pp.BackBufferHeight = height;
    pp.BackBufferFormat = UMESHU_D3D8_FMT_A8R8G8B8;
    pp.BackBufferCount = 1u;
    pp.MultiSampleType = UMESHU_D3D8_MULTISAMPLE_NONE;
    pp.SwapEffect = UMESHU_D3D8_SWAPEFFECT_DISCARD;
    pp.hDeviceWindow = (HWND)(uintptr_t)0x8888;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = FALSE;
    pp.FullScreen_PresentationInterval = UMESHU_D3D8_PRESENT_INTERVAL_DEFAULT;

    UmeshuIDirect3DDevice8* dev = NULL;
    assert(d3d8->lpVtbl->CreateDevice(
        d3d8, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3D8_DEVTYPE_HAL,
        pp.hDeviceWindow, UMESHU_D3D8_CREATE_HARDWARE_VERTEXPROCESSING | UMESHU_D3D8_CREATE_MULTITHREADED,
        &pp, &dev) == S_OK);
    assert(dev != NULL);
    assert(dev->lpVtbl->TestCooperativeLevel(dev) == S_OK);

    /* Verify QueryInterface & AddRef/Release */
    UmeshuIUnknown* unk = NULL;
    assert(dev->lpVtbl->QueryInterface(dev, &UMESHU_IID_IDirect3DDevice8, (void**)&unk) == S_OK);
    assert(unk->lpVtbl->Release(unk) == 1u);

    assert(dev->lpVtbl->GetRasterStatus(dev, NULL) == UMESHU_D3DERR_INVALIDCALL);
    int seen = 0;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    do {
        UMESHU_D3DRASTER_STATUS8 rs;
        assert(dev->lpVtbl->GetRasterStatus(dev, &rs) == S_OK);
        assert(rs.InVBlank ? rs.ScanLine == 0 : rs.ScanLine < 720);
        seen |= rs.InVBlank ? 1 : 2;
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while (seen != 3 && (now.tv_sec - start.tv_sec) * 1000000000LL + now.tv_nsec - start.tv_nsec < 500000000);
    assert(seen == 3);
    UMESHU_D3DPRESENT_PARAMETERS8 fullscreen = pp;
    fullscreen.Windowed = FALSE;
    fullscreen.FullScreen_RefreshRateInHz = 75;
    assert(dev->lpVtbl->Reset(dev, &fullscreen) == S_OK);
    UMESHU_D3DDISPLAYMODE8 mode;
    assert(dev->lpVtbl->GetDisplayMode(dev, &mode) == S_OK);
    assert(mode.Width == width && mode.Height == height && mode.RefreshRate == 75);
    UMESHU_D3DRASTER_STATUS8 rs;
    assert(dev->lpVtbl->GetRasterStatus(dev, &rs) == S_OK && rs.ScanLine < height);
    assert(dev->lpVtbl->Reset(dev, &pp) == S_OK);
    assert(dev->lpVtbl->GetDisplayMode(dev, &mode) == S_OK && mode.Height == 720);
    UmeshuIDirect3DTexture8* texture;
    UmeshuIDirect3DSurface8* level;
    void* parent = NULL;
    assert(dev->lpVtbl->CreateTexture(dev, 4, 4, 1, 0, UMESHU_D3D8_FMT_A8R8G8B8,
                                       UMESHU_D3D8_POOL_MANAGED, &texture) == S_OK);
    assert(texture->lpVtbl->GetSurfaceLevel(texture, 0, &level) == S_OK);
    assert(texture->lpVtbl->Release(texture) == 1);
    assert(level->lpVtbl->GetContainer(level, &UMESHU_IID_IDirect3DTexture8, &parent) == S_OK);
    assert(parent == texture && texture->lpVtbl->Release(texture) == 1);
    assert(level->lpVtbl->Release(level) == 0);
    test_fixed_function(dev);
    test_malformed_region();
    test_device_cache(dev, pp);

    /* 3. CreateVertexBuffer + Lock/Unlock via forced bounce buffer */
    const DWORD kFvf = UMESHU_D3D8_FVF_XYZRHW | UMESHU_D3D8_FVF_DIFFUSE;
    UmeshuIDirect3DVertexBuffer8* vb = NULL;
    assert(dev->lpVtbl->CreateVertexBuffer(
        dev, (UINT)(sizeof(D3D8TestVertex) * 3u),
        UMESHU_D3D8_USAGE_WRITEONLY | UMESHU_D3D8_USAGE_DYNAMIC,
        kFvf, UMESHU_D3D8_POOL_DEFAULT, &vb) == S_OK);
    assert(vb != NULL);

    BYTE* vb_ptr = NULL;
    assert(vb->lpVtbl->Lock(vb, 0, 0, &vb_ptr, UMESHU_D3D8_LOCK_DISCARD) == S_OK);
    assert(vb_ptr != NULL);
    const D3D8TestVertex verts[3] = {
        { 32.0f,  6.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255, 255,   0,   0) }, /* top: red */
        { 58.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255,   0, 255,   0) }, /* bottom-right: green */
        {  6.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3D8_COLOR_ARGB(255,   0,   0, 255) }, /* bottom-left: blue */
    };
    memcpy(vb_ptr, verts, sizeof(verts));
    assert(vb->lpVtbl->Unlock(vb) == S_OK);

    /* 4. SetVertexShader (FVF) & StateBlock lifecycle */
    assert(dev->lpVtbl->SetVertexShader(dev, kFvf) == S_OK);
    DWORD active_vs = 0;
    assert(dev->lpVtbl->GetVertexShader(dev, &active_vs) == S_OK);
    assert(active_vs == kFvf);

    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_NONE) == S_OK);
    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_LIGHTING, FALSE) == S_OK);

    DWORD sb_tok = 0;
    assert(dev->lpVtbl->CreateStateBlock(dev, UMESHU_D3D8_SBT_ALL, &sb_tok) == S_OK);
    assert(sb_tok != 0);

    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_CW) == S_OK);
    assert(dev->lpVtbl->CaptureStateBlock(dev, sb_tok) == S_OK);

    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_NONE) == S_OK);
    assert(dev->lpVtbl->ApplyStateBlock(dev, sb_tok) == S_OK);
    DWORD cull_after_apply = 0;
    assert(dev->lpVtbl->GetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, &cull_after_apply) == S_OK);
    assert(cull_after_apply == UMESHU_D3D8_CULL_CW);

    assert(dev->lpVtbl->DeleteStateBlock(dev, sb_tok) == S_OK);
    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_NONE) == S_OK);

    /* 5. BeginScene / Clear / DrawPrimitive / EndScene */
    assert(dev->lpVtbl->BeginScene(dev) == S_OK);
    assert(dev->lpVtbl->Clear(
        dev, 0, NULL, UMESHU_D3D8_CLEAR_TARGET,
        UMESHU_D3D8_COLOR_ARGB(255, 26, 51, 77), 1.0f, 0) == S_OK);
    assert(dev->lpVtbl->SetStreamSource(dev, 0, vb, sizeof(D3D8TestVertex)) == S_OK);
    assert(dev->lpVtbl->DrawPrimitive(dev, UMESHU_D3D8_PT_TRIANGLELIST, 0, 1) == S_OK);
    assert(dev->lpVtbl->EndScene(dev) == S_OK);

    /* 6. GetBackBuffer + CreateImageSurface + CopyRects + LockRect pixel verification */
    UmeshuIDirect3DSurface8* backbuf = NULL;
    assert(dev->lpVtbl->GetBackBuffer(dev, 0, UMESHU_D3D8_BACKBUFFER_TYPE_MONO, &backbuf) == S_OK);
    assert(backbuf != NULL);

    /* Verify D3D8 inheritance rule: IDirect3DSurface8 does NOT implement IDirect3DResource8 */
    void* not_res = NULL;
    assert(backbuf->lpVtbl->QueryInterface(backbuf, &UMESHU_IID_IDirect3DResource8, &not_res) == E_NOINTERFACE);
    assert(not_res == NULL);

    UmeshuIDirect3DSurface8* readback = NULL;
    assert(dev->lpVtbl->CreateImageSurface(dev, width, height, UMESHU_D3D8_FMT_A8R8G8B8, &readback) == S_OK);
    assert(readback != NULL);
    assert(dev->lpVtbl->CopyRects(dev, backbuf, NULL, 0, readback, NULL) == S_OK);

    UMESHU_D3DLOCKED_RECT8 lr;
    memset(&lr, 0, sizeof(lr));
    assert(readback->lpVtbl->LockRect(readback, &lr, NULL, UMESHU_D3D8_LOCK_READONLY) == S_OK);
    assert(lr.pBits != NULL && lr.Pitch >= (INT)(width * 4u));

    const uint8_t* px = (const uint8_t*)lr.pBits;
    /* Little-endian A8R8G8B8: bytes are [B, G, R, A] */
    const uint8_t corner_rgba[4] = { px[2], px[1], px[0], px[3] };
    assert(corner_rgba[0] == 26 && corner_rgba[1] == 51 && corner_rgba[2] == 77 && corner_rgba[3] == 255);

    const uint8_t* ctr = px + (size_t)(height / 2u) * (size_t)lr.Pitch + (size_t)(width / 2u) * 4u;
    const uint8_t center_rgba[4] = { ctr[2], ctr[1], ctr[0], ctr[3] };
    assert(center_rgba[0] > 70 && center_rgba[1] > 40 && center_rgba[2] > 40 && center_rgba[3] == 255);

    const uint32_t checksum = fnv1a_rows(px, (uint32_t)lr.Pitch, width, height);
    assert(readback->lpVtbl->UnlockRect(readback) == S_OK);

    /* 7. Present + Reset (after releasing backbuffer) + second Present */
    umeshu_test_dispatch = check_dirty_dispatch;
    assert(dev->lpVtbl->Present(dev, NULL, NULL, NULL, (const RGNDATA*)&test_region) == S_OK);
    umeshu_test_dispatch = NULL;

    assert(dev->lpVtbl->Clear(dev, 0, NULL, UMESHU_D3D8_CLEAR_TARGET, 0, 1.0f, 0) == S_OK);
    assert(readback->lpVtbl->LockRect(readback, &lr, NULL, 0) == S_OK);
    memset(lr.pBits, 0, (size_t)lr.Pitch * height);
    assert(readback->lpVtbl->UnlockRect(readback) == S_OK);
    assert(dev->lpVtbl->GetFrontBuffer(dev, readback) == S_OK);
    assert(readback->lpVtbl->LockRect(readback, &lr, NULL, UMESHU_D3D8_LOCK_READONLY) == S_OK);
    assert(fnv1a_rows(lr.pBits, (uint32_t)lr.Pitch, width, height) == checksum);
    assert(readback->lpVtbl->UnlockRect(readback) == S_OK);
    assert(readback->lpVtbl->Release(readback) == 0u);
    readback = NULL;
    assert(backbuf->lpVtbl->Release(backbuf) == 0u);
    backbuf = NULL;

    pp.BackBufferWidth = 128u;
    pp.BackBufferHeight = 96u;
    assert(dev->lpVtbl->Reset(dev, &pp) == S_OK);

    assert(dev->lpVtbl->GetBackBuffer(dev, 0, UMESHU_D3D8_BACKBUFFER_TYPE_MONO, &backbuf) == S_OK);
    UMESHU_D3DSURFACE_DESC8 bb_desc;
    memset(&bb_desc, 0, sizeof(bb_desc));
    assert(backbuf->lpVtbl->GetDesc(backbuf, &bb_desc) == S_OK);
    assert(bb_desc.Width == 128u && bb_desc.Height == 96u);
    assert(backbuf->lpVtbl->Release(backbuf) == 0u);
    backbuf = NULL;

    assert(dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL) == S_OK);

    /* 7b. Regression test: LockRect(D3DLOCK_NO_DIRTY_UPDATE) + AddDirtyRect + UpdateTexture */
    {
        UmeshuIDirect3DTexture8* sys_tex = NULL;
        UmeshuIDirect3DTexture8* def_tex = NULL;
        assert(dev->lpVtbl->CreateTexture(
            dev, 16u, 16u, 1u, 0u, UMESHU_D3D8_FMT_A8R8G8B8,
            UMESHU_D3D8_POOL_SYSTEMMEM, &sys_tex) == S_OK);
        assert(dev->lpVtbl->CreateTexture(
            dev, 16u, 16u, 1u, 0u, UMESHU_D3D8_FMT_A8R8G8B8,
            UMESHU_D3D8_POOL_DEFAULT, &def_tex) == S_OK);
        assert(sys_tex != NULL && def_tex != NULL);

        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture8*)sys_tex,
            (UmeshuIDirect3DBaseTexture8*)def_tex) == S_OK);

        UMESHU_D3DLOCKED_RECT8 tlr;
        memset(&tlr, 0, sizeof(tlr));
        assert(sys_tex->lpVtbl->LockRect(
            sys_tex, 0u, &tlr, NULL, UMESHU_D3D8_LOCK_NO_DIRTY_UPDATE) == S_OK);
        memset(tlr.pBits, 0xBB, (size_t)tlr.Pitch * 16u);
        assert(sys_tex->lpVtbl->UnlockRect(sys_tex, 0u) == S_OK);

        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture8*)sys_tex,
            (UmeshuIDirect3DBaseTexture8*)def_tex) == S_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3D8_LOCK_READONLY) == S_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0x00u);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 4u + 4u * 4u] == 0x00u);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == S_OK);

        const RECT dirty = { 4, 4, 8, 8 };
        assert(sys_tex->lpVtbl->AddDirtyRect(sys_tex, &dirty) == S_OK);
        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture8*)sys_tex,
            (UmeshuIDirect3DBaseTexture8*)def_tex) == S_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3D8_LOCK_READONLY) == S_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0x00u);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 4u + 4u * 4u] == 0xBBu);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 15u + 15u * 4u] == 0x00u);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == S_OK);

        assert(sys_tex->lpVtbl->AddDirtyRect(sys_tex, NULL) == S_OK);
        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture8*)sys_tex,
            (UmeshuIDirect3DBaseTexture8*)def_tex) == S_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3D8_LOCK_READONLY) == S_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0xBBu);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 15u + 15u * 4u] == 0xBBu);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == S_OK);

        assert(def_tex->lpVtbl->Release(def_tex) == 0u);
        assert(sys_tex->lpVtbl->Release(sys_tex) == 0u);
    }

    /* 8. Reverse-order COM release & zero-leak check */
    assert(vb->lpVtbl->Release(vb) == 0u);
    assert(dev->lpVtbl->Release(dev) == 0u);
    assert(d3d8->lpVtbl->Release(d3d8) == 0u);

    umeshu_dxmt_stats_params_t stats;
    memset(&stats, 0, sizeof(stats));
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &stats, (uint32_t)sizeof(stats)) == S_OK);
    stats.draw_count -= before.draw_count;
    stats.present_count -= before.present_count;
    stats.map_bounce_count -= before.map_bounce_count;
    assert(stats.live_handles == 0);
    assert(stats.created_total == stats.destroyed_total);
    assert(stats.map_bounce_count >= 2);
    assert(stats.present_count == 3);
    assert(stats.draw_count == 1);

#ifdef METAL_TEST
    record_metal_frame(checksum, corner_rgba, center_rgba);
#else
    assert(checksum == 0xa728d155u);
    printf("test_com_d3d8_e2e: OK (checksum=0x%08x, corner_rgba=%u,%u,%u,%u, center_rgba=%u,%u,%u,%u, created=%llu, destroyed=%llu, live=%llu, bounce_maps=%llu)\n",
           checksum,
           corner_rgba[0], corner_rgba[1], corner_rgba[2], corner_rgba[3],
           center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
           (unsigned long long)stats.created_total,
           (unsigned long long)stats.destroyed_total,
           (unsigned long long)stats.live_handles,
           (unsigned long long)stats.map_bounce_count);
#endif
    return 0;
}
