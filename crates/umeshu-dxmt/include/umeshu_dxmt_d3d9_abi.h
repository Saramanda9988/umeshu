#ifndef UMESHU_DXMT_D3D9_ABI_H
#define UMESHU_DXMT_D3D9_ABI_H

/*
 * Cross-architecture fixed-layout ABI for Direct3D 9 / 9Ex (opcodes 0x0500..0x05FF).
 *
 * All structs use fixed-width integer/float types and zero implicit padding
 * (verified with -Wpadded -Werror and UMESHU_DXMT_STATIC_ASSERT).
 */

#include "umeshu_dxmt_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

enum umeshu_dxmt_d3d9_opcode {
    /* IDirect3D9 / IDirect3D9Ex */
    UMESHU_DXMT_OP_D3D9_CREATE                       = 0x0500u,
    UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT            = 0x0501u,
    UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER       = 0x0502u,
    UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT       = 0x0503u,
    UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES           = 0x0504u,
    UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE     = 0x0505u,
    UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE            = 0x0506u,
    UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT          = 0x0507u,
    UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE     = 0x0508u,
    UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH    = 0x0509u,
    UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV     = 0x050Au,
    UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS              = 0x050Bu,
    UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR          = 0x050Cu,
    UMESHU_DXMT_OP_D3D9_CREATE_DEVICE                = 0x050Du,

    /* IDirect3DDevice9 / Ex lifecycle & swapchain */
    UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL   = 0x0510u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM        = 0x0511u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D             = 0x0512u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS          = 0x0513u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE         = 0x0514u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS      = 0x0515u,
    UMESHU_DXMT_OP_D3D9_DEV_RESET                    = 0x0516u,
    UMESHU_DXMT_OP_D3D9_DEV_PRESENT                  = 0x0517u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER          = 0x0518u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN     = 0x0519u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN            = 0x051Au,
    UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS       = 0x051Bu,
    UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER         = 0x051Cu,
    UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS        = 0x051Du,
    UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK              = 0x051Eu,

    /* Scene, clear, fixed-function, state blocks, textures & samplers */
    UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE              = 0x0520u,
    UMESHU_DXMT_OP_D3D9_DEV_END_SCENE                = 0x0521u,
    UMESHU_DXMT_OP_D3D9_DEV_CLEAR                    = 0x0522u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM            = 0x0523u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM            = 0x0524u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT             = 0x0525u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT             = 0x0526u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL             = 0x0527u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT                = 0x0528u,
    UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE             = 0x0529u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE         = 0x052Au,
    UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE         = 0x052Bu,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK       = 0x052Cu,
    UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK        = 0x052Du,
    UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK          = 0x052Eu,
    UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE              = 0x052Fu,
    UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE              = 0x0530u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE      = 0x0531u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE        = 0x0532u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT         = 0x0533u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE      = 0x0534u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE        = 0x0535u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ   = 0x0536u,
    UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE              = 0x0537u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL             = 0x0538u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT                = 0x0539u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE         = 0x053Au,
    UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT         = 0x053Bu,
    UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE               = 0x053Cu,

    /* Resource creation, transfers, render targets */
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE           = 0x0540u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER     = 0x0541u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER      = 0x0542u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET     = 0x0543u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL     = 0x0544u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE = 0x0545u,
    UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE           = 0x0546u,
    UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE           = 0x0547u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA              = 0x0548u,
    UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT             = 0x0549u,
    UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL               = 0x054Au,
    UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET        = 0x054Bu,
    UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET        = 0x054Cu,
    UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL        = 0x054Du,
    UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL        = 0x054Eu,

    /* Vertex decls, shaders, constants, streams, draw, query */
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL       = 0x0550u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL          = 0x0551u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_FVF                  = 0x0552u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS                = 0x0553u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VS                   = 0x0554u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F           = 0x0555u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I           = 0x0556u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B           = 0x0557u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS                = 0x0558u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_PS                   = 0x0559u,
    UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F           = 0x055Au,
    UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I           = 0x055Bu,
    UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B           = 0x055Cu,
    UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE        = 0x055Du,
    UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ   = 0x055Eu,
    UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES              = 0x055Fu,
    UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE           = 0x0560u,
    UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM        = 0x0561u,
    UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP        = 0x0562u,
    UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP     = 0x0563u,
    UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY             = 0x0564u,
    UMESHU_DXMT_OP_D3D9_DEV_GET_FVF                  = 0x0565u,

    /* IDirect3DSwapChain9 */
    UMESHU_DXMT_OP_D3D9_SC_PRESENT                   = 0x0570u,
    UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER           = 0x0571u,
    UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS        = 0x0572u,
    UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER          = 0x0573u,
    UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS         = 0x0574u,

    /* IDirect3DSurface9 */
    UMESHU_DXMT_OP_D3D9_SURF_GET_DESC                = 0x0578u,
    UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT               = 0x0579u,
    UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT             = 0x057Au,
    UMESHU_DXMT_OP_D3D9_SURF_GET_DC                  = 0x057Bu,
    UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC              = 0x057Cu,

    /* IDirect3DTexture9 */
    UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT          = 0x0580u,
    UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC           = 0x0581u,
    UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL        = 0x0582u,
    UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT                = 0x0583u,
    UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT              = 0x0584u,
    UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT           = 0x0585u,
    UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER       = 0x0586u,
    UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS            = 0x0587u,

    /* IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 */
    UMESHU_DXMT_OP_D3D9_BUF_LOCK                     = 0x0588u,
    UMESHU_DXMT_OP_D3D9_BUF_UNLOCK                   = 0x0589u,
    UMESHU_DXMT_OP_D3D9_BUF_GET_DESC                 = 0x058Au,

    /* IDirect3DStateBlock9 */
    UMESHU_DXMT_OP_D3D9_SB_CAPTURE                   = 0x0590u,
    UMESHU_DXMT_OP_D3D9_SB_APPLY                     = 0x0591u,

    /* IDirect3DQuery9 */
    UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE               = 0x0598u,
    UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE          = 0x0599u,
    UMESHU_DXMT_OP_D3D9_QUERY_ISSUE                  = 0x059Au,
    UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA               = 0x059Bu,
};

/* ---------- Fixed-layout value descriptors (zero padding) ---------- */

typedef struct umeshu_d3d9_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} umeshu_d3d9_rect_t;

typedef struct umeshu_d3d9_point {
    int32_t x;
    int32_t y;
} umeshu_d3d9_point_t;

typedef struct umeshu_d3d9_display_mode {
    uint32_t width;
    uint32_t height;
    uint32_t refresh_rate;
    uint32_t format;
} umeshu_d3d9_display_mode_t;

typedef struct umeshu_d3d9_display_mode_ex {
    uint32_t size;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_rate;
    uint32_t format;
    uint32_t scan_line_ordering;
} umeshu_d3d9_display_mode_ex_t;

typedef struct umeshu_d3d9_present_params {
    uint32_t back_buffer_width;
    uint32_t back_buffer_height;
    uint32_t back_buffer_format;
    uint32_t back_buffer_count;
    uint32_t multi_sample_type;
    uint32_t multi_sample_quality;
    uint32_t swap_effect;
    uint32_t windowed;
    uint64_t device_window;
    uint32_t enable_auto_depth_stencil;
    uint32_t auto_depth_stencil_format;
    uint32_t flags;
    uint32_t fullscreen_refresh_rate_hz;
    uint32_t presentation_interval;
    uint32_t client_width;
    uint32_t client_height;
    uint32_t reserved;
} umeshu_d3d9_present_params_t;

typedef struct umeshu_d3d9_adapter_identifier {
    char     driver[512];
    char     description[512];
    char     device_name[32];
    uint32_t driver_version_low;
    int32_t  driver_version_high;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t sub_sys_id;
    uint32_t revision;
    uint32_t guid_data1;
    uint16_t guid_data2;
    uint16_t guid_data3;
    uint8_t  guid_data4[8];
    uint32_t whql_level;
} umeshu_d3d9_adapter_identifier_t;

typedef struct umeshu_d3d9_caps {
    uint32_t words[76]; /* Exact 304-byte mirror of D3DCAPS9 */
} umeshu_d3d9_caps_t;

typedef struct umeshu_d3d9_viewport {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    float    min_z;
    float    max_z;
} umeshu_d3d9_viewport_t;

typedef struct umeshu_d3d9_matrix {
    float m[16];
} umeshu_d3d9_matrix_t;

typedef struct umeshu_d3d9_material {
    float diffuse[4];
    float ambient[4];
    float specular[4];
    float emissive[4];
    float power;
} umeshu_d3d9_material_t;

typedef struct umeshu_d3d9_light {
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
} umeshu_d3d9_light_t;

typedef struct umeshu_d3d9_surface_desc {
    uint32_t format;
    uint32_t type;
    uint32_t usage;
    uint32_t pool;
    uint32_t multi_sample_type;
    uint32_t multi_sample_quality;
    uint32_t width;
    uint32_t height;
} umeshu_d3d9_surface_desc_t;

typedef struct umeshu_d3d9_buffer_desc {
    uint32_t format;
    uint32_t type;
    uint32_t usage;
    uint32_t pool;
    uint32_t size;
    uint32_t fvf;
} umeshu_d3d9_buffer_desc_t;

typedef struct umeshu_d3d9_vertex_element {
    uint16_t stream;
    uint16_t offset;
    uint8_t  type;
    uint8_t  method;
    uint8_t  usage;
    uint8_t  usage_index;
} umeshu_d3d9_vertex_element_t;

/* ---------- IDirect3D9 / Ex parameter blocks ---------- */

typedef struct umeshu_d3d9_create_params {
    umeshu_dxmt_call_header_t hdr;
    uint32_t sdk_version;
    uint32_t is_ex;
    umeshu_dxmt_handle_t out_d3d9;
} umeshu_d3d9_create_params_t;

typedef struct umeshu_d3d9_adapter_count_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t out_count;
    uint32_t reserved;
} umeshu_d3d9_adapter_count_params_t;

typedef struct umeshu_d3d9_adapter_identifier_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t flags;
    umeshu_d3d9_adapter_identifier_t identifier;
    uint32_t reserved;
} umeshu_d3d9_adapter_identifier_params_t;

typedef struct umeshu_d3d9_adapter_mode_count_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t format;
    uint32_t out_count;
    uint32_t reserved;
} umeshu_d3d9_adapter_mode_count_params_t;

typedef struct umeshu_d3d9_enum_adapter_modes_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t format;
    uint32_t mode_index;
    uint32_t reserved;
    umeshu_d3d9_display_mode_t out_mode;
} umeshu_d3d9_enum_adapter_modes_params_t;

typedef struct umeshu_d3d9_adapter_display_mode_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t reserved;
    umeshu_d3d9_display_mode_t out_mode;
} umeshu_d3d9_adapter_display_mode_params_t;

typedef struct umeshu_d3d9_check_device_type_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint32_t adapter_format;
    uint32_t back_buffer_format;
    uint32_t windowed;
    uint32_t reserved;
} umeshu_d3d9_check_device_type_params_t;

typedef struct umeshu_d3d9_check_device_format_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint32_t adapter_format;
    uint32_t usage;
    uint32_t rtype;
    uint32_t check_format;
} umeshu_d3d9_check_device_format_params_t;

typedef struct umeshu_d3d9_check_multisample_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint32_t surface_format;
    uint32_t windowed;
    uint32_t multi_sample_type;
    uint32_t out_quality_levels;
} umeshu_d3d9_check_multisample_params_t;

typedef struct umeshu_d3d9_check_ds_match_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint32_t adapter_format;
    uint32_t rt_format;
    uint32_t ds_format;
    uint32_t reserved;
} umeshu_d3d9_check_ds_match_params_t;

typedef struct umeshu_d3d9_check_format_conv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint32_t source_format;
    uint32_t target_format;
} umeshu_d3d9_check_format_conv_params_t;

typedef struct umeshu_d3d9_get_caps_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* IDirect3D9 or IDirect3DDevice9 */
    uint32_t adapter;
    uint32_t dev_type;
    umeshu_d3d9_caps_t out_caps;
} umeshu_d3d9_get_caps_params_t;

typedef struct umeshu_d3d9_get_monitor_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t reserved;
    uint64_t out_monitor;
} umeshu_d3d9_get_monitor_params_t;

typedef struct umeshu_d3d9_create_device_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t d3d9;
    uint32_t adapter;
    uint32_t dev_type;
    uint64_t focus_window;
    uint32_t behavior_flags;
    uint32_t is_ex;
    uint32_t has_fullscreen_mode;
    uint32_t reserved;
    umeshu_d3d9_present_params_t present_params;
    umeshu_d3d9_display_mode_ex_t fullscreen_mode;
    umeshu_dxmt_handle_t out_device;
} umeshu_d3d9_create_device_params_t;

/* ---------- IDirect3DDevice9 / Ex parameter blocks ---------- */

typedef struct umeshu_d3d9_dev_simple_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
} umeshu_d3d9_dev_simple_params_t;

typedef struct umeshu_d3d9_dev_u32_out_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t in_value;
    uint32_t out_value;
} umeshu_d3d9_dev_u32_out_params_t;

typedef struct umeshu_d3d9_dev_handle_out_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t index;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_handle;
} umeshu_d3d9_dev_handle_out_params_t;

typedef struct umeshu_d3d9_front_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    umeshu_dxmt_handle_t destination;
    uint32_t swapchain_index;
    uint32_t reserved;
} umeshu_d3d9_front_buffer_params_t;

typedef struct umeshu_d3d9_raster_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t swapchain_index;
    uint32_t in_vblank;
    uint32_t scan_line;
    uint32_t reserved;
} umeshu_d3d9_raster_params_t;

UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_front_buffer_params_t) == 40, "front buffer params");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_raster_params_t) == 40, "raster params");

typedef struct umeshu_d3d9_dev_display_mode_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t swapchain_index;
    uint32_t reserved;
    umeshu_d3d9_display_mode_t out_mode;
} umeshu_d3d9_dev_display_mode_params_t;

typedef struct umeshu_d3d9_dev_creation_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t adapter_ordinal;
    uint32_t device_type;
    uint64_t focus_window;
    uint32_t behavior_flags;
    uint32_t reserved;
} umeshu_d3d9_dev_creation_params_t;

typedef struct umeshu_d3d9_dev_reset_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t is_ex;
    uint32_t has_fullscreen_mode;
    umeshu_d3d9_present_params_t present_params;
    umeshu_d3d9_display_mode_ex_t fullscreen_mode;
} umeshu_d3d9_dev_reset_params_t;

typedef struct umeshu_d3d9_present_call_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* device or swapchain */
    uint32_t has_src_rect;
    uint32_t has_dst_rect;
    umeshu_d3d9_rect_t src_rect;
    umeshu_d3d9_rect_t dst_rect;
    uint64_t dest_window_override;
    uint32_t flags;
    uint32_t is_ex;
    umeshu_d3d_dirty_region_t dirty;
} umeshu_d3d9_present_call_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_present_call_params_t) == 104, "D3D9 present");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d9_present_call_params_t, dirty) == 80, "D3D9 dirty offset");


typedef struct umeshu_d3d9_get_back_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* device or swapchain */
    uint32_t swapchain_index;
    uint32_t back_buffer_index;
    uint32_t back_buffer_type;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_surface;
} umeshu_d3d9_get_back_buffer_params_t;

typedef struct umeshu_d3d9_create_swapchain_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d9_present_params_t present_params;
    umeshu_dxmt_handle_t out_swapchain;
} umeshu_d3d9_create_swapchain_params_t;

typedef struct umeshu_d3d9_sc_present_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    umeshu_d3d9_present_params_t out_present_params;
} umeshu_d3d9_sc_present_params_t;

typedef struct umeshu_d3d9_clear_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t count;
    uint32_t flags;
    uint32_t color;
    float    z;
    uint32_t stencil;
    uint32_t reserved;
    uint64_t rects_ptr; /* umeshu_d3d9_rect_t[count] */
} umeshu_d3d9_clear_params_t;

typedef struct umeshu_d3d9_transform_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t state;
    uint32_t reserved;
    umeshu_d3d9_matrix_t matrix;
} umeshu_d3d9_transform_params_t;

typedef struct umeshu_d3d9_viewport_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d9_viewport_t viewport;
} umeshu_d3d9_viewport_params_t;

typedef struct umeshu_d3d9_material_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d9_material_t material;
    uint32_t reserved;
} umeshu_d3d9_material_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_material_params_t) == 96, "D3D9 material");

typedef struct umeshu_d3d9_light_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t index;
    uint32_t reserved;
    umeshu_d3d9_light_t light;
} umeshu_d3d9_light_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_light_params_t) == 136, "D3D9 light");

typedef struct umeshu_d3d9_state_kv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t index; /* stage / sampler / light index / state */
    uint32_t key;   /* type / enable */
    uint32_t value;
    uint32_t reserved;
} umeshu_d3d9_state_kv_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_state_kv_params_t) == 40, "D3D9 state size");

typedef struct umeshu_d3d9_state_block_create_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t sb_type;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_state_block;
} umeshu_d3d9_state_block_create_params_t;

typedef struct umeshu_d3d9_set_texture_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t stage;
    uint32_t reserved;
    umeshu_dxmt_handle_t texture;
} umeshu_d3d9_set_texture_params_t;

typedef struct umeshu_d3d9_scissor_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d9_rect_t rect;
} umeshu_d3d9_scissor_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_scissor_params_t) == 40, "D3D9 scissor");

typedef struct umeshu_d3d9_create_texture_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t width;
    uint32_t height;
    uint32_t levels;
    uint32_t usage;
    uint32_t format;
    uint32_t pool;
    umeshu_dxmt_handle_t out_texture;
} umeshu_d3d9_create_texture_params_t;

typedef struct umeshu_d3d9_create_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t length;
    uint32_t usage;
    uint32_t fvf_or_format;
    uint32_t pool;
    umeshu_dxmt_handle_t out_buffer;
} umeshu_d3d9_create_buffer_params_t;

typedef struct umeshu_d3d9_create_surface_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t multi_sample_type;
    uint32_t multi_sample_quality;
    uint32_t pool_or_flag; /* lockable / discard / pool */
    umeshu_dxmt_handle_t out_surface;
} umeshu_d3d9_create_surface_params_t;

typedef struct umeshu_d3d9_update_surface_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t src_surface;
    umeshu_dxmt_handle_t dst_surface;
    uint32_t has_src_rect;
    uint32_t has_dst_point;
    umeshu_d3d9_rect_t src_rect;
    umeshu_d3d9_point_t dst_point;
} umeshu_d3d9_update_surface_params_t;

typedef struct umeshu_d3d9_two_handle_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t src;
    umeshu_dxmt_handle_t dst;
} umeshu_d3d9_two_handle_params_t;

typedef struct umeshu_d3d9_stretch_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t src_surface;
    umeshu_dxmt_handle_t dst_surface;
    uint32_t has_src_rect;
    uint32_t has_dst_rect;
    umeshu_d3d9_rect_t src_rect;
    umeshu_d3d9_rect_t dst_rect;
    uint32_t filter;
    uint32_t reserved;
} umeshu_d3d9_stretch_rect_params_t;

typedef struct umeshu_d3d9_color_fill_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t surface;
    uint32_t has_rect;
    uint32_t color;
    umeshu_d3d9_rect_t rect;
} umeshu_d3d9_color_fill_params_t;

typedef struct umeshu_d3d9_set_target_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t surface;
    uint32_t index;
    uint32_t reserved;
} umeshu_d3d9_set_target_params_t;

typedef struct umeshu_d3d9_create_vertex_decl_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t elements_ptr; /* umeshu_d3d9_vertex_element_t[num_elements] including D3DDECL_END */
    uint32_t num_elements;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_decl;
} umeshu_d3d9_create_vertex_decl_params_t;

typedef struct umeshu_d3d9_set_object_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t object;
} umeshu_d3d9_set_object_params_t;

typedef struct umeshu_d3d9_create_shader_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t bytecode_ptr;
    uint32_t bytecode_dwords;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_shader;
} umeshu_d3d9_create_shader_params_t;

typedef struct umeshu_d3d9_set_shader_const_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t start_register;
    uint32_t count;
    uint64_t data_ptr;
} umeshu_d3d9_set_shader_const_params_t;

typedef struct umeshu_d3d9_set_stream_source_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t vb;
    uint32_t stream_number;
    uint32_t offset_in_bytes;
    uint32_t stride;
    uint32_t reserved;
} umeshu_d3d9_set_stream_source_params_t;

typedef struct umeshu_d3d9_draw_primitive_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t primitive_type;
    uint32_t start_vertex;
    uint32_t primitive_count;
    uint32_t reserved;
} umeshu_d3d9_draw_primitive_params_t;

typedef struct umeshu_d3d9_draw_indexed_prim_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t primitive_type;
    int32_t  base_vertex_index;
    uint32_t min_vertex_index;
    uint32_t num_vertices;
    uint32_t start_index;
    uint32_t primitive_count;
} umeshu_d3d9_draw_indexed_prim_params_t;

typedef struct umeshu_d3d9_draw_up_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t primitive_type;
    uint32_t min_vertex_index;
    uint32_t num_vertices;
    uint32_t primitive_count;
    uint32_t index_format;
    uint32_t vertex_stride;
    uint64_t vertex_data_ptr;
    uint64_t index_data_ptr;
} umeshu_d3d9_draw_up_params_t;

typedef struct umeshu_d3d9_create_query_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t query_type;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_query;
} umeshu_d3d9_create_query_params_t;

/* ---------- Surface / Texture / Buffer / StateBlock / Query blocks ---------- */

typedef struct umeshu_d3d9_surf_dc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object;
    uint32_t dc;
    uint32_t reserved;
    umeshu_dxmt_dib_t dib;
} umeshu_d3d9_surf_dc_params_t;

typedef umeshu_d3d9_surf_dc_params_t umeshu_d3d9_surf_get_dc_params_t;
typedef umeshu_d3d9_surf_dc_params_t umeshu_d3d9_surf_release_dc_params_t;
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_surf_dc_params_t) == 48, "surface9 DC");

typedef struct umeshu_d3d9_surf_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t reserved;
    umeshu_d3d9_surface_desc_t out_desc;
} umeshu_d3d9_surf_desc_params_t;

typedef struct umeshu_d3d9_lock_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t has_rect;
    umeshu_d3d9_rect_t rect;
    uint32_t flags;
    uint32_t force_bounce;
    uint64_t bounce_ptr;
    uint64_t bounce_capacity;
    uint64_t direct_ptr;
    uint64_t required_bytes;
    int32_t  pitch;
    uint32_t used_bounce;
} umeshu_d3d9_lock_rect_params_t;

typedef struct umeshu_d3d9_unlock_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t object; /* surface or texture */
    uint32_t level;
    uint32_t reserved;
} umeshu_d3d9_unlock_rect_params_t;

typedef struct umeshu_d3d9_tex_surface_level_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t texture;
    uint32_t level;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_surface;
} umeshu_d3d9_tex_surface_level_params_t;

typedef struct umeshu_d3d9_tex_add_dirty_rect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t texture;
    uint32_t has_rect;
    uint32_t reserved;
    umeshu_d3d9_rect_t rect;
} umeshu_d3d9_tex_add_dirty_rect_params_t;

typedef struct umeshu_d3d9_buf_lock_params {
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
} umeshu_d3d9_buf_lock_params_t;

typedef struct umeshu_d3d9_buf_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t buffer;
    umeshu_d3d9_buffer_desc_t out_desc;
} umeshu_d3d9_buf_desc_params_t;

typedef struct umeshu_d3d9_query_get_data_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t query;
    uint64_t data_ptr;
    uint32_t data_size;
    uint32_t flags;
} umeshu_d3d9_query_get_data_params_t;

/* Compile-time ABI layout assertions (32-bit x86 == 64-bit ARM64) */
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_present_params_t) == 72, "d3d9 present params size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d9_present_params_t, device_window) == 32, "d3d9 present device_window offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_adapter_identifier_t) == 1100, "d3d9 adapter identifier size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_adapter_identifier_params_t) == 1136, "d3d9 adapter identifier params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_caps_t) == 304, "d3d9 caps size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_get_caps_params_t) == 336, "d3d9 get caps params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_create_device_params_t) == 160, "d3d9 create device params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_lock_rect_params_t) == 96, "d3d9 lock rect params size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d9_lock_rect_params_t, bounce_ptr) == 56, "d3d9 lock rect bounce_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_tex_add_dirty_rect_params_t) == 48, "d3d9 tex add dirty rect params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_buf_lock_params_t) == 80, "d3d9 buf lock params size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d9_buf_lock_params_t, bounce_ptr) == 40, "d3d9 buf lock bounce_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_draw_up_params_t) == 64, "d3d9 draw up params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d9_query_get_data_params_t) == 40, "d3d9 query get data params size");

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXMT_D3D9_ABI_H */
