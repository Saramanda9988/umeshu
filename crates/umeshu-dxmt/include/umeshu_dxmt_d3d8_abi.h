#ifndef UMESHU_DXMT_D3D8_ABI_H
#define UMESHU_DXMT_D3D8_ABI_H

/*
 * Cross-architecture fixed-layout ABI for Direct3D 8 (opcodes 0x0600..0x06FF)
 * between x86 32-bit PE d3d8.dll and the ARM64 native DXMT Unix backend.
 *
 * Rules:
 *  - Fixed-width types only (uint32_t, int32_t, uint64_t, int64_t, float, uint8_t).
 *  - Zero implicit padding (verified with -Wpadded -Werror and static asserts).
 *  - Opaque 64-bit handles for all backend COM objects; guest pointers zero-extended to uint64_t.
 */

#include "umeshu_dxmt_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

enum umeshu_dxmt_d3d8_opcode {
    /* Direct3DCreate8 & IDirect3D8 (0x0600..0x060F) */
    UMESHU_DXMT_OP_D3D8_CREATE                    = 0x0600u,
    UMESHU_DXMT_OP_D3D8_GET_ADAPTER_COUNT         = 0x0601u,
    UMESHU_DXMT_OP_D3D8_GET_ADAPTER_IDENTIFIER    = 0x0602u,
    UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MODE_COUNT    = 0x0603u,
    UMESHU_DXMT_OP_D3D8_ENUM_ADAPTER_MODES        = 0x0604u,
    UMESHU_DXMT_OP_D3D8_GET_ADAPTER_DISPLAY_MODE  = 0x0605u,
    UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_TYPE         = 0x0606u,
    UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_FORMAT       = 0x0607u,
    UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_MULTISAMPLE  = 0x0608u,
    UMESHU_DXMT_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH = 0x0609u,
    UMESHU_DXMT_OP_D3D8_GET_DEVICE_CAPS           = 0x060Au,
    UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MONITOR       = 0x060Bu,
    UMESHU_DXMT_OP_D3D8_CREATE_DEVICE             = 0x060Cu,

    /* IDirect3DDevice8 lifecycle & presentation (0x0610..0x061F) */
    UMESHU_DXMT_OP_D3D8_DEV_TEST_COOP_LEVEL       = 0x0610u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_AVAIL_TEX_MEM     = 0x0611u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_DIRECT3D          = 0x0612u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_DEVICE_CAPS       = 0x0613u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_DISPLAY_MODE      = 0x0614u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_CREATION_PARAMS   = 0x0615u,
    UMESHU_DXMT_OP_D3D8_DEV_RESET                 = 0x0616u,
    UMESHU_DXMT_OP_D3D8_DEV_PRESENT               = 0x0617u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_BACK_BUFFER       = 0x0618u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_SWAPCHAIN      = 0x0619u,
    UMESHU_DXMT_OP_D3D8_DEV_BEGIN_SCENE           = 0x061Au,
    UMESHU_DXMT_OP_D3D8_DEV_END_SCENE             = 0x061Bu,
    UMESHU_DXMT_OP_D3D8_DEV_CLEAR                 = 0x061Cu,
    UMESHU_DXMT_OP_D3D8_DEV_GET_RASTER_STATUS     = 0x061Du,

    /* IDirect3DDevice8 fixed-function, state, stateblocks & textures (0x0620..0x063F) */
    UMESHU_DXMT_OP_D3D8_DEV_SET_TRANSFORM         = 0x0620u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_TRANSFORM         = 0x0621u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_VIEWPORT          = 0x0622u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_VIEWPORT          = 0x0623u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_MATERIAL          = 0x0624u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_LIGHT             = 0x0625u,
    UMESHU_DXMT_OP_D3D8_DEV_LIGHT_ENABLE          = 0x0626u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_STATE      = 0x0627u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_STATE      = 0x0628u,
    UMESHU_DXMT_OP_D3D8_DEV_BEGIN_STATE_BLOCK     = 0x0629u,
    UMESHU_DXMT_OP_D3D8_DEV_END_STATE_BLOCK       = 0x062Au,
    UMESHU_DXMT_OP_D3D8_DEV_APPLY_STATE_BLOCK     = 0x062Bu,
    UMESHU_DXMT_OP_D3D8_DEV_CAPTURE_STATE_BLOCK   = 0x062Cu,
    UMESHU_DXMT_OP_D3D8_DEV_DELETE_STATE_BLOCK    = 0x062Du,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_STATE_BLOCK    = 0x062Eu,
    UMESHU_DXMT_OP_D3D8_DEV_SET_TEXTURE           = 0x062Fu,
    UMESHU_DXMT_OP_D3D8_DEV_GET_TEXTURE           = 0x0630u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_TSS               = 0x0631u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_TSS               = 0x0632u,
    UMESHU_DXMT_OP_D3D8_DEV_COLOR_STATE           = 0x0633u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_MATERIAL          = 0x0634u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT             = 0x0635u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT_ENABLE      = 0x0636u,
    UMESHU_DXMT_OP_D3D8_DEV_CLIP_STATE            = 0x0637u,

    /* IDirect3DDevice8 resources & surface transfers (0x0640..0x065F) */
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_TEXTURE        = 0x0640u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_BUFFER  = 0x0641u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_INDEX_BUFFER   = 0x0642u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_RENDER_TARGET  = 0x0643u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_DEPTH_STENCIL  = 0x0644u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_IMAGE_SURFACE  = 0x0645u,
    UMESHU_DXMT_OP_D3D8_DEV_COPY_RECTS            = 0x0646u,
    UMESHU_DXMT_OP_D3D8_DEV_UPDATE_TEXTURE        = 0x0647u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_FRONT_BUFFER      = 0x0648u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_TARGET     = 0x0649u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_TARGET     = 0x064Au,
    UMESHU_DXMT_OP_D3D8_DEV_GET_DEPTH_STENCIL     = 0x064Bu,

    /* IDirect3DDevice8 shaders, streams & draws (0x0660..0x067F) */
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_SHADER  = 0x0660u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_VERTEX_SHADER     = 0x0661u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_VERTEX_SHADER     = 0x0662u,
    UMESHU_DXMT_OP_D3D8_DEV_DELETE_VERTEX_SHADER  = 0x0663u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_VS_CONST          = 0x0664u,
    UMESHU_DXMT_OP_D3D8_DEV_CREATE_PIXEL_SHADER   = 0x0665u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_PIXEL_SHADER      = 0x0666u,
    UMESHU_DXMT_OP_D3D8_DEV_GET_PIXEL_SHADER      = 0x0667u,
    UMESHU_DXMT_OP_D3D8_DEV_DELETE_PIXEL_SHADER   = 0x0668u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_PS_CONST          = 0x0669u,
    UMESHU_DXMT_OP_D3D8_DEV_SET_STREAM_SOURCE     = 0x066Au,
    UMESHU_DXMT_OP_D3D8_DEV_SET_INDICES           = 0x066Bu,
    UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE        = 0x066Cu,
    UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM     = 0x066Du,
    UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE_UP     = 0x066Eu,
    UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP  = 0x066Fu,

    /* IDirect3DSwapChain8 (0x0680..0x068F) */
    UMESHU_DXMT_OP_D3D8_SC_PRESENT                = 0x0680u,
    UMESHU_DXMT_OP_D3D8_SC_GET_BACK_BUFFER        = 0x0681u,

    /* IDirect3DSurface8 (0x0690..0x069F) */
    UMESHU_DXMT_OP_D3D8_SURF_GET_DESC             = 0x0690u,
    UMESHU_DXMT_OP_D3D8_SURF_LOCK_RECT            = 0x0691u,
    UMESHU_DXMT_OP_D3D8_SURF_UNLOCK_RECT          = 0x0692u,

    /* IDirect3DTexture8 (0x06A0..0x06AF) */
    UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_COUNT       = 0x06A0u,
    UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_DESC        = 0x06A1u,
    UMESHU_DXMT_OP_D3D8_TEX_GET_SURFACE_LEVEL     = 0x06A2u,
    UMESHU_DXMT_OP_D3D8_TEX_LOCK_RECT             = 0x06A3u,
    UMESHU_DXMT_OP_D3D8_TEX_UNLOCK_RECT           = 0x06A4u,
    UMESHU_DXMT_OP_D3D8_TEX_ADD_DIRTY_RECT        = 0x06A5u,

    /* IDirect3DVertexBuffer8 & IDirect3DIndexBuffer8 (0x06B0..0x06BF) */
    UMESHU_DXMT_OP_D3D8_BUF_LOCK                  = 0x06B0u,
    UMESHU_DXMT_OP_D3D8_BUF_UNLOCK                = 0x06B1u,
    UMESHU_DXMT_OP_D3D8_BUF_GET_DESC              = 0x06B2u,
};

/* =========================================================================
 * Fixed-layout D3D8 descriptors (zero implicit padding)
 * ========================================================================= */

typedef struct umeshu_d3d8_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} umeshu_d3d8_rect_t;

typedef struct umeshu_d3d8_point {
    int32_t x;
    int32_t y;
} umeshu_d3d8_point_t;

typedef struct umeshu_d3d8_display_mode {
    uint32_t width;
    uint32_t height;
    uint32_t refresh_rate;
    uint32_t format;
} umeshu_d3d8_display_mode_t;

typedef struct umeshu_d3d8_adapter_identifier {
    char     driver[512];
    char     description[512];
    int64_t  driver_version;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t sub_sys_id;
    uint32_t revision;
    uint8_t  device_identifier[16];
    uint32_t whql_level;
    uint32_t reserved;
} umeshu_d3d8_adapter_identifier_t;

typedef struct umeshu_d3d8_caps {
    uint32_t device_type;
    uint32_t adapter_ordinal;
    uint32_t caps;
    uint32_t caps2;
    uint32_t caps3;
    uint32_t presentation_intervals;
    uint32_t cursor_caps;
    uint32_t dev_caps;
    uint32_t primitive_misc_caps;
    uint32_t raster_caps;
    uint32_t z_cmp_caps;
    uint32_t src_blend_caps;
    uint32_t dest_blend_caps;
    uint32_t alpha_cmp_caps;
    uint32_t shade_caps;
    uint32_t texture_caps;
    uint32_t texture_filter_caps;
    uint32_t cube_texture_filter_caps;
    uint32_t volume_texture_filter_caps;
    uint32_t texture_address_caps;
    uint32_t volume_texture_address_caps;
    uint32_t line_caps;
    uint32_t max_texture_width;
    uint32_t max_texture_height;
    uint32_t max_volume_extent;
    uint32_t max_texture_repeat;
    uint32_t max_texture_aspect_ratio;
    uint32_t max_anisotropy;
    float    max_vertex_w;
    float    guard_band_left;
    float    guard_band_top;
    float    guard_band_right;
    float    guard_band_bottom;
    float    extents_adjust;
    uint32_t stencil_caps;
    uint32_t fvf_caps;
    uint32_t texture_op_caps;
    uint32_t max_texture_blend_stages;
    uint32_t max_simultaneous_textures;
    uint32_t vertex_processing_caps;
    uint32_t max_active_lights;
    uint32_t max_user_clip_planes;
    uint32_t max_vertex_blend_matrices;
    uint32_t max_vertex_blend_matrix_index;
    float    max_point_size;
    uint32_t max_primitive_count;
    uint32_t max_vertex_index;
    uint32_t max_streams;
    uint32_t max_stream_stride;
    uint32_t vertex_shader_version;
    uint32_t max_vertex_shader_const;
    uint32_t pixel_shader_version;
    float    max_pixel_shader_value;
} umeshu_d3d8_caps_t;

typedef struct umeshu_d3d8_present_params {
    uint32_t back_buffer_width;
    uint32_t back_buffer_height;
    uint32_t back_buffer_format;
    uint32_t back_buffer_count;
    uint32_t multi_sample_type;
    uint32_t swap_effect;
    uint64_t h_device_window;
    uint32_t windowed;
    uint32_t enable_auto_depth_stencil;
    uint32_t auto_depth_stencil_format;
    uint32_t flags;
    uint32_t fullscreen_refresh_rate_hz;
    uint32_t fullscreen_presentation_interval;
    uint32_t client_width;
    uint32_t client_height;
} umeshu_d3d8_present_params_t;

typedef struct umeshu_d3d8_surface_desc {
    uint32_t format;
    uint32_t type;
    uint32_t usage;
    uint32_t pool;
    uint32_t size;
    uint32_t multi_sample_type;
    uint32_t width;
    uint32_t height;
} umeshu_d3d8_surface_desc_t;

typedef struct umeshu_d3d8_buffer_desc {
    uint32_t format;
    uint32_t type;
    uint32_t usage;
    uint32_t pool;
    uint32_t size;
    uint32_t fvf;
} umeshu_d3d8_buffer_desc_t;

typedef struct umeshu_d3d8_viewport {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    float    min_z;
    float    max_z;
} umeshu_d3d8_viewport_t;

typedef struct umeshu_d3d8_matrix {
    float m[16];
} umeshu_d3d8_matrix_t;

typedef struct umeshu_d3d8_material {
    float diffuse[4];
    float ambient[4];
    float specular[4];
    float emissive[4];
    float power;
} umeshu_d3d8_material_t;

typedef struct umeshu_d3d8_light {
    uint32_t type;
    float    diffuse[4];
    float    specular[4];
    float    ambient[4];
    float    position[3];
    float    direction[3];
    float    range;
    float    falloff;
    float    attenuation0;
    float    attenuation1;
    float    attenuation2;
    float    theta;
    float    phi;
} umeshu_d3d8_light_t;

/* =========================================================================
 * Call parameter structs (all start with umeshu_dxmt_call_header_t)
 * ========================================================================= */

typedef struct umeshu_d3d8_create_params {
    umeshu_dxmt_call_header_t hdr;
    uint32_t sdk_version;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_d3d8;
} umeshu_d3d8_create_params_t;

typedef struct umeshu_d3d8_u32_query_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t out_value;
    uint32_t reserved;
} umeshu_d3d8_u32_query_params_t;

typedef struct umeshu_d3d8_u64_query_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t arg0;
    uint32_t reserved;
    uint64_t out_value;
} umeshu_d3d8_u64_query_params_t;

typedef struct umeshu_d3d8_adapter_ident_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d8;
    uint32_t adapter;
    uint32_t flags;
    umeshu_d3d8_adapter_identifier_t identifier;
} umeshu_d3d8_adapter_ident_params_t;

typedef struct umeshu_d3d8_display_mode_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t adapter;
    uint32_t mode_index;
    umeshu_d3d8_display_mode_t mode;
} umeshu_d3d8_display_mode_params_t;

typedef struct umeshu_d3d8_check_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d8;
    uint32_t adapter;
    uint32_t device_type;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
} umeshu_d3d8_check_params_t;

typedef struct umeshu_d3d8_caps_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t adapter;
    uint32_t device_type;
    umeshu_d3d8_caps_t caps;
    uint32_t reserved;
} umeshu_d3d8_caps_params_t;

typedef struct umeshu_d3d8_create_device_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d8;
    uint32_t adapter;
    uint32_t device_type;
    uint64_t h_focus_window;
    uint32_t behavior_flags;
    uint32_t reserved;
    umeshu_d3d8_present_params_t present_params;
    umeshu_dxmt_handle_t out_device;
} umeshu_d3d8_create_device_params_t;

typedef struct umeshu_d3d8_dev_simple_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
} umeshu_d3d8_dev_simple_params_t;

typedef struct umeshu_d3d8_dev_get_object_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t index;
    uint32_t type;
    umeshu_dxmt_handle_t out_object;
} umeshu_d3d8_dev_get_object_params_t;

typedef struct umeshu_d3d8_creation_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t adapter_ordinal;
    uint32_t device_type;
    uint64_t h_focus_window;
    uint32_t behavior_flags;
    uint32_t reserved;
} umeshu_d3d8_creation_params_t;

typedef struct umeshu_d3d8_reset_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d8_present_params_t present_params;
} umeshu_d3d8_reset_params_t;

typedef struct umeshu_d3d8_create_swapchain_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d8_present_params_t present_params;
    umeshu_dxmt_handle_t out_swapchain;
} umeshu_d3d8_create_swapchain_params_t;

typedef struct umeshu_d3d8_raster_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t in_vblank;
    uint32_t scan_line;
} umeshu_d3d8_raster_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_raster_params_t) == 32, "D3D8 raster size");

typedef struct umeshu_d3d8_present_call_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t target; /* device or swapchain */
    uint32_t has_src_rect;
    uint32_t has_dst_rect;
    umeshu_d3d8_rect_t src_rect;
    umeshu_d3d8_rect_t dst_rect;
    uint64_t h_dest_window_override;
    umeshu_d3d_dirty_region_t dirty;
} umeshu_d3d8_present_call_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_present_call_params_t) == 96, "D3D8 present");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_present_call_params_t, dirty) == 72, "D3D8 dirty offset");


typedef struct umeshu_d3d8_clear_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t count;
    uint32_t flags;
    uint64_t rects_ptr; /* umeshu_d3d8_rect_t[count] (same layout as D3DRECT) */
    uint32_t color;
    float    z;
    uint32_t stencil;
    uint32_t reserved;
} umeshu_d3d8_clear_params_t;

typedef struct umeshu_d3d8_transform_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t state;
    uint32_t reserved;
    umeshu_d3d8_matrix_t matrix;
} umeshu_d3d8_transform_params_t;

typedef struct umeshu_d3d8_viewport_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d8_viewport_t viewport;
} umeshu_d3d8_viewport_params_t;

typedef struct umeshu_d3d8_material_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d8_material_t material;
    uint32_t reserved;
} umeshu_d3d8_material_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_material_params_t) == 96, "D3D8 material");

typedef struct umeshu_d3d8_light_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t index;
    uint32_t enable;
    umeshu_d3d8_light_t light;
} umeshu_d3d8_light_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_light_params_t) == 136, "D3D8 light");

typedef struct umeshu_d3d8_state_u32_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t value;
    uint32_t reserved;
} umeshu_d3d8_state_u32_params_t;

typedef struct umeshu_d3d8_texture_stage_obj_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t stage;
    uint32_t reserved;
    umeshu_dxmt_handle_t texture;
} umeshu_d3d8_texture_stage_obj_params_t;

typedef struct umeshu_d3d8_create_texture_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t width;
    uint32_t height;
    uint32_t levels;
    uint32_t usage;
    uint32_t format;
    uint32_t pool;
    umeshu_dxmt_handle_t out_texture;
} umeshu_d3d8_create_texture_params_t;

typedef struct umeshu_d3d8_create_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t length;
    uint32_t usage;
    uint32_t fvf_or_format;
    uint32_t pool;
    umeshu_dxmt_handle_t out_buffer;
} umeshu_d3d8_create_buffer_params_t;

typedef struct umeshu_d3d8_create_surface_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t multi_sample;
    uint32_t lockable;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_surface;
} umeshu_d3d8_create_surface_params_t;

typedef struct umeshu_d3d8_copy_rects_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t src_surface;
    umeshu_dxmt_handle_t dst_surface;
    uint64_t src_rects_ptr;   /* const umeshu_d3d8_rect_t[rect_count] */
    uint64_t dst_points_ptr;  /* const umeshu_d3d8_point_t[rect_count] */
    uint32_t rect_count;
    uint32_t reserved;
} umeshu_d3d8_copy_rects_params_t;

typedef struct umeshu_d3d8_two_obj_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t obj0;
    umeshu_dxmt_handle_t obj1;
} umeshu_d3d8_two_obj_params_t;

typedef struct umeshu_d3d8_create_shader_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t decl_ptr;
    uint64_t func_ptr;
    uint32_t usage;
    uint32_t out_shader_handle;
} umeshu_d3d8_create_shader_params_t;

/* Length extension, present when hdr.struct_size covers both counts.
 * The original prefix remains valid for identity-mode callers. */
typedef struct umeshu_d3d8_sized_shader_params {
    umeshu_d3d8_create_shader_params_t base;
    uint32_t decl_dwords;
    uint32_t func_dwords;
} umeshu_d3d8_sized_shader_params_t;

typedef struct umeshu_d3d8_shader_const_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t data_ptr;
    uint32_t start_register;
    uint32_t constant_count;
} umeshu_d3d8_shader_const_params_t;

typedef struct umeshu_d3d8_set_stream_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t buffer;
    uint32_t stream_or_base_vertex;
    uint32_t stride;
} umeshu_d3d8_set_stream_params_t;

typedef struct umeshu_d3d8_draw_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t primitive_type;
    uint32_t start_vertex_or_index;
    uint32_t primitive_count;
    uint32_t min_vertex_index;
    uint32_t num_vertices;
    uint32_t index_format;
    uint64_t vertex_data_ptr;
    uint64_t index_data_ptr;
    uint32_t vertex_stride;
    uint32_t reserved;
} umeshu_d3d8_draw_params_t;

typedef struct umeshu_d3d8_surface_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t reserved;
    umeshu_d3d8_surface_desc_t desc;
} umeshu_d3d8_surface_desc_params_t;

typedef struct umeshu_d3d8_buffer_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t buffer;
    umeshu_d3d8_buffer_desc_t desc;
} umeshu_d3d8_buffer_desc_params_t;

/*
 * LockRect / UnlockRect cross-architecture protocol (Surface8 & Texture8):
 * Mirrors D3D11 Map/Unmap low-4GiB zero-copy / >4GiB bounce-buffer protocol.
 */
typedef struct umeshu_d3d8_lock_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t flags;
    uint32_t has_rect;
    uint32_t force_bounce;
    umeshu_d3d8_rect_t rect;
    uint64_t bounce_ptr;
    uint64_t bounce_capacity;
    uint64_t direct_ptr;
    uint64_t required_bytes;
    int32_t  pitch;
    uint32_t used_bounce;
} umeshu_d3d8_lock_rect_params_t;

typedef struct umeshu_d3d8_unlock_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t reserved;
} umeshu_d3d8_unlock_rect_params_t;

typedef struct umeshu_d3d8_tex_add_dirty_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t texture;
    uint32_t has_rect;
    uint32_t reserved;
    umeshu_d3d8_rect_t rect;
} umeshu_d3d8_tex_add_dirty_rect_params_t;

/*
 * Lock / Unlock cross-architecture protocol (VertexBuffer8 & IndexBuffer8).
 */
typedef struct umeshu_d3d8_buf_lock_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t buffer;
    uint32_t offset_to_lock;
    uint32_t size_to_lock;
    uint32_t flags;
    uint32_t force_bounce;
    uint64_t bounce_ptr;
    uint64_t bounce_capacity;
    uint64_t direct_ptr;
    uint64_t required_bytes;
    uint32_t used_bounce;
    uint32_t reserved;
} umeshu_d3d8_buf_lock_params_t;

typedef struct umeshu_d3d8_buf_unlock_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t buffer;
} umeshu_d3d8_buf_unlock_params_t;

/* Compile-time layout parity assertions (32-bit x86 == 64-bit ARM64) */
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_present_params_t) == 64, "d3d8 present_params size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_present_params_t, h_device_window) == 24, "d3d8 present_params hwnd offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_adapter_identifier_t) == 1072, "d3d8 adapter_identifier size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_adapter_identifier_t, driver_version) == 1024, "d3d8 driver_version offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_caps_t) == 212, "d3d8 caps size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_surface_desc_t) == 32, "d3d8 surface_desc size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_buffer_desc_t) == 24, "d3d8 buffer_desc size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_create_device_params_t) == 120, "d3d8 create_device size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_lock_rect_params_t) == 96, "d3d8 lock_rect size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_lock_rect_params_t, bounce_ptr) == 56, "d3d8 lock_rect bounce_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_tex_add_dirty_rect_params_t) == 48, "d3d8 tex add dirty rect params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_buf_lock_params_t) == 80, "d3d8 buf_lock size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_buf_lock_params_t, bounce_ptr) == 40, "d3d8 buf_lock bounce_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_create_shader_params_t) == 48, "d3d8 original shader size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_sized_shader_params_t) == 56, "d3d8 sized shader size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d8_sized_shader_params_t, decl_dwords) == 48, "d3d8 shader lengths");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d8_draw_params_t) == 72, "d3d8 draw_params size");

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXMT_D3D8_ABI_H */
