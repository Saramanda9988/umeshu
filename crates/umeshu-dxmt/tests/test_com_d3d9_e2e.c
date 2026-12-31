#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

/*
 * End-to-end host test exercising the REAL D3D9 COM proxy DLL code
 * (d3d9_proxy.c + proxy_common.c) over the ARM64 Unix dispatcher
 * (unix_dispatch.cpp + handle_table.hpp + backend_d3d9_mock.cpp).
 *
 * Coverage:
 *   - Direct3DCreate9 + GetAdapterCount + GetAdapterIdentifier + GetDeviceCaps
 *   - CreateDevice + TestCooperativeLevel + GetCreationParameters
 *   - CreateVertexBuffer + Lock/Unlock (forced bounce buffer path!)
 *   - CreateVertexDeclaration + SetVertexDeclaration + SetFVF
 *   - CreateStateBlock + Capture/Apply state restoration verification
 *   - CreateQuery (EVENT) + Issue(D3DISSUE_END) + GetData
 *   - BeginScene + Clear + DrawPrimitive (D3DFVF_XYZRHW | D3DFVF_DIFFUSE) + EndScene
 *   - GetBackBuffer + CreateOffscreenPlainSurface + GetRenderTargetData + LockRect
 *     (forced bounce buffer readback!) + corner/center pixel & FNV-1a checksum check
 *   - Present + release backbuffer + Reset + second Present
 *   - Reverse-order COM Release + live_handles == 0 zero-leak verification
 */

#include "proxy_common.h"
#include "umeshu_dxmt_d3d9_abi.h"
#include <time.h>
#include "umeshu_dxmt_d3d9_defs.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d_cache_test.h"

typedef struct D3D9TriangleVertex {
    float x, y, z, rhw;
    UMESHU_D3DCOLOR diffuse;
} D3D9TriangleVertex;

static uint32_t fnv1a_32(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

static void test_planar_lock(UmeshuIDirect3DDevice9* dev, UINT format, UINT height) {
    UmeshuIDirect3DSurface9* surface = NULL;
    assert(dev->lpVtbl->CreateOffscreenPlainSurface(dev, 64, height, format, UMESHU_D3DPOOL_DEFAULT,
                                                   &surface, NULL) == S_OK);
    const UINT chroma = (height + 1) / 2;
    const UINT luma_bytes = height * 64;
    const UINT size = (height + chroma) * 64;
    umeshu_d3d9_lock_rect_params_t p = {0};
    p.object = umeshu_proxy_get_handle(surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.force_bounce = 1;
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT, &p, sizeof(p)) == E_OUTOFMEMORY);
    assert(p.pitch == 64 && p.required_bytes == size && p.used_bounce && !p.direct_ptr);

    UMESHU_D3DLOCKED_RECT lock;
    assert(surface->lpVtbl->LockRect(surface, &lock, NULL, UMESHU_D3DLOCK_DISCARD) == S_OK);
    assert(lock.Pitch == 64 && size > 4096);
    BYTE* expected = malloc(size);
    assert(expected);
    for (UINT i = 0; i < size; ++i) expected[i] = (BYTE)(i * 37u + i / 97u);
    memcpy(lock.pBits, expected, size);
    assert(surface->lpVtbl->UnlockRect(surface) == S_OK);

    /* Clear the guest cache to ensure a stale bounce allocation cannot pass. */
    umeshu_bounce_release_for_resource(p.object);
    RECT full = {0, 0, 64, (LONG)height};
    assert(surface->lpVtbl->LockRect(surface, &lock, &full, UMESHU_D3DLOCK_READONLY) == S_OK);
    assert(!memcmp(lock.pBits, expected, size));
    memset(lock.pBits, 0, size);
    assert(surface->lpVtbl->UnlockRect(surface) == S_OK);

    RECT rect = {4, 6, 12, 10};
    assert(surface->lpVtbl->LockRect(surface, &lock, &rect, 0) == S_OK);
    BYTE* bits = lock.pBits;
    for (UINT y = 0; y < 4; ++y) {
        BYTE* row = expected + (6 + y) * 64 + 4;
        assert(!memcmp(bits + y * 64, row, 8));
        memset(row, 0x22, 8);
    }
    memset(bits, 0x22, 4 * 64);
    for (UINT plane = 0; plane < (format == UMESHU_D3DFMT_NV12 ? 1u : 2u); ++plane) {
        UINT stride = format == UMESHU_D3DFMT_NV12 ? 64 : 32;
        for (UINT y = 0; y < 2; ++y) {
            BYTE* row = expected + luma_bytes + (plane * chroma + 3 + y) * stride + stride / 16;
            BYTE* part = bits + 4 * 64 + (plane * 2 + y) * stride;
            assert(!memcmp(row, part, stride / 8));
            memset(row, 0xab + plane, stride / 8);
            memset(part, 0xab + plane, stride);
        }
    }
    assert(surface->lpVtbl->UnlockRect(surface) == S_OK);
    umeshu_bounce_release_for_resource(p.object);
    assert(surface->lpVtbl->LockRect(surface, &lock, NULL, UMESHU_D3DLOCK_READONLY) == S_OK);
    assert(!memcmp(lock.pBits, expected, size));
    assert(surface->lpVtbl->UnlockRect(surface) == S_OK);
    rect.left = 3;
    assert(surface->lpVtbl->LockRect(surface, &lock, &rect, 0) == UMESHU_D3DERR_INVALIDCALL);
    assert(!lock.pBits);
    free(expected);
    assert(surface->lpVtbl->Release(surface) == 0);
}

static void test_evr(UmeshuIDirect3DDevice9* dev, UMESHU_D3DPRESENT_PARAMETERS pp) {
    UmeshuIDirect3DSwapChain9* sc = NULL;
    pp.hDeviceWindow = (HWND)(uintptr_t)0x9876;
    assert(dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc) == S_OK);
    UmeshuIDirect3DSurface9* back = NULL;
    assert(sc->lpVtbl->GetBackBuffer(sc, 0, UMESHU_D3DBACKBUFFER_TYPE_MONO, &back) == S_OK);
    test_planar_lock(dev, UMESHU_D3DFMT_NV12, 64);
    test_planar_lock(dev, UMESHU_D3DFMT_YV12, 64);
    test_planar_lock(dev, UMESHU_D3DFMT_I420, 65);
    test_planar_lock(dev, UMESHU_D3DFMT_IYUV, 65);
    const UINT imc[] = {UMESHU_D3DFMT_IMC1, UMESHU_D3DFMT_IMC2, UMESHU_D3DFMT_IMC3, UMESHU_D3DFMT_IMC4};
    for (unsigned i = 0; i < 4; ++i) {
        UmeshuIDirect3DSurface9* surf = NULL;
        assert(dev->lpVtbl->CreateOffscreenPlainSurface(dev, 62, 66, imc[i], UMESHU_D3DPOOL_DEFAULT,
                                                       &surf, NULL) == S_OK);
        umeshu_d3d9_lock_rect_params_t p = {0};
        p.object = umeshu_proxy_get_handle(surf, UMESHU_DXMT_KIND_D3D9_SURFACE);
        p.force_bounce = 1;
        assert(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT, &p, sizeof(p)) == E_OUTOFMEMORY);
        assert(p.pitch == 64 && p.required_bytes == 64 * (i % 2 ? 66 + 33 : 80 + 48 + 33));
        surf->lpVtbl->Release(surf);
    }
    UmeshuIDirect3DTexture9* video = NULL;
    assert(dev->lpVtbl->CreateTexture(dev, 64, 64, 1, 0, UMESHU_D3DFMT_NV12,
                                      UMESHU_D3DPOOL_DEFAULT, &video, NULL) == S_OK);
    UMESHU_D3DLOCKED_RECT lr;
    assert(video->lpVtbl->LockRect(video, 0, &lr, NULL, 0) == S_OK && lr.Pitch == 64);
    memset(lr.pBits, 0x14, 4096);
    memset((BYTE*)lr.pBits + 4096, 0x87, 2048);
    assert(video->lpVtbl->UnlockRect(video, 0) == S_OK);
    UmeshuIDirect3DSurface9* level = NULL;
    assert(video->lpVtbl->GetSurfaceLevel(video, 0, &level) == S_OK);
    assert(level->lpVtbl->LockRect(level, &lr, NULL, UMESHU_D3DLOCK_READONLY) == S_OK);
    assert(((BYTE*)lr.pBits)[4095] == 0x14 && ((BYTE*)lr.pBits)[6143] == 0x87);
    assert(level->lpVtbl->UnlockRect(level) == S_OK);
    assert(dev->lpVtbl->StretchRect(dev, level, NULL, back, NULL, UMESHU_D3DTEXF_NONE) == S_OK);
    umeshu_test_dispatch = check_dirty_dispatch;
    assert(sc->lpVtbl->Present(sc, NULL, NULL, NULL, (const RGNDATA*)&test_region, 0) == S_OK);
    umeshu_test_dispatch = NULL;
    assert(video->lpVtbl->Release(video) == 1);
    void* parent = NULL;
    assert(level->lpVtbl->GetContainer(level, &UMESHU_IID_IDirect3DDevice9, &parent) == E_NOINTERFACE);
    assert(!parent);
    assert(level->lpVtbl->GetContainer(level, &UMESHU_IID_IDirect3DBaseTexture9, &parent) == S_OK);
    assert(parent == video && video->lpVtbl->Release(video) == 1);
    assert(level->lpVtbl->Release(level) == 0);
    assert(back->lpVtbl->GetContainer(back, &UMESHU_IID_IDirect3DDevice9, &parent) == S_OK && parent == dev);
    dev->lpVtbl->Release(dev);
    back->lpVtbl->Release(back);
    sc->lpVtbl->Release(sc);
}

static void test_mips(UmeshuIDirect3DDevice9* dev) {
    UmeshuIDirect3DTexture9* tex = NULL;
    assert(dev->lpVtbl->CreateTexture(dev, 4, 4, 0, UMESHU_D3DUSAGE_AUTOGENMIPMAP,
        UMESHU_D3DFMT_A8R8G8B8, UMESHU_D3DPOOL_DEFAULT, &tex, NULL) == S_OK);
    assert(tex->lpVtbl->SetAutoGenFilterType(tex, UMESHU_D3DTEXF_POINT) == S_OK);
    assert(tex->lpVtbl->SetAutoGenFilterType(tex, UMESHU_D3DTEXF_NONE) == UMESHU_D3DERR_INVALIDCALL);
    assert(tex->lpVtbl->GetAutoGenFilterType(tex) == UMESHU_D3DTEXF_POINT);
    UMESHU_D3DLOCKED_RECT lr;
    assert(tex->lpVtbl->LockRect(tex, 0, &lr, NULL, 0) == S_OK);
    memset(lr.pBits, 0xdf, 4 * lr.Pitch);
    assert(tex->lpVtbl->UnlockRect(tex, 0) == S_OK);
    tex->lpVtbl->GenerateMipSubLevels(tex);
    assert(tex->lpVtbl->GetLevelCount(tex) == 1);
    UMESHU_D3DSURFACE_DESC desc;
    UmeshuIDirect3DSurface9* hidden = NULL;
    assert(tex->lpVtbl->GetLevelDesc(tex, 1, &desc) == UMESHU_D3DERR_INVALIDCALL);
    assert(tex->lpVtbl->GetSurfaceLevel(tex, 1, &hidden) == UMESHU_D3DERR_INVALIDCALL && !hidden);
    assert(tex->lpVtbl->LockRect(tex, 1, &lr, NULL, 0) == UMESHU_D3DERR_INVALIDCALL);
    assert(tex->lpVtbl->LockRect(tex, 2, &lr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3DERR_INVALIDCALL);
    assert(tex->lpVtbl->UnlockRect(tex, 1) == UMESHU_D3DERR_INVALIDCALL);
    tex->lpVtbl->Release(tex);

    assert(dev->lpVtbl->CreateTexture(dev, 4, 4, 0,
        UMESHU_D3DUSAGE_RENDERTARGET | UMESHU_D3DUSAGE_AUTOGENMIPMAP,
        UMESHU_D3DFMT_A8R8G8B8, UMESHU_D3DPOOL_DEFAULT, &tex, NULL) == S_OK);
    assert(tex->lpVtbl->GetLevelCount(tex) == 1);
    assert(tex->lpVtbl->SetAutoGenFilterType(tex, UMESHU_D3DTEXF_LINEAR) == S_OK);
    assert(tex->lpVtbl->GetAutoGenFilterType(tex) == UMESHU_D3DTEXF_LINEAR);
    tex->lpVtbl->GenerateMipSubLevels(tex);
    assert(tex->lpVtbl->LockRect(tex, 1, &lr, NULL, 0) == UMESHU_D3DERR_INVALIDCALL);
    tex->lpVtbl->Release(tex);
}

static void test_fullscreen_ex(UMESHU_D3DPRESENT_PARAMETERS pp) {
    UmeshuIDirect3D9Ex* d = NULL;
    UmeshuIDirect3DDevice9Ex* dev = NULL;
    assert(Direct3DCreate9Ex(UMESHU_D3D_SDK_VERSION, &d) == S_OK);
    pp.Windowed = FALSE;
    pp.FullScreen_RefreshRateInHz = 60;
    UMESHU_D3DDISPLAYMODEEX dm = {sizeof(dm), pp.BackBufferWidth, pp.BackBufferHeight, 60, pp.BackBufferFormat, 1};
    assert(d->lpVtbl->CreateDeviceEx(d, 0, UMESHU_D3DDEVTYPE_HAL, pp.hDeviceWindow, 0, &pp, &dm, &dev) == S_OK);
    UMESHU_D3DDISPLAYMODE mode;
    assert(dev->lpVtbl->GetDisplayMode(dev, 0, &mode) == S_OK);
    assert(mode.Width == dm.Width && mode.Height == dm.Height && mode.RefreshRate == dm.RefreshRate);
    UmeshuIDirect3DSurface9 *old, *fresh;
    umeshu_test_dispatch = count_dispatch;
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &old));
    EXPECT_CALLS(1, dev->lpVtbl->SetFVF(dev, UMESHU_D3DFVF_XYZRHW));
    assert(dev->lpVtbl->ResetEx(dev, &pp, &dm) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->SetFVF(dev, UMESHU_D3DFVF_XYZRHW));
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &fresh));
    assert(old != fresh && old->lpVtbl->Release(old) == 0);
    assert(fresh->lpVtbl->Release(fresh) == 0);
    umeshu_test_dispatch = NULL;
    umeshu_test_dispatch = check_dirty_dispatch;
    assert(dev->lpVtbl->PresentEx(dev, NULL, NULL, NULL, (const RGNDATA*)&test_region, 0) == S_OK);
    umeshu_test_dispatch = NULL;
    assert(dev->lpVtbl->WaitForVBlank(dev, 1) == UMESHU_D3DERR_INVALIDCALL);
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < 2; i++) assert(dev->lpVtbl->WaitForVBlank(dev, 0) == S_OK);
    clock_gettime(CLOCK_MONOTONIC, &end);
    assert((end.tv_sec - start.tv_sec) * 1000000000LL + end.tv_nsec - start.tv_nsec >= 10000000);
    dev->lpVtbl->Release(dev);
    d->lpVtbl->Release(d);
}

static void set_scalars(UmeshuIDirect3DDevice9* dev, DWORD value, unsigned count) {
    EXPECT_CALLS(count, dev->lpVtbl->SetRenderState(dev, 7, value));
    EXPECT_CALLS(count, dev->lpVtbl->SetTextureStageState(dev, 7, 1, value));
    EXPECT_CALLS(count, dev->lpVtbl->SetSamplerState(dev, 15, 5, value));
    EXPECT_CALLS(count, dev->lpVtbl->SetFVF(dev, value));
}

static UmeshuIDirect3DDevice9* shared_device;
static UMESHU_D3DPRESENT_PARAMETERS reset_params;

static UmeshuIDirect3DSurface9* competing_buffer;
static UmeshuIDirect3DStateBlock9* shared_block;

static void apply_block(void) {
    assert(shared_block->lpVtbl->Apply(shared_block) == S_OK);
}

static void fetch_buffer(void) {
    assert(shared_device->lpVtbl->GetBackBuffer(shared_device, 0, 0, 0, &competing_buffer) == S_OK);
}

static void reset_device(void) {
    assert(shared_device->lpVtbl->Reset(shared_device, &reset_params) == S_OK);
}

static void test_device_cache(UmeshuIDirect3DDevice9* dev, UMESHU_D3DPRESENT_PARAMETERS pp) {
    umeshu_test_dispatch = count_dispatch;
    const uint64_t baseline = live_handles();
    UmeshuIDirect3DSurface9 *first, *again, *other, *fresh;
    UmeshuIDirect3DSwapChain9* sc;
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &first));
    for (unsigned i = 0; i < 1024; ++i) {
        EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &again));
        assert(again == first);
    }
    assert(live_handles() == baseline + 1);
    for (unsigned i = 1024; i; --i) assert(first->lpVtbl->Release(first) == i);
    UmeshuIDirect3DSwapChain9* implicit = NULL;
    assert(dev->lpVtbl->GetSwapChain(dev, 0, &implicit) == S_OK);
    EXPECT_CALLS(0, implicit->lpVtbl->GetBackBuffer(implicit, 0, 0, &again));
    assert(again == first);
    again->lpVtbl->Release(again);
    assert(implicit->lpVtbl->Release(implicit) == 0);
    assert(dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc) == S_OK);
    assert(dev->lpVtbl->GetNumberOfSwapChains(dev) == 1);
    EXPECT_CALLS(1, sc->lpVtbl->GetBackBuffer(sc, 0, 0, &other));
    EXPECT_CALLS(0, sc->lpVtbl->GetBackBuffer(sc, 0, 0, &again));
    assert(other != first && again == other && live_handles() == baseline + 3);
    assert(again->lpVtbl->Release(again) == 1);

    set_scalars(dev, 2, 1);
    set_scalars(dev, 2, 0);
    DWORD state;
    EXPECT_CALLS(0, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));
    assert(state == 2);
    EXPECT_CALLS(0, dev->lpVtbl->GetSamplerState(dev, 15, 5, &state));
    assert(state == 2);
    assert(dev->lpVtbl->GetSamplerState(dev, 0, 1, NULL) == UMESHU_D3DERR_INVALIDCALL);
    assert(dev->lpVtbl->GetTextureStageState(dev, 0, 1, NULL) == UMESHU_D3DERR_INVALIDCALL);
    DWORD fvf;
    EXPECT_CALLS(0, dev->lpVtbl->GetFVF(dev, &fvf));
    assert(fvf == 2);
    EXPECT_CALLS(1, dev->lpVtbl->SetVertexDeclaration(dev, NULL));
    EXPECT_CALLS(1, dev->lpVtbl->SetFVF(dev, 2));
    EXPECT_CALLS(1, dev->lpVtbl->SetSamplerState(dev, 256, 5, 1));
    EXPECT_CALLS(1, dev->lpVtbl->SetSamplerState(dev, 256, 5, 1));
    set_scalars(dev, 4, 1);
    assert(dev->lpVtbl->BeginStateBlock(dev) == S_OK);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 2, 1);
    UmeshuIDirect3DStateBlock9* block = NULL;
    assert(dev->lpVtbl->EndStateBlock(dev, &block) == S_OK);
    assert(dev->lpVtbl->GetFVF(dev, &fvf) == S_OK && fvf == 4);
    set_scalars(dev, 4, 1);
    assert(block->lpVtbl->Apply(block) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));
    assert(state == 2);
    EXPECT_CALLS(1, dev->lpVtbl->GetSamplerState(dev, 15, 5, &state));
    assert(state == 2);
    assert(dev->lpVtbl->GetFVF(dev, &fvf) == S_OK && fvf == 2);
    set_scalars(dev, 4, 1);
    set_scalars(dev, 4, 0);
    shared_block = block;
    after_dispatch = apply_block;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 3));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 3));
    assert(block->lpVtbl->Release(block) == 0);
    set_scalars(dev, 4, 1);
    fail_opcode = UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE;
    assert(dev->lpVtbl->SetRenderState(dev, 7, 1) == E_FAIL);
    fail_opcode = UMESHU_DXMT_OP_D3D9_DEV_RESET;
    assert(dev->lpVtbl->Reset(dev, &pp) == E_FAIL);
    fail_opcode = 0;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 4));
    EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &again));
    assert(again == first && again->lpVtbl->Release(again) == 1);
    assert(dev->lpVtbl->Reset(dev, &pp) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));
    assert(state == 1);
    EXPECT_CALLS(1, dev->lpVtbl->GetSamplerState(dev, 15, 5, &state));
    assert(state == 1);
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &fresh));
    assert(fresh != first && first->lpVtbl->Release(first) == 0);
    EXPECT_CALLS(0, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &again));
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
    EXPECT_CALLS(1, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));
    assert(state == 2);
    EXPECT_CALLS(0, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));

    assert(dev->lpVtbl->BeginStateBlock(dev) == S_OK);
    assert(dev->lpVtbl->SetTextureStageState(dev, 7, 1, 3) == S_OK);
    EXPECT_CALLS(1, dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state));
    assert(state == 2);
    assert(dev->lpVtbl->EndStateBlock(dev, &block) == S_OK);
    assert(dev->lpVtbl->SetSamplerState(dev, 15, 5, 2) == S_OK);
    assert(block->lpVtbl->Apply(block) == S_OK);
    assert(dev->lpVtbl->GetTextureStageState(dev, 7, 1, &state) == S_OK && state == 3);
    assert(dev->lpVtbl->GetSamplerState(dev, 15, 5, &state) == S_OK && state == 2);
    assert(block->lpVtbl->Release(block) == 0);
    assert(dev->lpVtbl->CreateStateBlock(dev, UMESHU_D3DSBT_VERTEXSTATE, &block) == S_OK);
    assert(dev->lpVtbl->SetSamplerState(dev, 15, 5, 1) == S_OK);
    assert(block->lpVtbl->Apply(block) == S_OK);
    assert(dev->lpVtbl->GetSamplerState(dev, 15, 5, &state) == S_OK && state == 1);
    assert(block->lpVtbl->Release(block) == 0);
    /* Backend finished the setter, but its reply arrives after Reset. */
    shared_device = dev;
    reset_params = pp;
    after_dispatch = reset_device;
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));
    EXPECT_CALLS(1, dev->lpVtbl->SetRenderState(dev, 7, 1));

    /* A second miss wins publication. The losing handle is released once. */
    after_dispatch = fetch_buffer;
    EXPECT_CALLS(2, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &again));
    assert(again == competing_buffer && live_handles() == baseline + 1);
    assert(competing_buffer->lpVtbl->Release(competing_buffer) == 1);
    assert(again->lpVtbl->Release(again) == 0);
    /* A reply from before Reset must never populate the new generation. */
    after_dispatch = reset_device;
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &first));
    EXPECT_CALLS(1, dev->lpVtbl->GetBackBuffer(dev, 0, 0, 0, &fresh));
    assert(first != fresh && first->lpVtbl->Release(first) == 0);
    assert(fresh->lpVtbl->Release(fresh) == 0);
    assert(live_handles() == baseline);
    umeshu_test_dispatch = NULL;
}

static void test_fixed_function(UmeshuIDirect3DDevice9* dev) {
    UMESHU_D3DMATERIAL9 mat = {0};
    mat.Power = 7.0f;
    assert(dev->lpVtbl->SetMaterial(dev, &mat) == S_OK);
    mat.Power = 0;
    assert(dev->lpVtbl->GetMaterial(dev, &mat) == S_OK && mat.Power == 7.0f);
    UMESHU_D3DLIGHT9 light = {0};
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
    UMESHU_D3DCLIPSTATUS9 status = {7, 2}, result_status;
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
    UMESHU_D3DGAMMARAMP ramp, result;
    dev->lpVtbl->GetGammaRamp(dev, 0, &ramp);
    assert(ramp.blue[255] == 65535 && ramp.green[0] == 0);
    ramp.red[100] += 1;
    dev->lpVtbl->SetGammaRamp(dev, 0, 0, &ramp);
    dev->lpVtbl->GetGammaRamp(dev, 0, &result);
    assert(!memcmp(&result, &ramp, sizeof(ramp)));
}

#include "render_test.h"

int RENDER_TEST(void) {
    setenv("UMESHU_DXMT_NATIVE_BACKEND", TEST_BACKEND, 1);
    setenv("UMESHU_DXMT_FORCE_BOUNCE", "1", 1);
    umeshu_dxmt_stats_params_t before = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &before, sizeof(before)) == S_OK);

    /* 1. Direct3DCreate9 + Adapter enumeration + Caps */
    UmeshuIDirect3D9* d3d9 = Direct3DCreate9(UMESHU_D3D_SDK_VERSION);
    assert(d3d9 != NULL);
    assert(d3d9->lpVtbl->GetAdapterCount(d3d9) == 1u);

    UMESHU_D3DADAPTER_IDENTIFIER9 ident;
    memset(&ident, 0, sizeof(ident));
    assert(d3d9->lpVtbl->GetAdapterIdentifier(d3d9, UMESHU_D3DADAPTER_DEFAULT, 0, &ident) == UMESHU_D3D_OK);
    assert(ident.VendorId == (TEST_BACKEND_ID == UMESHU_DXMT_BACKEND_METAL_DIRECT ? 0x106bu : 0x5143u));
    assert(ident.DeviceId == (TEST_BACKEND_ID == UMESHU_DXMT_BACKEND_METAL_DIRECT ? 0u : 0x0740u));
    assert(ident.Description[0] != '\0');

    UMESHU_D3DCAPS9 caps;
    memset(&caps, 0, sizeof(caps));
    assert(d3d9->lpVtbl->GetDeviceCaps(d3d9, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3DDEVTYPE_HAL, &caps) == UMESHU_D3D_OK);
    assert(caps.MaxTextureWidth >= 2048u);
    assert(caps.VertexShaderVersion >= 0xFFFE0300u);
    assert(caps.PixelShaderVersion >= 0xFFFF0300u);

    /* 2. CreateDevice */
    const UINT width = 64u;
    const UINT height = 64u;
    UMESHU_D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = width;
    pp.BackBufferHeight = height;
    pp.BackBufferFormat = UMESHU_D3DFMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = UMESHU_D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = (HWND)(uintptr_t)0x5678;
    pp.Windowed = TRUE;
    pp.PresentationInterval = UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE;

    UmeshuIDirect3DDevice9* dev = NULL;
    HRESULT hr = d3d9->lpVtbl->CreateDevice(
        d3d9, UMESHU_D3DADAPTER_DEFAULT, UMESHU_D3DDEVTYPE_HAL,
        pp.hDeviceWindow, UMESHU_D3DCREATE_HARDWARE_VERTEXPROCESSING | UMESHU_D3DCREATE_MULTITHREADED,
        &pp, &dev);
    assert(hr == UMESHU_D3D_OK && dev != NULL);
    assert(dev->lpVtbl->TestCooperativeLevel(dev) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->GetAvailableTextureMem(dev) > 0u);

    /* Verify QueryInterface & AddRef/Release */
    UmeshuIUnknown* unk = NULL;
    assert(dev->lpVtbl->QueryInterface(dev, &UMESHU_IID_IUnknown, (void**)&unk) == S_OK);
    assert(unk->lpVtbl->Release(unk) == 1u);

    test_evr(dev, pp);
    test_mips(dev);
    test_fullscreen_ex(pp);

    RECT scissor = {1, 2, 24, 20};
    assert(dev->lpVtbl->SetScissorRect(dev, &scissor) == S_OK);
    scissor.left = 0;
    assert(dev->lpVtbl->GetScissorRect(dev, &scissor) == S_OK && scissor.left == 1);
    UINT frequency;
    assert(dev->lpVtbl->SetStreamSourceFreq(dev, 1, 0x80000002u) == S_OK);
    assert(dev->lpVtbl->GetStreamSourceFreq(dev, 1, &frequency) == S_OK && frequency == 0x80000002u);
    test_fixed_function(dev);
    test_malformed_region();
    test_device_cache(dev, pp);

    /* 3. CreateVertexBuffer + Lock/Unlock via forced bounce buffer */
    UmeshuIDirect3DVertexBuffer9* vb = NULL;
    const DWORD fvf = UMESHU_D3DFVF_XYZRHW | UMESHU_D3DFVF_DIFFUSE;
    assert(dev->lpVtbl->CreateVertexBuffer(
        dev, (UINT)(sizeof(D3D9TriangleVertex) * 3u),
        UMESHU_D3DUSAGE_WRITEONLY, fvf, UMESHU_D3DPOOL_MANAGED, &vb, NULL) == UMESHU_D3D_OK);
    assert(vb != NULL);

    UMESHU_D3DVERTEXBUFFER_DESC vbd;
    memset(&vbd, 0, sizeof(vbd));
    assert(vb->lpVtbl->GetDesc(vb, &vbd) == UMESHU_D3D_OK);
    assert(vbd.Size == sizeof(D3D9TriangleVertex) * 3u && vbd.FVF == fvf);

    void* vb_ptr = NULL;
    assert(vb->lpVtbl->Lock(vb, 0, sizeof(D3D9TriangleVertex) * 3u, &vb_ptr, 0) == UMESHU_D3D_OK);
    assert(vb_ptr != NULL);
    const D3D9TriangleVertex verts[3] = {
        { 32.0f,  6.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255, 255,   0,   0) }, /* top: red */
        { 58.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255,   0, 255,   0) }, /* bottom-right: green */
        {  6.0f, 58.0f, 0.5f, 1.0f, UMESHU_D3DCOLOR_ARGB(255,   0,   0, 255) }, /* bottom-left: blue */
    };
    memcpy(vb_ptr, verts, sizeof(verts));
    assert(vb->lpVtbl->Unlock(vb) == UMESHU_D3D_OK);

    /* 4. CreateVertexDeclaration */
    const UMESHU_D3DVERTEXELEMENT9 decl_elems[3] = {
        { 0,  0, UMESHU_D3DDECLTYPE_FLOAT4,   UMESHU_D3DDECLMETHOD_DEFAULT, UMESHU_D3DDECLUSAGE_POSITIONT, 0 },
        { 0, 16, UMESHU_D3DDECLTYPE_D3DCOLOR, UMESHU_D3DDECLMETHOD_DEFAULT, UMESHU_D3DDECLUSAGE_COLOR,     0 },
        UMESHU_D3DDECL_END(),
    };
    UmeshuIDirect3DVertexDeclaration9* vdecl = NULL;
    assert(dev->lpVtbl->CreateVertexDeclaration(dev, decl_elems, &vdecl) == UMESHU_D3D_OK && vdecl != NULL);
    assert(dev->lpVtbl->SetVertexDeclaration(dev, vdecl) == UMESHU_D3D_OK);

    /* 5. CreateStateBlock + Capture/Apply verification */
    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3DRS_CULLMODE, UMESHU_D3DCULL_NONE) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3DRS_LIGHTING, FALSE) == UMESHU_D3D_OK);

    UmeshuIDirect3DStateBlock9* sb = NULL;
    assert(dev->lpVtbl->CreateStateBlock(dev, UMESHU_D3DSBT_ALL, &sb) == UMESHU_D3D_OK && sb != NULL);
    assert(sb->lpVtbl->Capture(sb) == UMESHU_D3D_OK);

    /* Mutate render state and verify Apply restores it */
    assert(dev->lpVtbl->SetRenderState(dev, UMESHU_D3DRS_CULLMODE, UMESHU_D3DCULL_CW) == UMESHU_D3D_OK);
    DWORD rs_val = 0;
    assert(dev->lpVtbl->GetRenderState(dev, UMESHU_D3DRS_CULLMODE, &rs_val) == UMESHU_D3D_OK);
    assert(rs_val == UMESHU_D3DCULL_CW);

    assert(sb->lpVtbl->Apply(sb) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->GetRenderState(dev, UMESHU_D3DRS_CULLMODE, &rs_val) == UMESHU_D3D_OK);
    assert(rs_val == UMESHU_D3DCULL_NONE);

    /* 6. CreateQuery (EVENT) + Issue + GetData */
    UmeshuIDirect3DQuery9* query = NULL;
    assert(dev->lpVtbl->CreateQuery(dev, UMESHU_D3DQUERYTYPE_EVENT, &query) == UMESHU_D3D_OK && query != NULL);
    assert(query->lpVtbl->GetType(query) == UMESHU_D3DQUERYTYPE_EVENT);
    assert(query->lpVtbl->GetDataSize(query) >= sizeof(BOOL));

    /* 7. BeginScene / Clear / DrawPrimitive / EndScene */
    assert(dev->lpVtbl->BeginScene(dev) == UMESHU_D3D_OK);
    const UMESHU_D3DCOLOR clear_col = UMESHU_D3DCOLOR_ARGB(255, 26, 51, 77);
    assert(dev->lpVtbl->Clear(dev, 0, NULL, UMESHU_D3DCLEAR_TARGET, clear_col, 1.0f, 0) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->SetFVF(dev, fvf) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->SetStreamSource(dev, 0, vb, 0, sizeof(D3D9TriangleVertex)) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->DrawPrimitive(dev, UMESHU_D3DPT_TRIANGLELIST, 0, 1) == UMESHU_D3D_OK);
    UmeshuIDirect3DIndexBuffer9* ib = NULL;
    const uint16_t indices[3] = {0, 1, 2};
    assert(dev->lpVtbl->CreateIndexBuffer(dev, sizeof(indices), UMESHU_D3DUSAGE_WRITEONLY,
        UMESHU_D3DFMT_INDEX16, UMESHU_D3DPOOL_MANAGED, &ib, NULL) == S_OK);
    void* data = NULL;
    assert(ib->lpVtbl->Lock(ib, 0, sizeof(indices), &data, 0) == S_OK && data);
    memcpy(data, indices, sizeof(indices));
    assert(ib->lpVtbl->Unlock(ib) == S_OK);
    assert(dev->lpVtbl->SetIndices(dev, ib) == S_OK);
    assert(dev->lpVtbl->DrawIndexedPrimitive(dev, UMESHU_D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1) == S_OK);
    assert(dev->lpVtbl->SetIndices(dev, NULL) == S_OK);
    ib->lpVtbl->Release(ib);
    assert(dev->lpVtbl->DrawPrimitiveUP(dev, UMESHU_D3DPT_TRIANGLELIST, 1, verts, sizeof(verts[0])) == S_OK);
    assert(dev->lpVtbl->EndScene(dev) == UMESHU_D3D_OK);

    assert(query->lpVtbl->Issue(query, UMESHU_D3DISSUE_END) == UMESHU_D3D_OK);
    BOOL query_done = FALSE;
    assert(query->lpVtbl->GetData(query, &query_done, sizeof(query_done), UMESHU_D3DGETDATA_FLUSH) == S_OK);
    assert(query_done == TRUE);

    /* 8. GetBackBuffer + CreateOffscreenPlainSurface + GetRenderTargetData + LockRect */
    UmeshuIDirect3DSurface9* backbuffer = NULL;
    assert(dev->lpVtbl->GetBackBuffer(dev, 0, 0, UMESHU_D3DBACKBUFFER_TYPE_MONO, &backbuffer) == UMESHU_D3D_OK);
    assert(backbuffer != NULL);

    UMESHU_D3DSURFACE_DESC bb_desc;
    memset(&bb_desc, 0, sizeof(bb_desc));
    assert(backbuffer->lpVtbl->GetDesc(backbuffer, &bb_desc) == UMESHU_D3D_OK);
    assert(bb_desc.Width == width && bb_desc.Height == height && bb_desc.Format == UMESHU_D3DFMT_A8R8G8B8);

    UmeshuIDirect3DSurface9* sys_surf = NULL;
    assert(dev->lpVtbl->CreateOffscreenPlainSurface(
        dev, width, height, UMESHU_D3DFMT_A8R8G8B8, UMESHU_D3DPOOL_SYSTEMMEM, &sys_surf, NULL) == UMESHU_D3D_OK);
    assert(sys_surf != NULL);

    assert(dev->lpVtbl->GetRenderTargetData(dev, backbuffer, sys_surf) == UMESHU_D3D_OK);

    UMESHU_D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    assert(sys_surf->lpVtbl->LockRect(sys_surf, &lr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3D_OK);
    assert(lr.pBits != NULL && lr.Pitch == (INT)(width * 4u));

    const uint8_t* pixels = (const uint8_t*)lr.pBits;
    /* A8R8G8B8 memory order is BGRA: corner (0,0) == clear_col (R=26, G=51, B=77, A=255) */
    assert(pixels[0] == 77u && pixels[1] == 51u && pixels[2] == 26u && pixels[3] == 255u);

    /* Center (32, 32) lies inside RGB triangle */
    const uint8_t* center = pixels + (32u * (size_t)lr.Pitch) + (32u * 4u);
    const uint8_t center_rgba[4] = { center[2], center[1], center[0], center[3] };
    assert(center_rgba[0] > 70u && center_rgba[1] > 40u && center_rgba[2] > 40u && center_rgba[3] == 255u);

#ifdef METAL_TEST
    const uint8_t corner_rgba[] = {pixels[2], pixels[1], pixels[0], pixels[3]};
#endif
    const uint32_t checksum = fnv1a_32(pixels, (size_t)lr.Pitch * height);
    assert(sys_surf->lpVtbl->UnlockRect(sys_surf) == UMESHU_D3D_OK);

    HDC dc = NULL, duplicate = NULL;
    assert(sys_surf->lpVtbl->GetDC(sys_surf, &dc) == S_OK && dc);
    assert(sys_surf->lpVtbl->GetDC(sys_surf, &duplicate) == UMESHU_D3DERR_INVALIDCALL && !duplicate);
    assert(sys_surf->lpVtbl->ReleaseDC(sys_surf, NULL) == UMESHU_D3DERR_INVALIDCALL);
    assert(*(uint32_t*)dc == 0xff1a334du);
    *(uint32_t*)dc = 0xff112233u;
    assert(sys_surf->lpVtbl->ReleaseDC(sys_surf, dc) == S_OK);
    assert(sys_surf->lpVtbl->ReleaseDC(sys_surf, dc) == UMESHU_D3DERR_INVALIDCALL);
    assert(sys_surf->lpVtbl->LockRect(sys_surf, &lr, NULL, UMESHU_D3DLOCK_READONLY) == S_OK);
    assert(*(uint32_t*)lr.pBits == 0xff112233u);
    assert(sys_surf->lpVtbl->GetDC(sys_surf, &duplicate) == UMESHU_D3DERR_INVALIDCALL);
    assert(sys_surf->lpVtbl->UnlockRect(sys_surf) == S_OK);

    /* 9. Present + release backbuffer + Reset + second Present */
    umeshu_test_dispatch = check_dirty_dispatch;
    assert(dev->lpVtbl->Present(dev, NULL, NULL, NULL, (const RGNDATA*)&test_region) == S_OK);
    umeshu_test_dispatch = NULL;

    UmeshuIDirect3DSwapChain9 *a = NULL, *b = NULL;
    assert(dev->lpVtbl->GetSwapChain(dev, 0, &a) == S_OK);
    assert(dev->lpVtbl->GetSwapChain(dev, 0, &b) == S_OK && a == b);
    assert(a->lpVtbl->QueryInterface(a, &UMESHU_IID_IUnknown, (void**)&unk) == S_OK);
    assert((void*)unk == (void*)b);
    unk->lpVtbl->Release(unk);
    assert(a->lpVtbl->Release(a) == 1);
    UMESHU_D3DRASTER_STATUS rs;
    assert(dev->lpVtbl->GetRasterStatus(dev, 99, &rs) == UMESHU_D3DERR_INVALIDCALL);
    for (unsigned i = 0; i < 50; ++i) {
        assert(b->lpVtbl->GetRasterStatus(b, &rs) == S_OK);
        if (!rs.InVBlank) break;
        struct timespec delay = {0, 1000000};
        nanosleep(&delay, NULL);
    }
    assert(!rs.InVBlank && rs.ScanLine < 720);
    assert(dev->lpVtbl->GetRasterStatus(dev, 0, &rs) == S_OK);
    assert(rs.InVBlank ? rs.ScanLine == 0 : rs.ScanLine < 720);
    assert(dev->lpVtbl->GetFrontBufferData(dev, 99, sys_surf) == UMESHU_D3DERR_INVALIDCALL);
    for (int i = 0; i < 2; ++i) {
        assert(sys_surf->lpVtbl->LockRect(sys_surf, &lr, NULL, 0) == S_OK);
        memset(lr.pBits, 0, lr.Pitch * height);
        sys_surf->lpVtbl->UnlockRect(sys_surf);
        assert((i ? b->lpVtbl->GetFrontBufferData(b, sys_surf) :
                    dev->lpVtbl->GetFrontBufferData(dev, 0, sys_surf)) == S_OK);
        assert(sys_surf->lpVtbl->LockRect(sys_surf, &lr, NULL, UMESHU_D3DLOCK_READONLY) == S_OK);
        assert(fnv1a_32(lr.pBits, lr.Pitch * height) == checksum);
        sys_surf->lpVtbl->UnlockRect(sys_surf);
    }
    assert(b->lpVtbl->Release(b) == 0);
    assert(dev->lpVtbl->GetSwapChain(dev, 0, &a) == S_OK);
    assert(a->lpVtbl->Release(a) == 0);

    assert(backbuffer->lpVtbl->Release(backbuffer) == 0u);
    backbuffer = NULL;

    pp.BackBufferWidth = 128u;
    pp.BackBufferHeight = 96u;
    assert(dev->lpVtbl->Reset(dev, &pp) == UMESHU_D3D_OK);
    assert(dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL) == UMESHU_D3D_OK);

    /* 9b. Regression test: >64 live textures + simultaneous bounce-locked dst/src + >64 concurrent locks */
    {
        enum { kTexCount = 80 };
        UmeshuIDirect3DTexture9* texs[kTexCount];
        UMESHU_D3DLOCKED_RECT rects[kTexCount];
        memset(texs, 0, sizeof(texs));
        memset(rects, 0, sizeof(rects));

        for (int i = 0; i < kTexCount; i++) {
            assert(dev->lpVtbl->CreateTexture(
                dev, 16u, 16u, 1u, 0u, UMESHU_D3DFMT_A8R8G8B8,
                UMESHU_D3DPOOL_MANAGED, &texs[i], NULL) == UMESHU_D3D_OK);
            assert(texs[i] != NULL);
        }

        /* Phase A: fill the 64-slot idle bounce cache, then simultaneously lock tex[64] (dst) & tex[65] (src) */
        for (int i = 0; i < 64; i++) {
            UMESHU_D3DLOCKED_RECT tlr;
            memset(&tlr, 0, sizeof(tlr));
            assert(texs[i]->lpVtbl->LockRect(texs[i], 0u, &tlr, NULL, 0u) == UMESHU_D3D_OK);
            assert(tlr.pBits != NULL && tlr.Pitch >= 64);
            memset(tlr.pBits, (i + 1) & 0xFF, (size_t)tlr.Pitch * 16u);
            assert(texs[i]->lpVtbl->UnlockRect(texs[i], 0u) == UMESHU_D3D_OK);
        }

        UMESHU_D3DLOCKED_RECT dst_lr, src_lr;
        memset(&dst_lr, 0, sizeof(dst_lr));
        memset(&src_lr, 0, sizeof(src_lr));
        assert(texs[64]->lpVtbl->LockRect(texs[64], 0u, &dst_lr, NULL, 0u) == UMESHU_D3D_OK);
        assert(texs[65]->lpVtbl->LockRect(texs[65], 0u, &src_lr, NULL, 0u) == UMESHU_D3D_OK);
        assert(dst_lr.pBits != NULL && src_lr.pBits != NULL && dst_lr.pBits != src_lr.pBits);
        memset(src_lr.pBits, 0x5Au, (size_t)src_lr.Pitch * 16u);
        memcpy(dst_lr.pBits, src_lr.pBits, (size_t)dst_lr.Pitch * 16u);
        assert(texs[65]->lpVtbl->UnlockRect(texs[65], 0u) == UMESHU_D3D_OK);
        assert(texs[64]->lpVtbl->UnlockRect(texs[64], 0u) == UMESHU_D3D_OK);

        /* Phase B: hold all 80 textures locked simultaneously (>64 dynamic growth) */
        for (int i = 0; i < kTexCount; i++) {
            assert(texs[i]->lpVtbl->LockRect(texs[i], 0u, &rects[i], NULL, 0u) == UMESHU_D3D_OK);
            assert(rects[i].pBits != NULL && rects[i].Pitch >= 64);
        }
        for (int i = 0; i < kTexCount; i++) {
            uint8_t* p = (uint8_t*)rects[i].pBits;
            for (int y = 0; y < 16; y++) {
                memset(p + (size_t)y * (size_t)rects[i].Pitch, (uint8_t)(0xA0u + (unsigned)i), 64u);
            }
        }
        for (int i = 0; i < kTexCount; i++) {
            assert(texs[i]->lpVtbl->UnlockRect(texs[i], 0u) == UMESHU_D3D_OK);
        }

        /* Read back and verify every texture survived without bounce-buffer corruption */
        for (int i = 0; i < kTexCount; i++) {
            UMESHU_D3DLOCKED_RECT check_lr;
            memset(&check_lr, 0, sizeof(check_lr));
            assert(texs[i]->lpVtbl->LockRect(texs[i], 0u, &check_lr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3D_OK);
            const uint8_t* p = (const uint8_t*)check_lr.pBits;
            assert(p[0] == (uint8_t)(0xA0u + (unsigned)i));
            assert(p[(size_t)check_lr.Pitch * 15u + 63u] == (uint8_t)(0xA0u + (unsigned)i));
            assert(texs[i]->lpVtbl->UnlockRect(texs[i], 0u) == UMESHU_D3D_OK);
        }

        for (int i = 0; i < kTexCount; i++) {
            assert(texs[i]->lpVtbl->Release(texs[i]) == 0u);
        }
    }

    /* 9c. Regression test: LockRect(D3DLOCK_NO_DIRTY_UPDATE) + AddDirtyRect + UpdateTexture */
    {
        UmeshuIDirect3DTexture9* sys_tex = NULL;
        UmeshuIDirect3DTexture9* def_tex = NULL;
        assert(dev->lpVtbl->CreateTexture(
            dev, 16u, 16u, 1u, 0u, UMESHU_D3DFMT_A8R8G8B8,
            UMESHU_D3DPOOL_SYSTEMMEM, &sys_tex, NULL) == UMESHU_D3D_OK);
        assert(dev->lpVtbl->CreateTexture(
            dev, 16u, 16u, 1u, 0u, UMESHU_D3DFMT_A8R8G8B8,
            UMESHU_D3DPOOL_DEFAULT, &def_tex, NULL) == UMESHU_D3D_OK);
        assert(sys_tex != NULL && def_tex != NULL);

        /* Clear initial full-dirty state */
        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture9*)sys_tex,
            (UmeshuIDirect3DBaseTexture9*)def_tex) == UMESHU_D3D_OK);

        /* Modify sys_tex with D3DLOCK_NO_DIRTY_UPDATE: UpdateTexture alone must upload 0 pixels */
        UMESHU_D3DLOCKED_RECT tlr;
        memset(&tlr, 0, sizeof(tlr));
        assert(sys_tex->lpVtbl->LockRect(
            sys_tex, 0u, &tlr, NULL, UMESHU_D3DLOCK_NO_DIRTY_UPDATE) == UMESHU_D3D_OK);
        memset(tlr.pBits, 0xAA, (size_t)tlr.Pitch * 16u);
        assert(sys_tex->lpVtbl->UnlockRect(sys_tex, 0u) == UMESHU_D3D_OK);

        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture9*)sys_tex,
            (UmeshuIDirect3DBaseTexture9*)def_tex) == UMESHU_D3D_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3D_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0x00u);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 4u + 4u * 4u] == 0x00u);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == UMESHU_D3D_OK);

        /* Mark sub-rect dirty via AddDirtyRect -> UpdateTexture copies only that sub-rect */
        const RECT dirty = { 4, 4, 8, 8 };
        assert(sys_tex->lpVtbl->AddDirtyRect(sys_tex, &dirty) == UMESHU_D3D_OK);
        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture9*)sys_tex,
            (UmeshuIDirect3DBaseTexture9*)def_tex) == UMESHU_D3D_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3D_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0x00u);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 4u + 4u * 4u] == 0xAAu);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 15u + 15u * 4u] == 0x00u);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == UMESHU_D3D_OK);

        /* Mark whole texture dirty via AddDirtyRect(NULL) -> UpdateTexture copies full image */
        assert(sys_tex->lpVtbl->AddDirtyRect(sys_tex, NULL) == UMESHU_D3D_OK);
        assert(dev->lpVtbl->UpdateTexture(
            dev, (UmeshuIDirect3DBaseTexture9*)sys_tex,
            (UmeshuIDirect3DBaseTexture9*)def_tex) == UMESHU_D3D_OK);
        memset(&tlr, 0, sizeof(tlr));
        assert(def_tex->lpVtbl->LockRect(def_tex, 0u, &tlr, NULL, UMESHU_D3DLOCK_READONLY) == UMESHU_D3D_OK);
        assert(((const uint8_t*)tlr.pBits)[0] == 0xAAu);
        assert(((const uint8_t*)tlr.pBits)[(size_t)tlr.Pitch * 15u + 15u * 4u] == 0xAAu);
        assert(def_tex->lpVtbl->UnlockRect(def_tex, 0u) == UMESHU_D3D_OK);

        assert(def_tex->lpVtbl->Release(def_tex) == 0u);
        assert(sys_tex->lpVtbl->Release(sys_tex) == 0u);
    }

    /* 10. Reverse-order COM Release and handle-table leak check */
    assert(sys_surf->lpVtbl->Release(sys_surf) == 0u);
    assert(query->lpVtbl->Release(query) == 0u);
    assert(sb->lpVtbl->Release(sb) == 0u);
    assert(vdecl->lpVtbl->Release(vdecl) == 0u);
    assert(vb->lpVtbl->Release(vb) == 0u);
    assert(dev->lpVtbl->Release(dev) == 0u);
    assert(d3d9->lpVtbl->Release(d3d9) == 0u);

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
    assert(stats.draw_count == 3);

#ifdef METAL_TEST
    record_metal_frame(checksum, corner_rgba, center_rgba);
#else
    assert(checksum == 0xa728d155u);
    printf("test_com_d3d9_e2e: OK (checksum=0x%08x, center_rgba=%u,%u,%u,%u, created=%llu, destroyed=%llu, bounce_maps=%llu)\n",
           checksum, center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
           (unsigned long long)stats.created_total,
           (unsigned long long)stats.destroyed_total,
           (unsigned long long)stats.map_bounce_count);
#endif
    return 0;
}
