#include "backend_iface.hpp"
#include "handle_table.hpp"
#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d11_defs.h"
#include "wine_unix_entry.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

namespace umeshu::dxvk_native {

namespace {

struct RuntimeState {
    HandleTable handles;
    std::unique_ptr<NativeBackend> backend;
    std::once_flag init_once;

    NativeBackend* ensureBackend() {
        std::call_once(init_once, [this]() {
            const char* mode = std::getenv("UMESHU_DXVK_NATIVE_BACKEND");
            if (mode && std::strcmp(mode, "mock") == 0) {
                backend = createMockBackend();
                return;
            }
            backend = createDxvkNativeBackend();
            if (!backend) {
                const char* allow_mock = std::getenv("UMESHU_DXVK_NATIVE_ALLOW_MOCK");
                if (allow_mock && std::strcmp(allow_mock, "1") == 0) {
                    backend = createMockBackend();
                }
            }
        });
        return backend.get();
    }
};

RuntimeState& runtimeState() {
    static RuntimeState state;
    return state;
}

int32_t dispatchImpl(void* raw_params) {
    if (!raw_params) {
        return E_INVALIDARG;
    }
    auto* hdr = static_cast<umeshu_dxvk_call_header_t*>(raw_params);
    if (hdr->abi_version != UMESHU_DXVK_ABI_VERSION ||
        hdr->struct_size < sizeof(umeshu_dxvk_call_header_t)) {
        hdr->hresult = E_INVALIDARG;
        return E_INVALIDARG;
    }

    RuntimeState& st = runtimeState();
    NativeBackend* backend = st.ensureBackend();

    switch (hdr->opcode) {
        case UMESHU_DXVK_OP_PING_INFO: {
            if (hdr->struct_size < sizeof(umeshu_dxvk_ping_info_params_t)) {
                hdr->hresult = E_INVALIDARG;
                return E_INVALIDARG;
            }
            auto* p = static_cast<umeshu_dxvk_ping_info_params_t*>(raw_params);
            p->backend_type = backend
                ? backend->backendType()
                : static_cast<uint32_t>(UMESHU_DXVK_BACKEND_NONE);
            p->host_ptr_bits = static_cast<uint32_t>(sizeof(void*) * 8u);
            p->feature_flags = 0x1u; // bit 0: bounce-buffer Map/Unmap supported
            p->reserved = 0;
            std::memset(p->backend_name, 0, sizeof(p->backend_name));
            const char* name = backend ? backend->backendName() : "unavailable";
            const size_t name_len = std::strlen(name);
            const size_t copy_len = name_len < (sizeof(p->backend_name) - 1) ? name_len : (sizeof(p->backend_name) - 1);
            std::memcpy(p->backend_name, name, copy_len);
            hdr->hresult = backend ? S_OK : E_FAIL;
            return hdr->hresult;
        }

        case UMESHU_DXVK_OP_ADDREF: {
            if (hdr->struct_size < sizeof(umeshu_dxvk_ref_params_t)) {
                hdr->hresult = E_INVALIDARG;
                return E_INVALIDARG;
            }
            auto* p = static_cast<umeshu_dxvk_ref_params_t*>(raw_params);
            const uint32_t rc = st.handles.addRef(p->handle);
            p->new_refcount = rc;
            hdr->hresult = rc > 0 ? S_OK : E_INVALIDARG;
            return hdr->hresult;
        }

        case UMESHU_DXVK_OP_RELEASE: {
            if (hdr->struct_size < sizeof(umeshu_dxvk_ref_params_t)) {
                hdr->hresult = E_INVALIDARG;
                return E_INVALIDARG;
            }
            auto* p = static_cast<umeshu_dxvk_ref_params_t*>(raw_params);
            uint32_t rc = 0;
            const bool ok = st.handles.release(p->handle, &rc);
            p->new_refcount = rc;
            hdr->hresult = ok ? S_OK : E_INVALIDARG;
            return hdr->hresult;
        }

        case UMESHU_DXVK_OP_GET_STATS: {
            if (hdr->struct_size < sizeof(umeshu_dxvk_stats_params_t)) {
                hdr->hresult = E_INVALIDARG;
                return E_INVALIDARG;
            }
            auto* p = static_cast<umeshu_dxvk_stats_params_t*>(raw_params);
            const HandleStats hs = st.handles.stats();
            p->created_total = hs.created_total;
            p->destroyed_total = hs.destroyed_total;
            p->live_handles = hs.live_handles;
            p->map_direct_count = backend ? backend->mapDirectCount() : 0;
            p->map_bounce_count = backend ? backend->mapBounceCount() : 0;
            p->present_count = backend ? backend->presentCount() : 0;
            p->draw_count = backend ? backend->drawCount() : 0;
            hdr->hresult = S_OK;
            return S_OK;
        }

        default:
            break;
    }

    if (!backend) {
        hdr->hresult = E_FAIL;
        return E_FAIL;
    }

    int32_t hr = E_NOTIMPL;
    const bool is_mock = (backend->backendType() == UMESHU_DXVK_BACKEND_MOCK);
    if (hdr->opcode >= UMESHU_DXVK_OP_D3D10_BASE && hdr->opcode <= UMESHU_DXVK_OP_D3D10_MAX) {
        hr = is_mock
            ? dispatchD3D10Mock(hdr->opcode, raw_params, st.handles, backend->counters())
            : dispatchD3D10Dxvk(hdr->opcode, raw_params, st.handles, backend->counters());
    } else if (hdr->opcode >= UMESHU_DXVK_OP_D3D9_BASE && hdr->opcode <= UMESHU_DXVK_OP_D3D9_MAX) {
        hr = is_mock
            ? dispatchD3D9Mock(hdr->opcode, raw_params, st.handles, backend->counters())
            : dispatchD3D9Dxvk(hdr->opcode, raw_params, st.handles, backend->counters());
    } else if (hdr->opcode >= UMESHU_DXVK_OP_D3D8_BASE && hdr->opcode <= UMESHU_DXVK_OP_D3D8_MAX) {
        hr = is_mock
            ? dispatchD3D8Mock(hdr->opcode, raw_params, st.handles, backend->counters())
            : dispatchD3D8Dxvk(hdr->opcode, raw_params, st.handles, backend->counters());
    } else {
        hr = backend->dispatch(hdr->opcode, raw_params, st.handles);
    }
    hdr->hresult = hr;
    return hr;
}

wine_ntstatus_t wineUnixDispatch(void* args) {
    if (!args) {
        return WINE_STATUS_INVALID_PARAMETER;
    }
    dispatchImpl(args);
    return WINE_STATUS_SUCCESS;
}

} // namespace

} // namespace umeshu::dxvk_native

extern "C" {

UMESHU_DXVK_EXPORT int32_t umeshu_dxvk_native_dispatch(void* params) {
    return umeshu::dxvk_native::dispatchImpl(params);
}

extern const wine_unixlib_entry_t __wine_unix_call_funcs[] = {
    umeshu::dxvk_native::wineUnixDispatch,
};

extern const wine_unixlib_entry_t __wine_unix_call_wow64_funcs[] = {
    umeshu::dxvk_native::wineUnixDispatch,
};

} // extern "C"
