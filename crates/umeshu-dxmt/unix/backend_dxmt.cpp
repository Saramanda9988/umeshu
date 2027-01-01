#include "backend_iface.hpp"
#include "surface_dc.hpp"
#include "metal_wsi.hpp"
#include "present.hpp"
#include "wsi_modes.hpp"
#include "umeshu_dxmt_d3d11_defs.h"
#include "../../umeshu-display/cpp/macos_frame_sender.hpp"

#include "../../umeshu-protocol/include/umeshu_diagnostic_unix.h"
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>


namespace umeshu::dxmt_native {

namespace {

/*
 * In crates/umeshu-dxmt/unix, the native DXMT ABI uses 4-byte wchar_t
 * for WCHAR and 64-bit values for SIZE_T, HWND and HMONITOR.
 */
struct DxmtNativeAdapterDesc {
    wchar_t Description[128];
    UINT    VendorId;
    UINT    DeviceId;
    UINT    SubSysId;
    UINT    Revision;
    SIZE_T  DedicatedVideoMemory;
    SIZE_T  DedicatedSystemMemory;
    SIZE_T  SharedSystemMemory;
    LUID    AdapterLuid;
};

struct DxmtNativeAdapterDesc1 {
    wchar_t Description[128];
    UINT    VendorId;
    UINT    DeviceId;
    UINT    SubSysId;
    UINT    Revision;
    SIZE_T  DedicatedVideoMemory;
    SIZE_T  DedicatedSystemMemory;
    SIZE_T  SharedSystemMemory;
    LUID    AdapterLuid;
    UINT    Flags;
};

struct DxmtNativeOutputDesc {
    wchar_t  DeviceName[32];
    RECT     DesktopCoordinates;
    BOOL     AttachedToDesktop;
    UINT     Rotation;
    HMONITOR Monitor;
};

/* C-compatible vtable wrappers for native DXMT objects that use wchar_t */
struct NativeAdapterVtbl {
    HRESULT (*QueryInterface)(void*, const GUID*, void**);
    ULONG   (*AddRef)(void*);
    ULONG   (*Release)(void*);
    HRESULT (*SetPrivateData)(void*, const GUID*, UINT, const void*);
    HRESULT (*SetPrivateDataInterface)(void*, const GUID*, const void*);
    HRESULT (*GetPrivateData)(void*, const GUID*, UINT*, void*);
    HRESULT (*GetParent)(void*, const GUID*, void**);
    HRESULT (*EnumOutputs)(void*, UINT, void**);
    HRESULT (*GetDesc)(void*, DxmtNativeAdapterDesc*);
    HRESULT (*CheckInterfaceSupport)(void*, const GUID*, int64_t*);
    HRESULT (*GetDesc1)(void*, DxmtNativeAdapterDesc1*);
};
struct NativeAdapter { const NativeAdapterVtbl* lpVtbl; };

struct NativeOutputVtbl {
    HRESULT (*QueryInterface)(void*, const GUID*, void**);
    ULONG   (*AddRef)(void*);
    ULONG   (*Release)(void*);
    HRESULT (*SetPrivateData)(void*, const GUID*, UINT, const void*);
    HRESULT (*SetPrivateDataInterface)(void*, const GUID*, const void*);
    HRESULT (*GetPrivateData)(void*, const GUID*, UINT*, void*);
    HRESULT (*GetParent)(void*, const GUID*, void**);
    HRESULT (*GetDesc)(void*, DxmtNativeOutputDesc*);
    HRESULT (*GetDisplayModeList)(void*, UINT, UINT, UINT*, UMESHU_DXGI_MODE_DESC*);
    HRESULT (*FindClosestMatchingMode)(void*, const UMESHU_DXGI_MODE_DESC*, UMESHU_DXGI_MODE_DESC*, void*);
};
struct NativeOutput { const NativeOutputVtbl* lpVtbl; };

struct NativeDxgiDeviceVtbl {
    HRESULT (*QueryInterface)(void*, const GUID*, void**);
    ULONG   (*AddRef)(void*);
    ULONG   (*Release)(void*);
    HRESULT (*SetPrivateData)(void*, const GUID*, UINT, const void*);
    HRESULT (*SetPrivateDataInterface)(void*, const GUID*, const void*);
    HRESULT (*GetPrivateData)(void*, const GUID*, UINT*, void*);
    HRESULT (*GetParent)(void*, const GUID*, void**);
    HRESULT (*GetAdapter)(void*, void**);
};
struct NativeDxgiDevice { const NativeDxgiDeviceVtbl* lpVtbl; };

/* Per-HWND cached dimensions supplied by the x86 PE side during CreateSwapChain / ResizeBuffers. */
struct WineSurface {
    const umeshu_macdrv_metal_api_v1* api = nullptr;
    uint64_t hwnd = 0;
    void* handle = nullptr;
    ~WineSurface() { if (handle) api->release_surface(handle); }
};

struct WindowSizeCache {
    std::unordered_map<void*, std::shared_ptr<WineSurface>> surfaces;
    FullscreenModes fullscreen;
    std::mutex mutex;
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> sizes;
};

WindowSizeCache& windowSizeCache() {
    static WindowSizeCache cache;
    return cache;
}

void recordWindowSize(uint64_t hwnd, uint32_t width, uint32_t height) {
    if (hwnd == 0 || width == 0 || height == 0) return;
    auto& cache = windowSizeCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.sizes[hwnd] = { width, height };
}

void wsiGetDesktopMode(uint32_t* width, uint32_t* height, uint32_t* refresh_mhz) {
    uint32_t w = 1280u;
    uint32_t h = 720u;
    uint32_t r = 60000u;
    if (const char* env_w = std::getenv("UMESHU_DISPLAY_WIDTH")) {
        unsigned long parsed = std::strtoul(env_w, nullptr, 10);
        if (parsed > 0 && parsed <= 16384) w = static_cast<uint32_t>(parsed);
    }
    if (const char* env_h = std::getenv("UMESHU_DISPLAY_HEIGHT")) {
        unsigned long parsed = std::strtoul(env_h, nullptr, 10);
        if (parsed > 0 && parsed <= 16384) h = static_cast<uint32_t>(parsed);
    }
    if (width) *width = w;
    if (height) *height = h;
    if (refresh_mhz) *refresh_mhz = r;
}

void wsiGetDisplayMode(uint32_t* width, uint32_t* height, uint32_t* refresh_mhz) {
    auto& cache = windowSizeCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (auto* active = cache.fullscreen.current()) {
        if (width) *width = active->width;
        if (height) *height = active->height;
        if (refresh_mhz) *refresh_mhz = active->refresh;
        return;
    }
    wsiGetDesktopMode(width, height, refresh_mhz);
}

void wsiGetWindowSize(uint64_t hwnd, uint32_t* width, uint32_t* height) {
    uint32_t w = 0, h = 0;
    const auto* api = macdrvMetal();
    if (api && api->get_client_size &&
        !api->get_client_size(reinterpret_cast<void*>(hwnd), &w, &h) && w && h) {
        if (width) *width = w;
        if (height) *height = h;
        return;
    }
    {
        auto& cache = windowSizeCache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto* mode = cache.fullscreen.find(hwnd)) {
            if (width) *width = mode->width;
            if (height) *height = mode->height;
            return;
        }
        auto it = cache.sizes.find(hwnd);
        if (it != cache.sizes.end()) {
            if (width) *width = it->second.first;
            if (height) *height = it->second.second;
            return;
        }
    }
    wsiGetDesktopMode(width, height, nullptr);
}

int wsiIsWindow(uint64_t hwnd) {
    if (!hwnd) return 0;
    uint32_t w, h;
    const auto* api = macdrvMetal();
    if (umeshu_display::macosHostPresentEnabled()) {
        bool usedDriver = false;
        const uint64_t wid = umeshu_display::resolveMacosHostWindowId(hwnd, &usedDriver);
        if (usedDriver && wid != 0) return 1;
        if (api && api->get_client_size &&
            api->get_client_size(reinterpret_cast<void*>(hwnd), &w, &h) == 0) {
            return 1;
        }
        {
            auto& cache = windowSizeCache();
            std::lock_guard<std::mutex> lock(cache.mutex);
            if (cache.fullscreen.find(hwnd) != nullptr || cache.sizes.find(hwnd) != cache.sizes.end()) {
                return 1;
            }
        }
        return (!usedDriver && !api) ? 1 : 0;
    }
    return !api || !api->get_client_size || !api->get_client_size(reinterpret_cast<void*>(hwnd), &w, &h);
}

void* createMetalSurface(uint64_t hwnd, void* device, void** layer) try {
    if (!layer) return nullptr;
    *layer = nullptr;
    // In macOS host mode, never acquire a real macOS Cocoa/CAMetalLayer window surface.
    // winemetal's offscreen host presenter handles swapchain surface creation directly.
    if (umeshu_display::macosHostPresentEnabled()) return nullptr;
    const auto* api = macdrvMetal();
    if (!api || !hwnd || !device) return nullptr;
    auto surface = std::make_shared<WineSurface>();
    surface->api = api;
    surface->hwnd = hwnd;
    surface->handle = api->acquire_surface(reinterpret_cast<void*>(hwnd), device, layer);
    if (!surface->handle) return nullptr;
    if (!*layer && api->get_metal_layer) *layer = api->get_metal_layer(surface->handle);
    if (!*layer) return nullptr;
    auto& cache = windowSizeCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.surfaces.emplace(surface.get(), surface);
    return surface.get();
} catch (...) {
    if (layer) *layer = nullptr;
    return nullptr;
}

void destroyMetalSurface(void* token) {
    auto& cache = windowSizeCache();
    std::shared_ptr<WineSurface> surface;
    std::lock_guard<std::mutex> lock(cache.mutex);
    auto it = cache.surfaces.find(token);
    if (it == cache.surfaces.end()) return;
    surface = std::move(it->second);
    cache.surfaces.erase(it);
}

void resizeWindow(uint64_t hwnd, uint32_t width, uint32_t height) try {
    recordWindowSize(hwnd, width, height);
    auto& cache = windowSizeCache();
    std::vector<std::shared_ptr<WineSurface>> surfaces;
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        for (const auto& item : cache.surfaces)
            if (item.second->hwnd == hwnd) surfaces.push_back(item.second);
    }
    for (const auto& surface : surfaces)
        if (surface->api->resize_surface) surface->api->resize_surface(surface->handle, width, height);
} catch (const std::bad_alloc&) {
    // Resize is advisory. The next query reads the current client size.
}

void addRefComObject(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->AddRef(unk);
}

void releaseComObject(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->Release(unk);
}

template<typename T>
auto queryCom(void* ptr, UmeshuRefIID iid) {
    auto* unknown = static_cast<UmeshuIUnknown*>(ptr);
    void* result = nullptr;
    if (FAILED(unknown->lpVtbl->QueryInterface(unknown, iid, &result))) result = nullptr;
    return std::unique_ptr<T, decltype(&releaseComObject)>(static_cast<T*>(result), releaseComObject);
}

void copyWideToUtf16(const wchar_t* src, uint16_t* dst, size_t count) {
    for (size_t i = 0; i < count; i++) {
        dst[i] = static_cast<uint16_t>(src[i] & 0xFFFFu);
        if (src[i] == 0) {
            for (size_t j = i + 1; j < count; j++) dst[j] = 0;
            break;
        }
    }
}


#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
void logDxmtError(const char* fmt, ...) {
    (void)fmt;
}

void logDxmtSharedOpen(bool same_dev, uint32_t format, uint32_t w, uint32_t h, uint32_t bind_flags) {
    (void)same_dev; (void)format; (void)w; (void)h; (void)bind_flags;
}

void logDxmtSharedCapture(const char* src_kind, uint64_t seq, size_t bytes, uint32_t row_pitch) {
    (void)src_kind; (void)seq; (void)bytes; (void)row_pitch;
}

void logDxmtMirrorUpload(uint64_t seq, size_t bytes, uint32_t row_pitch) {
    (void)seq; (void)bytes; (void)row_pitch;
}

uint32_t formatBlockBytes(uint32_t fmt) {
    /* BC1 (70..72), BC4 (79..81): 8 bytes per 4x4 block */
    if ((fmt >= 70u && fmt <= 72u) || (fmt >= 79u && fmt <= 81u)) {
        return 8u;
    }
    /* BC2 (73..75), BC3 (76..78), BC5 (82..84), BC6H (94..96), BC7 (97..99): 16 bytes per 4x4 block */
    if ((fmt >= 73u && fmt <= 78u) ||
        (fmt >= 82u && fmt <= 84u) ||
        (fmt >= 94u && fmt <= 99u)) {
        return 16u;
    }
    return 0u;
}

uint32_t formatBytesPerPixel(uint32_t fmt) {
    if (fmt >= 1u && fmt <= 4u) return 16u;   /* R32G32B32A32_* */
    if (fmt >= 5u && fmt <= 8u) return 12u;   /* R32G32B32_* */
    if (fmt >= 9u && fmt <= 22u) return 8u;   /* R16G16B16A16_*, R32G32_*, R32G8X24_* */
    if ((fmt >= 48u && fmt <= 59u) || fmt == 85u || fmt == 86u || fmt == 115u) {
        return 2u; /* R8G8_*, R16_*, B5G6R5, B5G5R5A1, B4G4R4A4 */
    }
    if (fmt >= 60u && fmt <= 65u) return 1u;  /* R8_TYPELESS..R8_SINT, A8_UNORM */
    return 4u;
}

bool isReadMap(uint32_t map_type) {
    return map_type == UMESHU_D3D11_MAP_READ || map_type == UMESHU_D3D11_MAP_READ_WRITE;
}

bool isWriteMap(uint32_t map_type) {
    return map_type == UMESHU_D3D11_MAP_WRITE ||
           map_type == UMESHU_D3D11_MAP_READ_WRITE ||
           map_type == UMESHU_D3D11_MAP_WRITE_DISCARD ||
           map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE;
}

uint64_t mapKey(const void* ctx_ptr, const void* res_ptr, uint32_t sub) {
    const uint64_t ctx = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx_ptr));
    const uint64_t res = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(res_ptr));
    return (ctx * 0x9E3779B97F4A7C15ULL) ^ res ^ (static_cast<uint64_t>(sub) << 17);
}

struct ActiveDxmtMap {
    std::shared_ptr<BackendObject> owner_ref;
    void*    mapped_va = nullptr;
    void*    bounce_host = nullptr;
    uint64_t bounce_ptr = 0;
    uint64_t byte_size = 0;
    uint64_t instance_id = 0;
    uint64_t generation = 0;
    uint32_t map_type = 0;
    uint32_t row_pitch = 0;
    bool     used_bounce = false;
    bool     has_live_owner = false;
};

constexpr uint64_t kMaxBounceShadowBytes = 16u * 1024u * 1024u;

struct BounceShadowEntry {
    std::vector<uint8_t> data;
    uint64_t last_bounce_ptr = 0;
    uint32_t row_pitch = 0;
};

struct BounceShadowStore {
    std::mutex mutex;
    std::atomic<uint32_t> entry_count{0};
    std::unordered_map<const void*, std::unordered_map<uint32_t, BounceShadowEntry>> by_resource;
    std::unordered_map<uint64_t, std::pair<const void*, uint32_t>> bounce_owner;

    void releaseBounceOwnerLocked(uint64_t bounce_ptr, const void* res, uint32_t sub) {
        if (bounce_ptr == 0) return;
        auto oit = bounce_owner.find(bounce_ptr);
        if (oit != bounce_owner.end() && oit->second.first == res && oit->second.second == sub) {
            bounce_owner.erase(oit);
        }
    }

    void claimBouncePtrLocked(const void* res, uint32_t sub, uint64_t bounce_ptr) {
        if (bounce_ptr == 0) return;
        auto oit = bounce_owner.find(bounce_ptr);
        if (oit != bounce_owner.end()) {
            if (oit->second.first == res && oit->second.second == sub) {
                return;
            }
            if (auto* prev = findLocked(oit->second.first, oit->second.second)) {
                if (prev->last_bounce_ptr == bounce_ptr) {
                    prev->last_bounce_ptr = 0;
                }
            }
            oit->second = {res, sub};
        } else {
            bounce_owner[bounce_ptr] = {res, sub};
        }
    }

    void eraseResource(const void* res) {
        if (entry_count.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(mutex);
        auto it = by_resource.find(res);
        if (it != by_resource.end()) {
            for (const auto& kv : it->second) {
                releaseBounceOwnerLocked(kv.second.last_bounce_ptr, res, kv.first);
            }
            by_resource.erase(it);
            entry_count.store(static_cast<uint32_t>(by_resource.size()), std::memory_order_release);
        }
    }

    void clearSubresourceLocked(const void* res, uint32_t sub) {
        auto rit = by_resource.find(res);
        if (rit != by_resource.end()) {
            auto sit = rit->second.find(sub);
            if (sit != rit->second.end()) {
                releaseBounceOwnerLocked(sit->second.last_bounce_ptr, res, sub);
                rit->second.erase(sit);
            }
            if (rit->second.empty()) {
                by_resource.erase(rit);
                entry_count.store(static_cast<uint32_t>(by_resource.size()), std::memory_order_release);
            }
        }
    }

    BounceShadowEntry* findLocked(const void* res, uint32_t sub) {
        auto rit = by_resource.find(res);
        if (rit == by_resource.end()) return nullptr;
        auto sit = rit->second.find(sub);
        return sit != rit->second.end() ? &sit->second : nullptr;
    }

    void storeLocked(
        const void* res,
        uint32_t sub,
        const void* data,
        size_t size,
        uint64_t bounce_ptr,
        uint32_t row_pitch)
    {
        auto& entry = by_resource[res][sub];
        if (entry.last_bounce_ptr != 0 && entry.last_bounce_ptr != bounce_ptr) {
            releaseBounceOwnerLocked(entry.last_bounce_ptr, res, sub);
        }
        entry.data.resize(size);
        if (size > 0 && data) {
            std::memcpy(entry.data.data(), data, size);
        }
        entry.last_bounce_ptr = bounce_ptr;
        entry.row_pitch = row_pitch;
        claimBouncePtrLocked(res, sub, bounce_ptr);
        entry_count.store(static_cast<uint32_t>(by_resource.size()), std::memory_order_release);
    }

    void clearAll() {
        std::lock_guard<std::mutex> lock(mutex);
        by_resource.clear();
        bounce_owner.clear();
        entry_count.store(0, std::memory_order_release);
    }
};

constexpr uint32_t kSharedMiscMask =
    UMESHU_D3D11_RESOURCE_MISC_SHARED |
    UMESHU_D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX |
    UMESHU_D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

bool isPlanar420Format(uint32_t fmt) {
    return fmt == 103u || fmt == 104u || fmt == 105u; /* NV12, P010, P016 */
}

uint32_t texture2dTotalRows(uint32_t fmt, uint32_t height) {
    return isPlanar420Format(fmt) ? (height + (height + 1u) / 2u) : height;
}

struct SharedFrameBuf {
    uint32_t row_pitch = 0;
    std::vector<uint8_t> data;
};

struct SharedTexState {
    uint64_t token = 0;
    uint32_t kind = UMESHU_DXMT_KIND_NONE;
    uint32_t owner_handles = 1;
    void*    owner_device = nullptr;
    void*    owner_resource = nullptr;
    UMESHU_D3D11_TEXTURE2D_DESC tex2d_desc{};
    UMESHU_D3D11_BUFFER_DESC    buf_desc{};
    UmeshuID3D11Texture2D* readback_staging = nullptr;

    std::atomic<uint64_t> seq{0};
    std::mutex write_mutex; /* serializes producer captures and readback_staging */
    std::mutex data_mutex;  /* tiny lock for latest_frame snapshot handoff only */
    std::shared_ptr<SharedFrameBuf> frame_pool[2];
    std::shared_ptr<const SharedFrameBuf> latest_frame;

    uint64_t publishFrameLocked(const void* src_ptr, size_t bytes, uint32_t rp) {
        std::shared_ptr<SharedFrameBuf> dst;
        for (auto& slot : frame_pool) {
            if (!slot) {
                slot = std::make_shared<SharedFrameBuf>();
            }
            if (slot.use_count() == 1) {
                dst = slot;
                break;
            }
        }
        if (!dst) {
            dst = std::make_shared<SharedFrameBuf>();
        }
        dst->row_pitch = rp;
        dst->data.resize(bytes);
        std::memcpy(dst->data.data(), src_ptr, bytes);
        {
            std::lock_guard<std::mutex> dlock(data_mutex);
            latest_frame = dst;
        }
        return seq.fetch_add(1, std::memory_order_release) + 1u;
    }

    uint64_t publishFrame(const void* src_ptr, size_t bytes, uint32_t rp) {
        std::lock_guard<std::mutex> wlock(write_mutex);
        return publishFrameLocked(src_ptr, bytes, rp);
    }

    std::shared_ptr<const SharedFrameBuf> snapshotFrame() {
        std::lock_guard<std::mutex> dlock(data_mutex);
        return latest_frame;
    }

    ~SharedTexState() {
        if (readback_staging) {
            releaseComObject(readback_staging);
            readback_staging = nullptr;
        }
    }
};

struct SharedMirrorState {
    std::shared_ptr<SharedTexState> source;
    std::shared_ptr<std::atomic<uint32_t>> active_counter;
    void* mirror_device = nullptr;
    void* mirror_resource = nullptr;
    UmeshuID3D11Texture2D* upload_staging = nullptr;
    std::atomic<uint64_t> synced_seq{0};
    std::mutex sync_mutex;

    ~SharedMirrorState() {
        if (upload_staging) {
            releaseComObject(upload_staging);
            upload_staging = nullptr;
        }
        if (mirror_resource) {
            releaseComObject(mirror_resource);
            mirror_resource = nullptr;
        }
        if (mirror_device) {
            releaseComObject(mirror_device);
            mirror_device = nullptr;
        }
        if (active_counter) {
            active_counter->fetch_sub(1, std::memory_order_acq_rel);
        }
    }
};

enum BoundMirrorStage : uint32_t {
    kStagePS = 0,
    kStageVS = 1,
    kStageGS = 2,
    kStageHS = 3,
    kStageDS = 4,
    kStageCS = 5,
    kStageCount = 6,
};

constexpr uint32_t kBoundMirrorSlotsPerStage = 128u;
constexpr uint32_t kMaxRpcSlotBatch = 16u;

struct BoundMirrorState {
    std::vector<std::shared_ptr<SharedMirrorState>> slots; /* lazily kStageCount * kBoundMirrorSlotsPerStage */
    uint32_t stage_bound_count[kStageCount]{};
    uint32_t bound_count = 0;
    uint32_t handle_refs = 0;
    bool has_any = false;
    std::vector<std::shared_ptr<SharedMirrorState>> recorded_mirrors;
};

struct SharedRegistry {
    std::mutex mutex;
    uint32_t next_token = 0x40000001u;
    std::atomic<uint32_t> source_count{0};
    std::atomic<uint32_t> mirror_res_count{0};
    std::atomic<uint32_t> mirror_srv_count{0};
    std::shared_ptr<std::atomic<uint32_t>> active_mirror_count = std::make_shared<std::atomic<uint32_t>>(0);
    std::unordered_map<void*, std::shared_ptr<SharedTexState>> by_source;
    std::unordered_map<uint64_t, std::shared_ptr<SharedTexState>> by_token;
    std::unordered_map<void*, std::shared_ptr<SharedMirrorState>> mirror_by_res;
    std::unordered_map<void*, std::shared_ptr<SharedMirrorState>> mirror_by_srv;

    std::mutex bound_mutex;
    std::atomic<uint32_t> bound_mirror_total{0};
    std::atomic<uint32_t> cmdlist_mirror_count{0};
    std::unordered_map<const void*, BoundMirrorState> bound_by_ctx;
    std::unordered_map<const void*, std::vector<std::shared_ptr<SharedMirrorState>>> command_list_mirrors;

    static void appendUniqueMirror(
        std::vector<std::shared_ptr<SharedMirrorState>>& dst,
        const std::shared_ptr<SharedMirrorState>& m)
    {
        if (!m) return;
        for (const auto& existing : dst) {
            if (existing.get() == m.get()) return;
        }
        dst.push_back(m);
    }

    std::shared_ptr<SharedTexState> registerSource(
        void* owner_device,
        void* owner_resource,
        uint32_t kind,
        const UMESHU_D3D11_TEXTURE2D_DESC* td,
        const UMESHU_D3D11_BUFFER_DESC* bd)
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = by_source.find(owner_resource);
        if (it != by_source.end()) {
            return it->second;
        }
        auto st = std::make_shared<SharedTexState>();
        uint32_t tok = next_token++;
        if (tok == 0) tok = next_token++;
        st->token = static_cast<uint64_t>(tok);
        st->kind = kind;
        st->owner_handles = 1;
        st->owner_device = owner_device;
        st->owner_resource = owner_resource;
        if (td) st->tex2d_desc = *td;
        if (bd) st->buf_desc = *bd;
        by_source[owner_resource] = st;
        by_token[st->token] = st;
        source_count.store(static_cast<uint32_t>(by_source.size()), std::memory_order_release);
        return st;
    }

    std::shared_ptr<SharedTexState> findSource(void* res_ptr) {
        if (source_count.load(std::memory_order_acquire) == 0) return nullptr;
        std::lock_guard<std::mutex> lock(mutex);
        auto it = by_source.find(res_ptr);
        return it != by_source.end() ? it->second : nullptr;
    }

    std::shared_ptr<SharedTexState> findByToken(uint64_t token) {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = by_token.find(token);
        return it != by_token.end() ? it->second : nullptr;
    }

    void addSourceHandleRef(const std::shared_ptr<SharedTexState>& st) {
        std::lock_guard<std::mutex> lock(mutex);
        st->owner_handles++;
    }

    std::shared_ptr<SharedMirrorState> createMirror(
        std::shared_ptr<SharedTexState> src,
        void* mirror_device,
        void* mirror_resource)
    {
        auto mirror = std::make_shared<SharedMirrorState>();
        mirror->source = std::move(src);
        mirror->active_counter = active_mirror_count;
        active_mirror_count->fetch_add(1, std::memory_order_acq_rel);
        addRefComObject(mirror_device);
        addRefComObject(mirror_resource);
        mirror->mirror_device = mirror_device;
        mirror->mirror_resource = mirror_resource;
        return mirror;
    }

    void registerMirror(void* mirror_res, std::shared_ptr<SharedMirrorState> mirror) {
        std::shared_ptr<SharedMirrorState> prev;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& slot = mirror_by_res[mirror_res];
            prev = std::move(slot);
            slot = std::move(mirror);
            mirror_res_count.store(static_cast<uint32_t>(mirror_by_res.size()), std::memory_order_release);
        }
        prev.reset();
    }

    void registerSrvForResource(void* res_ptr, void* srv_ptr) {
        if (mirror_res_count.load(std::memory_order_acquire) == 0) return;
        std::shared_ptr<SharedMirrorState> prev;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = mirror_by_res.find(res_ptr);
            if (it != mirror_by_res.end()) {
                auto& slot = mirror_by_srv[srv_ptr];
                prev = std::move(slot);
                slot = it->second;
                mirror_srv_count.store(static_cast<uint32_t>(mirror_by_srv.size()), std::memory_order_release);
            }
        }
        prev.reset();
    }

    std::shared_ptr<SharedMirrorState> findMirrorByRes(void* res_ptr) {
        if (mirror_res_count.load(std::memory_order_acquire) == 0) return nullptr;
        std::lock_guard<std::mutex> lock(mutex);
        auto it = mirror_by_res.find(res_ptr);
        return it != mirror_by_res.end() ? it->second : nullptr;
    }

    bool resolveMirrorsForSrvs(
        void* const* srvs,
        uint32_t count,
        std::shared_ptr<SharedMirrorState>* out_resolved)
    {
        if (mirror_srv_count.load(std::memory_order_acquire) == 0) return false;
        bool any = false;
        std::lock_guard<std::mutex> lock(mutex);
        for (uint32_t i = 0; i < count; i++) {
            if (!srvs[i]) continue;
            auto it = mirror_by_srv.find(srvs[i]);
            if (it != mirror_by_srv.end()) {
                out_resolved[i] = it->second;
                any = true;
            }
        }
        return any;
    }

    void registerContext(const void* ctx) {
        if (!ctx) return;
        std::lock_guard<std::mutex> lock(bound_mutex);
        bound_by_ctx[ctx].handle_refs++;
    }

    void unregisterContext(const void* ctx) {
        if (!ctx) return;
        std::vector<std::shared_ptr<SharedMirrorState>> doomed;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            auto it = bound_by_ctx.find(ctx);
            if (it == bound_by_ctx.end()) return;
            if (it->second.handle_refs > 1) {
                it->second.handle_refs--;
                return;
            }
            if (it->second.bound_count > 0) {
                bound_mirror_total.fetch_sub(it->second.bound_count, std::memory_order_acq_rel);
                for (auto& m : it->second.slots) {
                    if (m) doomed.push_back(std::move(m));
                }
            }
            for (auto& m : it->second.recorded_mirrors) {
                if (m) doomed.push_back(std::move(m));
            }
            bound_by_ctx.erase(it);
        }
        doomed.clear();
    }

    void clearBoundMirrors(const void* ctx) {
        if (!ctx || bound_mirror_total.load(std::memory_order_acquire) == 0) return;
        std::vector<std::shared_ptr<SharedMirrorState>> doomed;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            auto it = bound_by_ctx.find(ctx);
            if (it == bound_by_ctx.end() || !it->second.has_any) return;
            auto& st = it->second;
            bound_mirror_total.fetch_sub(st.bound_count, std::memory_order_acq_rel);
            if (!st.slots.empty()) {
                for (uint32_t s = 0; s < kStageCount; s++) {
                    if (st.stage_bound_count[s] == 0) continue;
                    const size_t base = static_cast<size_t>(s) * kBoundMirrorSlotsPerStage;
                    for (uint32_t i = 0; i < kBoundMirrorSlotsPerStage; i++) {
                        if (st.slots[base + i]) {
                            doomed.push_back(std::move(st.slots[base + i]));
                        }
                    }
                    st.stage_bound_count[s] = 0;
                }
            }
            st.bound_count = 0;
            st.has_any = false;
        }
        doomed.clear();
    }

    void updateBoundMirrors(
        const void* ctx,
        uint32_t stage,
        uint32_t start_slot,
        const std::shared_ptr<SharedMirrorState>* resolved,
        uint32_t count,
        bool any_resolved)
    {
        if (!ctx || stage >= kStageCount || start_slot >= kBoundMirrorSlotsPerStage || count == 0) return;
        if (!any_resolved && bound_mirror_total.load(std::memory_order_acquire) == 0) return;

        std::vector<std::shared_ptr<SharedMirrorState>> doomed;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            auto it = bound_by_ctx.find(ctx);
            if (!any_resolved && (it == bound_by_ctx.end() || !it->second.has_any)) {
                return;
            }
            auto& st = (it != bound_by_ctx.end()) ? it->second : bound_by_ctx[ctx];
            if (st.slots.empty()) {
                if (!any_resolved) return;
                st.slots.resize(static_cast<size_t>(kStageCount) * kBoundMirrorSlotsPerStage);
            }
            const uint32_t prev_count = st.bound_count;
            const uint32_t limit = std::min(count, kBoundMirrorSlotsPerStage - start_slot);
            const size_t base = static_cast<size_t>(stage) * kBoundMirrorSlotsPerStage;
            for (uint32_t i = 0; i < limit; i++) {
                auto& slot = st.slots[base + start_slot + i];
                const auto& next = resolved[i];
                if (slot.get() == next.get()) continue;
                if (slot) {
                    st.bound_count--;
                    st.stage_bound_count[stage]--;
                    doomed.push_back(std::move(slot));
                }
                if (next) {
                    slot = next;
                    st.bound_count++;
                    st.stage_bound_count[stage]++;
                }
            }
            st.has_any = (st.bound_count > 0);
            if (st.bound_count > prev_count) {
                bound_mirror_total.fetch_add(st.bound_count - prev_count, std::memory_order_acq_rel);
            } else if (prev_count > st.bound_count) {
                bound_mirror_total.fetch_sub(prev_count - st.bound_count, std::memory_order_acq_rel);
            }
        }
        doomed.clear();
    }

    void collectBoundMirrors(
        const void* ctx,
        std::shared_ptr<SharedMirrorState>* out_stack,
        uint32_t stack_cap,
        uint32_t* out_stack_count,
        std::vector<std::shared_ptr<SharedMirrorState>>& out_overflow)
    {
        *out_stack_count = 0;
        if (!ctx || bound_mirror_total.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(bound_mutex);
        auto it = bound_by_ctx.find(ctx);
        if (it == bound_by_ctx.end() || !it->second.has_any || it->second.slots.empty()) return;
        const auto& st = it->second;
        uint32_t n = 0;
        for (uint32_t s = 0; s < kStageCount; s++) {
            if (st.stage_bound_count[s] == 0) continue;
            const size_t base = static_cast<size_t>(s) * kBoundMirrorSlotsPerStage;
            for (uint32_t i = 0; i < kBoundMirrorSlotsPerStage; i++) {
                const auto& m = st.slots[base + i];
                if (!m) continue;
                bool dup = false;
                for (uint32_t k = 0; k < n; k++) {
                    if (out_stack[k].get() == m.get()) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    for (const auto& ov : out_overflow) {
                        if (ov.get() == m.get()) {
                            dup = true;
                            break;
                        }
                    }
                }
                if (dup) continue;
                if (n < stack_cap) {
                    out_stack[n++] = m;
                } else {
                    out_overflow.push_back(m);
                }
            }
        }
        *out_stack_count = n;
    }

    void recordDeferredMirror(const void* ctx, const std::shared_ptr<SharedMirrorState>& m) {
        if (!ctx || !m) return;
        std::lock_guard<std::mutex> lock(bound_mutex);
        appendUniqueMirror(bound_by_ctx[ctx].recorded_mirrors, m);
    }

    void recordCurrentlyBoundMirrors(const void* ctx) {
        if (!ctx || bound_mirror_total.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(bound_mutex);
        auto it = bound_by_ctx.find(ctx);
        if (it == bound_by_ctx.end() || !it->second.has_any || it->second.slots.empty()) return;
        auto& st = it->second;
        for (uint32_t s = 0; s < kStageCount; s++) {
            if (st.stage_bound_count[s] == 0) continue;
            const size_t base = static_cast<size_t>(s) * kBoundMirrorSlotsPerStage;
            for (uint32_t i = 0; i < kBoundMirrorSlotsPerStage; i++) {
                const auto& m = st.slots[base + i];
                if (m) appendUniqueMirror(st.recorded_mirrors, m);
            }
        }
    }

    void finishCommandListMirrors(const void* ctx, const void* cl_ptr, bool restore_state) {
        if (!ctx || !cl_ptr || active_mirror_count->load(std::memory_order_acquire) == 0) return;
        std::vector<std::shared_ptr<SharedMirrorState>> doomed;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            auto it = bound_by_ctx.find(ctx);
            if (it == bound_by_ctx.end()) return;
            auto& st = it->second;
            std::vector<std::shared_ptr<SharedMirrorState>> cl_mirrors;
            cl_mirrors.swap(st.recorded_mirrors);
            if (st.has_any && !st.slots.empty()) {
                for (uint32_t s = 0; s < kStageCount; s++) {
                    if (st.stage_bound_count[s] == 0) continue;
                    const size_t base = static_cast<size_t>(s) * kBoundMirrorSlotsPerStage;
                    for (uint32_t i = 0; i < kBoundMirrorSlotsPerStage; i++) {
                        const auto& m = st.slots[base + i];
                        if (m) appendUniqueMirror(cl_mirrors, m);
                    }
                }
                if (!restore_state) {
                    bound_mirror_total.fetch_sub(st.bound_count, std::memory_order_acq_rel);
                    for (uint32_t s = 0; s < kStageCount; s++) {
                        if (st.stage_bound_count[s] == 0) continue;
                        const size_t base = static_cast<size_t>(s) * kBoundMirrorSlotsPerStage;
                        for (uint32_t i = 0; i < kBoundMirrorSlotsPerStage; i++) {
                            if (st.slots[base + i]) {
                                doomed.push_back(std::move(st.slots[base + i]));
                            }
                        }
                        st.stage_bound_count[s] = 0;
                    }
                    st.bound_count = 0;
                    st.has_any = false;
                }
            }
            if (!cl_mirrors.empty()) {
                auto& entry = command_list_mirrors[cl_ptr];
                for (auto& old_m : entry) {
                    if (old_m) doomed.push_back(std::move(old_m));
                }
                entry = std::move(cl_mirrors);
                cmdlist_mirror_count.store(
                    static_cast<uint32_t>(command_list_mirrors.size()), std::memory_order_release);
            }
        }
        doomed.clear();
    }

    void collectCommandListMirrors(
        const void* cl_ptr,
        std::vector<std::shared_ptr<SharedMirrorState>>& out)
    {
        if (!cl_ptr || cmdlist_mirror_count.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(bound_mutex);
        auto it = command_list_mirrors.find(cl_ptr);
        if (it != command_list_mirrors.end()) {
            out = it->second;
        }
    }

    void unregisterCommandList(const void* cl_ptr) {
        if (!cl_ptr || cmdlist_mirror_count.load(std::memory_order_acquire) == 0) return;
        std::vector<std::shared_ptr<SharedMirrorState>> doomed;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            auto it = command_list_mirrors.find(cl_ptr);
            if (it != command_list_mirrors.end()) {
                doomed = std::move(it->second);
                command_list_mirrors.erase(it);
                cmdlist_mirror_count.store(
                    static_cast<uint32_t>(command_list_mirrors.size()), std::memory_order_release);
            }
        }
        doomed.clear();
    }

    void unregisterResource(void* ptr) {
        if (source_count.load(std::memory_order_acquire) == 0 &&
            mirror_res_count.load(std::memory_order_acquire) == 0) {
            return;
        }
        std::shared_ptr<SharedTexState> doomed_src;
        std::shared_ptr<SharedMirrorState> doomed_mirror;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto sit = by_source.find(ptr);
            if (sit != by_source.end()) {
                auto& st = sit->second;
                if (st->owner_handles > 1) {
                    st->owner_handles--;
                } else {
                    st->owner_handles = 0;
                    st->owner_resource = nullptr;
                    by_token.erase(st->token);
                    doomed_src = std::move(st);
                    by_source.erase(sit);
                    source_count.store(static_cast<uint32_t>(by_source.size()), std::memory_order_release);
                }
            }
            auto mit = mirror_by_res.find(ptr);
            if (mit != mirror_by_res.end()) {
                doomed_mirror = std::move(mit->second);
                mirror_by_res.erase(mit);
                mirror_res_count.store(static_cast<uint32_t>(mirror_by_res.size()), std::memory_order_release);
            }
        }
        /* Keep SharedMirrorState alive if still referenced by any SRV, bound context
         * slot, or recorded command list; its own COM refs keep mirror_resource and
         * mirror_device valid until the last shared_ptr is released. */
        doomed_mirror.reset();
        doomed_src.reset();
    }

    void unregisterSrv(void* srv_ptr) {
        if (mirror_srv_count.load(std::memory_order_acquire) == 0) return;
        std::shared_ptr<SharedMirrorState> doomed;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = mirror_by_srv.find(srv_ptr);
            if (it != mirror_by_srv.end()) {
                doomed = std::move(it->second);
                mirror_by_srv.erase(it);
                mirror_srv_count.store(static_cast<uint32_t>(mirror_by_srv.size()), std::memory_order_release);
            }
        }
        doomed.reset();
    }

    void clearAll() {
        std::vector<std::shared_ptr<SharedMirrorState>> doomed_mirrors;
        std::vector<std::shared_ptr<SharedTexState>> doomed_sources;
        {
            std::lock_guard<std::mutex> lock(bound_mutex);
            for (auto& kv : command_list_mirrors) {
                for (auto& m : kv.second) {
                    if (m) doomed_mirrors.push_back(std::move(m));
                }
            }
            command_list_mirrors.clear();
            cmdlist_mirror_count.store(0, std::memory_order_release);
            for (auto& kv : bound_by_ctx) {
                for (auto& m : kv.second.slots) {
                    if (m) doomed_mirrors.push_back(std::move(m));
                }
                for (auto& m : kv.second.recorded_mirrors) {
                    if (m) doomed_mirrors.push_back(std::move(m));
                }
            }
            bound_by_ctx.clear();
            bound_mirror_total.store(0, std::memory_order_release);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& kv : mirror_by_srv) {
                if (kv.second) doomed_mirrors.push_back(std::move(kv.second));
            }
            mirror_by_srv.clear();
            mirror_srv_count.store(0, std::memory_order_release);
            for (auto& kv : mirror_by_res) {
                if (kv.second) doomed_mirrors.push_back(std::move(kv.second));
            }
            mirror_by_res.clear();
            mirror_res_count.store(0, std::memory_order_release);
            for (auto& kv : by_source) {
                if (kv.second) doomed_sources.push_back(std::move(kv.second));
            }
            by_source.clear();
            by_token.clear();
            source_count.store(0, std::memory_order_release);
        }
        doomed_mirrors.clear();
        doomed_sources.clear();
    }
};

struct DiagCounters {
    std::atomic<uint64_t> map_memcpy_bytes{0};
    std::atomic<uint64_t> unmap_copy_bytes{0};
    std::atomic<uint64_t> no_overwrite_maps{0};
    std::atomic<uint64_t> discard_maps{0};
    std::atomic<uint64_t> shared_captures{0};
    std::atomic<uint64_t> mirror_syncs{0};
};

using PfnCreateDXGIFactory  = HRESULT (*)(const GUID*, void**);
using PfnCreateDXGIFactory1 = HRESULT (*)(const GUID*, void**);
using PfnCreateDXGIFactory2 = HRESULT (*)(UINT, const GUID*, void**);

using PfnD3D11CreateDevice  = HRESULT (*)(
    void*, UINT, HMODULE, UINT, const UINT*, UINT, UINT, void**, UINT*, void**);
using PfnD3D11CreateDeviceAndSwapChain = HRESULT (*)(
    void*, UINT, HMODULE, UINT, const UINT*, UINT, UINT,
    const UMESHU_DXGI_SWAP_CHAIN_DESC*, void**, void**, UINT*, void**);

struct DlCloser {
    void operator()(void* h) const noexcept {
        if (h) dlclose(h);
    }
};
using DlHandle = std::unique_ptr<void, DlCloser>;

struct DxmtModules {
    DlHandle winemetal, dxgi, d3d11, d3d10, d3d9, d3d8;
};

class DxmtNativeBackend final : public NativeBackend {
public:
    explicit DxmtNativeBackend(DxmtModules modules) : m_modules(std::move(modules))
    {
        m_create_factory  = reinterpret_cast<PfnCreateDXGIFactory>(dlsym(m_modules.dxgi.get(), "CreateDXGIFactory"));
        m_create_factory1 = reinterpret_cast<PfnCreateDXGIFactory1>(dlsym(m_modules.dxgi.get(), "CreateDXGIFactory1"));
        m_create_factory2 = reinterpret_cast<PfnCreateDXGIFactory2>(dlsym(m_modules.dxgi.get(), "CreateDXGIFactory2"));
        m_create_device   = reinterpret_cast<PfnD3D11CreateDevice>(dlsym(m_modules.d3d11.get(), "D3D11CreateDevice"));
        m_create_dev_sc   = reinterpret_cast<PfnD3D11CreateDeviceAndSwapChain>(dlsym(m_modules.d3d11.get(), "D3D11CreateDeviceAndSwapChain"));
    }

    ~DxmtNativeBackend() override {
        if (m_bounce_shadows) m_bounce_shadows->clearAll();
        if (m_shared) m_shared->clearAll();
        m_bounce_shadows.reset();
        m_shared.reset();
    }

    bool isValid() const {
        return m_create_factory1 && m_create_device && m_create_dev_sc &&
               m_factories.create8 && m_factories.create9 && m_factories.create9ex && m_factories.create10;
    }

    uint32_t backendType() const override { return UMESHU_DXMT_BACKEND_DXMT_NATIVE; }
    const char* backendName() const override { return "umeshu-dxmt-arm64-native"; }

    int32_t dispatch(
        uint32_t opcode,
        void* raw_params,
        HandleTable& handles,
        const umeshu::guest::BridgeContext& bridge_ctx) override {
        if (opcode >= UMESHU_DXMT_OP_D3D10_BASE && opcode <= UMESHU_DXMT_OP_D3D10_MAX)
            return dispatchD3D10Dxmt(m_factories, opcode, raw_params, handles, m_counters, bridge_ctx);
        if (opcode >= UMESHU_DXMT_OP_D3D9_BASE && opcode <= UMESHU_DXMT_OP_D3D9_MAX)
            return dispatchD3D9Dxmt(m_factories, opcode, raw_params, handles, m_counters, bridge_ctx);
        if (opcode >= UMESHU_DXMT_OP_D3D8_BASE && opcode <= UMESHU_DXMT_OP_D3D8_MAX)
            return dispatchD3D8Dxmt(m_factories, opcode, raw_params, handles, m_counters, bridge_ctx);
        switch (opcode) {
            case UMESHU_DXMT_OP_DXGI_CREATE_FACTORY: {
                auto* p = static_cast<umeshu_dxgi_create_factory_params_t*>(raw_params);
                void* obj = nullptr;
                HRESULT hr = E_NOTIMPL;
                if (p->factory_version >= 2 && m_create_factory2) {
                    hr = m_create_factory2(p->flags, &UMESHU_IID_IDXGIFactory1, &obj);
                } else if (m_create_factory1) {
                    hr = m_create_factory1(&UMESHU_IID_IDXGIFactory1, &obj);
                } else if (m_create_factory) {
                    hr = m_create_factory(&UMESHU_IID_IDXGIFactory, &obj);
                }
                if (FAILED(hr) || !obj) return hr;
                p->out_factory = handles.insert(UMESHU_DXMT_KIND_DXGI_FACTORY, obj, releaseComObject);
                return p->out_factory ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_FACTORY_ENUM_ADAPTERS: {
                auto* p = static_cast<umeshu_dxgi_enum_adapters_params_t*>(raw_params);
                auto f = handles.lookup(p->factory, UMESHU_DXMT_KIND_DXGI_FACTORY);
                if (!f) return E_INVALIDARG;
                auto* factory = static_cast<UmeshuIDXGIFactory1*>(f->ptr);
                UmeshuIDXGIAdapter1* adapter = nullptr;
                HRESULT hr = factory->lpVtbl->EnumAdapters1(factory, p->adapter_index, &adapter);
                if (FAILED(hr) || !adapter) return hr;
                p->out_adapter = handles.insert(UMESHU_DXMT_KIND_DXGI_ADAPTER, adapter, releaseComObject);
                return p->out_adapter ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_FACTORY_CREATE_SWAPCHAIN: {
                auto* p = static_cast<umeshu_dxgi_create_swapchain_params_t*>(raw_params);
                auto f = handles.lookup(p->factory, UMESHU_DXMT_KIND_DXGI_FACTORY);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
                if (!f || !d) return E_INVALIDARG;
                recordWindowSize(p->desc.output_window, p->desc.client_width, p->desc.client_height);
                UMESHU_DXGI_SWAP_CHAIN_DESC scd{};
                toNativeSwapChainDesc(p->desc, scd);
                auto* factory = static_cast<UmeshuIDXGIFactory1*>(f->ptr);
                UmeshuIDXGISwapChain* sc = nullptr;
                HRESULT hr = factory->lpVtbl->CreateSwapChain(factory, d->ptr, &scd, &sc);
                if (FAILED(hr) || !sc) return hr;
                p->out_swapchain = handles.insert(UMESHU_DXMT_KIND_DXGI_SWAPCHAIN, sc, releaseComObject);
                return p->out_swapchain ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC: {
                auto* p = static_cast<umeshu_dxgi_make_window_assoc_params_t*>(raw_params);
                auto f = handles.lookup(p->factory, UMESHU_DXMT_KIND_DXGI_FACTORY);
                if (!f) return E_INVALIDARG;
                auto* factory = static_cast<UmeshuIDXGIFactory1*>(f->ptr);
                return factory->lpVtbl->MakeWindowAssociation(
                    factory, reinterpret_cast<HWND>(static_cast<uintptr_t>(p->hwnd)), p->flags);
            }

            case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_adapter_get_desc_params_t*>(raw_params);
                auto a = handles.lookup(p->adapter, UMESHU_DXMT_KIND_DXGI_ADAPTER);
                if (!a) return E_INVALIDARG;
                auto* adapter = static_cast<NativeAdapter*>(a->ptr);
                DxmtNativeAdapterDesc1 nd{};
                HRESULT hr = adapter->lpVtbl->GetDesc1(adapter, &nd);
                if (FAILED(hr)) return hr;
                std::memset(&p->desc, 0, sizeof(p->desc));
                copyWideToUtf16(nd.Description, p->desc.description, 128);
                p->desc.vendor_id = nd.VendorId;
                p->desc.device_id = nd.DeviceId;
                p->desc.sub_sys_id = nd.SubSysId;
                p->desc.revision = nd.Revision;
                p->desc.dedicated_video_memory = static_cast<uint64_t>(nd.DedicatedVideoMemory);
                p->desc.dedicated_system_memory = static_cast<uint64_t>(nd.DedicatedSystemMemory);
                p->desc.shared_system_memory = static_cast<uint64_t>(nd.SharedSystemMemory);
                p->desc.adapter_luid_low = nd.AdapterLuid.LowPart;
                p->desc.adapter_luid_high = nd.AdapterLuid.HighPart;
                p->desc.flags = nd.Flags;
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_ADAPTER_ENUM_OUTPUTS: {
                auto* p = static_cast<umeshu_dxgi_enum_outputs_params_t*>(raw_params);
                auto a = handles.lookup(p->adapter, UMESHU_DXMT_KIND_DXGI_ADAPTER);
                if (!a) return E_INVALIDARG;
                auto* adapter = static_cast<NativeAdapter*>(a->ptr);
                void* out = nullptr;
                HRESULT hr = adapter->lpVtbl->EnumOutputs(adapter, p->output_index, &out);
                if (FAILED(hr) || !out) return hr;
                p->out_output = handles.insert(UMESHU_DXMT_KIND_DXGI_OUTPUT, out, releaseComObject);
                return p->out_output ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_output_get_desc_params_t*>(raw_params);
                auto o = handles.lookup(p->output, UMESHU_DXMT_KIND_DXGI_OUTPUT);
                if (!o) return E_INVALIDARG;
                auto* output = static_cast<NativeOutput*>(o->ptr);
                DxmtNativeOutputDesc nd{};
                HRESULT hr = output->lpVtbl->GetDesc(output, &nd);
                if (FAILED(hr)) return hr;
                std::memset(&p->desc, 0, sizeof(p->desc));
                copyWideToUtf16(nd.DeviceName, p->desc.device_name, 32);
                p->desc.desktop_left = nd.DesktopCoordinates.left;
                p->desc.desktop_top = nd.DesktopCoordinates.top;
                p->desc.desktop_right = nd.DesktopCoordinates.right;
                p->desc.desktop_bottom = nd.DesktopCoordinates.bottom;
                p->desc.attached_to_desktop = nd.AttachedToDesktop ? 1u : 0u;
                p->desc.rotation = nd.Rotation;
                p->desc.monitor_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(nd.Monitor));
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_PARENT: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                auto a = handles.lookup(p->child, UMESHU_DXMT_KIND_DXGI_ADAPTER);
                if (!a) return E_INVALIDARG;
                auto* adapter = static_cast<NativeAdapter*>(a->ptr);
                void* factory = nullptr;
                HRESULT hr = adapter->lpVtbl->GetParent(adapter, &UMESHU_IID_IDXGIFactory1, &factory);
                if (FAILED(hr) || !factory) return hr;
                p->out_parent = handles.insert(UMESHU_DXMT_KIND_DXGI_FACTORY, factory, releaseComObject);
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DISPLAY_MODES: {
                auto* p = static_cast<umeshu_dxgi_output_get_modes_params_t*>(raw_params);
                auto o = handles.lookup(p->output, UMESHU_DXMT_KIND_DXGI_OUTPUT);
                if (!o) return E_INVALIDARG;
                auto* output = static_cast<NativeOutput*>(o->ptr);
                UINT count = 0;
                HRESULT hr = output->lpVtbl->GetDisplayModeList(output, p->enum_format, p->flags, &count, nullptr);
                std::vector<UMESHU_DXGI_MODE_DESC> modes;
                if (SUCCEEDED(hr) && count > 0) {
                    modes.resize(count);
                    hr = output->lpVtbl->GetDisplayModeList(output, p->enum_format, p->flags, &count, modes.data());
                    if (SUCCEEDED(hr)) modes.resize(count);
                    else modes.clear();
                }
                if (modes.empty()) {
                    uint32_t w = 1280u, h = 720u, r = 60000u;
                    wsiGetDisplayMode(&w, &h, &r);
                    UMESHU_DXGI_MODE_DESC m{};
                    m.Width = w; m.Height = h;
                    m.RefreshRate.Numerator = r; m.RefreshRate.Denominator = 1000u;
                    m.Format = p->enum_format ? p->enum_format : UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
                    modes.push_back(m);
                    if (w != 1280u || h != 720u) {
                        m.Width = 1280u; m.Height = 720u;
                        modes.push_back(m);
                    }
                    if (w != 1920u || h != 1080u) {
                        m.Width = 1920u; m.Height = 1080u;
                        modes.push_back(m);
                    }
                }
                if (p->modes_ptr == 0) {
                    p->num_modes = static_cast<uint32_t>(modes.size());
                    return S_OK;
                }
                const uint32_t n = std::min(p->capacity, static_cast<uint32_t>(modes.size()));
                if (p->capacity > 0) {
                    UMESHU_DXGI_MODE_DESC* dst = nullptr;
                    if (!umeshu::guest::decodeGuestArray(bridge_ctx, p->modes_ptr, p->capacity, true, &dst)) {
                        return E_INVALIDARG;
                    }
                    for (uint32_t i = 0; i < n; i++) dst[i] = modes[i];
                }
                p->num_modes = n;
                return (p->capacity < modes.size()) ? DXGI_ERROR_MORE_DATA : S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_OUTPUT_FIND_CLOSEST_MODE: {
                auto* p = static_cast<umeshu_dxgi_output_find_mode_params_t*>(raw_params);
                auto o = handles.lookup(p->output, UMESHU_DXMT_KIND_DXGI_OUTPUT);
                if (!o) return E_INVALIDARG;
                auto d = p->device ? handles.lookup(p->device) : nullptr;
                auto* output = static_cast<NativeOutput*>(o->ptr);
                UMESHU_DXGI_MODE_DESC req{
                    p->mode_to_match.width, p->mode_to_match.height,
                    {p->mode_to_match.refresh_rate.numerator, p->mode_to_match.refresh_rate.denominator},
                    p->mode_to_match.format, p->mode_to_match.scanline_ordering, p->mode_to_match.scaling
                };
                UMESHU_DXGI_MODE_DESC closest{};
                HRESULT hr = output->lpVtbl->FindClosestMatchingMode(output, &req, &closest, d ? d->ptr : nullptr);
                if (FAILED(hr)) {
                    uint32_t w = 1280u, h = 720u, r = 60000u;
                    wsiGetDisplayMode(&w, &h, &r);
                    closest = req;
                    if (closest.Width == 0) closest.Width = w;
                    if (closest.Height == 0) closest.Height = h;
                    if (closest.RefreshRate.Numerator == 0 || closest.RefreshRate.Denominator == 0) {
                        closest.RefreshRate.Numerator = r;
                        closest.RefreshRate.Denominator = 1000u;
                    }
                    if (closest.Format == UMESHU_DXGI_FORMAT_UNKNOWN) {
                        closest.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
                    }
                }
                p->closest_match.width = closest.Width;
                p->closest_match.height = closest.Height;
                p->closest_match.refresh_rate.numerator = closest.RefreshRate.Numerator;
                p->closest_match.refresh_rate.denominator = closest.RefreshRate.Denominator;
                p->closest_match.format = closest.Format;
                p->closest_match.scanline_ordering = closest.ScanlineOrdering;
                p->closest_match.scaling = closest.Scaling;
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_CONTAINING_OUTPUT: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                auto s = handles.lookup(p->child, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                UmeshuIDXGIOutput* out = nullptr;
                HRESULT hr = sc->lpVtbl->GetContainingOutput(sc, &out);
                if (FAILED(hr) || !out) return hr;
                p->out_parent = handles.insert(UMESHU_DXMT_KIND_DXGI_OUTPUT, out, releaseComObject);
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT: {
                auto* p = static_cast<umeshu_dxgi_swapchain_present_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                if (!validPresent(*p)) return E_INVALIDARG;
                HRESULT hr;
                if (p->present1) {
                    void* iface = nullptr;
                    hr = sc->lpVtbl->QueryInterface(sc, &UMESHU_IID_IDXGISwapChain1, &iface);
                    if (FAILED(hr)) return hr;
                    auto* sc1 = static_cast<UmeshuIDXGISwapChain1*>(iface);
                    RECT rects[UMESHU_DXMT_MAX_DIRTY_RECTS], scroll;
                    POINT offset{p->scroll_x, p->scroll_y};
                    UMESHU_DXGI_PRESENT_PARAMETERS args{};
                    if (p->dirty_count) {
                        std::memcpy(rects, p->dirty, p->dirty_count * sizeof(RECT));
                        args.DirtyRectsCount = p->dirty_count;
                        args.pDirtyRects = rects;
                    }
                    if (p->has_scroll) {
                        std::memcpy(&scroll, &p->scroll, sizeof(scroll));
                        args.pScrollRect = &scroll;
                        args.pScrollOffset = &offset;
                    }
                    hr = sc1->lpVtbl->Present1(sc1, p->sync_interval, p->flags, &args);
                    sc1->lpVtbl->Release(sc1);
                } else {
                    hr = sc->lpVtbl->Present(sc, p->sync_interval, p->flags);
                }
                if (SUCCEEDED(hr)) {
                    const uint64_t presents = m_counters.present.fetch_add(1, std::memory_order_relaxed) + 1u;
                    maybeLogPeriodicStats(presents);
                }
                return hr;
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER: {
                auto* p = static_cast<umeshu_dxgi_swapchain_get_buffer_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                void* tex = nullptr;
                HRESULT hr = sc->lpVtbl->GetBuffer(sc, p->buffer_index, &UMESHU_IID_ID3D11Texture2D, &tex);
                if (FAILED(hr) || !tex) return hr;
                p->out_texture2d = handles.insert(UMESHU_DXMT_KIND_D3D11_TEXTURE2D, tex, releaseComObject);
                return p->out_texture2d ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_swapchain_get_desc_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                UMESHU_DXGI_SWAP_CHAIN_DESC nd{};
                HRESULT hr = sc->lpVtbl->GetDesc(sc, &nd);
                if (FAILED(hr)) return hr;
                fromNativeSwapChainDesc(nd, p->desc);
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS: {
                auto* p = static_cast<umeshu_dxgi_swapchain_resize_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                if (p->width > 0 && p->height > 0) {
                    UMESHU_DXGI_SWAP_CHAIN_DESC nd{};
                    if (SUCCEEDED(sc->lpVtbl->GetDesc(sc, &nd))) {
                        recordWindowSize(
                            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(nd.OutputWindow)),
                            p->width, p->height);
                    }
                }
                return sc->lpVtbl->ResizeBuffers(sc, p->buffer_count, p->width, p->height, p->new_format, p->swapchain_flags);
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN: {
                auto* p = static_cast<umeshu_dxgi_swapchain_fullscreen_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto out = p->target_output ? handles.lookup(p->target_output, UMESHU_DXMT_KIND_DXGI_OUTPUT) : nullptr;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                return sc->lpVtbl->SetFullscreenState(sc, p->fullscreen ? TRUE : FALSE,
                    out ? static_cast<UmeshuIDXGIOutput*>(out->ptr) : nullptr);
            }

            case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN: {
                auto* p = static_cast<umeshu_dxgi_swapchain_fullscreen_params_t*>(raw_params);
                auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
                if (!s) return E_INVALIDARG;
                auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
                BOOL fs = FALSE;
                UmeshuIDXGIOutput* out = nullptr;
                HRESULT hr = sc->lpVtbl->GetFullscreenState(sc, &fs, &out);
                if (FAILED(hr)) return hr;
                p->fullscreen = fs ? 1u : 0u;
                p->target_output = out ? handles.insert(UMESHU_DXMT_KIND_DXGI_OUTPUT, out, releaseComObject) : UMESHU_DXMT_HANDLE_INVALID;
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CREATE_DEVICE: {
                auto* p = static_cast<umeshu_d3d11_create_device_params_t*>(raw_params);
                auto adapter = p->adapter ? handles.lookup(p->adapter, UMESHU_DXMT_KIND_DXGI_ADAPTER) : nullptr;
                void* dev = nullptr;
                void* ctx = nullptr;
                void* sc = nullptr;
                UINT fl = 0;
                const UINT* fls = p->feature_level_count > 0 ? p->feature_levels : nullptr;
                const UINT fl_cnt = std::min(p->feature_level_count, 8u);
                HRESULT hr = S_OK;
                if (p->create_swapchain) {
                    recordWindowSize(p->swapchain_desc.output_window, p->swapchain_desc.client_width, p->swapchain_desc.client_height);
                    UMESHU_DXGI_SWAP_CHAIN_DESC scd{};
                    toNativeSwapChainDesc(p->swapchain_desc, scd);
                    hr = m_create_dev_sc(adapter ? adapter->ptr : nullptr, p->driver_type, nullptr,
                                         p->flags, fls, fl_cnt, p->sdk_version, &scd, &sc, &dev, &fl, &ctx);
                } else {
                    hr = m_create_device(adapter ? adapter->ptr : nullptr, p->driver_type, nullptr,
                                         p->flags, fls, fl_cnt, p->sdk_version, &dev, &fl, &ctx);
                }
                if (FAILED(hr) || !dev) return hr;
                p->out_feature_level = fl;
                p->out_device = handles.insert(UMESHU_DXMT_KIND_D3D11_DEVICE, dev, releaseComObject);
                if (ctx) {
                    m_shared->registerContext(ctx);
                    p->out_context = handles.insert(UMESHU_DXMT_KIND_D3D11_CONTEXT, ctx, makeContextDeleter());
                    if (!p->out_context) {
                        m_shared->unregisterContext(ctx);
                        releaseComObject(ctx);
                    }
                } else {
                    p->out_context = UMESHU_DXMT_HANDLE_INVALID;
                }
                p->out_swapchain = sc ? handles.insert(UMESHU_DXMT_KIND_DXGI_SWAPCHAIN, sc, releaseComObject) : UMESHU_DXMT_HANDLE_INVALID;
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_QUERY_D3D11_DEVICE: {
                auto* p = static_cast<umeshu_dxgi_query_device_params_t*>(raw_params);
                auto d = handles.lookup(p->device10, UMESHU_DXMT_KIND_D3D10_DEVICE);
                if (!d) return E_INVALIDARG;
                auto dev = queryCom<UmeshuID3D11Device>(d->ptr, &UMESHU_IID_ID3D11Device);
                if (dev) {
                    p->out_device = handles.insert(UMESHU_DXMT_KIND_D3D11_DEVICE, dev.release(), releaseComObject);
                } else {
                    // A D3D10-only driver can still supply the DXGI device tear-off.
                    if (!queryCom<UmeshuIDXGIDevice1>(d->ptr, &UMESHU_IID_IDXGIDevice)) return E_NOINTERFACE;
                    if (!handles.addRef(p->device10)) return E_INVALIDARG;
                    p->out_device = p->device10;
                }
                return p->out_device ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC:
            case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE:
            case UMESHU_DXMT_OP_DXGI_SURFACE_GET_PARENT: {
                auto* p = static_cast<umeshu_dxgi_surface_info_params_t*>(raw_params);
                auto t = handles.lookup(p->texture, UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
                if (!t) return E_INVALIDARG;
                auto surface = queryCom<UmeshuIDXGISurface>(t->ptr, &UMESHU_IID_IDXGISurface);
                if (!surface) return E_NOINTERFACE;
                if (opcode == UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC) {
                    UMESHU_DXGI_SURFACE_DESC desc{};
                    HRESULT hr = surface->lpVtbl->GetDesc(surface.get(), &desc);
                    if (FAILED(hr)) return hr;
                    p->width = desc.Width;
                    p->height = desc.Height;
                    p->format = desc.Format;
                    p->sample_count = desc.SampleDesc.Count;
                    p->sample_quality = desc.SampleDesc.Quality;
                    return S_OK;
                }
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto device = queryCom<UmeshuIUnknown>(d->ptr, &UMESHU_IID_IUnknown);
                void* owner = nullptr;
                auto get_owner = opcode == UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE ?
                    surface->lpVtbl->GetDevice : surface->lpVtbl->GetParent;
                HRESULT hr = get_owner(surface.get(), &UMESHU_IID_IUnknown, &owner);
                if (FAILED(hr)) return hr;
                const bool matches = owner && owner == device.get();
                releaseComObject(owner);
                return matches ? S_OK : E_NOINTERFACE;
            }

            case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC:
            case UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC: {
                auto* p = static_cast<umeshu_dxgi_surface_dc_params_t*>(raw_params);
                auto t = handles.lookup(p->texture, UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
                if (!t) return E_INVALIDARG;
                auto surface = queryCom<UmeshuIDXGISurface1>(t->ptr, &UMESHU_IID_IDXGISurface1);
                if (!surface) return E_NOINTERFACE;
                // Native DXMT's surface GetDC is a stub. Stage BGRA into the guest DIB.
                if (p->hdr.struct_size >= sizeof(umeshu_dxgi_surface_dib_params_t)) {
                    const auto& dib = static_cast<umeshu_dxgi_surface_dib_params_t*>(raw_params)->dib;
                    const bool acquire = (opcode == UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC);
                    auto* tex = static_cast<UmeshuID3D11Texture2D*>(t->ptr);
                    UMESHU_D3D11_TEXTURE2D_DESC desc{};
                    tex->lpVtbl->GetDesc(tex, &desc);
                    DibRect area;
                    uint8_t* dib_host = nullptr;
                    if (!(desc.MiscFlags & UMESHU_D3D11_RESOURCE_MISC_GDI_COMPATIBLE) ||
                        desc.Format != UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count != 1 ||
                        !resolveDibBits(bridge_ctx, dib, desc.Width, desc.Height, acquire, &dib_host) ||
                        !area.init(*p, dib))
                        return DXGI_ERROR_INVALID_CALL;
                    p->out_dc = umeshu_dxmt_handle_slot(p->texture);
                    if (acquire && p->discard) return S_OK;
                    UmeshuID3D11Device* device = nullptr;
                    tex->lpVtbl->GetDevice(tex, &device);
                    if (!device) return E_FAIL;
                    std::unique_ptr<void, decltype(&releaseComObject)> dev_ref(device, releaseComObject);
                    UmeshuID3D11DeviceContext* ctx = nullptr;
                    device->lpVtbl->GetImmediateContext(device, &ctx);
                    if (!ctx) return E_FAIL;
                    std::unique_ptr<void, decltype(&releaseComObject)> ctx_ref(ctx, releaseComObject);
                    auto* res = static_cast<UmeshuID3D11Resource*>(t->ptr);
                    if (!acquire) {
                        if (area.l == area.r || area.t == area.b) return S_OK;
                        UMESHU_D3D11_BOX box{area.l, area.t, 0, area.r, area.b, 1};
                        auto* src = dib_host + (size_t(area.t) * dib.width + area.l) * 4;
                        ctx->lpVtbl->UpdateSubresource(ctx, res, 0, &box, src, dib.width * 4, 0);
                        return S_OK;
                    }
                    desc.Usage = UMESHU_D3D11_USAGE_STAGING;
                    desc.BindFlags = desc.MiscFlags = 0;
                    desc.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
                    UmeshuID3D11Texture2D* staging = nullptr;
                    HRESULT hr = device->lpVtbl->CreateTexture2D(device, &desc, nullptr, &staging);
                    if (FAILED(hr)) return hr;
                    auto* tmp = reinterpret_cast<UmeshuID3D11Resource*>(staging);
                    ctx->lpVtbl->CopyResource(ctx, tmp, res);
                    UMESHU_D3D11_MAPPED_SUBRESOURCE mapped{};
                    hr = ctx->lpVtbl->Map(ctx, tmp, 0, UMESHU_D3D11_MAP_READ, 0, &mapped);
                    if (SUCCEEDED(hr)) {
                        copyDibHost(dib_host, dib.width, mapped.pData, mapped.RowPitch, true, area);
                        ctx->lpVtbl->Unmap(ctx, tmp, 0);
                    }
                    releaseComObject(staging);
                    return hr;
                }
                if (opcode == UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC) {
                    RECT dirty{p->dirty_rect[0], p->dirty_rect[1], p->dirty_rect[2], p->dirty_rect[3]};
                    return surface->lpVtbl->ReleaseDC(surface.get(), p->has_dirty_rect ? &dirty : nullptr);
                }
                HDC dc = nullptr;
                HRESULT hr = surface->lpVtbl->GetDC(surface.get(), p->discard, &dc);
                if (FAILED(hr)) return hr;
                const uintptr_t value = reinterpret_cast<uintptr_t>(dc);
                if (!value || value > UINT32_MAX) {
                    surface->lpVtbl->ReleaseDC(surface.get(), nullptr);
                    return DXGI_ERROR_UNSUPPORTED;
                }
                p->out_dc = static_cast<uint32_t>(value);
                return hr;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_context_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->count || p->count > 8) return E_INVALIDARG;
                auto dev = queryCom<UmeshuID3D11Device1>(d->ptr, &UMESHU_IID_ID3D11Device1);
                if (!dev) return E_NOINTERFACE;
                GUID iid;
                std::memcpy(&iid, p->emulated_iid, sizeof(iid));
                UmeshuID3DDeviceContextState* state = nullptr;
                HRESULT hr = dev->lpVtbl->CreateDeviceContextState(dev.get(), p->flags, p->levels, p->count,
                                                                   p->sdk_version, &iid, &p->chosen_level, &state);
                if (FAILED(hr)) return hr;
                p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE, state, releaseComObject);
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_SWAP_STATE: {
                auto* p = static_cast<umeshu_d3d11_swap_state_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto state = handles.lookup(p->state, UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE);
                if (!c || (p->state && !state)) return E_INVALIDARG;
                auto ctx = queryCom<UmeshuID3D11DeviceContext1>(c->ptr, &UMESHU_IID_ID3D11DeviceContext1);
                if (!ctx) return E_NOINTERFACE;
                UmeshuID3DDeviceContextState* old = nullptr;
                ctx->lpVtbl->SwapDeviceContextState(ctx.get(),
                    state ? static_cast<UmeshuID3DDeviceContextState*>(state->ptr) : nullptr,
                    p->want_previous ? &old : nullptr);
                if (old) {
                    p->previous = handles.insert(UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE, old, releaseComObject);
                    if (!p->previous) return E_OUTOFMEMORY;
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_GET_FEATURE_LEVEL: {
                auto* p = static_cast<umeshu_d3d11_device_query_u32_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                p->output_value = dev->lpVtbl->GetFeatureLevel(dev);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT: {
                auto* p = static_cast<umeshu_d3d11_device_query_u32_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UINT support = 0;
                HRESULT hr = dev->lpVtbl->CheckFormatSupport(dev, p->input_value, &support);
                p->output_value = support;
                return hr;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_GET_ADAPTER: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                auto d = handles.lookup(p->child, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) d = handles.lookup(p->child, UMESHU_DXMT_KIND_D3D10_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuIUnknown*>(d->ptr);
                void* dxgi_dev_raw = nullptr;
                HRESULT hr = dev->lpVtbl->QueryInterface(dev, &UMESHU_IID_IDXGIDevice, &dxgi_dev_raw);
                if (FAILED(hr) || !dxgi_dev_raw) return hr;
                auto* dxgi_dev = static_cast<NativeDxgiDevice*>(dxgi_dev_raw);
                void* adapter = nullptr;
                hr = dxgi_dev->lpVtbl->GetAdapter(dxgi_dev, &adapter);
                dxgi_dev->lpVtbl->Release(dxgi_dev);
                if (FAILED(hr) || !adapter) return hr;
                p->out_parent = handles.insert(UMESHU_DXMT_KIND_DXGI_ADAPTER, adapter, releaseComObject);
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_MS_QUALITY: {
                auto* p = static_cast<umeshu_d3d11_device_ms_quality_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UINT levels = 0;
                HRESULT hr = dev->lpVtbl->CheckMultisampleQualityLevels(dev, p->format, p->sample_count, &levels);
                p->out_quality_levels = levels;
                return hr;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT: {
                auto* p = static_cast<umeshu_d3d11_device_check_feature_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->data_ptr || p->data_size == 0) return E_INVALIDARG;
                void* data_host = nullptr;
                if (!umeshu::guest::decodeGuestSpan(bridge_ctx, p->data_ptr, p->data_size, true, &data_host)) {
                    return E_INVALIDARG;
                }
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                return dev->lpVtbl->CheckFeatureSupport(dev, p->feature, data_host, p->data_size);
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE1D: {
                auto* p = static_cast<umeshu_d3d11_create_texture1d_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_TEXTURE1D_DESC td{
                    p->desc.width, p->desc.mip_levels, p->desc.array_size, p->desc.format,
                    p->desc.usage, p->desc.bind_flags, p->desc.cpu_access_flags, p->desc.misc_flags
                };
                std::vector<UMESHU_D3D11_SUBRESOURCE_DATA> init_vec;
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    const uint32_t arr = p->desc.array_size ? p->desc.array_size : 1u;
                    if (!decodeInitialSubresources(
                            bridge_ctx, p->desc.format, p->desc.width, 1u, 1u,
                            p->desc.mip_levels, arr, p->initial_data_ptr, p->initial_data_count, init_vec)) {
                        return E_INVALIDARG;
                    }
                }
                void* tex = nullptr;
                HRESULT hr = dev->lpVtbl->CreateTexture1D(
                    dev, &td, init_vec.empty() ? nullptr : init_vec.data(), &tex);
                if (FAILED(hr) || !tex) return hr;
                p->out_texture = handles.insert(UMESHU_DXMT_KIND_D3D11_TEXTURE1D, tex, makeResourceDeleter());
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE3D: {
                auto* p = static_cast<umeshu_d3d11_create_texture3d_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_TEXTURE3D_DESC td{
                    p->desc.width, p->desc.height, p->desc.depth, p->desc.mip_levels, p->desc.format,
                    p->desc.usage, p->desc.bind_flags, p->desc.cpu_access_flags, p->desc.misc_flags
                };
                std::vector<UMESHU_D3D11_SUBRESOURCE_DATA> init_vec;
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    if (!decodeInitialSubresources(
                            bridge_ctx, p->desc.format, p->desc.width, p->desc.height, p->desc.depth,
                            p->desc.mip_levels, 1u, p->initial_data_ptr, p->initial_data_count, init_vec)) {
                        return E_INVALIDARG;
                    }
                }
                void* tex = nullptr;
                HRESULT hr = dev->lpVtbl->CreateTexture3D(
                    dev, &td, init_vec.empty() ? nullptr : init_vec.data(), &tex);
                if (FAILED(hr) || !tex) return hr;
                p->out_texture = handles.insert(UMESHU_DXMT_KIND_D3D11_TEXTURE3D, tex, makeResourceDeleter());
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_UAV: {
                auto* p = static_cast<umeshu_d3d11_create_uav_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                auto r = handles.lookup(p->resource);
                if (!d || !r) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC desc{
                    p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2
                };
                void* uav = nullptr;
                HRESULT hr = dev->lpVtbl->CreateUnorderedAccessView(
                    dev, static_cast<UmeshuID3D11Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &uav);
                if (FAILED(hr) || !uav) return hr;
                p->out_uav = handles.insert(UMESHU_DXMT_KIND_D3D11_UAV, uav, releaseComObject);
                return p->out_uav ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS:
            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS:
            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS:
            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CS: {
                auto* p = static_cast<umeshu_d3d11_create_shader_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->bytecode_ptr || p->bytecode_length == 0) return E_INVALIDARG;
                const void* bc = nullptr;
                if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc)) {
                    return E_INVALIDARG;
                }
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                const SIZE_T len = static_cast<SIZE_T>(p->bytecode_length);
                void* sh = nullptr;
                uint32_t kind = UMESHU_DXMT_KIND_NONE;
                HRESULT hr = E_NOTIMPL;
                if (opcode == UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS) {
                    hr = dev->lpVtbl->CreateGeometryShader(dev, bc, len, nullptr, &sh);
                    kind = UMESHU_DXMT_KIND_D3D11_GEOM_SHADER;
                } else if (opcode == UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS) {
                    hr = dev->lpVtbl->CreateHullShader(dev, bc, len, nullptr, &sh);
                    kind = UMESHU_DXMT_KIND_D3D11_HULL_SHADER;
                } else if (opcode == UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS) {
                    hr = dev->lpVtbl->CreateDomainShader(dev, bc, len, nullptr, &sh);
                    kind = UMESHU_DXMT_KIND_D3D11_DOMAIN_SHADER;
                } else {
                    hr = dev->lpVtbl->CreateComputeShader(dev, bc, len, nullptr, &sh);
                    kind = UMESHU_DXMT_KIND_D3D11_COMPUTE_SHADER;
                }
                if (FAILED(hr) || !sh) return hr;
                p->out_shader = handles.insert(kind, sh, releaseComObject);
                return p->out_shader ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_GET_IMM_CONTEXT: {
                auto* p = static_cast<umeshu_d3d11_device_context_out_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UmeshuID3D11DeviceContext* ctx = nullptr;
                dev->lpVtbl->GetImmediateContext(dev, &ctx);
                if (!ctx) return E_FAIL;
                m_shared->registerContext(ctx);
                p->out_context = handles.insert(UMESHU_DXMT_KIND_D3D11_CONTEXT, ctx, makeContextDeleter());
                if (!p->out_context) {
                    m_shared->unregisterContext(ctx);
                    releaseComObject(ctx);
                    return E_OUTOFMEMORY;
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT: {
                auto* p = static_cast<umeshu_d3d11_device_context_out_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UmeshuID3D11DeviceContext* ctx = nullptr;
                HRESULT hr = dev->lpVtbl->CreateDeferredContext(dev, p->context_flags, &ctx);
                if (FAILED(hr) || !ctx) return hr;
                m_shared->registerContext(ctx);
                p->out_context = handles.insert(UMESHU_DXMT_KIND_D3D11_CONTEXT, ctx, makeContextDeleter());
                if (!p->out_context) {
                    m_shared->unregisterContext(ctx);
                    releaseComObject(ctx);
                    return E_OUTOFMEMORY;
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BUFFER: {
                auto* p = static_cast<umeshu_d3d11_create_buffer_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_BUFFER_DESC bd{
                    p->desc.byte_width, p->desc.usage, p->desc.bind_flags,
                    p->desc.cpu_access_flags, p->desc.misc_flags, p->desc.structure_byte_stride
                };
                UMESHU_D3D11_SUBRESOURCE_DATA init{};
                const UMESHU_D3D11_SUBRESOURCE_DATA* init_ptr = nullptr;
                if (p->has_initial_data) {
                    const void* sys_mem = nullptr;
                    if (p->desc.byte_width == 0 || !p->initial_data.sys_mem_ptr ||
                        !umeshu::guest::decodeGuestSpanConst(
                            bridge_ctx, p->initial_data.sys_mem_ptr, p->desc.byte_width, &sys_mem)) {
                        return E_INVALIDARG;
                    }
                    init.pSysMem = sys_mem;
                    init.SysMemPitch = p->initial_data.sys_mem_pitch;
                    init.SysMemSlicePitch = p->initial_data.sys_mem_slice_pitch;
                    init_ptr = &init;
                }
                UmeshuID3D11Buffer* buf = nullptr;
                HRESULT hr = dev->lpVtbl->CreateBuffer(dev, &bd, init_ptr, &buf);
                if (FAILED(hr) || !buf) return hr;
                if ((bd.MiscFlags & kSharedMiscMask) != 0) {
                    m_shared->registerSource(d->ptr, buf, UMESHU_DXMT_KIND_D3D11_BUFFER, nullptr, &bd);
                }
                p->out_buffer = handles.insert(UMESHU_DXMT_KIND_D3D11_BUFFER, buf, makeResourceDeleter());
                return p->out_buffer ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE2D: {
                auto* p = static_cast<umeshu_d3d11_create_texture2d_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_TEXTURE2D_DESC td{
                    p->desc.width, p->desc.height, p->desc.mip_levels, p->desc.array_size,
                    p->desc.format, {p->desc.sample_desc.count, p->desc.sample_desc.quality},
                    p->desc.usage, p->desc.bind_flags, p->desc.cpu_access_flags, p->desc.misc_flags
                };
                std::vector<UMESHU_D3D11_SUBRESOURCE_DATA> init_vec;
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    const uint32_t arr = p->desc.array_size ? p->desc.array_size : 1u;
                    if (!decodeInitialSubresources(
                            bridge_ctx, p->desc.format, p->desc.width, p->desc.height, 1u,
                            p->desc.mip_levels, arr, p->initial_data_ptr, p->initial_data_count, init_vec)) {
                        return E_INVALIDARG;
                    }
                }
                const bool wants_shared = (td.MiscFlags & kSharedMiscMask) != 0;
                UMESHU_D3D11_TEXTURE2D_DESC orig_td = td;
                /* Unconditionally strip Win32 shared misc flags before calling DXMT Native
                 * because cross-device sharing
                 * is handled by Umeshu's SharedRegistry mirror path using orig_td. */
                if (wants_shared) {
                    td.MiscFlags &= ~kSharedMiscMask;
                }
                UmeshuID3D11Texture2D* tex = nullptr;
                HRESULT hr = dev->lpVtbl->CreateTexture2D(
                    dev, &td, init_vec.empty() ? nullptr : init_vec.data(), &tex);
                if (FAILED(hr) || !tex) {
                    logDxmtError(
                        "CreateTexture2D failed: op=0x%x fmt=%u %ux%u mips=%u arr=%u usage=%u bind=0x%x hr=0x%08x",
                        opcode, orig_td.Format, orig_td.Width, orig_td.Height,
                        orig_td.MipLevels, orig_td.ArraySize, orig_td.Usage, orig_td.BindFlags,
                        static_cast<uint32_t>(hr));
                    return hr;
                }
                if (wants_shared) {
                    UMESHU_D3D11_TEXTURE2D_DESC actual_td = orig_td;
                    tex->lpVtbl->GetDesc(tex, &actual_td);
                    actual_td.MiscFlags = orig_td.MiscFlags;
                    auto st = m_shared->registerSource(
                        d->ptr, tex, UMESHU_DXMT_KIND_D3D11_TEXTURE2D, &actual_td, nullptr);
                    if (!init_vec.empty() && init_vec[0].pSysMem) {
                        captureFromCpuBuffer(st, init_vec[0].pSysMem, init_vec[0].SysMemPitch);
                    }
                }
                p->out_texture = handles.insert(UMESHU_DXMT_KIND_D3D11_TEXTURE2D, tex, makeResourceDeleter());
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV: {
                auto* p = static_cast<umeshu_d3d11_create_rtv_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                auto r = handles.lookup(p->resource);
                if (!d || !r) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_RENDER_TARGET_VIEW_DESC desc{
                    p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2
                };
                UmeshuID3D11RenderTargetView* rtv = nullptr;
                HRESULT hr = dev->lpVtbl->CreateRenderTargetView(
                    dev, static_cast<UmeshuID3D11Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &rtv);
                if (FAILED(hr) || !rtv) return hr;
                p->out_rtv = handles.insert(UMESHU_DXMT_KIND_D3D11_RTV, rtv, releaseComObject);
                return p->out_rtv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DSV: {
                auto* p = static_cast<umeshu_d3d11_create_dsv_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                auto r = handles.lookup(p->resource);
                if (!d || !r) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC desc{
                    p->desc.format, p->desc.view_dimension, p->desc.flags, p->desc.param0, p->desc.param1, p->desc.param2
                };
                UmeshuID3D11DepthStencilView* dsv = nullptr;
                HRESULT hr = dev->lpVtbl->CreateDepthStencilView(
                    dev, static_cast<UmeshuID3D11Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &dsv);
                if (FAILED(hr) || !dsv) return hr;
                p->out_dsv = handles.insert(UMESHU_DXMT_KIND_D3D11_DSV, dsv, releaseComObject);
                return p->out_dsv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SRV: {
                auto* p = static_cast<umeshu_d3d11_create_srv_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                auto r = handles.lookup(p->resource);
                if (!d || !r) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC desc{
                    p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2, p->desc.param3
                };
                UmeshuID3D11ShaderResourceView* srv = nullptr;
                HRESULT hr = dev->lpVtbl->CreateShaderResourceView(
                    dev, static_cast<UmeshuID3D11Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &srv);
                if (FAILED(hr) || !srv) {
                    logDxmtError(
                        "CreateShaderResourceView failed: op=0x%x has_desc=%u fmt=%u dim=%u hr=0x%08x",
                        opcode, p->has_desc, p->desc.format, p->desc.view_dimension,
                        static_cast<uint32_t>(hr));
                    return hr;
                }
                m_shared->registerSrvForResource(r->ptr, srv);
                p->out_srv = handles.insert(UMESHU_DXMT_KIND_D3D11_SRV, srv, makeSrvDeleter());
                return p->out_srv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_SHARED_HANDLE: {
                auto* p = static_cast<umeshu_d3d11_resource_shared_handle_params_t*>(raw_params);
                auto r = handles.lookup(p->resource);
                if (!r) return E_INVALIDARG;
                if (r->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE2D &&
                    r->kind != UMESHU_DXMT_KIND_D3D11_BUFFER &&
                    r->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE1D &&
                    r->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE3D) {
                    return E_INVALIDARG;
                }
                auto st = m_shared->findSource(r->ptr);
                if (!st) {
                    auto* res = static_cast<UmeshuID3D11Resource*>(r->ptr);
                    UmeshuID3D11Device* owner_dev = nullptr;
                    res->lpVtbl->GetDevice(res, &owner_dev);
                    void* dev_ptr = owner_dev;
                    if (owner_dev) owner_dev->lpVtbl->Release(owner_dev);
                    if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                        auto* t = static_cast<UmeshuID3D11Texture2D*>(r->ptr);
                        UMESHU_D3D11_TEXTURE2D_DESC td{};
                        t->lpVtbl->GetDesc(t, &td);
                        st = m_shared->registerSource(dev_ptr, r->ptr, r->kind, &td, nullptr);
                    } else if (r->kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
                        auto* b = static_cast<UmeshuID3D11Buffer*>(r->ptr);
                        UMESHU_D3D11_BUFFER_DESC bd{};
                        b->lpVtbl->GetDesc(b, &bd);
                        st = m_shared->registerSource(dev_ptr, r->ptr, r->kind, nullptr, &bd);
                    } else {
                        st = m_shared->registerSource(dev_ptr, r->ptr, r->kind, nullptr, nullptr);
                    }
                }
                p->out_shared_handle = st ? st->token : 0;
                return st ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE: {
                auto* p = static_cast<umeshu_d3d11_device_open_shared_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || p->shared_handle == 0) return E_INVALIDARG;
                auto st = m_shared->findByToken(p->shared_handle);
                if (!st || !st->owner_resource) {
                    logDxmtError(
                        "OpenSharedResource failed: op=0x%x token=0x%llx hr=0x%08x",
                        opcode, static_cast<unsigned long long>(p->shared_handle),
                        static_cast<uint32_t>(E_INVALIDARG));
                    return E_INVALIDARG;
                }

                /* Fast path: same ID3D11Device -> zero-copy AddRef to the exact native resource. */
                if (d->ptr == st->owner_device) {
                    auto* unk = static_cast<UmeshuIUnknown*>(st->owner_resource);
                    unk->lpVtbl->AddRef(unk);
                    m_shared->addSourceHandleRef(st);
                    p->out_resource = handles.insert(st->kind, st->owner_resource, makeResourceDeleter());
                    if (!p->out_resource) {
                        m_shared->unregisterResource(st->owner_resource);
                        unk->lpVtbl->Release(unk);
                        return E_OUTOFMEMORY;
                    }
                    if (st->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                        logDxmtSharedOpen(
                            true, st->tex2d_desc.Format, st->tex2d_desc.Width,
                            st->tex2d_desc.Height, st->tex2d_desc.BindFlags);
                    } else if (st->kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
                        logDxmtSharedOpen(
                            true, 0u, st->buf_desc.ByteWidth, 1u, st->buf_desc.BindFlags);
                    } else {
                        logDxmtSharedOpen(true, 0u, 0u, 0u, 0u);
                    }
                    p->out_resource_kind = st->kind;
                    return S_OK;
                }

                /* Cross-device path (e.g. Unity dedicated MF video device -> render device):
                 * create a native Texture2D mirror on the target device and lazily sync frames
                 * on the target device's immediate context to avoid cross-VkDevice crashes. */
                if (st->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                    auto* dst_dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                    UMESHU_D3D11_TEXTURE2D_DESC td = st->tex2d_desc;
                    td.MiscFlags &= ~kSharedMiscMask;
                    if (td.Usage == UMESHU_D3D11_USAGE_DEFAULT && td.SampleDesc.Count <= 1) {
                        td.BindFlags |= UMESHU_D3D11_BIND_SHADER_RESOURCE;
                    }
                    UmeshuID3D11Texture2D* mirror_tex = nullptr;
                    HRESULT hr = dst_dev->lpVtbl->CreateTexture2D(dst_dev, &td, nullptr, &mirror_tex);
                    if (FAILED(hr) || !mirror_tex) {
                        logDxmtError(
                            "OpenSharedResource mirror CreateTexture2D failed: op=0x%x fmt=%u %ux%u bind=0x%x hr=0x%08x",
                            opcode, td.Format, td.Width, td.Height, td.BindFlags,
                            static_cast<uint32_t>(hr));
                        return hr;
                    }
                    logDxmtSharedOpen(false, td.Format, td.Width, td.Height, td.BindFlags);
                    auto mirror = m_shared->createMirror(st, d->ptr, mirror_tex);
                    m_shared->registerMirror(mirror_tex, std::move(mirror));
                    p->out_resource = handles.insert(
                        UMESHU_DXMT_KIND_D3D11_TEXTURE2D, mirror_tex, makeResourceDeleter());
                    if (!p->out_resource) {
                        m_shared->unregisterResource(mirror_tex);
                        releaseComObject(mirror_tex);
                        return E_OUTOFMEMORY;
                    }
                    p->out_resource_kind = UMESHU_DXMT_KIND_D3D11_TEXTURE2D;
                    return S_OK;
                }
                return E_NOTIMPL;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_VS: {
                auto* p = static_cast<umeshu_d3d11_create_shader_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->bytecode_ptr || p->bytecode_length == 0) return E_INVALIDARG;
                const void* bc = nullptr;
                if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc)) {
                    return E_INVALIDARG;
                }
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UmeshuID3D11VertexShader* vs = nullptr;
                HRESULT hr = dev->lpVtbl->CreateVertexShader(
                    dev, bc, static_cast<SIZE_T>(p->bytecode_length), nullptr, &vs);
                if (FAILED(hr) || !vs) {
                    logDxmtError(
                        "CreateVertexShader failed: op=0x%x len=%llu hr=0x%08x",
                        opcode, static_cast<unsigned long long>(p->bytecode_length),
                        static_cast<uint32_t>(hr));
                    return hr;
                }
                p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER, vs, releaseComObject);
                return p->out_shader ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_PS: {
                auto* p = static_cast<umeshu_d3d11_create_shader_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->bytecode_ptr || p->bytecode_length == 0) return E_INVALIDARG;
                const void* bc = nullptr;
                if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc)) {
                    return E_INVALIDARG;
                }
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UmeshuID3D11PixelShader* ps = nullptr;
                HRESULT hr = dev->lpVtbl->CreatePixelShader(
                    dev, bc, static_cast<SIZE_T>(p->bytecode_length), nullptr, &ps);
                if (FAILED(hr) || !ps) {
                    logDxmtError(
                        "CreatePixelShader failed: op=0x%x len=%llu hr=0x%08x",
                        opcode, static_cast<unsigned long long>(p->bytecode_length),
                        static_cast<uint32_t>(hr));
                    return hr;
                }
                p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER, ps, releaseComObject);
                return p->out_shader ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT: {
                auto* p = static_cast<umeshu_d3d11_create_input_layout_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d || !p->elements_ptr || !p->bytecode_ptr ||
                    p->num_elements == 0 || p->bytecode_length == 0) return E_INVALIDARG;
                const umeshu_d3d11_input_element_desc_t* in = nullptr;
                const void* bc = nullptr;
                if (!umeshu::guest::decodeGuestArrayConst(bridge_ctx, p->elements_ptr, p->num_elements, &in) ||
                    !umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc)) {
                    return E_INVALIDARG;
                }
                std::vector<UMESHU_D3D11_INPUT_ELEMENT_DESC> elems(p->num_elements);
                for (uint32_t i = 0; i < p->num_elements; i++) {
                    if (!umeshu::guest::hasNulTerminator(in[i].semantic_name, sizeof(in[i].semantic_name))) return E_INVALIDARG;
                    elems[i].SemanticName = in[i].semantic_name;
                    elems[i].SemanticIndex = in[i].semantic_index;
                    elems[i].Format = in[i].format;
                    elems[i].InputSlot = in[i].input_slot;
                    elems[i].AlignedByteOffset = in[i].aligned_byte_offset;
                    elems[i].InputSlotClass = in[i].input_slot_class;
                    elems[i].InstanceDataStepRate = in[i].instance_data_step_rate;
                }
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UmeshuID3D11InputLayout* layout = nullptr;
                HRESULT hr = dev->lpVtbl->CreateInputLayout(
                    dev, elems.data(), p->num_elements,
                    bc, static_cast<SIZE_T>(p->bytecode_length), &layout);
                if (FAILED(hr) || !layout) {
                    logDxmtError(
                        "CreateInputLayout failed: op=0x%x elems=%u bc_len=%llu hr=0x%08x",
                        opcode, p->num_elements, static_cast<unsigned long long>(p->bytecode_length),
                        static_cast<uint32_t>(hr));
                    return hr;
                }
                p->out_layout = handles.insert(UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT, layout, releaseComObject);
                return p->out_layout ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RASTER_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_raster_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_RASTERIZER_DESC desc{
                    p->desc.fill_mode, p->desc.cull_mode, static_cast<BOOL>(p->desc.front_counter_clockwise),
                    p->desc.depth_bias, p->desc.depth_bias_clamp, p->desc.slope_scaled_depth_bias,
                    static_cast<BOOL>(p->desc.depth_clip_enable), static_cast<BOOL>(p->desc.scissor_enable),
                    static_cast<BOOL>(p->desc.multisample_enable), static_cast<BOOL>(p->desc.antialiased_line_enable)
                };
                UmeshuID3D11RasterizerState* st = nullptr;
                HRESULT hr = dev->lpVtbl->CreateRasterizerState(dev, &desc, &st);
                if (FAILED(hr) || !st) return hr;
                p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D11_RASTER_STATE, st, releaseComObject);
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BLEND_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_blend_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_BLEND_DESC desc{};
                desc.AlphaToCoverageEnable = static_cast<BOOL>(p->desc.alpha_to_coverage_enable);
                desc.IndependentBlendEnable = static_cast<BOOL>(p->desc.independent_blend_enable);
                for (int i = 0; i < 8; i++) {
                    desc.RenderTarget[i].BlendEnable = static_cast<BOOL>(p->desc.render_target[i].blend_enable);
                    desc.RenderTarget[i].SrcBlend = p->desc.render_target[i].src_blend;
                    desc.RenderTarget[i].DestBlend = p->desc.render_target[i].dest_blend;
                    desc.RenderTarget[i].BlendOp = p->desc.render_target[i].blend_op;
                    desc.RenderTarget[i].SrcBlendAlpha = p->desc.render_target[i].src_blend_alpha;
                    desc.RenderTarget[i].DestBlendAlpha = p->desc.render_target[i].dest_blend_alpha;
                    desc.RenderTarget[i].BlendOpAlpha = p->desc.render_target[i].blend_op_alpha;
                    desc.RenderTarget[i].RenderTargetWriteMask = static_cast<UINT8>(p->desc.render_target[i].render_target_write_mask);
                }
                UmeshuID3D11BlendState* st = nullptr;
                HRESULT hr = dev->lpVtbl->CreateBlendState(dev, &desc, &st);
                if (FAILED(hr) || !st) return hr;
                p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D11_BLEND_STATE, st, releaseComObject);
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEPTH_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_depth_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_DEPTH_STENCIL_DESC desc{};
                desc.DepthEnable = static_cast<BOOL>(p->desc.depth_enable);
                desc.DepthWriteMask = p->desc.depth_write_mask;
                desc.DepthFunc = p->desc.depth_func;
                desc.StencilEnable = static_cast<BOOL>(p->desc.stencil_enable);
                desc.StencilReadMask = static_cast<UINT8>(p->desc.stencil_read_mask);
                desc.StencilWriteMask = static_cast<UINT8>(p->desc.stencil_write_mask);
                desc.FrontFace = {p->desc.front_face.stencil_fail_op, p->desc.front_face.stencil_depth_fail_op,
                                  p->desc.front_face.stencil_pass_op, p->desc.front_face.stencil_func};
                desc.BackFace  = {p->desc.back_face.stencil_fail_op, p->desc.back_face.stencil_depth_fail_op,
                                  p->desc.back_face.stencil_pass_op, p->desc.back_face.stencil_func};
                UmeshuID3D11DepthStencilState* st = nullptr;
                HRESULT hr = dev->lpVtbl->CreateDepthStencilState(dev, &desc, &st);
                if (FAILED(hr) || !st) return hr;
                p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D11_DEPTH_STATE, st, releaseComObject);
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_sampler_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_SAMPLER_DESC desc{};
                desc.Filter = p->desc.filter;
                desc.AddressU = p->desc.address_u;
                desc.AddressV = p->desc.address_v;
                desc.AddressW = p->desc.address_w;
                desc.MipLODBias = p->desc.mip_lod_bias;
                desc.MaxAnisotropy = p->desc.max_anisotropy;
                desc.ComparisonFunc = p->desc.comparison_func;
                std::memcpy(desc.BorderColor, p->desc.border_color, sizeof(desc.BorderColor));
                desc.MinLOD = p->desc.min_lod;
                desc.MaxLOD = p->desc.max_lod;
                UmeshuID3D11SamplerState* st = nullptr;
                HRESULT hr = dev->lpVtbl->CreateSamplerState(dev, &desc, &st);
                if (FAILED(hr) || !st) return hr;
                p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE, st, releaseComObject);
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_QUERY: {
                auto* p = static_cast<umeshu_d3d11_create_query_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D11_DEVICE);
                if (!d) return E_INVALIDARG;
                auto* dev = static_cast<UmeshuID3D11Device*>(d->ptr);
                UMESHU_D3D11_QUERY_DESC desc{ p->desc.query_type, p->desc.misc_flags };
                UmeshuID3D11Query* q = nullptr;
                HRESULT hr = dev->lpVtbl->CreateQuery(dev, &desc, &q);
                if (FAILED(hr) || !q) return hr;
                p->out_query = handles.insert(UMESHU_DXMT_KIND_D3D11_QUERY, q, releaseComObject);
                return p->out_query ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO: {
                auto* p = static_cast<umeshu_d3d11_resource_info_params_t*>(raw_params);
                auto r = handles.lookup(p->resource);
                if (!r) return E_INVALIDARG;
                p->resource_kind = r->kind;
                if (r->kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
                    auto* b = static_cast<UmeshuID3D11Buffer*>(r->ptr);
                    UMESHU_D3D11_BUFFER_DESC bd{};
                    b->lpVtbl->GetDesc(b, &bd);
                    p->buffer_desc = {bd.ByteWidth, bd.Usage, bd.BindFlags, bd.CPUAccessFlags, bd.MiscFlags, bd.StructureByteStride};
                    p->mapped_byte_size = bd.ByteWidth;
                    return S_OK;
                }
                if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                    auto* t = static_cast<UmeshuID3D11Texture2D*>(r->ptr);
                    UMESHU_D3D11_TEXTURE2D_DESC td{};
                    t->lpVtbl->GetDesc(t, &td);
                    p->texture2d_desc = {td.Width, td.Height, td.MipLevels, td.ArraySize, td.Format,
                                         {td.SampleDesc.Count, td.SampleDesc.Quality},
                                         td.Usage, td.BindFlags, td.CPUAccessFlags, td.MiscFlags};
                    p->mapped_byte_size = static_cast<uint32_t>(computeSubresourceBytes(r.get(), 0, 0, 0));
                    return S_OK;
                }
                return E_INVALIDARG;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_rtv_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto rtv = handles.lookup(p->rtv, UMESHU_DXMT_KIND_D3D11_RTV);
                if (!c || !rtv) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->ClearRenderTargetView(ctx, static_cast<UmeshuID3D11RenderTargetView*>(rtv->ptr), p->color);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_DSV: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_dsv_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto dsv = handles.lookup(p->dsv, UMESHU_DXMT_KIND_D3D11_DSV);
                if (!c || !dsv) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->ClearDepthStencilView(ctx, static_cast<UmeshuID3D11DepthStencilView*>(dsv->ptr),
                                                   p->clear_flags, p->depth, static_cast<UINT8>(p->stencil));
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto obj = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->IASetInputLayout(ctx, obj ? static_cast<UmeshuID3D11InputLayout*>(obj->ptr) : nullptr);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS: {
                auto* p = static_cast<umeshu_d3d11_ctx_ia_set_vb_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->num_buffers, 16u);
                std::shared_ptr<BackendObject> refs[16];
                UmeshuID3D11Buffer* ptrs[16]{};
                for (uint32_t i = 0; i < n; i++) {
                    if (p->buffers[i]) {
                        refs[i] = handles.lookup(p->buffers[i], UMESHU_DXMT_KIND_D3D11_BUFFER);
                        ptrs[i] = refs[i] ? static_cast<UmeshuID3D11Buffer*>(refs[i]->ptr) : nullptr;
                    }
                }
                ctx->lpVtbl->IASetVertexBuffers(ctx, p->start_slot, n, ptrs, p->strides, p->offsets);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INDEX_BUFFER: {
                auto* p = static_cast<umeshu_d3d11_ctx_ia_set_ib_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto b = p->buffer ? handles.lookup(p->buffer, UMESHU_DXMT_KIND_D3D11_BUFFER) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->IASetIndexBuffer(ctx, b ? static_cast<UmeshuID3D11Buffer*>(b->ptr) : nullptr, p->format, p->offset);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_TOPOLOGY: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_u32_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->IASetPrimitiveTopology(ctx, p->value);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SHADER: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->VSSetShader(ctx, sh ? static_cast<UmeshuID3D11VertexShader*>(sh->ptr) : nullptr, nullptr, 0);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SHADER: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->PSSetShader(ctx, sh ? static_cast<UmeshuID3D11PixelShader*>(sh->ptr) : nullptr, nullptr, 0);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SAMPLERS: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_slots_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->count, 16u);
                std::shared_ptr<BackendObject> refs[16];
                void* ptrs[16]{};
                for (uint32_t i = 0; i < n; i++) {
                    if (p->handles[i]) {
                        refs[i] = handles.lookup(p->handles[i]);
                        ptrs[i] = refs[i] ? refs[i]->ptr : nullptr;
                    }
                }
                if (opcode == UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS)
                    ctx->lpVtbl->VSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs));
                else if (opcode == UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS)
                    ctx->lpVtbl->PSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs));
                else if (opcode == UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS) {
                    syncMirrorsForSrvs(ctx, kStagePS, p->start_slot, ptrs, n);
                    ctx->lpVtbl->PSSetShaderResources(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11ShaderResourceView* const*>(ptrs));
                }
                else
                    ctx->lpVtbl->PSSetSamplers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11SamplerState* const*>(ptrs));
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_STATE: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto st = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_RASTER_STATE) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->RSSetState(ctx, st ? static_cast<UmeshuID3D11RasterizerState*>(st->ptr) : nullptr);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_VIEWPORTS: {
                auto* p = static_cast<umeshu_d3d11_ctx_rs_set_viewports_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->num_viewports, 16u);
                UMESHU_D3D11_VIEWPORT vps[16]{};
                for (uint32_t i = 0; i < n; i++) {
                    vps[i] = {p->viewports[i].top_left_x, p->viewports[i].top_left_y,
                              p->viewports[i].width, p->viewports[i].height,
                              p->viewports[i].min_depth, p->viewports[i].max_depth};
                }
                ctx->lpVtbl->RSSetViewports(ctx, n, vps);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS: {
                auto* p = static_cast<umeshu_d3d11_ctx_rs_set_scissors_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->num_rects, 16u);
                RECT rects[16]{};
                for (uint32_t i = 0; i < n; i++) {
                    rects[i] = {p->rects[i].left, p->rects[i].top, p->rects[i].right, p->rects[i].bottom};
                }
                ctx->lpVtbl->RSSetScissorRects(ctx, n, rects);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RENDER_TARGETS: {
                auto* p = static_cast<umeshu_d3d11_ctx_om_set_rtvs_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->num_views, 8u);
                std::shared_ptr<BackendObject> refs[8];
                UmeshuID3D11RenderTargetView* rtvs[8]{};
                for (uint32_t i = 0; i < n; i++) {
                    if (p->rtvs[i]) {
                        refs[i] = handles.lookup(p->rtvs[i], UMESHU_DXMT_KIND_D3D11_RTV);
                        rtvs[i] = refs[i] ? static_cast<UmeshuID3D11RenderTargetView*>(refs[i]->ptr) : nullptr;
                    }
                }
                auto dsv = p->dsv ? handles.lookup(p->dsv, UMESHU_DXMT_KIND_D3D11_DSV) : nullptr;
                ctx->lpVtbl->OMSetRenderTargets(ctx, n, rtvs, dsv ? static_cast<UmeshuID3D11DepthStencilView*>(dsv->ptr) : nullptr);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_BLEND_STATE: {
                auto* p = static_cast<umeshu_d3d11_ctx_om_set_blend_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto st = p->blend_state ? handles.lookup(p->blend_state, UMESHU_DXMT_KIND_D3D11_BLEND_STATE) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->OMSetBlendState(ctx, st ? static_cast<UmeshuID3D11BlendState*>(st->ptr) : nullptr, p->blend_factor, p->sample_mask);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_DEPTH_STATE: {
                auto* p = static_cast<umeshu_d3d11_ctx_om_set_depth_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto st = p->depth_state ? handles.lookup(p->depth_state, UMESHU_DXMT_KIND_D3D11_DEPTH_STATE) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->OMSetDepthStencilState(ctx, st ? static_cast<UmeshuID3D11DepthStencilState*>(st->ptr) : nullptr, p->stencil_ref);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DRAW: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncBoundMirrors(ctx);
                ctx->lpVtbl->Draw(ctx, p->count, p->start_location);
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncBoundMirrors(ctx);
                ctx->lpVtbl->DrawIndexed(ctx, p->count, p->start_location, p->base_vertex_location);
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_SURFACE_MAP:
            case UMESHU_DXMT_OP_D3D11_CTX_MAP: {
                auto* p = static_cast<umeshu_d3d11_ctx_map_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto r = handles.lookup(p->resource);
                if (!c || !r) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                auto* res = static_cast<UmeshuID3D11Resource*>(r->ptr);

                UMESHU_D3D11_MAPPED_SUBRESOURCE mapped{};
                const bool is_surface = opcode == UMESHU_DXMT_OP_DXGI_SURFACE_MAP;
                std::unique_ptr<UmeshuIDXGISurface, decltype(&releaseComObject)> surface(nullptr, releaseComObject);
                if (is_surface) {
                    if (r->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE2D || p->subresource) return E_INVALIDARG;
                    surface = queryCom<UmeshuIDXGISurface>(r->ptr, &UMESHU_IID_IDXGISurface);
                    if (!surface) return E_NOINTERFACE;
                    UMESHU_DXGI_MAPPED_RECT rect{};
                    HRESULT hr = surface->lpVtbl->Map(surface.get(), &rect, p->map_flags);
                    if (FAILED(hr)) return hr;
                    if (rect.Pitch <= 0 || !rect.pBits) {
                        surface->lpVtbl->Unmap(surface.get());
                        return DXGI_ERROR_UNSUPPORTED;
                    }
                    mapped.pData = rect.pBits;
                    mapped.RowPitch = rect.Pitch;
                } else {
                    HRESULT hr = ctx->lpVtbl->Map(ctx, res, p->subresource, p->map_type, p->map_flags, &mapped);
                    if (FAILED(hr)) return hr;
                }

                uint64_t byte_size = computeSubresourceBytes(r.get(), p->subresource, mapped.RowPitch, mapped.DepthPitch);
                p->required_bytes = byte_size;
                p->row_pitch = mapped.RowPitch;
                p->depth_pitch = mapped.DepthPitch;

                uint64_t direct_guest = 0;
                const bool fits_32bit = !p->force_bounce &&
                                        umeshu::guest::encodeHostSpan32(bridge_ctx, mapped.pData, byte_size, &direct_guest);
                if (fits_32bit) {
                    p->direct_ptr = direct_guest;
                    p->used_bounce = 0;
                    {
                        ActiveDxmtMap am{};
                        am.owner_ref = r;
                        am.mapped_va = mapped.pData;
                        am.byte_size = byte_size;
                        am.instance_id = bridge_ctx.layout.instance_id;
                        am.generation = bridge_ctx.layout.generation;
                        am.map_type = p->map_type;
                        am.row_pitch = mapped.RowPitch;
                        am.used_bounce = false;
                        am.has_live_owner = bridge_ctx.has_live_owner;
                        std::lock_guard<std::mutex> lock(m_map_mutex);
                        m_active_maps[mapKey(ctx, res, p->subresource)] = std::move(am);
                    }
                    if (p->map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE) {
                        m_diag.no_overwrite_maps.fetch_add(1, std::memory_order_relaxed);
                    } else if (p->map_type == UMESHU_D3D11_MAP_WRITE_DISCARD) {
                        m_diag.discard_maps.fetch_add(1, std::memory_order_relaxed);
                    }
                    m_counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                    return S_OK;
                }

                if (p->bounce_ptr == 0 || p->bounce_capacity < byte_size) {
                    if (surface) surface->lpVtbl->Unmap(surface.get());
                    else ctx->lpVtbl->Unmap(ctx, res, p->subresource);
                    p->direct_ptr = 0;
                    p->used_bounce = 1;
                    return E_OUTOFMEMORY;
                }

                void* guest_dst = nullptr;
                if (!umeshu::guest::decodeGuestSpan(bridge_ctx, p->bounce_ptr, p->bounce_capacity, true, &guest_dst)) {
                    if (surface) surface->lpVtbl->Unmap(surface.get());
                    else ctx->lpVtbl->Unmap(ctx, res, p->subresource);
                    p->direct_ptr = 0;
                    p->used_bounce = 1;
                    return E_INVALIDARG;
                }
                const uint64_t shadow_tag = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(guest_dst));
                if (isReadMap(p->map_type)) {
                    if (byte_size > 0 && mapped.pData) {
                        std::memcpy(guest_dst, mapped.pData, static_cast<size_t>(byte_size));
                        m_diag.map_memcpy_bytes.fetch_add(byte_size, std::memory_order_relaxed);
                    }
                    if (m_bounce_shadows->entry_count.load(std::memory_order_acquire) != 0) {
                        std::lock_guard<std::mutex> slock(m_bounce_shadows->mutex);
                        m_bounce_shadows->claimBouncePtrLocked(res, p->subresource, shadow_tag);
                    }
                } else if (p->map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE ||
                           p->map_type == UMESHU_D3D11_MAP_WRITE) {
                    if (byte_size > 0) {
                        std::lock_guard<std::mutex> slock(m_bounce_shadows->mutex);
                        m_bounce_shadows->claimBouncePtrLocked(res, p->subresource, shadow_tag);
                        auto* shadow = m_bounce_shadows->findLocked(res, p->subresource);
                        if (shadow && shadow->data.size() == byte_size) {
                            shadow->row_pitch = mapped.RowPitch;
                            if (shadow->last_bounce_ptr != shadow_tag) {
                                std::memcpy(guest_dst, shadow->data.data(), static_cast<size_t>(byte_size));
                                shadow->last_bounce_ptr = shadow_tag;
                                m_diag.map_memcpy_bytes.fetch_add(byte_size, std::memory_order_relaxed);
                            }
                        } else if (mapped.pData) {
                            std::memcpy(guest_dst, mapped.pData, static_cast<size_t>(byte_size));
                            m_diag.map_memcpy_bytes.fetch_add(byte_size, std::memory_order_relaxed);
                            if (byte_size <= kMaxBounceShadowBytes) {
                                m_bounce_shadows->storeLocked(
                                    res, p->subresource, guest_dst, static_cast<size_t>(byte_size),
                                    shadow_tag, mapped.RowPitch);
                            }
                        }
                    }
                } else if (p->map_type == UMESHU_D3D11_MAP_WRITE_DISCARD) {
                    std::lock_guard<std::mutex> slock(m_bounce_shadows->mutex);
                    m_bounce_shadows->clearSubresourceLocked(res, p->subresource);
                    m_bounce_shadows->claimBouncePtrLocked(res, p->subresource, shadow_tag);
                }

                if (p->map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE) {
                    m_diag.no_overwrite_maps.fetch_add(1, std::memory_order_relaxed);
                } else if (p->map_type == UMESHU_D3D11_MAP_WRITE_DISCARD) {
                    m_diag.discard_maps.fetch_add(1, std::memory_order_relaxed);
                }

                p->direct_ptr = 0;
                p->used_bounce = 1;
                {
                    ActiveDxmtMap am{};
                    am.owner_ref = r;
                    am.mapped_va = mapped.pData;
                    am.bounce_host = guest_dst;
                    am.bounce_ptr = p->bounce_ptr;
                    am.byte_size = byte_size;
                    am.instance_id = bridge_ctx.layout.instance_id;
                    am.generation = bridge_ctx.layout.generation;
                    am.map_type = p->map_type;
                    am.row_pitch = mapped.RowPitch;
                    am.used_bounce = true;
                    am.has_live_owner = bridge_ctx.has_live_owner;
                    std::lock_guard<std::mutex> lock(m_map_mutex);
                    m_active_maps[mapKey(ctx, res, p->subresource)] = std::move(am);
                }
                m_counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP:
            case UMESHU_DXMT_OP_D3D11_CTX_UNMAP: {
                auto* p = static_cast<umeshu_d3d11_ctx_unmap_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto r = handles.lookup(p->resource);
                if (!c || !r) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                auto* res = static_cast<UmeshuID3D11Resource*>(r->ptr);
                std::unique_ptr<UmeshuIDXGISurface, decltype(&releaseComObject)> surface(nullptr, releaseComObject);
                if (opcode == UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP) {
                    if (r->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE2D || p->subresource) return E_INVALIDARG;
                    surface = queryCom<UmeshuIDXGISurface>(r->ptr, &UMESHU_IID_IDXGISurface);
                    if (!surface) return E_NOINTERFACE;
                }
                ActiveDxmtMap am{};
                bool found = false;
                {
                    std::lock_guard<std::mutex> lock(m_map_mutex);
                    auto it = m_active_maps.find(mapKey(ctx, res, p->subresource));
                    if (it != m_active_maps.end()) {
                        am = std::move(it->second);
                        found = true;
                        m_active_maps.erase(it);
                    }
                }
                const bool stale = found && !umeshu::guest::checkLiveInstance(
                    bridge_ctx, am.instance_id, am.generation, am.has_live_owner);
                if (found && !stale && am.used_bounce && isWriteMap(am.map_type) &&
                    am.bounce_host && am.mapped_va && am.byte_size > 0) {
                    const auto* guest_src = static_cast<const uint8_t*>(am.bounce_host);
                    auto* dst_va = static_cast<uint8_t*>(am.mapped_va);
                    const size_t total = static_cast<size_t>(am.byte_size);
                    const uint64_t shadow_tag = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(am.bounce_host));
                    std::lock_guard<std::mutex> slock(m_bounce_shadows->mutex);
                    if (am.map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE ||
                        am.map_type == UMESHU_D3D11_MAP_WRITE) {
                        auto* shadow = m_bounce_shadows->findLocked(res, p->subresource);
                        if (shadow && shadow->data.size() == total) {
                            uint8_t* shadow_data = shadow->data.data();
                            constexpr size_t kChunk = 64u;
                            size_t pos = 0;
                            size_t copied_bytes = 0;
                            while (pos < total) {
                                const size_t chunk = std::min(kChunk, total - pos);
                                if (std::memcmp(guest_src + pos, shadow_data + pos, chunk) == 0) {
                                    pos += chunk;
                                    continue;
                                }
                                size_t span_start = pos;
                                while (span_start < pos + chunk &&
                                       guest_src[span_start] == shadow_data[span_start]) {
                                    span_start++;
                                }
                                size_t scan = pos + chunk;
                                while (scan < total) {
                                    const size_t next_chunk = std::min(kChunk, total - scan);
                                    if (std::memcmp(guest_src + scan, shadow_data + scan, next_chunk) == 0) {
                                        break;
                                    }
                                    scan += next_chunk;
                                }
                                size_t span_end = scan;
                                while (span_end > span_start &&
                                       guest_src[span_end - 1] == shadow_data[span_end - 1]) {
                                    span_end--;
                                }
                                if (span_end > span_start) {
                                    const size_t len = span_end - span_start;
                                    std::memcpy(dst_va + span_start, guest_src + span_start, len);
                                    std::memcpy(shadow_data + span_start, guest_src + span_start, len);
                                    copied_bytes += len;
                                }
                                pos = scan;
                            }
                            if (shadow->last_bounce_ptr != 0 && shadow->last_bounce_ptr != shadow_tag) {
                                m_bounce_shadows->releaseBounceOwnerLocked(shadow->last_bounce_ptr, res, p->subresource);
                            }
                            shadow->last_bounce_ptr = shadow_tag;
                            shadow->row_pitch = am.row_pitch;
                            m_bounce_shadows->claimBouncePtrLocked(res, p->subresource, shadow_tag);
                            if (copied_bytes > 0) {
                                m_diag.unmap_copy_bytes.fetch_add(copied_bytes, std::memory_order_relaxed);
                            }
                        } else {
                            std::memcpy(dst_va, guest_src, total);
                            m_diag.unmap_copy_bytes.fetch_add(total, std::memory_order_relaxed);
                            if (am.byte_size <= kMaxBounceShadowBytes) {
                                m_bounce_shadows->storeLocked(
                                    res, p->subresource, guest_src, total, shadow_tag, am.row_pitch);
                            } else {
                                m_bounce_shadows->clearSubresourceLocked(res, p->subresource);
                            }
                        }
                    } else {
                        std::memcpy(dst_va, guest_src, total);
                        m_diag.unmap_copy_bytes.fetch_add(total, std::memory_order_relaxed);
                        if (am.byte_size <= kMaxBounceShadowBytes) {
                            m_bounce_shadows->storeLocked(
                                res, p->subresource, guest_src, total, shadow_tag, am.row_pitch);
                        } else {
                            m_bounce_shadows->clearSubresourceLocked(res, p->subresource);
                        }
                    }
                }
                if (found && !stale && isWriteMap(am.map_type) && p->subresource == 0) {
                    if (auto st = m_shared->findSource(res)) {
                        if (st->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                            const void* cap_src = (am.used_bounce && am.bounce_host)
                                ? am.bounce_host
                                : am.mapped_va;
                            if (cap_src) {
                                captureFromCpuBuffer(st, cap_src, am.row_pitch);
                            }
                        }
                    }
                }
                if (surface) {
                    if (!found) return DXGI_ERROR_INVALID_CALL;
                    const HRESULT hr = surface->lpVtbl->Unmap(surface.get());
                    return stale ? E_INVALIDARG : hr;
                }
                ctx->lpVtbl->Unmap(ctx, res, p->subresource);
                return stale ? E_INVALIDARG : S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_UPDATE_SUBRESOURCE: {
                auto* p = static_cast<umeshu_d3d11_ctx_update_subresource_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto r = handles.lookup(p->dst_resource);
                if (!c || !r || !p->src_data_ptr) return E_INVALIDARG;
                uint64_t src_bytes = 0;
                const void* src_ptr = nullptr;
                if (!computeUpdateSubresourceSpan(r.get(), p, &src_bytes) ||
                    !umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->src_data_ptr, src_bytes, &src_ptr)) {
                    return E_INVALIDARG;
                }
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                UMESHU_D3D11_BOX box{p->dst_box.left, p->dst_box.top, p->dst_box.front,
                                     p->dst_box.right, p->dst_box.bottom, p->dst_box.back};
                m_bounce_shadows->eraseResource(r->ptr);
                ctx->lpVtbl->UpdateSubresource(
                    ctx, static_cast<UmeshuID3D11Resource*>(r->ptr), p->dst_subresource,
                    p->has_dst_box ? &box : nullptr, src_ptr, p->src_row_pitch, p->src_depth_pitch);
                if (p->dst_subresource == 0 && !p->has_dst_box) {
                    if (auto st = m_shared->findSource(r->ptr)) {
                        captureFromCpuBuffer(st, src_ptr, p->src_row_pitch);
                    }
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_COPY_RESOURCE: {
                auto* p = static_cast<umeshu_d3d11_ctx_copy_resource_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto dst = handles.lookup(p->dst_resource);
                auto src = handles.lookup(p->src_resource);
                if (!c || !dst || !src) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                m_bounce_shadows->eraseResource(dst->ptr);
                if (auto mirror = m_shared->findMirrorByRes(src->ptr)) {
                    if (ctx->lpVtbl->GetType(ctx) == 0) {
                        syncMirrorIfNeeded(ctx, mirror);
                    } else {
                        m_shared->recordDeferredMirror(ctx, mirror);
                    }
                }
                auto dst_shared = m_shared->findSource(dst->ptr);
                bool captured_before = false;
                if (dst_shared && src->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                    captured_before = tryCaptureFromStaging(ctx, src.get(), 0, dst_shared);
                }
                ctx->lpVtbl->CopyResource(ctx, static_cast<UmeshuID3D11Resource*>(dst->ptr),
                                          static_cast<UmeshuID3D11Resource*>(src->ptr));
                if (dst_shared && !captured_before) {
                    captureFromSourceGpuReadback(ctx, dst_shared);
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION: {
                auto* p = static_cast<umeshu_d3d11_ctx_copy_region_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto dst = handles.lookup(p->dst_resource);
                auto src = handles.lookup(p->src_resource);
                if (!c || !dst || !src) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                m_bounce_shadows->eraseResource(dst->ptr);
                if (auto mirror = m_shared->findMirrorByRes(src->ptr)) {
                    if (ctx->lpVtbl->GetType(ctx) == 0) {
                        syncMirrorIfNeeded(ctx, mirror);
                    } else {
                        m_shared->recordDeferredMirror(ctx, mirror);
                    }
                }
                auto dst_shared = (p->dst_subresource == 0) ? m_shared->findSource(dst->ptr) : nullptr;
                bool captured_before = false;
                if (dst_shared && !p->has_src_box && p->dst_x == 0 && p->dst_y == 0 &&
                    src->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
                    captured_before = tryCaptureFromStaging(ctx, src.get(), p->src_subresource, dst_shared);
                }
                UMESHU_D3D11_BOX box{p->src_box.left, p->src_box.top, p->src_box.front,
                                     p->src_box.right, p->src_box.bottom, p->src_box.back};
                ctx->lpVtbl->CopySubresourceRegion(
                    ctx, static_cast<UmeshuID3D11Resource*>(dst->ptr), p->dst_subresource,
                    p->dst_x, p->dst_y, p->dst_z,
                    static_cast<UmeshuID3D11Resource*>(src->ptr), p->src_subresource,
                    p->has_src_box ? &box : nullptr);
                if (dst_shared && !captured_before) {
                    captureFromSourceGpuReadback(ctx, dst_shared);
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_BEGIN: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto q = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_QUERY);
                if (!c || !q) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->Begin(ctx, static_cast<UmeshuID3D11Query*>(q->ptr));
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_END: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto q = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_QUERY);
                if (!c || !q) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->End(ctx, static_cast<UmeshuID3D11Query*>(q->ptr));
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_GET_DATA: {
                auto* p = static_cast<umeshu_d3d11_ctx_get_data_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto q = handles.lookup(p->async_obj, UMESHU_DXMT_KIND_D3D11_QUERY);
                if (!c || !q) return E_INVALIDARG;
                void* dst = nullptr;
                if (p->data_size > 0) {
                    if (!p->data_ptr ||
                        !umeshu::guest::decodeGuestSpan(bridge_ctx, p->data_ptr, p->data_size, true, &dst)) {
                        return E_INVALIDARG;
                    }
                }
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                return ctx->lpVtbl->GetData(
                    ctx, static_cast<UmeshuID3D11Query*>(q->ptr), dst, p->data_size, p->get_data_flags);
            }

            case UMESHU_DXMT_OP_D3D11_CTX_FLUSH: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->Flush(ctx);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_STATE: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                m_shared->clearBoundMirrors(ctx);
                ctx->lpVtbl->ClearState(ctx);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_FINISH_CMDLIST: {
                auto* p = static_cast<umeshu_d3d11_ctx_finish_cmdlist_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                UmeshuID3D11CommandList* cl = nullptr;
                HRESULT hr = ctx->lpVtbl->FinishCommandList(ctx, p->restore_deferred_context_state ? TRUE : FALSE, &cl);
                if (FAILED(hr) || !cl) return hr;
                m_shared->finishCommandListMirrors(ctx, cl, p->restore_deferred_context_state != 0);
                p->out_command_list = handles.insert(
                    UMESHU_DXMT_KIND_D3D11_COMMAND_LIST, cl, makeCommandListDeleter());
                if (!p->out_command_list) {
                    m_shared->unregisterCommandList(cl);
                    releaseComObject(cl);
                    return E_OUTOFMEMORY;
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_EXECUTE_CMDLIST: {
                auto* p = static_cast<umeshu_d3d11_ctx_execute_cmdlist_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto cl = handles.lookup(p->command_list, UMESHU_DXMT_KIND_D3D11_COMMAND_LIST);
                if (!c || !cl) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncCommandListMirrors(ctx, cl->ptr);
                ctx->lpVtbl->ExecuteCommandList(ctx, static_cast<UmeshuID3D11CommandList*>(cl->ptr),
                                                p->restore_context_state ? TRUE : FALSE);
                if (!p->restore_context_state) {
                    m_shared->clearBoundMirrors(ctx);
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_instanced_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncBoundMirrors(ctx);
                ctx->lpVtbl->DrawInstanced(ctx, p->count_per_instance, p->instance_count,
                                           p->start_location, p->start_instance_location);
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_instanced_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncBoundMirrors(ctx);
                ctx->lpVtbl->DrawIndexedInstanced(ctx, p->count_per_instance, p->instance_count,
                                                  p->start_location, p->base_vertex_location,
                                                  p->start_instance_location);
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER:
            case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER:
            case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER:
            case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SHADER: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto sh = p->object ? handles.lookup(p->object) : nullptr;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                void* ptr = sh ? sh->ptr : nullptr;
                if (opcode == UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER)
                    ctx->lpVtbl->GSSetShader(ctx, ptr, nullptr, 0);
                else if (opcode == UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER)
                    ctx->lpVtbl->HSSetShader(ctx, ptr, nullptr, 0);
                else if (opcode == UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER)
                    ctx->lpVtbl->DSSetShader(ctx, ptr, nullptr, 0);
                else
                    ctx->lpVtbl->CSSetShader(ctx, ptr, nullptr, 0);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS:
            case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS:
            case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS:
            case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS:
            case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS:
            case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS:
            case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_slots_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->count, 16u);
                std::shared_ptr<BackendObject> refs[16];
                void* ptrs[16]{};
                for (uint32_t i = 0; i < n; i++) {
                    if (p->handles[i]) {
                        refs[i] = handles.lookup(p->handles[i]);
                        ptrs[i] = refs[i] ? refs[i]->ptr : nullptr;
                    }
                }
                switch (opcode) {
                    case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS:
                        syncMirrorsForSrvs(ctx, kStageVS, p->start_slot, ptrs, n);
                        ctx->lpVtbl->VSSetShaderResources(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS:
                        ctx->lpVtbl->VSSetSamplers(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS:
                        ctx->lpVtbl->GSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs)); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS:
                        syncMirrorsForSrvs(ctx, kStageGS, p->start_slot, ptrs, n);
                        ctx->lpVtbl->GSSetShaderResources(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS:
                        ctx->lpVtbl->GSSetSamplers(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS:
                        ctx->lpVtbl->HSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs)); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS:
                        syncMirrorsForSrvs(ctx, kStageHS, p->start_slot, ptrs, n);
                        ctx->lpVtbl->HSSetShaderResources(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS:
                        ctx->lpVtbl->HSSetSamplers(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS:
                        ctx->lpVtbl->DSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs)); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS:
                        syncMirrorsForSrvs(ctx, kStageDS, p->start_slot, ptrs, n);
                        ctx->lpVtbl->DSSetShaderResources(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS:
                        ctx->lpVtbl->DSSetSamplers(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS:
                        ctx->lpVtbl->CSSetConstantBuffers(ctx, p->start_slot, n, reinterpret_cast<UmeshuID3D11Buffer* const*>(ptrs)); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS:
                        syncMirrorsForSrvs(ctx, kStageCS, p->start_slot, ptrs, n);
                        ctx->lpVtbl->CSSetShaderResources(ctx, p->start_slot, n, ptrs); break;
                    case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS:
                        ctx->lpVtbl->CSSetSamplers(ctx, p->start_slot, n, ptrs); break;
                    default: break;
                }
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_UAVS: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_uavs_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                const uint32_t n = std::min(p->count, 8u);
                std::shared_ptr<BackendObject> refs[8];
                void* ptrs[8]{};
                for (uint32_t i = 0; i < n; i++) {
                    if (p->handles[i]) {
                        refs[i] = handles.lookup(p->handles[i], UMESHU_DXMT_KIND_D3D11_UAV);
                        ptrs[i] = refs[i] ? refs[i]->ptr : nullptr;
                    }
                }
                ctx->lpVtbl->CSSetUnorderedAccessViews(ctx, p->start_slot, n, ptrs, p->initial_counts);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS: {
                auto* p = static_cast<umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                std::shared_ptr<BackendObject> rtv_refs[8], uav_refs[8];
                UmeshuID3D11RenderTargetView* rtvs[8]{};
                void* uavs[8]{};
                if (p->num_rtvs != 0xFFFFFFFFu) {
                    const uint32_t n = std::min(p->num_rtvs, 8u);
                    for (uint32_t i = 0; i < n; i++) {
                        if (p->rtvs[i]) {
                            rtv_refs[i] = handles.lookup(p->rtvs[i], UMESHU_DXMT_KIND_D3D11_RTV);
                            rtvs[i] = rtv_refs[i] ? static_cast<UmeshuID3D11RenderTargetView*>(rtv_refs[i]->ptr) : nullptr;
                        }
                    }
                }
                if (p->num_uavs != 0xFFFFFFFFu) {
                    const uint32_t n = std::min(p->num_uavs, 8u);
                    for (uint32_t i = 0; i < n; i++) {
                        if (p->uavs[i]) {
                            uav_refs[i] = handles.lookup(p->uavs[i], UMESHU_DXMT_KIND_D3D11_UAV);
                            uavs[i] = uav_refs[i] ? uav_refs[i]->ptr : nullptr;
                        }
                    }
                }
                auto dsv = p->dsv ? handles.lookup(p->dsv, UMESHU_DXMT_KIND_D3D11_DSV) : nullptr;
                ctx->lpVtbl->OMSetRenderTargetsAndUnorderedAccessViews(
                    ctx, p->num_rtvs, (p->num_rtvs == 0xFFFFFFFFu) ? nullptr : rtvs,
                    dsv ? static_cast<UmeshuID3D11DepthStencilView*>(dsv->ptr) : nullptr,
                    p->uav_start_slot, p->num_uavs, (p->num_uavs == 0xFFFFFFFFu) ? nullptr : uavs,
                    (p->num_uavs == 0xFFFFFFFFu) ? nullptr : p->uav_initial_counts);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH: {
                auto* p = static_cast<umeshu_d3d11_ctx_dispatch_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                syncBoundMirrors(ctx);
                ctx->lpVtbl->Dispatch(ctx, p->group_x, p->group_y, p->group_z);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT:
            case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT:
            case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT: {
                auto* p = static_cast<umeshu_d3d11_ctx_indirect_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto b = handles.lookup(p->buffer, UMESHU_DXMT_KIND_D3D11_BUFFER);
                if (!c || !b) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                auto* buf = static_cast<UmeshuID3D11Buffer*>(b->ptr);
                syncBoundMirrors(ctx);
                if (opcode == UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT)
                    ctx->lpVtbl->DispatchIndirect(ctx, buf, p->aligned_byte_offset);
                else if (opcode == UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT)
                    ctx->lpVtbl->DrawInstancedIndirect(ctx, buf, p->aligned_byte_offset);
                else
                    ctx->lpVtbl->DrawIndexedInstancedIndirect(ctx, buf, p->aligned_byte_offset);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_GENERATE_MIPS: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto srv = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D11_SRV);
                if (!c || !srv) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->GenerateMips(ctx, static_cast<UmeshuID3D11ShaderResourceView*>(srv->ptr));
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_RESOLVE_SUBRESOURCE: {
                auto* p = static_cast<umeshu_d3d11_ctx_resolve_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto dst = handles.lookup(p->dst_resource);
                auto src = handles.lookup(p->src_resource);
                if (!c || !dst || !src) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->ResolveSubresource(
                    ctx, static_cast<UmeshuID3D11Resource*>(dst->ptr), p->dst_subresource,
                    static_cast<UmeshuID3D11Resource*>(src->ptr), p->src_subresource, p->format);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_UINT: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_uav_uint_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto u = handles.lookup(p->uav, UMESHU_DXMT_KIND_D3D11_UAV);
                if (!c || !u) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->ClearUnorderedAccessViewUint(ctx, u->ptr, p->values);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_FLOAT: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_rtv_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto u = handles.lookup(p->rtv, UMESHU_DXMT_KIND_D3D11_UAV);
                if (!c || !u) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->ClearUnorderedAccessViewFloat(ctx, u->ptr, p->color);
                return S_OK;
            }

            case UMESHU_DXMT_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD: {
                auto* p = static_cast<umeshu_d3d11_ctx_min_lod_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D11_CONTEXT);
                auto r = handles.lookup(p->resource);
                if (!c || !r) return E_INVALIDARG;
                auto* ctx = static_cast<UmeshuID3D11DeviceContext*>(c->ptr);
                ctx->lpVtbl->SetResourceMinLOD(ctx, static_cast<UmeshuID3D11Resource*>(r->ptr), p->min_lod);
                return S_OK;
            }

            default:
                return E_NOTIMPL;
        }
    }

private:
    static bool decodeInitialSubresources(
        const umeshu::guest::BridgeContext& bridge_ctx,
        uint32_t format,
        uint32_t width,
        uint32_t height,
        uint32_t depth,
        uint32_t mip_levels_in,
        uint32_t array_size,
        uint64_t initial_data_ptr,
        uint32_t initial_data_count,
        std::vector<UMESHU_D3D11_SUBRESOURCE_DATA>& out)
    {
        if (width == 0 || height == 0 || depth == 0 || array_size == 0 || initial_data_count == 0) {
            return false;
        }
        const uint32_t mips = mip_levels_in ? mip_levels_in
            : umeshu::guest::computeFullMipLevels(width, height, depth);
        uint64_t expected = 0;
        if (mips == 0 || !umeshu::guest::checkedMulU64(mips, array_size, &expected) ||
            expected != initial_data_count || initial_data_count > 65536u) {
            return false;
        }
        const umeshu_d3d11_subresource_data_t* in = nullptr;
        if (!umeshu::guest::decodeGuestArrayConst(bridge_ctx, initial_data_ptr, initial_data_count, &in)) {
            return false;
        }
        out.resize(initial_data_count);
        for (uint32_t i = 0; i < initial_data_count; ++i) {
            const uint32_t mip = i % mips;
            const uint32_t mw = (mip < 32u && (width >> mip) > 0u) ? (width >> mip) : 1u;
            const uint32_t mh = (mip < 32u && (height >> mip) > 0u) ? (height >> mip) : 1u;
            const uint32_t md = (mip < 32u && (depth >> mip) > 0u) ? (depth >> mip) : 1u;
            uint64_t sub_bytes = 0;
            const void* sys_mem_host = nullptr;
            if (!umeshu::guest::computeDxgiSubresourceUploadSpan(
                    format, mw, mh, md, in[i].sys_mem_pitch, in[i].sys_mem_slice_pitch, &sub_bytes) ||
                !umeshu::guest::decodeGuestSpanConst(bridge_ctx, in[i].sys_mem_ptr, sub_bytes, &sys_mem_host)) {
                return false;
            }
            out[i].pSysMem = sys_mem_host;
            out[i].SysMemPitch = in[i].sys_mem_pitch;
            out[i].SysMemSlicePitch = in[i].sys_mem_slice_pitch;
        }
        return true;
    }

    static bool computeUpdateSubresourceSpan(
        BackendObject* r,
        const umeshu_d3d11_ctx_update_subresource_params_t* p,
        uint64_t* out_bytes)
    {
        if (!r || !p || !out_bytes) return false;
        if (r->kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
            auto* b = static_cast<UmeshuID3D11Buffer*>(r->ptr);
            UMESHU_D3D11_BUFFER_DESC bd{};
            b->lpVtbl->GetDesc(b, &bd);
            if (p->has_dst_box) {
                if (p->dst_box.left >= p->dst_box.right || p->dst_box.right > bd.ByteWidth) return false;
                *out_bytes = static_cast<uint64_t>(p->dst_box.right - p->dst_box.left);
                return *out_bytes > 0u;
            }
            *out_bytes = bd.ByteWidth;
            return bd.ByteWidth > 0u;
        }
        uint32_t fmt = 0, w = 0, h = 1, d = 1, mips = 1;
        if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE1D) {
            auto* t = static_cast<UmeshuID3D11Texture1D*>(r->ptr);
            UMESHU_D3D11_TEXTURE1D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            fmt = td.Format; w = td.Width; mips = td.MipLevels ? td.MipLevels : 1u;
        } else if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
            auto* t = static_cast<UmeshuID3D11Texture2D*>(r->ptr);
            UMESHU_D3D11_TEXTURE2D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            fmt = td.Format; w = td.Width; h = td.Height; mips = td.MipLevels ? td.MipLevels : 1u;
        } else if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE3D) {
            auto* t = static_cast<UmeshuID3D11Texture3D*>(r->ptr);
            UMESHU_D3D11_TEXTURE3D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            fmt = td.Format; w = td.Width; h = td.Height; d = td.Depth; mips = td.MipLevels ? td.MipLevels : 1u;
        } else {
            return false;
        }
        const uint32_t mip = p->dst_subresource % mips;
        uint32_t mw = (mip < 32u && (w >> mip) > 0u) ? (w >> mip) : 1u;
        uint32_t mh = (mip < 32u && (h >> mip) > 0u) ? (h >> mip) : 1u;
        uint32_t md = (mip < 32u && (d >> mip) > 0u) ? (d >> mip) : 1u;
        if (p->has_dst_box) {
            if (p->dst_box.left >= p->dst_box.right || p->dst_box.right > mw ||
                p->dst_box.top >= p->dst_box.bottom || p->dst_box.bottom > mh ||
                p->dst_box.front >= p->dst_box.back || p->dst_box.back > md) {
                return false;
            }
            mw = p->dst_box.right - p->dst_box.left;
            mh = p->dst_box.bottom - p->dst_box.top;
            md = p->dst_box.back - p->dst_box.front;
        }
        return umeshu::guest::computeDxgiSubresourceUploadSpan(
            fmt, mw, mh, md, p->src_row_pitch, p->src_depth_pitch, out_bytes);
    }

    static void toNativeSwapChainDesc(const umeshu_dxgi_swapchain_desc_t& in, UMESHU_DXGI_SWAP_CHAIN_DESC& out) {
        out.BufferDesc.Width = in.buffer_desc.width;
        out.BufferDesc.Height = in.buffer_desc.height;
        out.BufferDesc.RefreshRate.Numerator = in.buffer_desc.refresh_rate.numerator;
        out.BufferDesc.RefreshRate.Denominator = in.buffer_desc.refresh_rate.denominator;
        out.BufferDesc.Format = in.buffer_desc.format;
        out.BufferDesc.ScanlineOrdering = in.buffer_desc.scanline_ordering;
        out.BufferDesc.Scaling = in.buffer_desc.scaling;
        out.SampleDesc.Count = in.sample_desc.count;
        out.SampleDesc.Quality = in.sample_desc.quality;
        out.BufferUsage = in.buffer_usage;
        out.BufferCount = in.buffer_count;
        out.OutputWindow = reinterpret_cast<HWND>(static_cast<uintptr_t>(in.output_window));
        out.Windowed = in.windowed ? TRUE : FALSE;
        out.SwapEffect = in.swap_effect;
        out.Flags = in.flags;
    }

    static void fromNativeSwapChainDesc(const UMESHU_DXGI_SWAP_CHAIN_DESC& in, umeshu_dxgi_swapchain_desc_t& out) {
        std::memset(&out, 0, sizeof(out));
        out.buffer_desc.width = in.BufferDesc.Width;
        out.buffer_desc.height = in.BufferDesc.Height;
        out.buffer_desc.refresh_rate.numerator = in.BufferDesc.RefreshRate.Numerator;
        out.buffer_desc.refresh_rate.denominator = in.BufferDesc.RefreshRate.Denominator;
        out.buffer_desc.format = in.BufferDesc.Format;
        out.buffer_desc.scanline_ordering = in.BufferDesc.ScanlineOrdering;
        out.buffer_desc.scaling = in.BufferDesc.Scaling;
        out.sample_desc.count = in.SampleDesc.Count;
        out.sample_desc.quality = in.SampleDesc.Quality;
        out.buffer_usage = in.BufferUsage;
        out.buffer_count = in.BufferCount;
        out.output_window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(in.OutputWindow));
        out.windowed = in.Windowed ? 1u : 0u;
        out.swap_effect = in.SwapEffect;
        out.flags = in.Flags;
    }

    static uint64_t computeSubresourceBytes(
        BackendObject* r, uint32_t subresource, uint32_t row_pitch, uint32_t depth_pitch)
    {
        if (r->kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
            auto* b = static_cast<UmeshuID3D11Buffer*>(r->ptr);
            UMESHU_D3D11_BUFFER_DESC bd{};
            b->lpVtbl->GetDesc(b, &bd);
            return bd.ByteWidth;
        }
        if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE1D) {
            auto* t = static_cast<UmeshuID3D11Texture1D*>(r->ptr);
            UMESHU_D3D11_TEXTURE1D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            const uint32_t mip_levels = td.MipLevels ? td.MipLevels : 1u;
            const uint32_t mip = subresource % mip_levels;
            const uint32_t w = (mip < 32u && (td.Width >> mip) > 0u) ? (td.Width >> mip) : 1u;
            return row_pitch > 0 ? row_pitch : (static_cast<uint64_t>(w) * formatBytesPerPixel(td.Format));
        }
        if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
            auto* t = static_cast<UmeshuID3D11Texture2D*>(r->ptr);
            UMESHU_D3D11_TEXTURE2D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            const uint32_t mip_levels = td.MipLevels ? td.MipLevels : 1u;
            const uint32_t mip = subresource % mip_levels;
            const uint32_t w = (mip < 32u && (td.Width >> mip) > 0u) ? (td.Width >> mip) : 1u;
            const uint32_t h = (mip < 32u && (td.Height >> mip) > 0u) ? (td.Height >> mip) : 1u;
            /* Planar 4:2:0 video formats (NV12=103, P010=104, P016=105) place UV immediately after Y. */
            if (isPlanar420Format(td.Format)) {
                const uint32_t plane_bpp = (td.Format == 103u) ? 1u : 2u;
                const uint64_t rp = row_pitch > 0 ? static_cast<uint64_t>(row_pitch) : (static_cast<uint64_t>(w) * plane_bpp);
                const uint64_t uv_rows = (static_cast<uint64_t>(h) + 1u) / 2u;
                const uint64_t planar_bytes = rp * (static_cast<uint64_t>(h) + uv_rows);
                return std::max<uint64_t>(depth_pitch, planar_bytes);
            }
            const uint32_t block_bytes = formatBlockBytes(td.Format);
            if (block_bytes > 0) {
                const uint64_t block_cols = (static_cast<uint64_t>(w) + 3u) / 4u;
                const uint64_t block_rows = (static_cast<uint64_t>(h) + 3u) / 4u;
                const uint64_t rp = row_pitch > 0 ? static_cast<uint64_t>(row_pitch) : (block_cols * block_bytes);
                if (depth_pitch > 0) return depth_pitch;
                return rp * block_rows;
            }
            const uint64_t rp = row_pitch > 0
                ? static_cast<uint64_t>(row_pitch)
                : (static_cast<uint64_t>(w) * formatBytesPerPixel(td.Format));
            if (depth_pitch > 0) return depth_pitch;
            return rp * h;
        }
        if (r->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE3D) {
            auto* t = static_cast<UmeshuID3D11Texture3D*>(r->ptr);
            UMESHU_D3D11_TEXTURE3D_DESC td{};
            t->lpVtbl->GetDesc(t, &td);
            const uint32_t mip_levels = td.MipLevels ? td.MipLevels : 1u;
            const uint32_t mip = subresource % mip_levels;
            const uint32_t w = (mip < 32u && (td.Width >> mip) > 0u) ? (td.Width >> mip) : 1u;
            const uint32_t h = (mip < 32u && (td.Height >> mip) > 0u) ? (td.Height >> mip) : 1u;
            const uint32_t d = (mip < 32u && (td.Depth >> mip) > 0u) ? (td.Depth >> mip) : 1u;
            if (depth_pitch > 0) return static_cast<uint64_t>(depth_pitch) * d;
            const uint32_t block_bytes = formatBlockBytes(td.Format);
            if (block_bytes > 0) {
                const uint64_t block_cols = (static_cast<uint64_t>(w) + 3u) / 4u;
                const uint64_t block_rows = (static_cast<uint64_t>(h) + 3u) / 4u;
                const uint64_t rp = row_pitch > 0 ? static_cast<uint64_t>(row_pitch) : (block_cols * block_bytes);
                return rp * block_rows * d;
            }
            const uint64_t rp = row_pitch > 0
                ? static_cast<uint64_t>(row_pitch)
                : (static_cast<uint64_t>(w) * formatBytesPerPixel(td.Format));
            return rp * h * d;
        }
        return depth_pitch > 0 ? depth_pitch : row_pitch;
    }

    std::function<void(void*)> makeResourceDeleter() {
        std::weak_ptr<SharedRegistry> weak = m_shared;
        std::weak_ptr<BounceShadowStore> weak_shadows = m_bounce_shadows;
        return [weak, weak_shadows](void* ptr) {
            if (auto shadows = weak_shadows.lock()) {
                shadows->eraseResource(ptr);
            }
            if (auto reg = weak.lock()) {
                reg->unregisterResource(ptr);
            }
            releaseComObject(ptr);
        };
    }

    std::function<void(void*)> makeSrvDeleter() {
        std::weak_ptr<SharedRegistry> weak = m_shared;
        return [weak](void* ptr) {
            if (auto reg = weak.lock()) {
                reg->unregisterSrv(ptr);
            }
            releaseComObject(ptr);
        };
    }

    std::function<void(void*)> makeContextDeleter() {
        std::weak_ptr<SharedRegistry> weak = m_shared;
        return [weak](void* ptr) {
            if (auto reg = weak.lock()) {
                reg->unregisterContext(ptr);
            }
            releaseComObject(ptr);
        };
    }

    std::function<void(void*)> makeCommandListDeleter() {
        std::weak_ptr<SharedRegistry> weak = m_shared;
        return [weak](void* ptr) {
            if (auto reg = weak.lock()) {
                reg->unregisterCommandList(ptr);
            }
            releaseComObject(ptr);
        };
    }

    void maybeLogPeriodicStats(uint64_t presents) {
        (void)presents;
    }

    void captureFromCpuBuffer(
        const std::shared_ptr<SharedTexState>& st,
        const void* src_ptr,
        uint32_t src_row_pitch,
        const char* src_kind = "cpu")
    {
        if (!st || !src_ptr || st->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE2D) return;
        const uint32_t rows = texture2dTotalRows(st->tex2d_desc.Format, st->tex2d_desc.Height);
        const uint32_t rp = src_row_pitch > 0
            ? src_row_pitch
            : (st->tex2d_desc.Width * (isPlanar420Format(st->tex2d_desc.Format)
                ? (st->tex2d_desc.Format == 103u ? 1u : 2u)
                : formatBytesPerPixel(st->tex2d_desc.Format)));
        const size_t total = static_cast<size_t>(rp) * rows;
        if (total == 0) return;
        const uint64_t next_seq = st->publishFrame(src_ptr, total, rp);
        m_diag.shared_captures.fetch_add(1, std::memory_order_relaxed);
        logDxmtSharedCapture(src_kind, next_seq, total, rp);
    }

    bool tryCaptureFromStaging(
        UmeshuID3D11DeviceContext* ctx,
        BackendObject* src_obj,
        uint32_t src_sub,
        const std::shared_ptr<SharedTexState>& st)
    {
        if (!ctx || !src_obj || !st || ctx->lpVtbl->GetType(ctx) != 0) return false;
        auto* src_tex = static_cast<UmeshuID3D11Texture2D*>(src_obj->ptr);
        UMESHU_D3D11_TEXTURE2D_DESC sd{};
        src_tex->lpVtbl->GetDesc(src_tex, &sd);

        /* Fast path: if this staging/dynamic subresource already has a fresh CPU
         * shadow from bounce-mapped Map/Unmap, copy from it directly and avoid a
         * synchronous GPU staging Map(READ) stall. */
        if (m_bounce_shadows->entry_count.load(std::memory_order_acquire) != 0) {
            const uint32_t mip_levels = sd.MipLevels ? sd.MipLevels : 1u;
            const uint32_t mip = src_sub % mip_levels;
            const uint32_t mip_w = (mip < 32u && (sd.Width >> mip) > 0u) ? (sd.Width >> mip) : 1u;
            const uint32_t mip_h = (mip < 32u && (sd.Height >> mip) > 0u) ? (sd.Height >> mip) : 1u;
            if (mip_w == st->tex2d_desc.Width && mip_h == st->tex2d_desc.Height) {
                std::lock_guard<std::mutex> slock(m_bounce_shadows->mutex);
                if (const auto* shadow = m_bounce_shadows->findLocked(src_obj->ptr, src_sub)) {
                    const uint32_t rp = shadow->row_pitch > 0
                        ? shadow->row_pitch
                        : (st->tex2d_desc.Width * (isPlanar420Format(st->tex2d_desc.Format)
                            ? (st->tex2d_desc.Format == 103u ? 1u : 2u)
                            : formatBytesPerPixel(st->tex2d_desc.Format)));
                    const uint32_t rows = texture2dTotalRows(st->tex2d_desc.Format, st->tex2d_desc.Height);
                    const size_t st_total = static_cast<size_t>(rp) * rows;
                    const uint64_t expected_bytes = computeSubresourceBytes(src_obj, src_sub, shadow->row_pitch, 0);
                    if (st_total > 0 &&
                        expected_bytes > 0 &&
                        shadow->data.size() >= st_total &&
                        shadow->data.size() >= static_cast<size_t>(expected_bytes)) {
                        captureFromCpuBuffer(st, shadow->data.data(), shadow->row_pitch, "staging_shadow");
                        return true;
                    }
                }
            }
        }

        if (sd.Usage != UMESHU_D3D11_USAGE_STAGING || (sd.CPUAccessFlags & UMESHU_D3D11_CPU_ACCESS_READ) == 0) {
            return false;
        }
        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->lpVtbl->Map(ctx, static_cast<UmeshuID3D11Resource*>(src_obj->ptr),
                                    src_sub, UMESHU_D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }
        if (mapped.pData) {
            const uint64_t bytes = computeSubresourceBytes(src_obj, src_sub, mapped.RowPitch, mapped.DepthPitch);
            if (bytes > 0) {
                const uint64_t next_seq = st->publishFrame(
                    mapped.pData, static_cast<size_t>(bytes), mapped.RowPitch);
                m_diag.shared_captures.fetch_add(1, std::memory_order_relaxed);
                logDxmtSharedCapture("staging", next_seq, static_cast<size_t>(bytes), mapped.RowPitch);
            }
        }
        ctx->lpVtbl->Unmap(ctx, static_cast<UmeshuID3D11Resource*>(src_obj->ptr), src_sub);
        return true;
    }

    void captureFromSourceGpuReadback(
        UmeshuID3D11DeviceContext* ctx,
        const std::shared_ptr<SharedTexState>& st)
    {
        if (!ctx || !st || !st->owner_device || !st->owner_resource ||
            st->kind != UMESHU_DXMT_KIND_D3D11_TEXTURE2D || ctx->lpVtbl->GetType(ctx) != 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(st->write_mutex);
        if (!st->readback_staging) {
            auto* dev = static_cast<UmeshuID3D11Device*>(st->owner_device);
            UMESHU_D3D11_TEXTURE2D_DESC sd = st->tex2d_desc;
            sd.Usage = UMESHU_D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
            sd.MiscFlags = 0;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            if (FAILED(dev->lpVtbl->CreateTexture2D(dev, &sd, nullptr, &st->readback_staging)) || !st->readback_staging) {
                st->readback_staging = nullptr;
                return;
            }
        }
        ctx->lpVtbl->CopySubresourceRegion(
            ctx,
            reinterpret_cast<UmeshuID3D11Resource*>(st->readback_staging), 0, 0, 0, 0,
            static_cast<UmeshuID3D11Resource*>(st->owner_resource), 0, nullptr);
        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->lpVtbl->Map(ctx, reinterpret_cast<UmeshuID3D11Resource*>(st->readback_staging),
                                    0, UMESHU_D3D11_MAP_READ, 0, &mapped))) {
            return;
        }
        if (mapped.pData) {
            const uint32_t rows = texture2dTotalRows(st->tex2d_desc.Format, st->tex2d_desc.Height);
            const size_t bytes = static_cast<size_t>(mapped.RowPitch) * rows;
            if (bytes > 0) {
                const uint64_t next_seq = st->publishFrameLocked(mapped.pData, bytes, mapped.RowPitch);
                m_diag.shared_captures.fetch_add(1, std::memory_order_relaxed);
                logDxmtSharedCapture("gpu_readback", next_seq, bytes, mapped.RowPitch);
            }
        }
        ctx->lpVtbl->Unmap(ctx, reinterpret_cast<UmeshuID3D11Resource*>(st->readback_staging), 0);
    }

    void syncMirrorIfNeeded(
        UmeshuID3D11DeviceContext* ctx,
        const std::shared_ptr<SharedMirrorState>& mirror)
    {
        if (!ctx || !mirror || !mirror->source) return;
        const uint64_t target_seq = mirror->source->seq.load(std::memory_order_acquire);
        if (target_seq == 0 || mirror->synced_seq.load(std::memory_order_acquire) == target_seq) {
            return;
        }
        if (ctx->lpVtbl->GetType(ctx) != 0) return;

        std::lock_guard<std::mutex> sync_lock(mirror->sync_mutex);
        if (!mirror->mirror_resource || !mirror->mirror_device) return;
        const uint64_t cur_target = mirror->source->seq.load(std::memory_order_acquire);
        if (cur_target == 0 || mirror->synced_seq.load(std::memory_order_acquire) == cur_target) {
            return;
        }

        const auto frame = mirror->source->snapshotFrame();
        if (!frame || frame->data.empty() || frame->row_pitch == 0) {
            return;
        }

        const auto& td = mirror->source->tex2d_desc;
        const uint32_t rows = texture2dTotalRows(td.Format, td.Height);
        size_t uploaded_bytes = 0;
        uint32_t upload_pitch = frame->row_pitch;

        /* Fast path for non-planar DEFAULT Texture2D mirrors: UpdateSubresource
         * uploads through DXMT's lock-free global staging ring without allocating
         * per-mirror staging textures or stalling the render thread on a single
         * staging texture's GPU copy fence (e.g. under RenderEngine blur load). */
        if (td.Usage == UMESHU_D3D11_USAGE_DEFAULT &&
            td.SampleDesc.Count <= 1 &&
            !isPlanar420Format(td.Format) &&
            rows > 0 &&
            frame->data.size() >= static_cast<size_t>(frame->row_pitch) * rows) {
            ctx->lpVtbl->UpdateSubresource(
                ctx,
                static_cast<UmeshuID3D11Resource*>(mirror->mirror_resource),
                0,
                nullptr,
                frame->data.data(),
                frame->row_pitch,
                0);
            uploaded_bytes = static_cast<size_t>(frame->row_pitch) * rows;
            mirror->synced_seq.store(cur_target, std::memory_order_release);
            m_diag.mirror_syncs.fetch_add(1, std::memory_order_relaxed);
            logDxmtMirrorUpload(cur_target, uploaded_bytes, upload_pitch);
            return;
        }

        if (!mirror->upload_staging) {
            auto* dev = static_cast<UmeshuID3D11Device*>(mirror->mirror_device);
            UMESHU_D3D11_TEXTURE2D_DESC sd = td;
            sd.Usage = UMESHU_D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
            sd.MiscFlags = 0;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            HRESULT hr = dev->lpVtbl->CreateTexture2D(dev, &sd, nullptr, &mirror->upload_staging);
            if (FAILED(hr) || !mirror->upload_staging) {
                logDxmtError(
                    "syncMirrorIfNeeded CreateTexture2D(staging) failed: fmt=%u %ux%u hr=0x%08x",
                    sd.Format, sd.Width, sd.Height, static_cast<uint32_t>(hr));
                mirror->upload_staging = nullptr;
                return;
            }
        }

        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT map_hr = ctx->lpVtbl->Map(
            ctx, reinterpret_cast<UmeshuID3D11Resource*>(mirror->upload_staging),
            0, UMESHU_D3D11_MAP_WRITE, 0, &mapped);
        if (FAILED(map_hr)) {
            logDxmtError(
                "syncMirrorIfNeeded Map(staging) failed: fmt=%u %ux%u hr=0x%08x",
                td.Format, td.Width, td.Height, static_cast<uint32_t>(map_hr));
            return;
        }
        if (mapped.pData && mapped.RowPitch > 0 && rows > 0) {
            const auto& src_bytes = frame->data;
            const uint32_t src_pitch = frame->row_pitch;
            if (src_pitch == mapped.RowPitch) {
                const size_t copy_len = std::min(src_bytes.size(), static_cast<size_t>(mapped.RowPitch) * rows);
                std::memcpy(mapped.pData, src_bytes.data(), copy_len);
                uploaded_bytes = copy_len;
            } else {
                const uint32_t copy_row = std::min(src_pitch, mapped.RowPitch);
                auto* dst_base = static_cast<uint8_t*>(mapped.pData);
                for (uint32_t y = 0; y < rows; y++) {
                    const size_t src_off = static_cast<size_t>(y) * src_pitch;
                    if (src_off + copy_row > src_bytes.size()) break;
                    std::memcpy(dst_base + static_cast<size_t>(y) * mapped.RowPitch,
                                src_bytes.data() + src_off, copy_row);
                    uploaded_bytes += copy_row;
                }
            }
            upload_pitch = mapped.RowPitch;
        }
        ctx->lpVtbl->Unmap(ctx, reinterpret_cast<UmeshuID3D11Resource*>(mirror->upload_staging), 0);
        ctx->lpVtbl->CopySubresourceRegion(
            ctx,
            static_cast<UmeshuID3D11Resource*>(mirror->mirror_resource), 0, 0, 0, 0,
            reinterpret_cast<UmeshuID3D11Resource*>(mirror->upload_staging), 0, nullptr);
        mirror->synced_seq.store(cur_target, std::memory_order_release);
        m_diag.mirror_syncs.fetch_add(1, std::memory_order_relaxed);
        logDxmtMirrorUpload(cur_target, uploaded_bytes, upload_pitch);
    }

    void syncMirrorsForSrvs(
        UmeshuID3D11DeviceContext* ctx,
        uint32_t stage,
        uint32_t start_slot,
        void* const* srvs,
        uint32_t count)
    {
        if (m_shared->mirror_srv_count.load(std::memory_order_acquire) == 0 &&
            m_shared->bound_mirror_total.load(std::memory_order_acquire) == 0) {
            return;
        }
        const uint32_t n = std::min(count, kMaxRpcSlotBatch);
        std::shared_ptr<SharedMirrorState> resolved[kMaxRpcSlotBatch];
        const bool any_resolved = m_shared->resolveMirrorsForSrvs(srvs, n, resolved);
        m_shared->updateBoundMirrors(ctx, stage, start_slot, resolved, n, any_resolved);
        if (!any_resolved) return;
        if (ctx->lpVtbl->GetType(ctx) != 0) return;
        for (uint32_t i = 0; i < n; i++) {
            if (!resolved[i]) continue;
            bool dup = false;
            for (uint32_t k = 0; k < i; k++) {
                if (resolved[k].get() == resolved[i].get()) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                syncMirrorIfNeeded(ctx, resolved[i]);
            }
        }
    }

    void syncBoundMirrors(UmeshuID3D11DeviceContext* ctx) {
        if (m_shared->bound_mirror_total.load(std::memory_order_acquire) == 0) return;
        if (ctx->lpVtbl->GetType(ctx) != 0) {
            m_shared->recordCurrentlyBoundMirrors(ctx);
            return;
        }
        std::shared_ptr<SharedMirrorState> stack_mirrors[kMaxRpcSlotBatch];
        uint32_t stack_count = 0;
        std::vector<std::shared_ptr<SharedMirrorState>> overflow;
        m_shared->collectBoundMirrors(ctx, stack_mirrors, kMaxRpcSlotBatch, &stack_count, overflow);
        for (uint32_t i = 0; i < stack_count; i++) {
            syncMirrorIfNeeded(ctx, stack_mirrors[i]);
        }
        for (const auto& m : overflow) {
            syncMirrorIfNeeded(ctx, m);
        }
    }

    void syncCommandListMirrors(UmeshuID3D11DeviceContext* ctx, const void* cl_ptr) {
        if (!ctx || !cl_ptr || m_shared->cmdlist_mirror_count.load(std::memory_order_acquire) == 0) {
            return;
        }
        std::vector<std::shared_ptr<SharedMirrorState>> mirrors;
        m_shared->collectCommandListMirrors(cl_ptr, mirrors);
        if (mirrors.empty()) return;
        if (ctx->lpVtbl->GetType(ctx) != 0) {
            for (const auto& m : mirrors) {
                m_shared->recordDeferredMirror(ctx, m);
            }
            return;
        }
        for (const auto& m : mirrors) {
            syncMirrorIfNeeded(ctx, m);
        }
    }

    DxmtModules m_modules;
    DxmtFactories m_factories{
        dlsym(m_modules.d3d8.get(), "Direct3DCreate8"),
        dlsym(m_modules.d3d9.get(), "Direct3DCreate9"),
        dlsym(m_modules.d3d9.get(), "Direct3DCreate9Ex"),
        dlsym(m_modules.d3d10.get(), "D3D10CoreCreateDevice")
    };
    PfnCreateDXGIFactory m_create_factory = nullptr;
    PfnCreateDXGIFactory1 m_create_factory1 = nullptr;
    PfnCreateDXGIFactory2 m_create_factory2 = nullptr;
    PfnD3D11CreateDevice m_create_device = nullptr;
    PfnD3D11CreateDeviceAndSwapChain m_create_dev_sc = nullptr;
    std::mutex m_map_mutex;
    std::unordered_map<uint64_t, ActiveDxmtMap> m_active_maps;
    std::shared_ptr<BounceShadowStore> m_bounce_shadows = std::make_shared<BounceShadowStore>();
    std::shared_ptr<SharedRegistry> m_shared = std::make_shared<SharedRegistry>();
    DiagCounters m_diag;
};

// If the caller selects a runtime, never fill its gaps from an unrelated
// installation. The filenames in diagnostics are fixed, never user paths.
DlHandle openModule(const char* key, const char* name) {
    const char* override_path = std::getenv(key);
    const char* dir = std::getenv("UMESHU_DXMT_NATIVE_DIR");
    std::string path;
    if (override_path && *override_path) path = override_path;
    else if (dir && *dir) path = std::string(dir) + "/" + name;
    else path = std::string("@loader_path/") + name;
    DlHandle image(dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL));
    if (!image) {
        const char* error = dlerror();
        std::fprintf(stderr, "DXMT: cannot load %s: %s\n", name, error ? error : "unknown loader error");
        umeshu_diagnostic_send(UMESHU_DIAG_GRAPHICS_FAILED, uint32_t(E_FAIL), 0, "dxmt.loader", name);
    }
    return image;
}

} // namespace

const umeshu_macdrv_metal_api_v1* macdrvMetal() {
    auto* api = static_cast<const umeshu_macdrv_metal_api_v1*>(dlsym(RTLD_DEFAULT, "umeshu_macdrv_metal_v1"));
#ifdef __APPLE__
    if (!api) {
        static std::atomic<const umeshu_macdrv_metal_api_v1*> cached_winemac{nullptr};
        api = cached_winemac.load(std::memory_order_acquire);
        if (!api) {
            const uint32_t count = _dyld_image_count();
            for (uint32_t i = 0; i < count; ++i) {
                const char* img = _dyld_get_image_name(i);
                if (!img) continue;
                const size_t len = std::strlen(img);
                static constexpr char kSuffix[] = "/winemac.so";
                static constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
                if ((len >= kSuffixLen && std::strcmp(img + len - kSuffixLen, kSuffix) == 0) ||
                    std::strcmp(img, "winemac.so") == 0) {
                    void* h = dlopen(img, RTLD_NOLOAD | RTLD_LAZY);
                    if (h) {
                        api = static_cast<const umeshu_macdrv_metal_api_v1*>(dlsym(h, "umeshu_macdrv_metal_v1"));
                        dlclose(h);
                        if (api) {
                            cached_winemac.store(api, std::memory_order_release);
                            break;
                        }
                    }
                }
            }
        }
    }
#endif
    return api && api->version == 1 && api->struct_size >= sizeof(*api) &&
           api->acquire_surface && api->release_surface ? api : nullptr;
}

static bool registerUmeshuWsiCallbacks(void* lib) {
    using Setter = void (*)(const DxmtUmeshuWsiCallbacks*);
    auto set = reinterpret_cast<Setter>(dlsym(lib, "dxmt_umeshu_wsi_set_callbacks"));
    static const DxmtUmeshuWsiCallbacks callbacks{
        sizeof(DxmtUmeshuWsiCallbacks), 1, wsiGetDisplayMode, wsiGetWindowSize,
        wsiIsWindow, createMetalSurface, destroyMetalSurface, resizeWindow
    };
    if (!set) return false;
    set(&callbacks);
    return true;
}

void registerWindowSizeHint(uint64_t hwnd, uint32_t width, uint32_t height) {
    recordWindowSize(hwnd, width, height);
}

std::unique_ptr<NativeBackend> createDxmtNativeBackend() {
    DxmtModules modules;
    if (!(modules.winemetal = openModule("UMESHU_DXMT_NATIVE_WINEMETAL_DYLIB", "winemetal.dylib")) ||
        !(modules.dxgi = openModule("UMESHU_DXMT_NATIVE_DXGI_DYLIB", "dxgi.dylib")) ||
        !(modules.d3d11 = openModule("UMESHU_DXMT_NATIVE_D3D11_DYLIB", "d3d11.dylib")) ||
        !(modules.d3d10 = openModule("UMESHU_DXMT_NATIVE_D3D10CORE_DYLIB", "d3d10core.dylib")) ||
        !(modules.d3d9 = openModule("UMESHU_DXMT_NATIVE_D3D9_DYLIB", "d3d9.dylib")) ||
        !(modules.d3d8 = openModule("UMESHU_DXMT_NATIVE_D3D8_DYLIB", "d3d8.dylib")))
        return nullptr;

    void* winemetal = modules.winemetal.get();
    auto backend = std::make_unique<DxmtNativeBackend>(std::move(modules));
    if (!backend->isValid() || !registerUmeshuWsiCallbacks(winemetal)) {
        umeshu_diagnostic_send(UMESHU_DIAG_GRAPHICS_FAILED, uint32_t(E_FAIL), 0,
                               "dxmt.loader", "missing required DXMT export");
        return nullptr;
    }
    return backend;
}

} // namespace umeshu::dxmt_native
