#pragma once

#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d8_abi.h"

namespace umeshu::dxmt_native {

// Check the complete wire record before dispatching to any backend.
inline size_t minimumCallSize(uint32_t opcode) {
    switch (opcode) {
        case UMESHU_DXMT_OP_PING_INFO: return sizeof(umeshu_dxmt_ping_info_params_t);
        case UMESHU_DXMT_OP_ADDREF: return sizeof(umeshu_dxmt_ref_params_t);
        case UMESHU_DXMT_OP_RELEASE: return sizeof(umeshu_dxmt_ref_params_t);
        case UMESHU_DXMT_OP_GET_STATS: return sizeof(umeshu_dxmt_stats_params_t);
        case UMESHU_DXMT_OP_DXGI_CREATE_FACTORY: return sizeof(umeshu_dxgi_create_factory_params_t);
        case UMESHU_DXMT_OP_DXGI_FACTORY_ENUM_ADAPTERS: return sizeof(umeshu_dxgi_enum_adapters_params_t);
        case UMESHU_DXMT_OP_DXGI_FACTORY_CREATE_SWAPCHAIN: return sizeof(umeshu_dxgi_create_swapchain_params_t);
        case UMESHU_DXMT_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC: return sizeof(umeshu_dxgi_make_window_assoc_params_t);
        case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_DESC: return sizeof(umeshu_dxgi_adapter_get_desc_params_t);
        case UMESHU_DXMT_OP_DXGI_ADAPTER_ENUM_OUTPUTS: return sizeof(umeshu_dxgi_enum_outputs_params_t);
        case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DESC: return sizeof(umeshu_dxgi_output_get_desc_params_t);
        case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_PARENT: return sizeof(umeshu_dxgi_get_parent_params_t);
        case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DISPLAY_MODES: return sizeof(umeshu_dxgi_output_get_modes_params_t);
        case UMESHU_DXMT_OP_DXGI_OUTPUT_FIND_CLOSEST_MODE: return sizeof(umeshu_dxgi_output_find_mode_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT: return sizeof(umeshu_dxgi_swapchain_present_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER: return sizeof(umeshu_dxgi_swapchain_get_buffer_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_DESC: return sizeof(umeshu_dxgi_swapchain_get_desc_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS: return sizeof(umeshu_dxgi_swapchain_resize_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN: return sizeof(umeshu_dxgi_swapchain_fullscreen_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN: return sizeof(umeshu_dxgi_swapchain_fullscreen_params_t);
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_CONTAINING_OUTPUT: return sizeof(umeshu_dxgi_get_parent_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC: return sizeof(umeshu_dxgi_surface_dc_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC: return sizeof(umeshu_dxgi_surface_dc_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_MAP: return sizeof(umeshu_d3d11_ctx_map_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP: return sizeof(umeshu_d3d11_ctx_unmap_params_t);
        case UMESHU_DXMT_OP_DXGI_QUERY_D3D11_DEVICE: return sizeof(umeshu_dxgi_query_device_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC: return sizeof(umeshu_dxgi_surface_info_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE: return sizeof(umeshu_dxgi_surface_info_params_t);
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_PARENT: return sizeof(umeshu_dxgi_surface_info_params_t);
        case UMESHU_DXMT_OP_D3D11_CREATE_DEVICE: return sizeof(umeshu_d3d11_create_device_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_FEATURE_LEVEL: return sizeof(umeshu_d3d11_device_query_u32_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_IMM_CONTEXT: return sizeof(umeshu_d3d11_device_context_out_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT: return sizeof(umeshu_d3d11_device_context_out_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BUFFER: return sizeof(umeshu_d3d11_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE2D: return sizeof(umeshu_d3d11_create_texture2d_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV: return sizeof(umeshu_d3d11_create_rtv_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DSV: return sizeof(umeshu_d3d11_create_dsv_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SRV: return sizeof(umeshu_d3d11_create_srv_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_VS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_PS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT: return sizeof(umeshu_d3d11_create_input_layout_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RASTER_STATE: return sizeof(umeshu_d3d11_create_raster_state_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BLEND_STATE: return sizeof(umeshu_d3d11_create_blend_state_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEPTH_STATE: return sizeof(umeshu_d3d11_create_depth_state_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE: return sizeof(umeshu_d3d11_create_sampler_state_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_QUERY: return sizeof(umeshu_d3d11_create_query_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT: return sizeof(umeshu_d3d11_device_query_u32_params_t);
        case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO: return sizeof(umeshu_d3d11_resource_info_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_ADAPTER: return sizeof(umeshu_dxgi_get_parent_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_MS_QUALITY: return sizeof(umeshu_d3d11_device_ms_quality_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT: return sizeof(umeshu_d3d11_device_check_feature_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE1D: return sizeof(umeshu_d3d11_create_texture1d_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE3D: return sizeof(umeshu_d3d11_create_texture3d_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_UAV: return sizeof(umeshu_d3d11_create_uav_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CS: return sizeof(umeshu_d3d11_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_SHARED_HANDLE: return sizeof(umeshu_d3d11_resource_shared_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE: return sizeof(umeshu_d3d11_device_open_shared_params_t);
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE: return sizeof(umeshu_d3d11_create_context_state_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV: return sizeof(umeshu_d3d11_ctx_clear_rtv_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_DSV: return sizeof(umeshu_d3d11_ctx_clear_dsv_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS: return sizeof(umeshu_d3d11_ctx_ia_set_vb_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INDEX_BUFFER: return sizeof(umeshu_d3d11_ctx_ia_set_ib_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_TOPOLOGY: return sizeof(umeshu_d3d11_ctx_set_u32_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_STATE: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_VIEWPORTS: return sizeof(umeshu_d3d11_ctx_rs_set_viewports_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS: return sizeof(umeshu_d3d11_ctx_rs_set_scissors_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RENDER_TARGETS: return sizeof(umeshu_d3d11_ctx_om_set_rtvs_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_BLEND_STATE: return sizeof(umeshu_d3d11_ctx_om_set_blend_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_DEPTH_STATE: return sizeof(umeshu_d3d11_ctx_om_set_depth_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW: return sizeof(umeshu_d3d11_ctx_draw_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED: return sizeof(umeshu_d3d11_ctx_draw_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_MAP: return sizeof(umeshu_d3d11_ctx_map_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_UNMAP: return sizeof(umeshu_d3d11_ctx_unmap_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_UPDATE_SUBRESOURCE: return sizeof(umeshu_d3d11_ctx_update_subresource_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_COPY_RESOURCE: return sizeof(umeshu_d3d11_ctx_copy_resource_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION: return sizeof(umeshu_d3d11_ctx_copy_region_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_BEGIN: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_END: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GET_DATA: return sizeof(umeshu_d3d11_ctx_get_data_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_FLUSH: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_STATE: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_FINISH_CMDLIST: return sizeof(umeshu_d3d11_ctx_finish_cmdlist_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_EXECUTE_CMDLIST: return sizeof(umeshu_d3d11_ctx_execute_cmdlist_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED: return sizeof(umeshu_d3d11_ctx_draw_instanced_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED: return sizeof(umeshu_d3d11_ctx_draw_instanced_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SHADER: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS: return sizeof(umeshu_d3d11_ctx_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_UAVS: return sizeof(umeshu_d3d11_ctx_set_uavs_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH: return sizeof(umeshu_d3d11_ctx_dispatch_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT: return sizeof(umeshu_d3d11_ctx_indirect_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT: return sizeof(umeshu_d3d11_ctx_indirect_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT: return sizeof(umeshu_d3d11_ctx_indirect_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_GENERATE_MIPS: return sizeof(umeshu_d3d11_ctx_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_RESOLVE_SUBRESOURCE: return sizeof(umeshu_d3d11_ctx_resolve_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS: return sizeof(umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_UINT: return sizeof(umeshu_d3d11_ctx_clear_uav_uint_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_FLOAT: return sizeof(umeshu_d3d11_ctx_clear_rtv_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD: return sizeof(umeshu_d3d11_ctx_min_lod_params_t);
        case UMESHU_DXMT_OP_D3D11_CTX_SWAP_STATE: return sizeof(umeshu_d3d11_swap_state_params_t);
        case UMESHU_DXMT_OP_D3D10_CREATE_DEVICE: return sizeof(umeshu_d3d10_create_device_params_t);
        case UMESHU_DXMT_OP_D3D10_SWAPCHAIN_GET_BUFFER: return sizeof(umeshu_dxgi_swapchain_get_buffer_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_GET_FEATURE_LEVEL: return sizeof(umeshu_d3d10_device_query_u32_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT: return sizeof(umeshu_d3d10_device_query_u32_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BUFFER: return sizeof(umeshu_d3d10_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_TEXTURE2D: return sizeof(umeshu_d3d10_create_texture2d_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RTV: return sizeof(umeshu_d3d10_create_rtv_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DSV: return sizeof(umeshu_d3d10_create_dsv_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV: return sizeof(umeshu_d3d10_create_srv_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV1: return sizeof(umeshu_d3d10_create_srv_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_VS: return sizeof(umeshu_d3d10_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_PS: return sizeof(umeshu_d3d10_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_GS: return sizeof(umeshu_d3d10_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT: return sizeof(umeshu_d3d10_create_input_layout_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RASTER_STATE: return sizeof(umeshu_d3d10_create_raster_state_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE: return sizeof(umeshu_d3d10_create_blend_state_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE1: return sizeof(umeshu_d3d10_create_blend_state1_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DEPTH_STATE: return sizeof(umeshu_d3d10_create_depth_state_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE: return sizeof(umeshu_d3d10_create_sampler_state_params_t);
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_QUERY: return sizeof(umeshu_d3d10_create_query_params_t);
        case UMESHU_DXMT_OP_D3D10_RESOURCE_GET_INFO: return sizeof(umeshu_d3d10_resource_info_params_t);
        case UMESHU_DXMT_OP_D3D10_CLEAR_RTV: return sizeof(umeshu_d3d10_clear_rtv_params_t);
        case UMESHU_DXMT_OP_D3D10_CLEAR_DSV: return sizeof(umeshu_d3d10_clear_dsv_params_t);
        case UMESHU_DXMT_OP_D3D10_IA_SET_INPUT_LAYOUT: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_IA_SET_VERTEX_BUFFERS: return sizeof(umeshu_d3d10_ia_set_vb_params_t);
        case UMESHU_DXMT_OP_D3D10_IA_SET_INDEX_BUFFER: return sizeof(umeshu_d3d10_ia_set_ib_params_t);
        case UMESHU_DXMT_OP_D3D10_IA_SET_TOPOLOGY: return sizeof(umeshu_d3d10_set_u32_params_t);
        case UMESHU_DXMT_OP_D3D10_VS_SET_SHADER: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_VS_SET_CBUFFERS: return sizeof(umeshu_d3d10_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D10_PS_SET_SHADER: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_PS_SET_CBUFFERS: return sizeof(umeshu_d3d10_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D10_PS_SET_SRVS: return sizeof(umeshu_d3d10_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D10_PS_SET_SAMPLERS: return sizeof(umeshu_d3d10_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D10_GS_SET_SHADER: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_GS_SET_CBUFFERS: return sizeof(umeshu_d3d10_set_slots_params_t);
        case UMESHU_DXMT_OP_D3D10_RS_SET_STATE: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_RS_SET_VIEWPORTS: return sizeof(umeshu_d3d10_rs_set_viewports_params_t);
        case UMESHU_DXMT_OP_D3D10_RS_SET_SCISSOR_RECTS: return sizeof(umeshu_d3d10_rs_set_scissors_params_t);
        case UMESHU_DXMT_OP_D3D10_OM_SET_RENDER_TARGETS: return sizeof(umeshu_d3d10_om_set_rtvs_params_t);
        case UMESHU_DXMT_OP_D3D10_OM_SET_BLEND_STATE: return sizeof(umeshu_d3d10_om_set_blend_params_t);
        case UMESHU_DXMT_OP_D3D10_OM_SET_DEPTH_STATE: return sizeof(umeshu_d3d10_om_set_depth_params_t);
        case UMESHU_DXMT_OP_D3D10_DRAW: return sizeof(umeshu_d3d10_draw_params_t);
        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED: return sizeof(umeshu_d3d10_draw_params_t);
        case UMESHU_DXMT_OP_D3D10_DRAW_INSTANCED: return sizeof(umeshu_d3d10_draw_instanced_params_t);
        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED_INSTANCED: return sizeof(umeshu_d3d10_draw_instanced_params_t);
        case UMESHU_DXMT_OP_D3D10_UPDATE_SUBRESOURCE: return sizeof(umeshu_d3d10_update_subresource_params_t);
        case UMESHU_DXMT_OP_D3D10_COPY_RESOURCE: return sizeof(umeshu_d3d10_copy_resource_params_t);
        case UMESHU_DXMT_OP_D3D10_COPY_SUBRESOURCE_REGION: return sizeof(umeshu_d3d10_copy_region_params_t);
        case UMESHU_DXMT_OP_D3D10_FLUSH: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_CLEAR_STATE: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_GENERATE_MIPS: return sizeof(umeshu_d3d10_set_handle_params_t);
        case UMESHU_DXMT_OP_D3D10_RESOLVE_SUBRESOURCE: return sizeof(umeshu_d3d10_resolve_subresource_params_t);
        case UMESHU_DXMT_OP_D3D10_BUFFER_MAP: return sizeof(umeshu_d3d10_map_params_t);
        case UMESHU_DXMT_OP_D3D10_BUFFER_UNMAP: return sizeof(umeshu_d3d10_unmap_params_t);
        case UMESHU_DXMT_OP_D3D10_TEX2D_MAP: return sizeof(umeshu_d3d10_map_params_t);
        case UMESHU_DXMT_OP_D3D10_TEX2D_UNMAP: return sizeof(umeshu_d3d10_unmap_params_t);
        case UMESHU_DXMT_OP_D3D10_QUERY_BEGIN: return sizeof(umeshu_d3d10_query_op_params_t);
        case UMESHU_DXMT_OP_D3D10_QUERY_END: return sizeof(umeshu_d3d10_query_op_params_t);
        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA: return sizeof(umeshu_d3d10_query_get_data_params_t);
        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA_SIZE: return sizeof(umeshu_d3d10_query_op_params_t);
        case UMESHU_DXMT_OP_D3D9_CREATE: return sizeof(umeshu_d3d9_create_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT: return sizeof(umeshu_d3d9_adapter_count_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER: return sizeof(umeshu_d3d9_adapter_identifier_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT: return sizeof(umeshu_d3d9_adapter_mode_count_params_t);
        case UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES: return sizeof(umeshu_d3d9_enum_adapter_modes_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE: return sizeof(umeshu_d3d9_adapter_display_mode_params_t);
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE: return sizeof(umeshu_d3d9_check_device_type_params_t);
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT: return sizeof(umeshu_d3d9_check_device_format_params_t);
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE: return sizeof(umeshu_d3d9_check_multisample_params_t);
        case UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH: return sizeof(umeshu_d3d9_check_ds_match_params_t);
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV: return sizeof(umeshu_d3d9_check_format_conv_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS: return sizeof(umeshu_d3d9_get_caps_params_t);
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR: return sizeof(umeshu_d3d9_get_monitor_params_t);
        case UMESHU_DXMT_OP_D3D9_CREATE_DEVICE: return sizeof(umeshu_d3d9_create_device_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D: return sizeof(umeshu_d3d9_dev_handle_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS: return sizeof(umeshu_d3d9_get_caps_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE: return sizeof(umeshu_d3d9_dev_display_mode_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS: return sizeof(umeshu_d3d9_dev_creation_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_RESET: return sizeof(umeshu_d3d9_dev_reset_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_PRESENT: return sizeof(umeshu_d3d9_present_call_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER: return sizeof(umeshu_d3d9_get_back_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN: return sizeof(umeshu_d3d9_create_swapchain_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN: return sizeof(umeshu_d3d9_dev_handle_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER: return sizeof(umeshu_d3d9_front_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS: return sizeof(umeshu_d3d9_raster_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK: return sizeof(umeshu_d3d9_raster_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_END_SCENE: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CLEAR: return sizeof(umeshu_d3d9_clear_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM: return sizeof(umeshu_d3d9_transform_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM: return sizeof(umeshu_d3d9_transform_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT: return sizeof(umeshu_d3d9_viewport_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT: return sizeof(umeshu_d3d9_viewport_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL: return sizeof(umeshu_d3d9_material_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT: return sizeof(umeshu_d3d9_light_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK: return sizeof(umeshu_d3d9_state_block_create_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK: return sizeof(umeshu_d3d9_state_block_create_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE: return sizeof(umeshu_d3d9_set_texture_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE: return sizeof(umeshu_d3d9_set_texture_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT: return sizeof(umeshu_d3d9_scissor_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE: return sizeof(umeshu_d3d_color_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL: return sizeof(umeshu_d3d9_material_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT: return sizeof(umeshu_d3d9_light_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT: return sizeof(umeshu_d3d9_scissor_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE: return sizeof(umeshu_d3d_clip_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE: return sizeof(umeshu_d3d9_create_texture_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER: return sizeof(umeshu_d3d9_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER: return sizeof(umeshu_d3d9_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET: return sizeof(umeshu_d3d9_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL: return sizeof(umeshu_d3d9_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE: return sizeof(umeshu_d3d9_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE: return sizeof(umeshu_d3d9_update_surface_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE: return sizeof(umeshu_d3d9_two_handle_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA: return sizeof(umeshu_d3d9_two_handle_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT: return sizeof(umeshu_d3d9_stretch_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL: return sizeof(umeshu_d3d9_color_fill_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET: return sizeof(umeshu_d3d9_set_target_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET: return sizeof(umeshu_d3d9_dev_handle_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL: return sizeof(umeshu_d3d9_set_target_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL: return sizeof(umeshu_d3d9_dev_handle_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL: return sizeof(umeshu_d3d9_create_vertex_decl_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL: return sizeof(umeshu_d3d9_set_object_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_FVF: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS: return sizeof(umeshu_d3d9_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS: return sizeof(umeshu_d3d9_set_object_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS: return sizeof(umeshu_d3d9_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS: return sizeof(umeshu_d3d9_set_object_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B: return sizeof(umeshu_d3d9_set_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE: return sizeof(umeshu_d3d9_set_stream_source_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ: return sizeof(umeshu_d3d9_state_kv_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES: return sizeof(umeshu_d3d9_set_object_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE: return sizeof(umeshu_d3d9_draw_primitive_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM: return sizeof(umeshu_d3d9_draw_indexed_prim_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP: return sizeof(umeshu_d3d9_draw_up_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP: return sizeof(umeshu_d3d9_draw_up_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY: return sizeof(umeshu_d3d9_create_query_params_t);
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FVF: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_SC_PRESENT: return sizeof(umeshu_d3d9_present_call_params_t);
        case UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER: return sizeof(umeshu_d3d9_get_back_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS: return sizeof(umeshu_d3d9_sc_present_params_t);
        case UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER: return sizeof(umeshu_d3d9_front_buffer_params_t);
        case UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS: return sizeof(umeshu_d3d9_raster_params_t);
        case UMESHU_DXMT_OP_D3D9_SURF_GET_DESC: return sizeof(umeshu_d3d9_surf_desc_params_t);
        case UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT: return sizeof(umeshu_d3d9_lock_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT: return sizeof(umeshu_d3d9_unlock_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_SURF_GET_DC: return sizeof(umeshu_d3d9_surf_dc_params_t);
        case UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC: return sizeof(umeshu_d3d9_surf_dc_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC: return sizeof(umeshu_d3d9_surf_desc_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL: return sizeof(umeshu_d3d9_tex_surface_level_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT: return sizeof(umeshu_d3d9_lock_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT: return sizeof(umeshu_d3d9_unlock_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT: return sizeof(umeshu_d3d9_tex_add_dirty_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_BUF_LOCK: return sizeof(umeshu_d3d9_buf_lock_params_t);
        case UMESHU_DXMT_OP_D3D9_BUF_UNLOCK: return sizeof(umeshu_d3d9_unlock_rect_params_t);
        case UMESHU_DXMT_OP_D3D9_BUF_GET_DESC: return sizeof(umeshu_d3d9_buf_desc_params_t);
        case UMESHU_DXMT_OP_D3D9_SB_CAPTURE: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_SB_APPLY: return sizeof(umeshu_d3d9_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_QUERY_ISSUE: return sizeof(umeshu_d3d9_dev_u32_out_params_t);
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA: return sizeof(umeshu_d3d9_query_get_data_params_t);
        case UMESHU_DXMT_OP_D3D8_CREATE: return sizeof(umeshu_d3d8_create_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_COUNT: return sizeof(umeshu_d3d8_u32_query_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_IDENTIFIER: return sizeof(umeshu_d3d8_adapter_ident_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MODE_COUNT: return sizeof(umeshu_d3d8_u32_query_params_t);
        case UMESHU_DXMT_OP_D3D8_ENUM_ADAPTER_MODES: return sizeof(umeshu_d3d8_display_mode_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_DISPLAY_MODE: return sizeof(umeshu_d3d8_display_mode_params_t);
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_TYPE: return sizeof(umeshu_d3d8_check_params_t);
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_FORMAT: return sizeof(umeshu_d3d8_check_params_t);
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_MULTISAMPLE: return sizeof(umeshu_d3d8_check_params_t);
        case UMESHU_DXMT_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH: return sizeof(umeshu_d3d8_check_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_DEVICE_CAPS: return sizeof(umeshu_d3d8_caps_params_t);
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MONITOR: return sizeof(umeshu_d3d8_u64_query_params_t);
        case UMESHU_DXMT_OP_D3D8_CREATE_DEVICE: return sizeof(umeshu_d3d8_create_device_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_TEST_COOP_LEVEL: return sizeof(umeshu_d3d8_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_AVAIL_TEX_MEM: return sizeof(umeshu_d3d8_u32_query_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DIRECT3D: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEVICE_CAPS: return sizeof(umeshu_d3d8_caps_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DISPLAY_MODE: return sizeof(umeshu_d3d8_display_mode_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_CREATION_PARAMS: return sizeof(umeshu_d3d8_creation_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_RESET: return sizeof(umeshu_d3d8_reset_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_PRESENT: return sizeof(umeshu_d3d8_present_call_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_BACK_BUFFER: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_SWAPCHAIN: return sizeof(umeshu_d3d8_create_swapchain_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_SCENE: return sizeof(umeshu_d3d8_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_END_SCENE: return sizeof(umeshu_d3d8_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CLEAR: return sizeof(umeshu_d3d8_clear_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RASTER_STATUS: return sizeof(umeshu_d3d8_raster_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TRANSFORM: return sizeof(umeshu_d3d8_transform_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TRANSFORM: return sizeof(umeshu_d3d8_transform_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VIEWPORT: return sizeof(umeshu_d3d8_viewport_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_VIEWPORT: return sizeof(umeshu_d3d8_viewport_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_MATERIAL: return sizeof(umeshu_d3d8_material_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_LIGHT: return sizeof(umeshu_d3d8_light_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_LIGHT_ENABLE: return sizeof(umeshu_d3d8_light_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_STATE: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_STATE: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_STATE_BLOCK: return sizeof(umeshu_d3d8_dev_simple_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_END_STATE_BLOCK: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_APPLY_STATE_BLOCK: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CAPTURE_STATE_BLOCK: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_STATE_BLOCK: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_STATE_BLOCK: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TEXTURE: return sizeof(umeshu_d3d8_texture_stage_obj_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TEXTURE: return sizeof(umeshu_d3d8_texture_stage_obj_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TSS: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TSS: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_COLOR_STATE: return sizeof(umeshu_d3d_color_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_MATERIAL: return sizeof(umeshu_d3d8_material_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT: return sizeof(umeshu_d3d8_light_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT_ENABLE: return sizeof(umeshu_d3d8_light_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CLIP_STATE: return sizeof(umeshu_d3d_clip_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_TEXTURE: return sizeof(umeshu_d3d8_create_texture_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_BUFFER: return sizeof(umeshu_d3d8_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_INDEX_BUFFER: return sizeof(umeshu_d3d8_create_buffer_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_RENDER_TARGET: return sizeof(umeshu_d3d8_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_DEPTH_STENCIL: return sizeof(umeshu_d3d8_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_IMAGE_SURFACE: return sizeof(umeshu_d3d8_create_surface_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_COPY_RECTS: return sizeof(umeshu_d3d8_copy_rects_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_UPDATE_TEXTURE: return sizeof(umeshu_d3d8_two_obj_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_FRONT_BUFFER: return sizeof(umeshu_d3d8_two_obj_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_TARGET: return sizeof(umeshu_d3d8_two_obj_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_TARGET: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEPTH_STENCIL: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_SHADER: return sizeof(umeshu_d3d8_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VERTEX_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_VERTEX_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_VERTEX_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VS_CONST: return sizeof(umeshu_d3d8_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_PIXEL_SHADER: return sizeof(umeshu_d3d8_create_shader_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_PIXEL_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_GET_PIXEL_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_PIXEL_SHADER: return sizeof(umeshu_d3d8_state_u32_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_PS_CONST: return sizeof(umeshu_d3d8_shader_const_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_STREAM_SOURCE: return sizeof(umeshu_d3d8_set_stream_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_SET_INDICES: return sizeof(umeshu_d3d8_set_stream_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE: return sizeof(umeshu_d3d8_draw_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM: return sizeof(umeshu_d3d8_draw_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE_UP: return sizeof(umeshu_d3d8_draw_params_t);
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP: return sizeof(umeshu_d3d8_draw_params_t);
        case UMESHU_DXMT_OP_D3D8_SC_PRESENT: return sizeof(umeshu_d3d8_present_call_params_t);
        case UMESHU_DXMT_OP_D3D8_SC_GET_BACK_BUFFER: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_SURF_GET_DESC: return sizeof(umeshu_d3d8_surface_desc_params_t);
        case UMESHU_DXMT_OP_D3D8_SURF_LOCK_RECT: return sizeof(umeshu_d3d8_lock_rect_params_t);
        case UMESHU_DXMT_OP_D3D8_SURF_UNLOCK_RECT: return sizeof(umeshu_d3d8_unlock_rect_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_COUNT: return sizeof(umeshu_d3d8_u32_query_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_DESC: return sizeof(umeshu_d3d8_surface_desc_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_GET_SURFACE_LEVEL: return sizeof(umeshu_d3d8_dev_get_object_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_LOCK_RECT: return sizeof(umeshu_d3d8_lock_rect_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_UNLOCK_RECT: return sizeof(umeshu_d3d8_unlock_rect_params_t);
        case UMESHU_DXMT_OP_D3D8_TEX_ADD_DIRTY_RECT: return sizeof(umeshu_d3d8_tex_add_dirty_rect_params_t);
        case UMESHU_DXMT_OP_D3D8_BUF_LOCK: return sizeof(umeshu_d3d8_buf_lock_params_t);
        case UMESHU_DXMT_OP_D3D8_BUF_UNLOCK: return sizeof(umeshu_d3d8_buf_unlock_params_t);
        case UMESHU_DXMT_OP_D3D8_BUF_GET_DESC: return sizeof(umeshu_d3d8_buffer_desc_params_t);
        default: return sizeof(umeshu_dxmt_call_header_t);
    }
}

// Explicit allowlist of opcodes audited for 32-bit high-address window mode
// (every embedded pointer, length, direction, instance, and lifetime verified).
// Unadapted and unknown opcodes are rejected in
// window mode while preserving existing identity-mode behavior.
inline bool isOpcodeAdaptedForWindowMode(uint32_t opcode) {
    switch (opcode) {
        /* D3D10 */
        case UMESHU_DXMT_OP_D3D10_CREATE_DEVICE:
        case UMESHU_DXMT_OP_D3D10_SWAPCHAIN_GET_BUFFER:
        case UMESHU_DXMT_OP_D3D10_DEVICE_GET_FEATURE_LEVEL:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BUFFER:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_TEXTURE2D:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RTV:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DSV:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV1:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_VS:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_PS:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_GS:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RASTER_STATE:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE1:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DEPTH_STATE:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_QUERY:
        case UMESHU_DXMT_OP_D3D10_RESOURCE_GET_INFO:
        case UMESHU_DXMT_OP_D3D10_CLEAR_RTV:
        case UMESHU_DXMT_OP_D3D10_CLEAR_DSV:
        case UMESHU_DXMT_OP_D3D10_IA_SET_INPUT_LAYOUT:
        case UMESHU_DXMT_OP_D3D10_IA_SET_VERTEX_BUFFERS:
        case UMESHU_DXMT_OP_D3D10_IA_SET_INDEX_BUFFER:
        case UMESHU_DXMT_OP_D3D10_IA_SET_TOPOLOGY:
        case UMESHU_DXMT_OP_D3D10_VS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D10_VS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D10_PS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D10_GS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D10_GS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_RS_SET_STATE:
        case UMESHU_DXMT_OP_D3D10_RS_SET_VIEWPORTS:
        case UMESHU_DXMT_OP_D3D10_RS_SET_SCISSOR_RECTS:
        case UMESHU_DXMT_OP_D3D10_OM_SET_RENDER_TARGETS:
        case UMESHU_DXMT_OP_D3D10_OM_SET_BLEND_STATE:
        case UMESHU_DXMT_OP_D3D10_OM_SET_DEPTH_STATE:
        case UMESHU_DXMT_OP_D3D10_DRAW:
        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED:
        case UMESHU_DXMT_OP_D3D10_DRAW_INSTANCED:
        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED_INSTANCED:
        case UMESHU_DXMT_OP_D3D10_UPDATE_SUBRESOURCE:
        case UMESHU_DXMT_OP_D3D10_COPY_RESOURCE:
        case UMESHU_DXMT_OP_D3D10_COPY_SUBRESOURCE_REGION:
        case UMESHU_DXMT_OP_D3D10_FLUSH:
        case UMESHU_DXMT_OP_D3D10_CLEAR_STATE:
        case UMESHU_DXMT_OP_D3D10_GENERATE_MIPS:
        case UMESHU_DXMT_OP_D3D10_RESOLVE_SUBRESOURCE:
        case UMESHU_DXMT_OP_D3D10_BUFFER_MAP:
        case UMESHU_DXMT_OP_D3D10_BUFFER_UNMAP:
        case UMESHU_DXMT_OP_D3D10_TEX2D_MAP:
        case UMESHU_DXMT_OP_D3D10_TEX2D_UNMAP:
        case UMESHU_DXMT_OP_D3D10_QUERY_BEGIN:
        case UMESHU_DXMT_OP_D3D10_QUERY_END:
        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA:
        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA_SIZE:
        /* Core */
        case UMESHU_DXMT_OP_PING_INFO:
        case UMESHU_DXMT_OP_ADDREF:
        case UMESHU_DXMT_OP_RELEASE:
        case UMESHU_DXMT_OP_GET_STATS:
        /* D3D8 */
        case UMESHU_DXMT_OP_D3D8_CREATE:
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_COUNT:
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_IDENTIFIER:
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MODE_COUNT:
        case UMESHU_DXMT_OP_D3D8_ENUM_ADAPTER_MODES:
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_DISPLAY_MODE:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_TYPE:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_FORMAT:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_MULTISAMPLE:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH:
        case UMESHU_DXMT_OP_D3D8_GET_DEVICE_CAPS:
        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MONITOR:
        case UMESHU_DXMT_OP_D3D8_CREATE_DEVICE:
        case UMESHU_DXMT_OP_D3D8_DEV_TEST_COOP_LEVEL:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_AVAIL_TEX_MEM:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DIRECT3D:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEVICE_CAPS:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DISPLAY_MODE:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_CREATION_PARAMS:
        case UMESHU_DXMT_OP_D3D8_DEV_RESET:
        case UMESHU_DXMT_OP_D3D8_DEV_PRESENT:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_BACK_BUFFER:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_SWAPCHAIN:
        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_SCENE:
        case UMESHU_DXMT_OP_D3D8_DEV_END_SCENE:
        case UMESHU_DXMT_OP_D3D8_DEV_CLEAR:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TRANSFORM:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TRANSFORM:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VIEWPORT:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_VIEWPORT:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_MATERIAL:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_LIGHT:
        case UMESHU_DXMT_OP_D3D8_DEV_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_STATE:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_STATE:
        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_END_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_APPLY_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_CAPTURE_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TEXTURE:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TEXTURE:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TSS:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_TSS:
        case UMESHU_DXMT_OP_D3D8_DEV_COLOR_STATE:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_MATERIAL:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D8_DEV_CLIP_STATE:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_TEXTURE:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_BUFFER:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_INDEX_BUFFER:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_IMAGE_SURFACE:
        case UMESHU_DXMT_OP_D3D8_DEV_COPY_RECTS:
        case UMESHU_DXMT_OP_D3D8_DEV_UPDATE_TEXTURE:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_FRONT_BUFFER:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VERTEX_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_VERTEX_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_VERTEX_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_VS_CONST:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_PIXEL_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_PIXEL_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_GET_PIXEL_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_PIXEL_SHADER:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_PS_CONST:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_STREAM_SOURCE:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_INDICES:
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE:
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM:
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE_UP:
        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP:
        case UMESHU_DXMT_OP_D3D8_SC_PRESENT:
        case UMESHU_DXMT_OP_D3D8_SC_GET_BACK_BUFFER:
        case UMESHU_DXMT_OP_D3D8_SURF_GET_DESC:
        case UMESHU_DXMT_OP_D3D8_SURF_LOCK_RECT:
        case UMESHU_DXMT_OP_D3D8_SURF_UNLOCK_RECT:
        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_COUNT:
        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_DESC:
        case UMESHU_DXMT_OP_D3D8_TEX_GET_SURFACE_LEVEL:
        case UMESHU_DXMT_OP_D3D8_TEX_LOCK_RECT:
        case UMESHU_DXMT_OP_D3D8_TEX_UNLOCK_RECT:
        case UMESHU_DXMT_OP_D3D8_TEX_ADD_DIRTY_RECT:
        case UMESHU_DXMT_OP_D3D8_BUF_LOCK:
        case UMESHU_DXMT_OP_D3D8_BUF_UNLOCK:
        case UMESHU_DXMT_OP_D3D8_BUF_GET_DESC:
        /* DXGI */
        case UMESHU_DXMT_OP_DXGI_CREATE_FACTORY:
        case UMESHU_DXMT_OP_DXGI_FACTORY_ENUM_ADAPTERS:
        case UMESHU_DXMT_OP_DXGI_FACTORY_CREATE_SWAPCHAIN:
        case UMESHU_DXMT_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC:
        case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_DESC:
        case UMESHU_DXMT_OP_DXGI_ADAPTER_ENUM_OUTPUTS:
        case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DESC:
        case UMESHU_DXMT_OP_DXGI_ADAPTER_GET_PARENT:
        case UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DISPLAY_MODES:
        case UMESHU_DXMT_OP_DXGI_OUTPUT_FIND_CLOSEST_MODE:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_DESC:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN:
        case UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_CONTAINING_OUTPUT:
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC:
        case UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC:
        case UMESHU_DXMT_OP_DXGI_SURFACE_MAP:
        case UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP:
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC:
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE:
        case UMESHU_DXMT_OP_DXGI_SURFACE_GET_PARENT:
        /* D3D11 */
        case UMESHU_DXMT_OP_D3D11_CREATE_DEVICE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_FEATURE_LEVEL:
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_IMM_CONTEXT:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BUFFER:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE2D:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DSV:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SRV:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_VS:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_PS:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RASTER_STATE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BLEND_STATE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEPTH_STATE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_QUERY:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT:
        case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO:
        case UMESHU_DXMT_OP_D3D11_DEVICE_GET_ADAPTER:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_MS_QUALITY:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE1D:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE3D:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_UAV:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CS:
        case UMESHU_DXMT_OP_D3D11_RESOURCE_GET_SHARED_HANDLE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE:
        case UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE:
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV:
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_DSV:
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT:
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INDEX_BUFFER:
        case UMESHU_DXMT_OP_D3D11_CTX_IA_SET_TOPOLOGY:
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_STATE:
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_VIEWPORTS:
        case UMESHU_DXMT_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS:
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RENDER_TARGETS:
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_BLEND_STATE:
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_DEPTH_STATE:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED:
        case UMESHU_DXMT_OP_D3D11_CTX_MAP:
        case UMESHU_DXMT_OP_D3D11_CTX_UNMAP:
        case UMESHU_DXMT_OP_D3D11_CTX_UPDATE_SUBRESOURCE:
        case UMESHU_DXMT_OP_D3D11_CTX_COPY_RESOURCE:
        case UMESHU_DXMT_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION:
        case UMESHU_DXMT_OP_D3D11_CTX_BEGIN:
        case UMESHU_DXMT_OP_D3D11_CTX_END:
        case UMESHU_DXMT_OP_D3D11_CTX_GET_DATA:
        case UMESHU_DXMT_OP_D3D11_CTX_FLUSH:
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_STATE:
        case UMESHU_DXMT_OP_D3D11_CTX_FINISH_CMDLIST:
        case UMESHU_DXMT_OP_D3D11_CTX_EXECUTE_CMDLIST:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED:
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SHADER:
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS:
        case UMESHU_DXMT_OP_D3D11_CTX_CS_SET_UAVS:
        case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH:
        case UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT:
        case UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT:
        case UMESHU_DXMT_OP_D3D11_CTX_GENERATE_MIPS:
        case UMESHU_DXMT_OP_D3D11_CTX_RESOLVE_SUBRESOURCE:
        case UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS:
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_UINT:
        case UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_FLOAT:
        case UMESHU_DXMT_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD:
        case UMESHU_DXMT_OP_D3D11_CTX_SWAP_STATE:
        /* D3D9 (complete audited sample, including Surface GetDC/ReleaseDC DIB) */
        case UMESHU_DXMT_OP_D3D9_CREATE:
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT:
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER:
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT:
        case UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES:
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV:
        case UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS:
        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR:
        case UMESHU_DXMT_OP_D3D9_CREATE_DEVICE:
        case UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS:
        case UMESHU_DXMT_OP_D3D9_DEV_RESET:
        case UMESHU_DXMT_OP_D3D9_DEV_PRESENT:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK:
        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE:
        case UMESHU_DXMT_OP_D3D9_DEV_END_SCENE:
        case UMESHU_DXMT_OP_D3D9_DEV_CLEAR:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT:
        case UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ:
        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT:
        case UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE:
        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE:
        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA:
        case UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT:
        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_FVF:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES:
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE:
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM:
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP:
        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FVF:
        case UMESHU_DXMT_OP_D3D9_SC_PRESENT:
        case UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER:
        case UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS:
        case UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER:
        case UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_SURF_GET_DESC:
        case UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT:
        case UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT:
        case UMESHU_DXMT_OP_D3D9_SURF_GET_DC:
        case UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC:
        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT:
        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC:
        case UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL:
        case UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT:
        case UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT:
        case UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT:
        case UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER:
        case UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS:
        case UMESHU_DXMT_OP_D3D9_BUF_LOCK:
        case UMESHU_DXMT_OP_D3D9_BUF_UNLOCK:
        case UMESHU_DXMT_OP_D3D9_BUF_GET_DESC:
        case UMESHU_DXMT_OP_D3D9_SB_CAPTURE:
        case UMESHU_DXMT_OP_D3D9_SB_APPLY:
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE:
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE:
        case UMESHU_DXMT_OP_D3D9_QUERY_ISSUE:
        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA:
            return true;
        default:
            return false;
    }
}

} // namespace umeshu::dxmt_native
