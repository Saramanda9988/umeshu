/* Private in-process C++17 helper header shared by Umeshu native Unix bridges
 * (umeshu-dxvk and umeshu-dxmt).
 *
 * In-process constraints:
 *   - No signal handlers, no global mutable layout cache, no runtime dependencies
 *     beyond standard C++17 / libc / dlfcn.
 *   - Queries Wine Unix export:
 *       NTSTATUS CDECL __wine_umeshu_guest_layout(
 *           umeshu_guest_layout_v1 *out, UINT size, UINT version);
 *     via dlsym and validates every snapshot with umeshu_guest_validate().
 */
#ifndef UMESHU_GUEST_BRIDGE_HPP
#define UMESHU_GUEST_BRIDGE_HPP

#include "umeshu_guest.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef __linux__
#include <link.h>
#endif

namespace umeshu::guest {

/* Wine / Windows NTSTATUS & HRESULT codes used by bridge validation. */
inline constexpr int32_t kNtStatusSuccess           = 0;
inline constexpr int32_t kNtStatusUnsuccessful      = static_cast<int32_t>(0xC0000001u);
inline constexpr int32_t kNtStatusInvalidParameter  = static_cast<int32_t>(0xC000000Du);
inline constexpr int32_t kNtStatusRevisionMismatch  = static_cast<int32_t>(0xC0000059u);
inline constexpr int32_t kNtStatusProcedureNotFound = static_cast<int32_t>(0xC000007Au);

inline constexpr int32_t kHrOk         = 0;
inline constexpr int32_t kHrNotImpl    = static_cast<int32_t>(0x80004001u);
inline constexpr int32_t kHrFail       = static_cast<int32_t>(0x80004005u);
inline constexpr int32_t kHrInvalidArg = static_cast<int32_t>(0x80070057u);

/* Matches Wine Unix export:
 *   NTSTATUS CDECL __wine_umeshu_guest_layout(umeshu_guest_layout_v1 *out, UINT size, UINT version);
 */
using WineGuestLayoutFn = int32_t (*)(umeshu_guest_layout_v1* out, uint32_t size, uint32_t version);

enum class CallOrigin : uint32_t {
    NativeHost = 0, /* umeshu_dx{vk,mt}_native_dispatch (host C entry / host-test) */
    WineNative = 1, /* __wine_unix_call_funcs (64-bit native Wine PE) */
    WineWow64  = 2, /* __wine_unix_call_wow64_funcs (32-bit WoW64 Wine PE) */
};

enum class EnvModeParse : uint32_t {
    Unset    = 0,
    Default  = 1, /* "identity" or "fixed" */
    Elevated = 2, /* "window" or "relocated" */
    Invalid  = 3,
};

struct BridgeContext {
    CallOrigin origin = CallOrigin::NativeHost;
    umeshu_guest_layout_v1 layout{};
    bool has_live_owner = false;
    bool translate_guest32 = false;
    bool check_guest64_shared = false;
    bool window_mode = false;
};

struct BridgeResolveResult {
    int32_t ntstatus = kNtStatusSuccess;
    int32_t hresult = kHrOk;
    enum umeshu_guest_status guest_status = UMESHU_GUEST_OK;

    bool ok() const { return ntstatus == kNtStatusSuccess && hresult >= 0; }
};

inline bool isNtdllImageName(const char* image) {
    if (!image) return false;
    const char* slash = std::strrchr(image, '/');
    const char* name = slash ? slash + 1 : image;
    return !std::strcmp(name, "ntdll.so") || !std::strcmp(name, "libwine_ntdll.so") ||
           !std::strcmp(name, "ntdll.dylib");
}

/* The Wine loader holds ntdll with RTLD_NODELETE for the process lifetime.
 * RTLD_NOLOAD obtains its local handle without loading another copy or
 * broadening its visibility. Android packages the ntdll.so soname as
 * libwine_ntdll.so. Some loaders require the exact path used at startup. */
inline WineGuestLayoutFn loadedNtdllQuery(const char* path) {
    void* handle = dlopen(path, RTLD_NOLOAD | RTLD_LAZY);
    if (!handle) return nullptr;
    auto fn = reinterpret_cast<WineGuestLayoutFn>(dlsym(handle, "__wine_umeshu_guest_layout"));
    dlclose(handle);
    return fn;
}

inline WineGuestLayoutFn resolveWineGuestLayoutFn() {
    static const auto cached = []() -> WineGuestLayoutFn {
        if (auto fn = loadedNtdllQuery("ntdll.so")) return fn;
#ifdef __APPLE__
        if (auto fn = loadedNtdllQuery("ntdll.dylib")) return fn;
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* image = _dyld_get_image_name(i);
            if (isNtdllImageName(image)) {
                if (auto fn = loadedNtdllQuery(image)) return fn;
            }
        }
#elif defined(__linux__)
        if (auto fn = loadedNtdllQuery("libwine_ntdll.so")) return fn;
        // Do not enter dlopen while dl_iterate_phdr holds a loader lock.
        char path[PATH_MAX]{};
        dl_iterate_phdr([](struct dl_phdr_info* info, size_t, void* data) -> int {
            if (!info || !isNtdllImageName(info->dlpi_name)) return 0;
            const size_t size = std::strlen(info->dlpi_name) + 1;
            if (size > PATH_MAX) return 0;
            std::memcpy(data, info->dlpi_name, size);
            return 1;
        }, path);
        if (*path) {
            if (auto fn = loadedNtdllQuery(path)) return fn;
        }
#endif
        // Statically linked hosts and test executables may provide the API.
        return reinterpret_cast<WineGuestLayoutFn>(dlsym(RTLD_DEFAULT, "__wine_umeshu_guest_layout"));
    }();
    return cached;
}

inline EnvModeParse parseGuest32ModeEnv() {
    const char* val = std::getenv("UMESHU_GUEST32_MODE");
    if (!val || !val[0]) return EnvModeParse::Unset;
    if (std::strcmp(val, "identity") == 0) return EnvModeParse::Default;
    if (std::strcmp(val, "window") == 0) return EnvModeParse::Elevated;
    return EnvModeParse::Invalid;
}

inline EnvModeParse parseSharedDataModeEnv() {
    const char* val = std::getenv("UMESHU_SHARED_DATA_MODE");
    if (!val || !val[0]) return EnvModeParse::Unset;
    if (std::strcmp(val, "fixed") == 0) return EnvModeParse::Default;
    if (std::strcmp(val, "relocated") == 0) return EnvModeParse::Elevated;
    return EnvModeParse::Invalid;
}

inline umeshu_guest_layout_v1 makeLegacyIdentityLayout(uint32_t guest_bits) {
    umeshu_guest_layout_v1 layout{};
    layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    layout.struct_size = static_cast<uint32_t>(sizeof(layout));
    layout.instance_id = 1u;
    layout.generation = 1u;
    layout.base = 0u;
    layout.guest_end = (guest_bits == 32u)
        ? UMESHU_GUEST_WINDOW_SIZE
        : (UINT64_C(1) << 47);
    layout.shared_data = UMESHU_GUEST_SHARED_ADDRESS;
    layout.guest_bits = guest_bits;
    layout.guest32_mode = UMESHU_GUEST_IDENTITY;
    layout.shared_data_mode = UMESHU_GUEST_FIXED;
    layout.host_page_size = 4096u;
    layout.guest_page_size = 4096u;
    layout.allocation_granularity = 65536u;
    return layout;
}

inline BridgeContext makeNativeHostContext() {
    BridgeContext ctx{};
    ctx.origin = CallOrigin::NativeHost;
    ctx.layout = makeLegacyIdentityLayout(32u);
    ctx.has_live_owner = false;
    ctx.translate_guest32 = false;
    ctx.check_guest64_shared = false;
    ctx.window_mode = false;
    return ctx;
}

inline BridgeResolveResult resolveCallContext(CallOrigin origin, BridgeContext& out) {
    out = BridgeContext{};
    out.origin = origin;

    if (origin == CallOrigin::NativeHost) {
        out = makeNativeHostContext();
        return {};
    }

    // Launch requests are immutable within the Wine process. Only these
    // requests and the function pointer are cached. Query and validate the
    // live instance and generation again on each bridge entry.
    static const EnvModeParse guest32_env = parseGuest32ModeEnv();
    static const EnvModeParse shared_env = parseSharedDataModeEnv();
    if (guest32_env == EnvModeParse::Invalid || shared_env == EnvModeParse::Invalid) {
        return {kNtStatusInvalidParameter, kHrInvalidArg, UMESHU_GUEST_BAD_LAYOUT};
    }

    WineGuestLayoutFn fn = resolveWineGuestLayoutFn();
    if (fn) {
        umeshu_guest_layout_v1 raw{};
        const int32_t st = fn(&raw, static_cast<uint32_t>(sizeof(raw)), UMESHU_GUEST_ABI_VERSION);
        if (st != kNtStatusSuccess) {
            return {st, kHrFail, UMESHU_GUEST_BAD_ABI};
        }
        const enum umeshu_guest_status gs = umeshu_guest_validate(&raw);
        if (gs != UMESHU_GUEST_OK) {
            const int32_t nt = (gs == UMESHU_GUEST_BAD_ABI)
                ? kNtStatusRevisionMismatch
                : kNtStatusInvalidParameter;
            return {nt, kHrFail, gs};
        }

        if (shared_env == EnvModeParse::Elevated && raw.shared_data_mode != UMESHU_GUEST_RELOCATED) {
            return {kNtStatusInvalidParameter, kHrFail, UMESHU_GUEST_BAD_LAYOUT};
        }
        if (shared_env == EnvModeParse::Default && raw.shared_data_mode != UMESHU_GUEST_FIXED) {
            return {kNtStatusInvalidParameter, kHrFail, UMESHU_GUEST_BAD_LAYOUT};
        }

        if (raw.guest_bits == 32u) {
            if (guest32_env == EnvModeParse::Elevated && raw.guest32_mode != UMESHU_GUEST_WINDOW) {
                return {kNtStatusInvalidParameter, kHrFail, UMESHU_GUEST_BAD_LAYOUT};
            }
            if (guest32_env == EnvModeParse::Default && raw.guest32_mode != UMESHU_GUEST_IDENTITY) {
                return {kNtStatusInvalidParameter, kHrFail, UMESHU_GUEST_BAD_LAYOUT};
            }
        }

        if (origin == CallOrigin::WineWow64) {
            if (raw.guest_bits != 32u) {
                return {kNtStatusInvalidParameter, kHrInvalidArg, UMESHU_GUEST_BAD_LAYOUT};
            }
            out.layout = raw;
            out.has_live_owner = true;
            out.translate_guest32 = true;
            out.window_mode = (raw.guest32_mode == UMESHU_GUEST_WINDOW);
            return {};
        }

        /* CallOrigin::WineNative (__wine_unix_call_funcs) */
        if (raw.guest_bits == 32u && raw.guest32_mode == UMESHU_GUEST_WINDOW) {
            /* A 32-bit window-mode guest must enter via __wine_unix_call_wow64_funcs. */
            return {kNtStatusInvalidParameter, kHrInvalidArg, UMESHU_GUEST_BAD_LAYOUT};
        }
        out.layout = raw;
        out.has_live_owner = true;
        out.translate_guest32 = false;
        out.check_guest64_shared =
            (raw.guest_bits == 64u && raw.shared_data_mode == UMESHU_GUEST_RELOCATED);
        out.window_mode = false;
        return {};
    }

    /* Legacy path: Wine does not export __wine_umeshu_guest_layout.
     * Window or relocated mode MUST fail closed without a live owner. */
    if (guest32_env == EnvModeParse::Elevated || shared_env == EnvModeParse::Elevated) {
        return {kNtStatusProcedureNotFound, kHrFail, UMESHU_GUEST_BAD_ABI};
    }

    out.layout = makeLegacyIdentityLayout(origin == CallOrigin::WineWow64 ? 32u : 64u);
    out.has_live_owner = false;
    out.translate_guest32 = (origin == CallOrigin::WineWow64);
    out.check_guest64_shared = false;
    out.window_mode = false;
    return {};
}

/* Verify that a lock/callback captured against (instance_id, generation) still
 * matches the live owner snapshot obtained on the current call. */
inline bool checkLiveInstance(
    const BridgeContext& ctx,
    uint64_t expected_instance_id,
    uint64_t expected_generation,
    bool expected_has_live_owner)
{
    if (!expected_has_live_owner) return true;
    if (!ctx.has_live_owner) return false;
    return umeshu_guest_check_instance(
               &ctx.layout, expected_instance_id, expected_generation) == UMESHU_GUEST_OK;
}

inline bool checkedMulU64(uint64_t a, uint64_t b, uint64_t* out) {
    if (!out) return false;
    if (a != 0u && b > UINT64_MAX / a) return false;
    *out = a * b;
    return true;
}

inline bool checkedAddU64(uint64_t a, uint64_t b, uint64_t* out) {
    if (!out) return false;
    if (b > UINT64_MAX - a) return false;
    *out = a + b;
    return true;
}

inline bool decodeGuestSpan(
    const BridgeContext& ctx,
    uint64_t guest_addr,
    uint64_t byte_len,
    bool write_access,
    void** out_host)
{
    if (!out_host || guest_addr == 0u || byte_len == 0u || byte_len > SIZE_MAX) {
        return false;
    }
    if (ctx.translate_guest32) {
        uint64_t host = 0u;
        if (umeshu_guest_decode_span32(&ctx.layout, guest_addr, byte_len, &host) != UMESHU_GUEST_OK) {
            return false;
        }
        if (write_access) {
            const uint64_t sd_start = UMESHU_GUEST_SHARED_ADDRESS;
            const uint64_t sd_end = sd_start + ctx.layout.guest_page_size;
            if (guest_addr < sd_end && guest_addr + byte_len > sd_start) {
                return false;
            }
        }
        *out_host = reinterpret_cast<void*>(static_cast<uintptr_t>(host));
        return true;
    }
    if (ctx.check_guest64_shared) {
        enum umeshu_guest_access access = UMESHU_GUEST_ORDINARY;
        uint64_t host = 0u;
        if (umeshu_guest_classify_shared_access(
                &ctx.layout, guest_addr, byte_len, write_access ? 1 : 0, &access, &host) != UMESHU_GUEST_OK) {
            return false;
        }
        if (access != UMESHU_GUEST_ORDINARY && access != UMESHU_GUEST_SHARED_READ) {
            return false;
        }
        *out_host = reinterpret_cast<void*>(static_cast<uintptr_t>(host));
        return true;
    }
    if (guest_addr > UINTPTR_MAX || byte_len > static_cast<uint64_t>(UINTPTR_MAX) - guest_addr) {
        return false;
    }
    *out_host = reinterpret_cast<void*>(static_cast<uintptr_t>(guest_addr));
    return true;
}

inline bool decodeGuestSpanConst(
    const BridgeContext& ctx,
    uint64_t guest_addr,
    uint64_t byte_len,
    const void** out_host)
{
    void* ptr = nullptr;
    if (!out_host || !decodeGuestSpan(ctx, guest_addr, byte_len, false, &ptr)) {
        return false;
    }
    *out_host = ptr;
    return true;
}

template <typename T>
inline bool decodeGuestArray(
    const BridgeContext& ctx,
    uint64_t guest_addr,
    uint64_t count,
    bool write_access,
    T** out_host)
{
    if (!out_host || count == 0u) return false;
    uint64_t bytes = 0u;
    if (!checkedMulU64(count, sizeof(T), &bytes)) return false;
    void* ptr = nullptr;
    if (!decodeGuestSpan(ctx, guest_addr, bytes, write_access, &ptr)) return false;
    *out_host = static_cast<T*>(ptr);
    return true;
}

template <typename T>
inline bool decodeGuestArrayConst(
    const BridgeContext& ctx,
    uint64_t guest_addr,
    uint64_t count,
    const T** out_host)
{
    T* ptr = nullptr;
    if (!out_host || !decodeGuestArray<T>(ctx, guest_addr, count, false, &ptr)) return false;
    *out_host = ptr;
    return true;
}

inline bool fitsGuestSpanIdentity32(uint64_t address, uint64_t bytes) {
    return address != 0u && bytes != 0u &&
           address <= UINT32_MAX &&
           bytes <= UMESHU_GUEST_WINDOW_SIZE - address;
}

/* Reverse-encode a host mapping [host_ptr, host_ptr + byte_len) into the caller's
 * guest address space. Returns false when the mapping cannot be safely represented
 * directly and must fall back to a guest bounce buffer. */
inline bool encodeHostSpan32(
    const BridgeContext& ctx,
    const void* host_ptr,
    uint64_t byte_len,
    uint64_t* out_guest)
{
    if (!host_ptr || !out_guest || byte_len == 0u) return false;
    const uint64_t va = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host_ptr));
    if (ctx.translate_guest32) {
        uint32_t guest32 = 0u;
        if (umeshu_guest_encode_span32(&ctx.layout, va, byte_len, &guest32) != UMESHU_GUEST_OK) {
            return false;
        }
        /* Guest address 0 is NULL and KUSER_SHARED_DATA is read-only. */
        if (guest32 == 0u) return false;
        const uint64_t sd_start = UMESHU_GUEST_SHARED_ADDRESS;
        const uint64_t sd_end = sd_start + ctx.layout.guest_page_size;
        if (static_cast<uint64_t>(guest32) < sd_end &&
            static_cast<uint64_t>(guest32) + byte_len > sd_start) {
            return false;
        }
        *out_guest = static_cast<uint64_t>(guest32);
        return true;
    }
    if (ctx.origin == CallOrigin::WineNative && ctx.has_live_owner && ctx.layout.guest_bits == 64u) {
        enum umeshu_guest_access access = UMESHU_GUEST_ORDINARY;
        uint64_t mapped = 0u;
        if (umeshu_guest_classify_shared_access(
                &ctx.layout, va, byte_len, 1, &access, &mapped) != UMESHU_GUEST_OK ||
            access != UMESHU_GUEST_ORDINARY) {
            return false;
        }
        *out_guest = va;
        return true;
    }
    if (!fitsGuestSpanIdentity32(va, byte_len)) return false;
    *out_guest = va;
    return true;
}

/* Verify that a D3D9 shader token stream terminates with D3DVS_END / D3DPS_END
 * (0x0000FFFF) within [words, words + dwords), respecting comment token skips. */
inline bool validateD3D9ShaderBytecode(const uint32_t* words, uint32_t dwords) {
    if (!words || dwords < 2u || dwords > 65536u) return false;
    uint32_t idx = 1u;
    while (idx < dwords) {
        const uint32_t tok = words[idx++];
        if (tok == 0x0000FFFFu) return true;
        if ((tok & 0xFFFFu) == 0xFFFEu) {
            const uint32_t skip = (tok >> 16) & 0x7FFFu;
            if (skip > dwords - idx) return false;
            idx += skip;
        }
    }
    return false;
}

/* Verify that a D3D9 vertex element array terminates with D3DDECL_END (stream == 0xFF)
 * within [elems, elems + count). */
template <typename VertexElemT>
inline bool validateD3D9VertexElements(const VertexElemT* elems, uint32_t count) {
    if (!elems || count == 0u || count > 65u) return false;
    for (uint32_t i = 0u; i < count; ++i) {
        if (elems[i].stream == 0xFFu) return true;
    }
    return false;
}

/* Compute exact vertex or index count for D3D9 DrawPrimitiveUP / DrawIndexedPrimitiveUP. */
inline bool computeD3D9PrimitiveElementCount(
    uint32_t primitive_type,
    uint32_t primitive_count,
    uint64_t* out_count)
{
    if (!out_count || primitive_count == 0u) return false;
    switch (primitive_type) {
        case 1u: /* D3DPT_POINTLIST */
            *out_count = primitive_count;
            return true;
        case 2u: /* D3DPT_LINELIST */
            return checkedMulU64(primitive_count, 2u, out_count);
        case 3u: /* D3DPT_LINESTRIP */
            return checkedAddU64(primitive_count, 1u, out_count);
        case 4u: /* D3DPT_TRIANGLELIST */
            return checkedMulU64(primitive_count, 3u, out_count);
        case 5u: /* D3DPT_TRIANGLESTRIP */
        case 6u: /* D3DPT_TRIANGLEFAN */
            return checkedAddU64(primitive_count, 2u, out_count);
        default:
            return false;
    }
}

/* DXGI format geometry for validating nested D3D11/DXGI initial subresource data spans. */
struct DxgiFormatGeometry {
    uint32_t block_dim = 1u;      /* 1 for uncompressed/planar, 4 for BCn */
    uint32_t bytes_per_unit = 0u; /* bytes per pixel (or Y-plane pixel for planar), or per 4x4 block */
    bool is_planar420 = false;
};

inline bool queryDxgiFormatGeometry(uint32_t fmt, DxgiFormatGeometry& out) {
    out = DxgiFormatGeometry{};
    switch (fmt) {
        /* 128-bit (16 bytes/pixel) */
        case 1u: case 2u: case 3u: case 4u:
            out.bytes_per_unit = 16u;
            return true;
        /* 96-bit (12 bytes/pixel) */
        case 5u: case 6u: case 7u: case 8u:
            out.bytes_per_unit = 12u;
            return true;
        /* 64-bit (8 bytes/pixel) */
        case 9u: case 10u: case 11u: case 12u: case 13u: case 14u:
        case 15u: case 16u: case 17u: case 18u:
        case 19u: case 20u: case 21u: case 22u:
            out.bytes_per_unit = 8u;
            return true;
        /* 32-bit (4 bytes/pixel) */
        case 23u: case 24u: case 25u: case 26u:
        case 27u: case 28u: case 29u: case 30u: case 31u: case 32u:
        case 33u: case 34u: case 35u: case 36u: case 37u: case 38u:
        case 39u: case 40u: case 41u: case 42u: case 43u:
        case 44u: case 45u: case 46u: case 47u:
        case 67u: case 68u:
        case 87u: case 88u: case 90u: case 91u: case 92u: case 93u:
            out.bytes_per_unit = 4u;
            return true;
        /* 16-bit (2 bytes/pixel) */
        case 48u: case 49u: case 50u: case 51u: case 52u:
        case 53u: case 54u: case 55u: case 56u: case 57u: case 58u: case 59u:
        case 85u: case 86u: case 115u:
            out.bytes_per_unit = 2u;
            return true;
        /* 8-bit (1 byte/pixel) */
        case 60u: case 61u: case 62u: case 63u: case 64u: case 65u:
            out.bytes_per_unit = 1u;
            return true;
        /* BC1, BC4: 4x4 block = 8 bytes */
        case 70u: case 71u: case 72u:
        case 79u: case 80u: case 81u:
            out.block_dim = 4u;
            out.bytes_per_unit = 8u;
            return true;
        /* BC2, BC3, BC5, BC6H, BC7: 4x4 block = 16 bytes */
        case 73u: case 74u: case 75u:
        case 76u: case 77u: case 78u:
        case 82u: case 83u: case 84u:
        case 94u: case 95u: case 96u:
        case 97u: case 98u: case 99u:
            out.block_dim = 4u;
            out.bytes_per_unit = 16u;
            return true;
        /* Planar 4:2:0: NV12 (103), P010 (104), P016 (105) */
        case 103u:
            out.bytes_per_unit = 1u;
            out.is_planar420 = true;
            return true;
        case 104u:
        case 105u:
            out.bytes_per_unit = 2u;
            out.is_planar420 = true;
            return true;
        default:
            return false;
    }
}

inline uint32_t computeFullMipLevels(uint32_t width, uint32_t height, uint32_t depth) {
    uint32_t max_dim = width;
    if (height > max_dim) max_dim = height;
    if (depth > max_dim) max_dim = depth;
    if (max_dim == 0u) return 0u;
    uint32_t levels = 1u;
    while (max_dim > 1u) {
        max_dim >>= 1u;
        ++levels;
    }
    return levels;
}

/* Compute exact readable byte span for a D3D11 subresource upload
 * (CreateTexture1D/2D/3D initial data or UpdateSubresource). */
inline bool computeDxgiSubresourceUploadSpan(
    uint32_t dxgi_format,
    uint32_t width,
    uint32_t height,
    uint32_t depth,
    uint32_t row_pitch,
    uint32_t slice_pitch,
    uint64_t* out_bytes)
{
    if (!out_bytes || width == 0u || height == 0u || depth == 0u) return false;
    DxgiFormatGeometry geom{};
    if (!queryDxgiFormatGeometry(dxgi_format, geom)) return false;

    uint64_t row_units = 0u;
    uint64_t rows = 0u;
    if (geom.block_dim == 4u) {
        row_units = (static_cast<uint64_t>(width) + 3u) / 4u;
        rows = (static_cast<uint64_t>(height) + 3u) / 4u;
    } else if (geom.is_planar420) {
        row_units = width;
        rows = static_cast<uint64_t>(height) + (static_cast<uint64_t>(height) + 1u) / 2u;
    } else {
        row_units = width;
        rows = height;
    }

    uint64_t row_bytes = 0u;
    if (!checkedMulU64(row_units, geom.bytes_per_unit, &row_bytes) || row_bytes == 0u) {
        return false;
    }

    uint64_t slice_bytes = row_bytes;
    if (rows > 1u) {
        if (row_pitch < row_bytes) return false;
        uint64_t body = 0u;
        if (!checkedMulU64(rows - 1u, row_pitch, &body) ||
            !checkedAddU64(body, row_bytes, &slice_bytes)) {
            return false;
        }
    }

    uint64_t total_bytes = slice_bytes;
    if (depth > 1u) {
        if (slice_pitch < slice_bytes) return false;
        uint64_t body = 0u;
        if (!checkedMulU64(static_cast<uint64_t>(depth) - 1u, slice_pitch, &body) ||
            !checkedAddU64(body, slice_bytes, &total_bytes)) {
            return false;
        }
    }
    *out_bytes = total_bytes;
    return true;
}

/* Verify that a fixed-size semantic_name char buffer contains a NUL terminator. */
inline bool hasNulTerminator(const char* buf, size_t max_len) {
    if (!buf || max_len == 0u) return false;
    return std::memchr(buf, '\0', max_len) != nullptr;
}

} // namespace umeshu::guest

#endif /* UMESHU_GUEST_BRIDGE_HPP */
