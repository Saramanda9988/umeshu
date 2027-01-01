// COM test double shared by the DXVK and DXMT native dispatch tests.

#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d11_defs.h"
#include "umeshu_dxvk_d3d9_defs.h"
#include "umeshu_dxvk_d3d10_defs.h"
// D3D8 and D3D9 use independent versions of the same named constant.
#undef UMESHU_D3DERR_MOREDATA
#include "umeshu_dxvk_d3d8_defs.h"
#include "../../umeshu-dxmt/unix/metal_wsi.hpp"
#include <cassert>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

struct FixtureState {
    std::mutex mutex;
    void* next_d3d9_bits = nullptr;
    int32_t next_d3d9_pitch = 0;

    uint64_t last_focus_hwnd = 0;
    uint64_t last_device_hwnd = 0;
    uint64_t last_present_hwnd = 0;

    std::vector<uint32_t> last_vs_tokens;
    std::vector<uint8_t> last_draw_up_verts;
    std::vector<uint8_t> last_draw_up_indices;

    std::vector<uint8_t> last_d3d11_buf_init;

    std::atomic<uint32_t> d3d9_unlock_count{0};
    std::atomic<uint32_t> d3d9_live_objects{0};
    std::atomic<uint32_t> d3d10_create_calls{0};
    std::atomic<uint32_t> d3d8_create_calls{0};
};

FixtureState& state() {
    static FixtureState st;
    return st;
}

/* ---------- Helper to record refcounted COM objects ---------- */

template <typename Obj>
ULONG objAddRef(Obj* obj) {
    return obj->refs.fetch_add(1, std::memory_order_relaxed) + 1u;
}

template <typename Obj>
ULONG objRelease(Obj* obj) {
    const uint32_t prev = obj->refs.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1u) {
        delete obj;
        return 0u;
    }
    return prev - 1u;
}

/* ---------- D3D9 COM objects ---------- */

struct FakeD3D9Buffer {
    UmeshuIDirect3DVertexBuffer9 vb_iface;
    std::atomic<uint32_t> refs{1};
    uint32_t size = 0;
    uint32_t fvf = 0;
    void* external_bits = nullptr;
    std::vector<uint8_t> owned_storage;
    std::atomic<uint32_t> lock_count{0};

    ~FakeD3D9Buffer() {
        state().d3d9_live_objects.fetch_sub(1, std::memory_order_acq_rel);
    }
};

struct FakeD3D9SimpleChild {
    UmeshuIDirect3DVertexShader9 iface;
    std::atomic<uint32_t> refs{1};

    ~FakeD3D9SimpleChild() {
        state().d3d9_live_objects.fetch_sub(1, std::memory_order_acq_rel);
    }
};

struct FakeD3D9Device {
    UmeshuIDirect3DDevice9 iface;
    std::atomic<uint32_t> refs{1};
};

struct FakeD3D9Interface {
    UmeshuIDirect3D9 iface;
    std::atomic<uint32_t> refs{1};
};

HRESULT d3d9VbQI(UmeshuIDirect3DVertexBuffer9* b, UmeshuRefIID, void** ppv) {
    *ppv = b;
    objAddRef(reinterpret_cast<FakeD3D9Buffer*>(b));
    return S_OK;
}
ULONG d3d9VbAddRef(UmeshuIDirect3DVertexBuffer9* b) { return objAddRef(reinterpret_cast<FakeD3D9Buffer*>(b)); }
ULONG d3d9VbRelease(UmeshuIDirect3DVertexBuffer9* b) { return objRelease(reinterpret_cast<FakeD3D9Buffer*>(b)); }
HRESULT d3d9VbLock(UmeshuIDirect3DVertexBuffer9* b, UINT offset, UINT size, void** out, DWORD) {
    auto* self = reinterpret_cast<FakeD3D9Buffer*>(b);
    if (offset > self->size || (size && size > self->size - offset)) return UMESHU_D3DERR_INVALIDCALL;
    if (self->lock_count.fetch_add(1, std::memory_order_acq_rel) != 0u) {
        self->lock_count.fetch_sub(1, std::memory_order_acq_rel);
        return UMESHU_D3DERR_INVALIDCALL;
    }
    uint8_t* base = self->external_bits ? static_cast<uint8_t*>(self->external_bits) : self->owned_storage.data();
    *out = base + offset;
    return UMESHU_D3D_OK;
}
HRESULT d3d9VbUnlock(UmeshuIDirect3DVertexBuffer9* b) {
    auto* self = reinterpret_cast<FakeD3D9Buffer*>(b);
    if (self->lock_count.load(std::memory_order_acquire) > 0u) {
        self->lock_count.fetch_sub(1, std::memory_order_acq_rel);
    }
    state().d3d9_unlock_count.fetch_add(1, std::memory_order_relaxed);
    return UMESHU_D3D_OK;
}
HRESULT d3d9VbGetDesc(UmeshuIDirect3DVertexBuffer9* b, UMESHU_D3DVERTEXBUFFER_DESC* desc) {
    auto* self = reinterpret_cast<FakeD3D9Buffer*>(b);
    *desc = {UMESHU_D3DFMT_VERTEXDATA, UMESHU_D3DRTYPE_VERTEXBUFFER, 0, UMESHU_D3DPOOL_DEFAULT, self->size, self->fvf};
    return UMESHU_D3D_OK;
}

const UmeshuIDirect3DVertexBuffer9Vtbl kVbVtbl = []() {
    UmeshuIDirect3DVertexBuffer9Vtbl v{};
    v.QueryInterface = d3d9VbQI;
    v.AddRef = d3d9VbAddRef;
    v.Release = d3d9VbRelease;
    v.Lock = d3d9VbLock;
    v.Unlock = d3d9VbUnlock;
    v.GetDesc = d3d9VbGetDesc;
    return v;
}();

HRESULT d3d9ChildQI(UmeshuIDirect3DVertexShader9* c, UmeshuRefIID, void** ppv) {
    *ppv = c;
    objAddRef(reinterpret_cast<FakeD3D9SimpleChild*>(c));
    return S_OK;
}
ULONG d3d9ChildAddRef(UmeshuIDirect3DVertexShader9* c) { return objAddRef(reinterpret_cast<FakeD3D9SimpleChild*>(c)); }
ULONG d3d9ChildRelease(UmeshuIDirect3DVertexShader9* c) { return objRelease(reinterpret_cast<FakeD3D9SimpleChild*>(c)); }

const UmeshuIDirect3DVertexShader9Vtbl kChildVtbl = []() {
    UmeshuIDirect3DVertexShader9Vtbl v{};
    v.QueryInterface = d3d9ChildQI;
    v.AddRef = d3d9ChildAddRef;
    v.Release = d3d9ChildRelease;
    return v;
}();

FakeD3D9SimpleChild* makeSimpleChild() {
    auto* c = new FakeD3D9SimpleChild();
    c->iface.lpVtbl = &kChildVtbl;
    state().d3d9_live_objects.fetch_add(1, std::memory_order_relaxed);
    return c;
}

HRESULT d3d9DevQI(UmeshuIDirect3DDevice9* d, UmeshuRefIID, void** ppv) {
    *ppv = d;
    objAddRef(reinterpret_cast<FakeD3D9Device*>(d));
    return S_OK;
}
ULONG d3d9DevAddRef(UmeshuIDirect3DDevice9* d) { return objAddRef(reinterpret_cast<FakeD3D9Device*>(d)); }
ULONG d3d9DevRelease(UmeshuIDirect3DDevice9* d) { return objRelease(reinterpret_cast<FakeD3D9Device*>(d)); }
HRESULT d3d9DevPresent(UmeshuIDirect3DDevice9*, const RECT*, const RECT*, HWND hwnd, const RGNDATA*) {
    std::lock_guard<std::mutex> lk(state().mutex);
    state().last_present_hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    return UMESHU_D3D_OK;
}
HRESULT d3d9DevCreateVB(UmeshuIDirect3DDevice9*, UINT len, DWORD, DWORD fvf, UINT,
                        UmeshuIDirect3DVertexBuffer9** out, HANDLE*) {
    auto* b = new FakeD3D9Buffer();
    b->vb_iface.lpVtbl = &kVbVtbl;
    b->size = len;
    b->fvf = fvf;
    {
        std::lock_guard<std::mutex> lk(state().mutex);
        b->external_bits = state().next_d3d9_bits;
        state().next_d3d9_bits = nullptr;
        state().next_d3d9_pitch = 0;
    }
    if (!b->external_bits) b->owned_storage.assign(len, 0x33u);
    state().d3d9_live_objects.fetch_add(1, std::memory_order_relaxed);
    *out = &b->vb_iface;
    return UMESHU_D3D_OK;
}
HRESULT d3d9DevDrawPrimitiveUP(UmeshuIDirect3DDevice9*, UINT ptype, UINT pcount, const void* verts, UINT stride) {
    uint32_t vcount = (ptype == UMESHU_D3DPT_TRIANGLELIST) ? (pcount * 3u) : (pcount + 2u);
    std::lock_guard<std::mutex> lk(state().mutex);
    const auto* p = static_cast<const uint8_t*>(verts);
    state().last_draw_up_verts.assign(p, p + static_cast<size_t>(vcount) * stride);
    return UMESHU_D3D_OK;
}
static std::vector<uint32_t> readD3D9Tokens(const DWORD* fn) {
    std::vector<uint32_t> toks;
    toks.push_back(fn[0]);
    for (uint32_t i = 1u; i < 1024u;) {
        uint32_t t = fn[i++];
        toks.push_back(t);
        if (t == 0x0000FFFFu) break;
        if ((t & 0xFFFFu) == 0xFFFEu) {
            uint32_t skip = (t >> 16) & 0x7FFFu;
            for (uint32_t k = 0; k < skip && i < 1024u; ++k) toks.push_back(fn[i++]);
        }
    }
    return toks;
}
HRESULT d3d9DevCreateVS(UmeshuIDirect3DDevice9*, const DWORD* fn, UmeshuIDirect3DVertexShader9** out) {
    auto toks = readD3D9Tokens(fn);
    {
        std::lock_guard<std::mutex> lk(state().mutex);
        state().last_vs_tokens = std::move(toks);
    }
    *out = &makeSimpleChild()->iface;
    return UMESHU_D3D_OK;
}

const UmeshuIDirect3DDevice9Vtbl kD3D9DevVtbl = []() {
    UmeshuIDirect3DDevice9Vtbl v{};
    v.QueryInterface = d3d9DevQI;
    v.AddRef = d3d9DevAddRef;
    v.Release = d3d9DevRelease;
    v.Present = d3d9DevPresent;
    v.CreateVertexBuffer = d3d9DevCreateVB;
    v.SetStreamSource = [](UmeshuIDirect3DDevice9*, UINT stream, UmeshuIDirect3DVertexBuffer9* vb,
                           UINT offset, UINT stride) -> HRESULT {
        assert(stream == 2 && offset == 12 && stride == 24 && vb);
        return UMESHU_D3D_OK;
    };
    v.SetIndices = [](UmeshuIDirect3DDevice9*, UmeshuIDirect3DIndexBuffer9* ib) -> HRESULT {
        assert(!ib);
        return UMESHU_D3D_OK;
    };
    v.DrawPrimitiveUP = d3d9DevDrawPrimitiveUP;
    v.CreateVertexShader = d3d9DevCreateVS;
    return v;
}();

HRESULT d3d9QI(UmeshuIDirect3D9* d, UmeshuRefIID, void** ppv) {
    *ppv = d;
    objAddRef(reinterpret_cast<FakeD3D9Interface*>(d));
    return S_OK;
}
ULONG d3d9AddRef(UmeshuIDirect3D9* d) { return objAddRef(reinterpret_cast<FakeD3D9Interface*>(d)); }
ULONG d3d9Release(UmeshuIDirect3D9* d) { return objRelease(reinterpret_cast<FakeD3D9Interface*>(d)); }
UINT d3d9GetAdapterCount(UmeshuIDirect3D9*) { return 1u; }
HMONITOR d3d9GetAdapterMonitor(UmeshuIDirect3D9*, UINT) {
    return reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x00020088u));
}
HRESULT d3d9CreateDevice(UmeshuIDirect3D9*, UINT, UINT, HWND focus_hwnd, DWORD,
                         UMESHU_D3DPRESENT_PARAMETERS* pp, UmeshuIDirect3DDevice9** out) {
    {
        std::lock_guard<std::mutex> lk(state().mutex);
        state().last_focus_hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(focus_hwnd));
        state().last_device_hwnd = pp ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pp->hDeviceWindow)) : 0u;
    }
    auto* dev = new FakeD3D9Device();
    dev->iface.lpVtbl = &kD3D9DevVtbl;
    *out = &dev->iface;
    return UMESHU_D3D_OK;
}

const UmeshuIDirect3D9Vtbl kD3D9Vtbl = []() {
    UmeshuIDirect3D9Vtbl v{};
    v.QueryInterface = d3d9QI;
    v.AddRef = d3d9AddRef;
    v.Release = d3d9Release;
    v.GetAdapterCount = d3d9GetAdapterCount;
    v.GetAdapterMonitor = d3d9GetAdapterMonitor;
    v.CreateDevice = d3d9CreateDevice;
    return v;
}();

/* D3D11 */

struct FakeD3D11Buffer {
    UmeshuID3D11Buffer iface;
    std::atomic<uint32_t> refs{1};
    UMESHU_D3D11_BUFFER_DESC desc{};
};
struct FakeD3D11Context {
    UmeshuID3D11DeviceContext iface;
    std::atomic<uint32_t> refs{1};
};
struct FakeD3D11Device {
    UmeshuID3D11Device iface;
    std::atomic<uint32_t> refs{1};
    FakeD3D11Context* imm = nullptr;
    ~FakeD3D11Device() {
        if (imm) imm->iface.lpVtbl->Release(&imm->iface);
    }
};

HRESULT d11BufQI(UmeshuID3D11Buffer* b, UmeshuRefIID, void** ppv) { *ppv = b; objAddRef(reinterpret_cast<FakeD3D11Buffer*>(b)); return S_OK; }
ULONG d11BufAddRef(UmeshuID3D11Buffer* b) { return objAddRef(reinterpret_cast<FakeD3D11Buffer*>(b)); }
ULONG d11BufRelease(UmeshuID3D11Buffer* b) { return objRelease(reinterpret_cast<FakeD3D11Buffer*>(b)); }
void d11BufGetType(UmeshuID3D11Buffer*, UINT* t) { *t = UMESHU_D3D11_RESOURCE_DIMENSION_BUFFER; }
void d11BufGetDesc(UmeshuID3D11Buffer* b, UMESHU_D3D11_BUFFER_DESC* d) { *d = reinterpret_cast<FakeD3D11Buffer*>(b)->desc; }
const UmeshuID3D11BufferVtbl kD11BufVtbl = []() {
    UmeshuID3D11BufferVtbl v{};
    v.QueryInterface = d11BufQI;
    v.AddRef = d11BufAddRef;
    v.Release = d11BufRelease;
    v.GetType = d11BufGetType;
    v.GetDesc = d11BufGetDesc;
    return v;
}();

HRESULT d11CtxQI(UmeshuID3D11DeviceContext* c, UmeshuRefIID, void** ppv) { *ppv = c; objAddRef(reinterpret_cast<FakeD3D11Context*>(c)); return S_OK; }
ULONG d11CtxAddRef(UmeshuID3D11DeviceContext* c) { return objAddRef(reinterpret_cast<FakeD3D11Context*>(c)); }
ULONG d11CtxRelease(UmeshuID3D11DeviceContext* c) { return objRelease(reinterpret_cast<FakeD3D11Context*>(c)); }
UINT d11CtxGetType(UmeshuID3D11DeviceContext*) { return 0u; }

const UmeshuID3D11DeviceContext1Vtbl kD11CtxVtbl = []() {
    UmeshuID3D11DeviceContext1Vtbl v{};
    v.QueryInterface = d11CtxQI;
    v.AddRef = d11CtxAddRef;
    v.Release = d11CtxRelease;
    v.GetType = d11CtxGetType;
    return v;
}();

HRESULT d11DevQI(UmeshuID3D11Device* d, UmeshuRefIID, void** ppv) { *ppv = d; objAddRef(reinterpret_cast<FakeD3D11Device*>(d)); return S_OK; }
ULONG d11DevAddRef(UmeshuID3D11Device* d) { return objAddRef(reinterpret_cast<FakeD3D11Device*>(d)); }
ULONG d11DevRelease(UmeshuID3D11Device* d) { return objRelease(reinterpret_cast<FakeD3D11Device*>(d)); }
HRESULT d11DevCreateBuffer(UmeshuID3D11Device*, const UMESHU_D3D11_BUFFER_DESC* desc,
                           const UMESHU_D3D11_SUBRESOURCE_DATA* init, UmeshuID3D11Buffer** out) {
    auto* b = new FakeD3D11Buffer();
    b->iface.lpVtbl = &kD11BufVtbl;
    b->desc = *desc;
    if (init && init->pSysMem) {
        const auto* src = static_cast<const uint8_t*>(init->pSysMem);
        std::lock_guard<std::mutex> lk(state().mutex);
        state().last_d3d11_buf_init.assign(src, src + desc->ByteWidth);
    }
    *out = &b->iface;
    return S_OK;
}
void d11DevGetImmCtx(UmeshuID3D11Device* d, UmeshuID3D11DeviceContext** out) {
    auto* self = reinterpret_cast<FakeD3D11Device*>(d);
    objAddRef(self->imm);
    *out = &self->imm->iface;
}

const UmeshuID3D11Device1Vtbl kD11DevVtbl = []() {
    UmeshuID3D11Device1Vtbl v{};
    v.QueryInterface = d11DevQI;
    v.AddRef = d11DevAddRef;
    v.Release = d11DevRelease;
    v.CreateBuffer = d11DevCreateBuffer;
    v.GetImmediateContext = d11DevGetImmCtx;
    return v;
}();

} // namespace

extern "C" {

HRESULT CreateDXGIFactory1(UmeshuRefIID, void**) { return E_NOTIMPL; }

HRESULT D3D11CreateDevice(
    UmeshuIDXGIAdapter1*, UINT, HMODULE, UINT, const UINT*, UINT, UINT,
    UmeshuID3D11Device** ppDevice, UINT* pFeatureLevel, UmeshuID3D11DeviceContext** ppCtx)
{
    auto* ctx = new FakeD3D11Context();
    ctx->iface.lpVtbl = &kD11CtxVtbl;
    auto* dev = new FakeD3D11Device();
    dev->iface.lpVtbl = &kD11DevVtbl;
    dev->imm = ctx;
    if (pFeatureLevel) *pFeatureLevel = UMESHU_D3D_FEATURE_LEVEL_11_0;
    if (ppDevice) *ppDevice = &dev->iface;
    if (ppCtx) {
        objAddRef(ctx);
        *ppCtx = &ctx->iface;
    }
    return S_OK;
}

HRESULT D3D11CreateDeviceAndSwapChain(
    UmeshuIDXGIAdapter1* a, UINT dt, HMODULE sw, UINT flags, const UINT* fls, UINT nfl, UINT sdk,
    const UMESHU_DXGI_SWAP_CHAIN_DESC*, UmeshuIDXGISwapChain** ppSc,
    UmeshuID3D11Device** ppDev, UINT* pFl, UmeshuID3D11DeviceContext** ppCtx)
{
    if (ppSc) *ppSc = nullptr;
    return D3D11CreateDevice(a, dt, sw, flags, fls, nfl, sdk, ppDev, pFl, ppCtx);
}

UmeshuIDirect3D9* Direct3DCreate9(UINT) {
    auto* d = new FakeD3D9Interface();
    d->iface.lpVtbl = &kD3D9Vtbl;
    return &d->iface;
}

HRESULT Direct3DCreate9Ex(UINT sdk, UmeshuIDirect3D9Ex** out) {
    *out = reinterpret_cast<UmeshuIDirect3D9Ex*>(Direct3DCreate9(sdk));
    return UMESHU_D3D_OK;
}

HRESULT D3D10CoreCreateDevice(UmeshuIDXGIFactory1*, UmeshuIDXGIAdapter1*, UINT, UINT, UmeshuID3D10Device**) {
    state().d3d10_create_calls.fetch_add(1, std::memory_order_relaxed);
    return static_cast<HRESULT>(0x80005678u); // distinct marker HRESULT proving COM was reached
}

UmeshuIDirect3D8* Direct3DCreate8(UINT) {
    state().d3d8_create_calls.fetch_add(1, std::memory_order_relaxed);
    return nullptr; // causes UMESHU_D3DERR_NOTAVAILABLE (distinct from E_NOTIMPL)
}

void dxmt_umeshu_wsi_set_callbacks(const DxmtUmeshuWsiCallbacks* callbacks) {
    assert(callbacks && callbacks->version == 1);
}

/* ---------- Test inspection hooks ---------- */

void fixture_set_next_d3d9_bits(void* bits, int32_t pitch) {
    std::lock_guard<std::mutex> lk(state().mutex);
    state().next_d3d9_bits = bits;
    state().next_d3d9_pitch = pitch;
}

uint32_t fixture_d3d9_unlock_count() { return state().d3d9_unlock_count.load(std::memory_order_acquire); }

uint32_t fixture_d3d9_live_objects() { return state().d3d9_live_objects.load(std::memory_order_acquire); }

uint32_t fixture_d3d10_create_calls() { return state().d3d10_create_calls.load(std::memory_order_acquire); }

uint32_t fixture_d3d8_create_calls() { return state().d3d8_create_calls.load(std::memory_order_acquire); }

void fixture_get_hwnds(uint64_t* focus, uint64_t* device, uint64_t* present) {
    std::lock_guard<std::mutex> lk(state().mutex);
    if (focus) *focus = state().last_focus_hwnd;
    if (device) *device = state().last_device_hwnd;
    if (present) *present = state().last_present_hwnd;
}

size_t fixture_copy_last_vs_tokens(uint32_t* dst, size_t cap) {
    std::lock_guard<std::mutex> lk(state().mutex);
    const size_t n = state().last_vs_tokens.size() < cap ? state().last_vs_tokens.size() : cap;
    if (n && dst) std::memcpy(dst, state().last_vs_tokens.data(), n * sizeof(uint32_t));
    return state().last_vs_tokens.size();
}

size_t fixture_copy_last_draw_up(uint8_t* vdst, size_t vcap, uint8_t* idst, size_t icap) {
    std::lock_guard<std::mutex> lk(state().mutex);
    const size_t vn = state().last_draw_up_verts.size() < vcap ? state().last_draw_up_verts.size() : vcap;
    const size_t in = state().last_draw_up_indices.size() < icap ? state().last_draw_up_indices.size() : icap;
    if (vn && vdst) std::memcpy(vdst, state().last_draw_up_verts.data(), vn);
    if (in && idst) std::memcpy(idst, state().last_draw_up_indices.data(), in);
    return state().last_draw_up_verts.size();
}

size_t fixture_copy_last_d3d11_buf_init(uint8_t* dst, size_t cap) {
    std::lock_guard<std::mutex> lk(state().mutex);
    const size_t n = state().last_d3d11_buf_init.size() < cap ? state().last_d3d11_buf_init.size() : cap;
    if (n && dst) std::memcpy(dst, state().last_d3d11_buf_init.data(), n);
    return state().last_d3d11_buf_init.size();
}

} // extern "C"
