#include "umeshu_dxmt_abi.h"
#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d8_abi.h"

#if __STDC_HOSTED__
#include <assert.h>
#include <stdio.h>
#include <string.h>
#else
_Static_assert(sizeof(void*) == 4, "freestanding i686 probe");
#endif

_Static_assert(sizeof(umeshu_dxgi_surface_info_params_t) == 56, "surface info");
_Static_assert(offsetof(umeshu_dxgi_surface_info_params_t, device) == 24, "surface owner");
_Static_assert(sizeof(umeshu_dxgi_surface_dc_params_t) == 56, "DXGI surface DC size");
_Static_assert(offsetof(umeshu_dxgi_surface_dc_params_t, out_dc) == 48, "DC offset");
_Static_assert(sizeof(umeshu_dxgi_query_device_params_t) == 40, "DXGI device query size");
_Static_assert(offsetof(umeshu_dxgi_query_device_params_t, out_device) == 32, "device handle");
_Static_assert(sizeof(umeshu_d3d11_create_context_state_params_t) == 96, "context state size");
_Static_assert(offsetof(umeshu_d3d11_create_context_state_params_t, out_state) == 88, "state handle");
_Static_assert(sizeof(umeshu_d3d11_swap_state_params_t) == 48, "swap state size");
_Static_assert(offsetof(umeshu_d3d11_swap_state_params_t, previous) == 32, "previous handle");
_Static_assert(sizeof(umeshu_d3d9_front_buffer_params_t) == 40, "front buffer size");
_Static_assert(offsetof(umeshu_d3d9_front_buffer_params_t, destination) == 24, "front buffer destination");
_Static_assert(sizeof(umeshu_d3d9_raster_params_t) == 40, "raster size");
_Static_assert(offsetof(umeshu_d3d9_raster_params_t, scan_line) == 32, "scan line offset");

_Static_assert(sizeof(umeshu_d3d8_raster_params_t) == 32, "D3D8 raster size");
_Static_assert(offsetof(umeshu_d3d8_raster_params_t, scan_line) == 28, "D3D8 scan line");
_Static_assert(sizeof(umeshu_d3d9_state_kv_params_t) == 40, "D3D9 state size");
_Static_assert(offsetof(umeshu_d3d9_state_kv_params_t, value) == 32, "D3D9 state value");

_Static_assert(sizeof(umeshu_d3d_color_params_t) == 1576, "color state");
_Static_assert(offsetof(umeshu_d3d_color_params_t, data) == 40, "color data");

_Static_assert(sizeof(umeshu_d3d_dirty_region_t) == 24, "dirty region");
_Static_assert(offsetof(umeshu_d3d_dirty_region_t, bounds) == 8, "region bounds");
_Static_assert(sizeof(umeshu_dxgi_swapchain_present_params_t) == 584, "DXGI present");
_Static_assert(offsetof(umeshu_dxgi_swapchain_present_params_t, dirty) == 40, "DXGI dirty list");
_Static_assert(offsetof(umeshu_dxgi_swapchain_present_params_t, scroll) == 560, "DXGI scroll");
_Static_assert(sizeof(umeshu_d3d8_present_call_params_t) == 96, "D3D8 present");
_Static_assert(offsetof(umeshu_d3d8_present_call_params_t, dirty) == 72, "D3D8 dirty offset");
_Static_assert(sizeof(umeshu_d3d9_present_call_params_t) == 104, "D3D9 present");
_Static_assert(offsetof(umeshu_d3d9_present_call_params_t, dirty) == 80, "D3D9 dirty offset");

_Static_assert(sizeof(umeshu_d3d8_material_params_t) == 96, "D3D8 material");
_Static_assert(sizeof(umeshu_d3d8_light_params_t) == 136, "D3D8 light");
_Static_assert(sizeof(umeshu_d3d9_material_params_t) == 96, "D3D9 material");
_Static_assert(sizeof(umeshu_d3d9_light_params_t) == 136, "D3D9 light");
_Static_assert(sizeof(umeshu_d3d9_scissor_params_t) == 40, "D3D9 scissor");
_Static_assert(sizeof(umeshu_d3d_clip_params_t) == 56, "clip state");
_Static_assert(offsetof(umeshu_d3d_clip_params_t, plane) == 32, "clip plane");
_Static_assert(offsetof(umeshu_d3d_clip_params_t, status) == 48, "clip status");

_Static_assert(offsetof(umeshu_d3d9_surf_get_dc_params_t, dc) == 24, "D3D9 GetDC");
_Static_assert(offsetof(umeshu_d3d9_surf_release_dc_params_t, dib) == 32, "D3D9 ReleaseDC");
_Static_assert(offsetof(umeshu_dxgi_surface_dib_params_t, dib) == 56, "DXGI DIB");

#if __STDC_HOSTED__
int main(void) {
    /* Handle packing / unpacking roundtrip across all API families */
    const uint32_t kinds[] = {
        UMESHU_DXMT_KIND_D3D11_TEXTURE2D,
        UMESHU_DXMT_KIND_D3D10_DEVICE,
        UMESHU_DXMT_KIND_D3D9_DEVICE,
        UMESHU_DXMT_KIND_D3D8_DEVICE,
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        umeshu_dxmt_handle_t h = umeshu_dxmt_make_handle(0x12345u + (uint32_t)i, kinds[i], 0xABCDEF01u);
        assert(umeshu_dxmt_handle_slot(h) == 0x12345u + (uint32_t)i);
        assert(umeshu_dxmt_handle_kind(h) == kinds[i]);
        assert(umeshu_dxmt_handle_gen(h) == 0xABCDEF01u);
        assert(h != UMESHU_DXMT_HANDLE_INVALID);
    }

    /* ABI header & struct layout runtime verification */
    assert(sizeof(umeshu_dxmt_call_header_t) == 16);
    assert(sizeof(umeshu_dxmt_ref_params_t) == 32);
    assert(sizeof(umeshu_dxmt_stats_params_t) == 72);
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
    assert(offsetof(umeshu_dxmt_ref_params_t, handle) == 16);
    assert(offsetof(umeshu_d3d11_create_device_params_t, adapter) == 16);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, context) == 16);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, resource) == 24);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, bounce_ptr) == 48);
    assert(offsetof(umeshu_d3d11_ctx_map_params_t, direct_ptr) == 64);

    printf("test_abi_layout: OK (ABI v%u, D3D11+D3D10+D3D9+D3D8, host_ptr_bits=%zu)\n",
           UMESHU_DXMT_ABI_VERSION, sizeof(void*) * 8u);
    return 0;
}
#endif
