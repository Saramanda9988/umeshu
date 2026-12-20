#ifndef UMESHU_DXVK_D3D10_ABI_H
#define UMESHU_DXVK_D3D10_ABI_H

/*
 * Cross-architecture in-process ABI for Direct3D 10 / 10.1 between x86 32-bit
 * PE proxy DLLs (d3d10core.dll, d3d10.dll, d3d10_1.dll) and the ARM64 native
 * DXVK Unix backend (libdxvk_d3d10core.so via libwine_dxvk_native.so).
 *
 * Rules:
 *  - Fixed-width fields only, zero implicit compiler padding (-Wpadded clean).
 *  - Opcodes live strictly in 0x0400u..0x04FFu (0x0401u is already defined in
 *    umeshu_dxvk_abi.h as UMESHU_DXVK_OP_D3D10_SWAPCHAIN_GET_BUFFER).
 */

#include "umeshu_dxvk_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

enum umeshu_dxvk_d3d10_opcode {
    /* Device creation & queries */
    UMESHU_DXVK_OP_D3D10_CREATE_DEVICE               = 0x0400u,
    /* 0x0401u = UMESHU_DXVK_OP_D3D10_SWAPCHAIN_GET_BUFFER (umeshu_dxvk_abi.h) */
    UMESHU_DXVK_OP_D3D10_DEVICE_GET_FEATURE_LEVEL    = 0x0402u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT = 0x0403u,

    /* Resource / view / shader / state / query creation */
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BUFFER        = 0x0404u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_TEXTURE2D     = 0x0405u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RTV           = 0x0406u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DSV           = 0x0407u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV           = 0x0408u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV1          = 0x0409u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_VS            = 0x040Au,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_PS            = 0x040Bu,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_GS            = 0x040Cu,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT  = 0x040Du,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RASTER_STATE  = 0x040Eu,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE   = 0x040Fu,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE1  = 0x0410u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DEPTH_STATE   = 0x0411u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE = 0x0412u,
    UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_QUERY         = 0x0413u,
    UMESHU_DXVK_OP_D3D10_RESOURCE_GET_INFO           = 0x0414u,

    /* Device rendering & state commands (D3D10 has no separate DeviceContext) */
    UMESHU_DXVK_OP_D3D10_CLEAR_RTV                   = 0x0420u,
    UMESHU_DXVK_OP_D3D10_CLEAR_DSV                   = 0x0421u,
    UMESHU_DXVK_OP_D3D10_IA_SET_INPUT_LAYOUT         = 0x0422u,
    UMESHU_DXVK_OP_D3D10_IA_SET_VERTEX_BUFFERS       = 0x0423u,
    UMESHU_DXVK_OP_D3D10_IA_SET_INDEX_BUFFER         = 0x0424u,
    UMESHU_DXVK_OP_D3D10_IA_SET_TOPOLOGY             = 0x0425u,
    UMESHU_DXVK_OP_D3D10_VS_SET_SHADER               = 0x0426u,
    UMESHU_DXVK_OP_D3D10_VS_SET_CBUFFERS             = 0x0427u,
    UMESHU_DXVK_OP_D3D10_PS_SET_SHADER               = 0x0428u,
    UMESHU_DXVK_OP_D3D10_PS_SET_CBUFFERS             = 0x0429u,
    UMESHU_DXVK_OP_D3D10_PS_SET_SRVS                 = 0x042Au,
    UMESHU_DXVK_OP_D3D10_PS_SET_SAMPLERS             = 0x042Bu,
    UMESHU_DXVK_OP_D3D10_GS_SET_SHADER               = 0x042Cu,
    UMESHU_DXVK_OP_D3D10_GS_SET_CBUFFERS             = 0x042Du,
    UMESHU_DXVK_OP_D3D10_RS_SET_STATE                = 0x042Eu,
    UMESHU_DXVK_OP_D3D10_RS_SET_VIEWPORTS            = 0x042Fu,
    UMESHU_DXVK_OP_D3D10_RS_SET_SCISSOR_RECTS        = 0x0430u,
    UMESHU_DXVK_OP_D3D10_OM_SET_RENDER_TARGETS       = 0x0431u,
    UMESHU_DXVK_OP_D3D10_OM_SET_BLEND_STATE          = 0x0432u,
    UMESHU_DXVK_OP_D3D10_OM_SET_DEPTH_STATE          = 0x0433u,
    UMESHU_DXVK_OP_D3D10_DRAW                        = 0x0434u,
    UMESHU_DXVK_OP_D3D10_DRAW_INDEXED                = 0x0435u,
    UMESHU_DXVK_OP_D3D10_DRAW_INSTANCED              = 0x0436u,
    UMESHU_DXVK_OP_D3D10_DRAW_INDEXED_INSTANCED      = 0x0437u,
    UMESHU_DXVK_OP_D3D10_UPDATE_SUBRESOURCE          = 0x0438u,
    UMESHU_DXVK_OP_D3D10_COPY_RESOURCE               = 0x0439u,
    UMESHU_DXVK_OP_D3D10_COPY_SUBRESOURCE_REGION     = 0x043Au,
    UMESHU_DXVK_OP_D3D10_FLUSH                       = 0x043Bu,
    UMESHU_DXVK_OP_D3D10_CLEAR_STATE                 = 0x043Cu,
    UMESHU_DXVK_OP_D3D10_GENERATE_MIPS               = 0x043Du,
    UMESHU_DXVK_OP_D3D10_RESOLVE_SUBRESOURCE         = 0x043Eu,

    /* Resource Map / Unmap (methods directly on ID3D10Buffer / ID3D10Texture2D) */
    UMESHU_DXVK_OP_D3D10_BUFFER_MAP                  = 0x0440u,
    UMESHU_DXVK_OP_D3D10_BUFFER_UNMAP                = 0x0441u,
    UMESHU_DXVK_OP_D3D10_TEX2D_MAP                   = 0x0442u,
    UMESHU_DXVK_OP_D3D10_TEX2D_UNMAP                 = 0x0443u,

    /* Query / Asynchronous methods (methods directly on ID3D10Query) */
    UMESHU_DXVK_OP_D3D10_QUERY_BEGIN                 = 0x0450u,
    UMESHU_DXVK_OP_D3D10_QUERY_END                   = 0x0451u,
    UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA              = 0x0452u,
    UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA_SIZE         = 0x0453u,
};

/* D3D10-specific fixed-layout descriptors (where different from D3D11) */

typedef struct umeshu_d3d10_buffer_desc {
    uint32_t byte_width;
    uint32_t usage;
    uint32_t bind_flags;
    uint32_t cpu_access_flags;
    uint32_t misc_flags;
} umeshu_d3d10_buffer_desc_t;

typedef struct umeshu_d3d10_dsv_desc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t param0;
    uint32_t param1;
    uint32_t param2;
    uint32_t reserved;
} umeshu_d3d10_dsv_desc_t;

typedef struct umeshu_d3d10_blend_desc {
    uint32_t alpha_to_coverage_enable;
    uint32_t blend_enable[8];
    uint32_t src_blend;
    uint32_t dest_blend;
    uint32_t blend_op;
    uint32_t src_blend_alpha;
    uint32_t dest_blend_alpha;
    uint32_t blend_op_alpha;
    uint32_t render_target_write_mask[8];
} umeshu_d3d10_blend_desc_t;

typedef struct umeshu_d3d10_viewport {
    int32_t  top_left_x;
    int32_t  top_left_y;
    uint32_t width;
    uint32_t height;
    float    min_depth;
    float    max_depth;
} umeshu_d3d10_viewport_t;

/* D3D10 parameter blocks */

typedef struct umeshu_d3d10_create_device_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t factory;
    umeshu_dxvk_handle_t adapter;
    uint32_t flags;
    uint32_t feature_level;
    uint32_t out_feature_level;
    uint32_t reserved;
    umeshu_dxvk_handle_t out_device;
} umeshu_d3d10_create_device_params_t;

typedef struct umeshu_d3d10_create_buffer_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    umeshu_d3d10_buffer_desc_t desc;
    uint32_t has_initial_data;
    umeshu_d3d11_subresource_data_t initial_data;
    umeshu_dxvk_handle_t out_buffer;
} umeshu_d3d10_create_buffer_params_t;

typedef struct umeshu_d3d10_create_texture2d_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    umeshu_d3d11_texture2d_desc_t desc;
    uint32_t initial_data_count;
    uint64_t initial_data_ptr;
    umeshu_dxvk_handle_t out_texture;
} umeshu_d3d10_create_texture2d_params_t;

typedef struct umeshu_d3d10_create_dsv_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    umeshu_dxvk_handle_t resource;
    uint32_t has_desc;
    uint32_t reserved;
    umeshu_d3d10_dsv_desc_t desc;
    umeshu_dxvk_handle_t out_dsv;
} umeshu_d3d10_create_dsv_params_t;

typedef struct umeshu_d3d10_create_blend_state_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    umeshu_d3d10_blend_desc_t desc;
    uint32_t reserved;
    umeshu_dxvk_handle_t out_state;
} umeshu_d3d10_create_blend_state_params_t;

typedef struct umeshu_d3d10_resource_info_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t resource;
    uint32_t resource_kind;
    uint32_t mapped_byte_size;
    umeshu_d3d10_buffer_desc_t buffer_desc;
    umeshu_d3d11_texture2d_desc_t texture2d_desc;
} umeshu_d3d10_resource_info_params_t;

typedef struct umeshu_d3d10_rs_set_viewports_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    uint32_t num_viewports;
    uint32_t reserved;
    umeshu_d3d10_viewport_t viewports[16];
} umeshu_d3d10_rs_set_viewports_params_t;

typedef struct umeshu_d3d10_draw_instanced_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    uint32_t count_per_instance;
    uint32_t instance_count;
    uint32_t start_location;
    int32_t  base_vertex_location;
    uint32_t start_instance_location;
    uint32_t reserved;
} umeshu_d3d10_draw_instanced_params_t;

typedef struct umeshu_d3d10_resolve_subresource_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t device;
    umeshu_dxvk_handle_t dst_resource;
    umeshu_dxvk_handle_t src_resource;
    uint32_t dst_subresource;
    uint32_t src_subresource;
    uint32_t format;
    uint32_t reserved;
} umeshu_d3d10_resolve_subresource_params_t;

typedef struct umeshu_d3d10_map_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t resource;
    uint32_t subresource;
    uint32_t map_type;
    uint32_t map_flags;
    uint32_t force_bounce;
    uint64_t bounce_ptr;
    uint64_t bounce_capacity;
    uint64_t direct_ptr;
    uint64_t required_bytes;
    uint32_t row_pitch;
    uint32_t used_bounce;
} umeshu_d3d10_map_params_t;

typedef struct umeshu_d3d10_unmap_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t resource;
    uint32_t subresource;
    uint32_t reserved;
} umeshu_d3d10_unmap_params_t;

typedef struct umeshu_d3d10_query_op_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t query;
    uint32_t out_value;
    uint32_t reserved;
} umeshu_d3d10_query_op_params_t;

typedef struct umeshu_d3d10_query_get_data_params {
    umeshu_dxvk_call_header_t hdr;
    umeshu_dxvk_handle_t query;
    uint64_t data_ptr;
    uint32_t data_size;
    uint32_t get_data_flags;
} umeshu_d3d10_query_get_data_params_t;

/* Reused identical fixed-layout parameter blocks from umeshu_dxvk_abi.h */
typedef umeshu_d3d11_device_query_u32_params_t        umeshu_d3d10_device_query_u32_params_t;
typedef umeshu_d3d11_create_rtv_params_t              umeshu_d3d10_create_rtv_params_t;
typedef umeshu_d3d11_create_srv_params_t              umeshu_d3d10_create_srv_params_t;
typedef umeshu_d3d11_create_shader_params_t           umeshu_d3d10_create_shader_params_t;
typedef umeshu_d3d11_create_input_layout_params_t     umeshu_d3d10_create_input_layout_params_t;
typedef umeshu_d3d11_create_raster_state_params_t     umeshu_d3d10_create_raster_state_params_t;
typedef umeshu_d3d11_create_blend_state_params_t      umeshu_d3d10_create_blend_state1_params_t;
typedef umeshu_d3d11_create_depth_state_params_t      umeshu_d3d10_create_depth_state_params_t;
typedef umeshu_d3d11_create_sampler_state_params_t    umeshu_d3d10_create_sampler_state_params_t;
typedef umeshu_d3d11_create_query_params_t            umeshu_d3d10_create_query_params_t;
typedef umeshu_d3d11_ctx_clear_rtv_params_t           umeshu_d3d10_clear_rtv_params_t;
typedef umeshu_d3d11_ctx_clear_dsv_params_t           umeshu_d3d10_clear_dsv_params_t;
typedef umeshu_d3d11_ctx_set_handle_params_t          umeshu_d3d10_set_handle_params_t;
typedef umeshu_d3d11_ctx_set_u32_params_t             umeshu_d3d10_set_u32_params_t;
typedef umeshu_d3d11_ctx_ia_set_vb_params_t           umeshu_d3d10_ia_set_vb_params_t;
typedef umeshu_d3d11_ctx_ia_set_ib_params_t           umeshu_d3d10_ia_set_ib_params_t;
typedef umeshu_d3d11_ctx_set_slots_params_t           umeshu_d3d10_set_slots_params_t;
typedef umeshu_d3d11_ctx_rs_set_scissors_params_t     umeshu_d3d10_rs_set_scissors_params_t;
typedef umeshu_d3d11_ctx_om_set_rtvs_params_t         umeshu_d3d10_om_set_rtvs_params_t;
typedef umeshu_d3d11_ctx_om_set_blend_params_t        umeshu_d3d10_om_set_blend_params_t;
typedef umeshu_d3d11_ctx_om_set_depth_params_t        umeshu_d3d10_om_set_depth_params_t;
typedef umeshu_d3d11_ctx_draw_params_t                umeshu_d3d10_draw_params_t;
typedef umeshu_d3d11_ctx_update_subresource_params_t  umeshu_d3d10_update_subresource_params_t;
typedef umeshu_d3d11_ctx_copy_resource_params_t       umeshu_d3d10_copy_resource_params_t;
typedef umeshu_d3d11_ctx_copy_region_params_t         umeshu_d3d10_copy_region_params_t;

/* Compile-time layout parity assertions (32-bit x86 == 64-bit ARM64) */
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_buffer_desc_t) == 20, "d3d10 buffer desc size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_dsv_desc_t) == 24, "d3d10 dsv desc size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_blend_desc_t) == 92, "d3d10 blend desc size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_viewport_t) == 24, "d3d10 viewport size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_create_device_params_t) == 56, "d3d10 create device size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_create_buffer_params_t) == 72, "d3d10 create buffer size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_create_texture2d_params_t) == 88, "d3d10 create texture2d size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_create_dsv_params_t) == 72, "d3d10 create dsv size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_create_blend_state_params_t) == 128, "d3d10 create blend state size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_resource_info_params_t) == 96, "d3d10 resource info size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_rs_set_viewports_params_t) == 416, "d3d10 viewports size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_draw_instanced_params_t) == 48, "d3d10 draw instanced size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_resolve_subresource_params_t) == 56, "d3d10 resolve size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_map_params_t) == 80, "d3d10 map params size");
UMESHU_DXVK_STATIC_ASSERT(offsetof(umeshu_d3d10_map_params_t, bounce_ptr) == 40, "d3d10 map bounce_ptr offset");
UMESHU_DXVK_STATIC_ASSERT(offsetof(umeshu_d3d10_map_params_t, direct_ptr) == 56, "d3d10 map direct_ptr offset");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_unmap_params_t) == 32, "d3d10 unmap params size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_query_op_params_t) == 32, "d3d10 query op size");
UMESHU_DXVK_STATIC_ASSERT(sizeof(umeshu_d3d10_query_get_data_params_t) == 40, "d3d10 query get data size");

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXVK_D3D10_ABI_H */
