#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d10_abi.h"
#include "umeshu_dxvk_d3d9_abi.h"
#include "umeshu_dxvk_d3d8_abi.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* Handle packing / unpacking roundtrip across all API families */
    const uint32_t kinds[] = {
        UMESHU_DXVK_KIND_D3D11_TEXTURE2D,
        UMESHU_DXVK_KIND_D3D10_DEVICE,
        UMESHU_DXVK_KIND_D3D9_DEVICE,
        UMESHU_DXVK_KIND_D3D8_DEVICE,
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        umeshu_dxvk_handle_t h = umeshu_dxvk_make_handle(0x12345u + (uint32_t)i, kinds[i], 0xABCDEF01u);
        assert(umeshu_dxvk_handle_slot(h) == 0x12345u + (uint32_t)i);
        assert(umeshu_dxvk_handle_kind(h) == kinds[i]);
        assert(umeshu_dxvk_handle_gen(h) == 0xABCDEF01u);
        assert(h != UMESHU_DXVK_HANDLE_INVALID);
    }

    /* ABI header & struct layout runtime verification */
    assert(sizeof(umeshu_dxvk_call_header_t) == 16);
    assert(sizeof(umeshu_dxvk_ref_params_t) == 32);
    assert(sizeof(umeshu_dxvk_stats_params_t) == 72);
    assert(sizeof(umeshu_dxgi_swapchain_desc_t) == 80);
    assert(sizeof(umeshu_dxgi_adapter_desc_t) == 312);
    assert(sizeof(umeshu_d3d11_buffer_desc_t) == 24);
    assert(sizeof(umeshu_d3d11_texture2d_desc_t) == 44);
    assert(sizeof(umeshu_d3d11_ctx_map_params_t) == 96);
    assert(sizeof(umeshu_d3d11_ctx_unmap_params_t) == 40);
    assert(sizeof(umeshu_dxgi_get_parent_params_t) == 32);
    assert(sizeof(umeshu_dxgi_output_get_modes_params_t) == 48);
    assert(sizeof(umeshu_dxgi_output_find_mode_params_t) == 88);
    assert(sizeof(umeshu_d3d11_device_ms_quality_params_t) == 40);
    assert(sizeof(umeshu_d3d11_device_check_feature_params_t) == 40);
    assert(sizeof(umeshu_d3d11_create_texture1d_params_t) == 80);
    assert(sizeof(umeshu_d3d11_create_texture3d_params_t) == 80);
    assert(sizeof(umeshu_d3d11_create_uav_params_t) == 72);
    assert(sizeof(umeshu_d3d11_ctx_draw_instanced_params_t) == 48);
    assert(sizeof(umeshu_d3d11_ctx_set_uavs_params_t) == 128);
    assert(sizeof(umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t) == 208);
    assert(sizeof(umeshu_d3d11_resource_shared_handle_params_t) == 32);
    assert(sizeof(umeshu_d3d11_device_open_shared_params_t) == 48);
    assert(sizeof(umeshu_d3d9_tex_add_dirty_rect_params_t) == 48);
    assert(sizeof(umeshu_d3d8_tex_add_dirty_rect_params_t) == 48);

    /* Ensure alignment is deterministic across 32-bit x86 and 64-bit ARM64 */
    assert(offsetof(umeshu_dxvk_ref_params_t, handle) == 16);
    assert(offsetof(umeshu_d3d11_create_device_params_t, adapter) == 16);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, context) == 16);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, resource) == 24);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, bounce_ptr) == 48);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, direct_ptr) == 64);

    printf("test_abi_layout: OK (ABI v%u, D3D11+D3D10+D3D9+D3D8, host_ptr_bits=%zu)\n",
           UMESHU_DXVK_ABI_VERSION, sizeof(void*) * 8u);
    return 0;
}
