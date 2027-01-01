#ifndef UMESHU_DXMT_ABI_H
#define UMESHU_DXMT_ABI_H

/*
 * Cross-architecture in-process ABI between x86 32-bit PE proxy DLLs and
 * the ARM64 native DXMT Unix backend (libwine_dxmt_native.dylib).
 *
 * Rules:
 *  - Every field uses fixed-width types (uint32_t, int32_t, uint64_t, float, uint16_t, uint8_t).
 *  - No host pointers, size_t, long, BOOL, or HWND in ABI parameter structs.
 *  - Guest x86 memory addresses passed to Unix are zero-extended to uint64_t.
 *  - Backend C++ / COM / Metal objects are represented strictly by opaque
 *    64-bit generation-tagged handles (umeshu_dxmt_handle_t).
 *  - Runs in-process with zero signal handlers and no serialization runtime.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_DXMT_ABI_VERSION 2u
#define UMESHU_DXMT_HANDLE_INVALID ((uint64_t)0)

typedef uint64_t umeshu_dxmt_handle_t;

/* Opaque handle kind tags stored in bits [24..31] of umeshu_dxmt_handle_t. */
enum umeshu_dxmt_object_kind {
    UMESHU_DXMT_KIND_NONE                = 0,
    UMESHU_DXMT_KIND_DXGI_FACTORY        = 1,
    UMESHU_DXMT_KIND_DXGI_ADAPTER        = 2,
    UMESHU_DXMT_KIND_DXGI_OUTPUT         = 3,
    UMESHU_DXMT_KIND_DXGI_SWAPCHAIN      = 4,
    UMESHU_DXMT_KIND_D3D11_DEVICE        = 5,
    UMESHU_DXMT_KIND_D3D11_CONTEXT       = 6,
    UMESHU_DXMT_KIND_D3D11_BUFFER        = 7,
    UMESHU_DXMT_KIND_D3D11_TEXTURE2D     = 8,
    UMESHU_DXMT_KIND_D3D11_RTV           = 9,
    UMESHU_DXMT_KIND_D3D11_DSV           = 10,
    UMESHU_DXMT_KIND_D3D11_SRV           = 11,
    UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER = 12,
    UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER  = 13,
    UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT  = 14,
    UMESHU_DXMT_KIND_D3D11_RASTER_STATE  = 15,
    UMESHU_DXMT_KIND_D3D11_BLEND_STATE   = 16,
    UMESHU_DXMT_KIND_D3D11_DEPTH_STATE   = 17,
    UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE = 18,
    UMESHU_DXMT_KIND_D3D11_QUERY         = 19,
    UMESHU_DXMT_KIND_D3D11_COMMAND_LIST  = 20,
    UMESHU_DXMT_KIND_D3D11_TEXTURE1D     = 21,
    UMESHU_DXMT_KIND_D3D11_TEXTURE3D     = 22,
    UMESHU_DXMT_KIND_D3D11_UAV           = 23,
    UMESHU_DXMT_KIND_D3D11_GEOM_SHADER   = 24,
    UMESHU_DXMT_KIND_D3D11_HULL_SHADER   = 25,
    UMESHU_DXMT_KIND_D3D11_DOMAIN_SHADER = 26,
    UMESHU_DXMT_KIND_D3D11_COMPUTE_SHADER = 27,
    UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE = 28,

    /* D3D9 object kinds (64..95) */
    UMESHU_DXMT_KIND_D3D9_BASE           = 64,
    UMESHU_DXMT_KIND_D3D9_INTERFACE      = 64,
    UMESHU_DXMT_KIND_D3D9_DEVICE         = 65,
    UMESHU_DXMT_KIND_D3D9_SWAPCHAIN      = 66,
    UMESHU_DXMT_KIND_D3D9_SURFACE        = 67,
    UMESHU_DXMT_KIND_D3D9_TEXTURE        = 68,
    UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER  = 69,
    UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER   = 70,
    UMESHU_DXMT_KIND_D3D9_VERTEX_DECL    = 71,
    UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER  = 72,
    UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER   = 73,
    UMESHU_DXMT_KIND_D3D9_STATE_BLOCK    = 74,
    UMESHU_DXMT_KIND_D3D9_QUERY          = 75,

    /* D3D10 object kinds (96..127) */
    UMESHU_DXMT_KIND_D3D10_BASE          = 96,
    UMESHU_DXMT_KIND_D3D10_DEVICE        = 96,
    UMESHU_DXMT_KIND_D3D10_BUFFER        = 97,
    UMESHU_DXMT_KIND_D3D10_TEXTURE2D     = 98,
    UMESHU_DXMT_KIND_D3D10_RTV           = 99,
    UMESHU_DXMT_KIND_D3D10_DSV           = 100,
    UMESHU_DXMT_KIND_D3D10_SRV           = 101,
    UMESHU_DXMT_KIND_D3D10_VERTEX_SHADER = 102,
    UMESHU_DXMT_KIND_D3D10_PIXEL_SHADER  = 103,
    UMESHU_DXMT_KIND_D3D10_GEOM_SHADER   = 104,
    UMESHU_DXMT_KIND_D3D10_INPUT_LAYOUT  = 105,
    UMESHU_DXMT_KIND_D3D10_RASTER_STATE  = 106,
    UMESHU_DXMT_KIND_D3D10_BLEND_STATE   = 107,
    UMESHU_DXMT_KIND_D3D10_DEPTH_STATE   = 108,
    UMESHU_DXMT_KIND_D3D10_SAMPLER_STATE = 109,
    UMESHU_DXMT_KIND_D3D10_QUERY         = 110,

    /* D3D8 object kinds (128..159) */
    UMESHU_DXMT_KIND_D3D8_BASE           = 128,
    UMESHU_DXMT_KIND_D3D8_INTERFACE      = 128,
    UMESHU_DXMT_KIND_D3D8_DEVICE         = 129,
    UMESHU_DXMT_KIND_D3D8_SWAPCHAIN      = 130,
    UMESHU_DXMT_KIND_D3D8_SURFACE        = 131,
    UMESHU_DXMT_KIND_D3D8_TEXTURE        = 132,
    UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER  = 133,
    UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER   = 134,
};

static inline uint32_t umeshu_dxmt_handle_kind(umeshu_dxmt_handle_t h) {
    return (uint32_t)((h >> 24) & 0xFFu);
}

static inline uint32_t umeshu_dxmt_handle_slot(umeshu_dxmt_handle_t h) {
    return (uint32_t)(h & 0x00FFFFFFu);
}

static inline uint32_t umeshu_dxmt_handle_gen(umeshu_dxmt_handle_t h) {
    return (uint32_t)(h >> 32);
}

static inline umeshu_dxmt_handle_t umeshu_dxmt_make_handle(
    uint32_t slot, uint32_t kind, uint32_t gen)
{
    return ((uint64_t)gen << 32) | (((uint64_t)(kind & 0xFFu)) << 24) | ((uint64_t)(slot & 0x00FFFFFFu));
}

/*
 * Single Wine Unix call entry code used by dxmt_native.dll -> libwine_dxmt_native.dylib.
 * Using a single envelope opcode keeps __wine_unix_call_wow64_funcs minimal and
 * lets all API families (DXGI, D3D11, D3D9, D3D10, D3D8) share one handle table.
 */
enum umeshu_dxmt_wine_unix_func {
    UMESHU_DXMT_UNIX_DISPATCH = 0,
    UMESHU_DXMT_UNIX_FUNC_COUNT = 1,
};

/* Dispatch opcodes carried in umeshu_dxmt_call_header.opcode. */
enum umeshu_dxmt_opcode {
    /* Core / lifecycle */
    UMESHU_DXMT_OP_PING_INFO                         = 0x0001u,
    UMESHU_DXMT_OP_ADDREF                            = 0x0002u,
    UMESHU_DXMT_OP_RELEASE                           = 0x0003u,
    UMESHU_DXMT_OP_GET_STATS                         = 0x0004u,

    /* DXGI */
    UMESHU_DXMT_OP_DXGI_CREATE_FACTORY               = 0x0100u,
    UMESHU_DXMT_OP_DXGI_FACTORY_ENUM_ADAPTERS        = 0x0101u,
    UMESHU_DXMT_OP_DXGI_FACTORY_CREATE_SWAPCHAIN     = 0x0102u,
    UMESHU_DXMT_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC    = 0x0103u,
    UMESHU_DXMT_OP_DXGI_ADAPTER_GET_DESC             = 0x0104u,
    UMESHU_DXMT_OP_DXGI_ADAPTER_ENUM_OUTPUTS         = 0x0105u,
    UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DESC              = 0x0106u,
    UMESHU_DXMT_OP_DXGI_ADAPTER_GET_PARENT           = 0x0107u,
    UMESHU_DXMT_OP_DXGI_OUTPUT_GET_DISPLAY_MODES     = 0x0108u,
    UMESHU_DXMT_OP_DXGI_OUTPUT_FIND_CLOSEST_MODE     = 0x0109u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT            = 0x0110u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER         = 0x0111u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_DESC           = 0x0112u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS     = 0x0113u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN     = 0x0114u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN     = 0x0115u,
    UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_CONTAINING_OUTPUT = 0x0116u,
    UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC               = 0x0117u,
    UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC           = 0x0118u,
    UMESHU_DXMT_OP_DXGI_SURFACE_MAP                  = 0x0119u,
    UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP                = 0x011Au,
    UMESHU_DXMT_OP_DXGI_QUERY_D3D11_DEVICE           = 0x011Bu,
    UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC             = 0x011Cu,
    UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE           = 0x011Du,
    UMESHU_DXMT_OP_DXGI_SURFACE_GET_PARENT           = 0x011Eu,

    /* D3D11 Device */
    UMESHU_DXMT_OP_D3D11_CREATE_DEVICE               = 0x0200u,
    UMESHU_DXMT_OP_D3D11_DEVICE_GET_FEATURE_LEVEL    = 0x0201u,
    UMESHU_DXMT_OP_D3D11_DEVICE_GET_IMM_CONTEXT      = 0x0202u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT   = 0x0203u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BUFFER        = 0x0204u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE2D     = 0x0205u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV           = 0x0206u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DSV           = 0x0207u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SRV           = 0x0208u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_VS            = 0x0209u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_PS            = 0x020Au,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT  = 0x020Bu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RASTER_STATE  = 0x020Cu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BLEND_STATE   = 0x020Du,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEPTH_STATE   = 0x020Eu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE = 0x020Fu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_QUERY         = 0x0210u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT = 0x0211u,
    UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO           = 0x0212u,
    UMESHU_DXMT_OP_D3D11_DEVICE_GET_ADAPTER          = 0x0213u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_MS_QUALITY     = 0x0214u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT = 0x0215u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE1D     = 0x0216u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE3D     = 0x0217u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_UAV           = 0x0218u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS            = 0x0219u,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS            = 0x021Au,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS            = 0x021Bu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CS            = 0x021Cu,
    UMESHU_DXMT_OP_D3D11_RESOURCE_GET_SHARED_HANDLE  = 0x021Du,
    UMESHU_DXMT_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE = 0x021Eu,
    UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE = 0x021Fu,

    /* D3D11 DeviceContext */
    UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV               = 0x0300u,
    UMESHU_DXMT_OP_D3D11_CTX_CLEAR_DSV               = 0x0301u,
    UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT     = 0x0302u,
    UMESHU_DXMT_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS   = 0x0303u,
    UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INDEX_BUFFER     = 0x0304u,
    UMESHU_DXMT_OP_D3D11_CTX_IA_SET_TOPOLOGY         = 0x0305u,
    UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SHADER           = 0x0306u,
    UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS         = 0x0307u,
    UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SHADER           = 0x0308u,
    UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS         = 0x0309u,
    UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS             = 0x030Au,
    UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SAMPLERS         = 0x030Bu,
    UMESHU_DXMT_OP_D3D11_CTX_RS_SET_STATE            = 0x030Cu,
    UMESHU_DXMT_OP_D3D11_CTX_RS_SET_VIEWPORTS        = 0x030Du,
    UMESHU_DXMT_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS    = 0x030Eu,
    UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RENDER_TARGETS   = 0x030Fu,
    UMESHU_DXMT_OP_D3D11_CTX_OM_SET_BLEND_STATE      = 0x0310u,
    UMESHU_DXMT_OP_D3D11_CTX_OM_SET_DEPTH_STATE      = 0x0311u,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW                    = 0x0312u,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED            = 0x0313u,
    UMESHU_DXMT_OP_D3D11_CTX_MAP                     = 0x0314u,
    UMESHU_DXMT_OP_D3D11_CTX_UNMAP                   = 0x0315u,
    UMESHU_DXMT_OP_D3D11_CTX_UPDATE_SUBRESOURCE      = 0x0316u,
    UMESHU_DXMT_OP_D3D11_CTX_COPY_RESOURCE           = 0x0317u,
    UMESHU_DXMT_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION = 0x0318u,
    UMESHU_DXMT_OP_D3D11_CTX_BEGIN                   = 0x0319u,
    UMESHU_DXMT_OP_D3D11_CTX_END                     = 0x031Au,
    UMESHU_DXMT_OP_D3D11_CTX_GET_DATA                = 0x031Bu,
    UMESHU_DXMT_OP_D3D11_CTX_FLUSH                   = 0x031Cu,
    UMESHU_DXMT_OP_D3D11_CTX_CLEAR_STATE             = 0x031Du,
    UMESHU_DXMT_OP_D3D11_CTX_FINISH_CMDLIST          = 0x031Eu,
    UMESHU_DXMT_OP_D3D11_CTX_EXECUTE_CMDLIST         = 0x031Fu,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED          = 0x0320u,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED  = 0x0321u,
    UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS             = 0x0322u,
    UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS         = 0x0323u,
    UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER           = 0x0324u,
    UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS         = 0x0325u,
    UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS             = 0x0326u,
    UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS         = 0x0327u,
    UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER           = 0x0328u,
    UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS         = 0x0329u,
    UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS             = 0x032Au,
    UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS         = 0x032Bu,
    UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER           = 0x032Cu,
    UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS         = 0x032Du,
    UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS             = 0x032Eu,
    UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS         = 0x032Fu,
    UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SHADER           = 0x0330u,
    UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS         = 0x0331u,
    UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS             = 0x0332u,
    UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS         = 0x0333u,
    UMESHU_DXMT_OP_D3D11_CTX_CS_SET_UAVS             = 0x0334u,
    UMESHU_DXMT_OP_D3D11_CTX_DISPATCH                = 0x0335u,
    UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT       = 0x0336u,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT = 0x0337u,
    UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT = 0x0338u,
    UMESHU_DXMT_OP_D3D11_CTX_GENERATE_MIPS           = 0x0339u,
    UMESHU_DXMT_OP_D3D11_CTX_RESOLVE_SUBRESOURCE     = 0x033Au,
    UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS    = 0x033Bu,
    UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_UINT          = 0x033Cu,
    UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_FLOAT         = 0x033Du,
    UMESHU_DXMT_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD    = 0x033Eu,
    UMESHU_DXMT_OP_D3D11_CTX_SWAP_STATE              = 0x033Fu,

    /* D3D10 opcode range: 0x0400..0x04FF (detailed opcodes in umeshu_dxmt_d3d10_abi.h) */
    UMESHU_DXMT_OP_D3D10_BASE                        = 0x0400u,
    UMESHU_DXMT_OP_D3D10_SWAPCHAIN_GET_BUFFER        = 0x0401u,
    UMESHU_DXMT_OP_D3D10_MAX                         = 0x04FFu,

    /* D3D9 opcode range: 0x0500..0x05FF (detailed opcodes in umeshu_dxmt_d3d9_abi.h) */
    UMESHU_DXMT_OP_D3D9_BASE                         = 0x0500u,
    UMESHU_DXMT_OP_D3D9_MAX                          = 0x05FFu,

    /* D3D8 opcode range: 0x0600..0x06FF (detailed opcodes in umeshu_dxmt_d3d8_abi.h) */
    UMESHU_DXMT_OP_D3D8_BASE                         = 0x0600u,
    UMESHU_DXMT_OP_D3D8_MAX                          = 0x06FFu,
};

enum umeshu_dxmt_backend_type {
    UMESHU_DXMT_BACKEND_NONE        = 0,
    UMESHU_DXMT_BACKEND_DXMT_NATIVE = 1,
    /* Value 2 is retired. Keep existing ABI numbers stable. */
    UMESHU_DXMT_BACKEND_MOCK        = 3,
};

/* Common call envelope header placed at offset 0 of every parameter block. */
typedef struct umeshu_dxmt_call_header {
    uint32_t abi_version;
    uint32_t opcode;
    uint32_t struct_size;
    int32_t  hresult;
} umeshu_dxmt_call_header_t;

/* Core payloads */

typedef struct umeshu_dxmt_ping_info_params {
    umeshu_dxmt_call_header_t hdr;
    uint32_t backend_type;
    uint32_t host_ptr_bits;
    uint32_t feature_flags;
    uint32_t reserved;
    char     backend_name[64];
} umeshu_dxmt_ping_info_params_t;

typedef struct umeshu_dxmt_ref_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t handle;
    uint32_t new_refcount;
    uint32_t reserved;
} umeshu_dxmt_ref_params_t;

typedef struct umeshu_dxmt_stats_params {
    umeshu_dxmt_call_header_t hdr;
    uint64_t created_total;
    uint64_t destroyed_total;
    uint64_t live_handles;
    uint64_t map_direct_count;
    uint64_t map_bounce_count;
    uint64_t present_count;
    uint64_t draw_count;
} umeshu_dxmt_stats_params_t;

/* DXGI fixed-layout descriptors */

typedef struct umeshu_dxgi_rational {
    uint32_t numerator;
    uint32_t denominator;
} umeshu_dxgi_rational_t;

typedef struct umeshu_dxgi_mode_desc {
    uint32_t width;
    uint32_t height;
    umeshu_dxgi_rational_t refresh_rate;
    uint32_t format;
    uint32_t scanline_ordering;
    uint32_t scaling;
} umeshu_dxgi_mode_desc_t;

typedef struct umeshu_dxgi_sample_desc {
    uint32_t count;
    uint32_t quality;
} umeshu_dxgi_sample_desc_t;

typedef struct umeshu_dxgi_swapchain_desc {
    umeshu_dxgi_mode_desc_t   buffer_desc;
    umeshu_dxgi_sample_desc_t sample_desc;
    uint32_t buffer_usage;
    uint32_t buffer_count;
    uint32_t _pad0;
    uint64_t output_window;
    uint32_t windowed;
    uint32_t swap_effect;
    uint32_t flags;
    uint32_t client_width;
    uint32_t client_height;
    uint32_t reserved;
} umeshu_dxgi_swapchain_desc_t;

typedef struct umeshu_dxgi_adapter_desc {
    uint16_t description[128];
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t sub_sys_id;
    uint32_t revision;
    uint64_t dedicated_video_memory;
    uint64_t dedicated_system_memory;
    uint64_t shared_system_memory;
    uint32_t adapter_luid_low;
    int32_t  adapter_luid_high;
    uint32_t flags;
    uint32_t reserved;
} umeshu_dxgi_adapter_desc_t;

typedef struct umeshu_dxgi_output_desc {
    uint16_t device_name[32];
    int32_t  desktop_left;
    int32_t  desktop_top;
    int32_t  desktop_right;
    int32_t  desktop_bottom;
    uint32_t attached_to_desktop;
    uint32_t rotation;
    uint64_t monitor_handle;
} umeshu_dxgi_output_desc_t;

typedef struct umeshu_dxgi_create_factory_params {
    umeshu_dxmt_call_header_t hdr;
    uint32_t flags;
    uint32_t factory_version; /* 0, 1, or 2 */
    umeshu_dxmt_handle_t out_factory;
} umeshu_dxgi_create_factory_params_t;

typedef struct umeshu_dxgi_enum_adapters_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t factory;
    uint32_t adapter_index;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_adapter;
} umeshu_dxgi_enum_adapters_params_t;

typedef struct umeshu_dxgi_create_swapchain_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t factory;
    umeshu_dxmt_handle_t device;
    umeshu_dxgi_swapchain_desc_t desc;
    umeshu_dxmt_handle_t out_swapchain;
} umeshu_dxgi_create_swapchain_params_t;

typedef struct umeshu_dxgi_make_window_assoc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t factory;
    uint64_t hwnd;
    uint32_t flags;
    uint32_t reserved;
} umeshu_dxgi_make_window_assoc_params_t;

typedef struct umeshu_dxgi_adapter_get_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t adapter;
    umeshu_dxgi_adapter_desc_t desc;
} umeshu_dxgi_adapter_get_desc_params_t;

typedef struct umeshu_dxgi_enum_outputs_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t adapter;
    uint32_t output_index;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_output;
} umeshu_dxgi_enum_outputs_params_t;

typedef struct umeshu_dxgi_output_get_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t output;
    umeshu_dxgi_output_desc_t desc;
} umeshu_dxgi_output_get_desc_params_t;

typedef struct umeshu_d3d11_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} umeshu_d3d11_rect_t;

#define UMESHU_DXMT_MAX_DIRTY_RECTS 32u

typedef struct umeshu_d3d_dirty_region {
    uint32_t present, reserved;
    umeshu_d3d11_rect_t bounds;
} umeshu_d3d_dirty_region_t;

enum umeshu_d3d_clip_op {
    UMESHU_SET_CLIP_PLANE, UMESHU_GET_CLIP_PLANE, UMESHU_SET_CLIP_STATUS, UMESHU_GET_CLIP_STATUS
};

typedef struct umeshu_d3d_clip_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t op, index;
    float plane[4];
    uint32_t status[2]; /* ClipUnion, ClipIntersection */
} umeshu_d3d_clip_params_t;

enum umeshu_d3d_color_op {
    UMESHU_SET_PALETTE, UMESHU_GET_PALETTE, UMESHU_SET_CURRENT_PALETTE,
    UMESHU_GET_CURRENT_PALETTE, UMESHU_SET_GAMMA, UMESHU_GET_GAMMA
};

typedef struct umeshu_d3d_color_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t op, index, flags, reserved;
    union {
        uint8_t palette[256][4];
        uint16_t gamma[3][256];
    } data;
} umeshu_d3d_color_params_t;

typedef struct umeshu_dxgi_swapchain_present_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    uint32_t sync_interval;
    uint32_t flags;
    uint32_t present1, dirty_count;
    umeshu_d3d11_rect_t dirty[UMESHU_DXMT_MAX_DIRTY_RECTS];
    uint32_t has_scroll, reserved;
    umeshu_d3d11_rect_t scroll;
    int32_t scroll_x, scroll_y;
} umeshu_dxgi_swapchain_present_params_t;

typedef struct umeshu_dxgi_swapchain_get_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    uint32_t buffer_index;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_texture2d;
} umeshu_dxgi_swapchain_get_buffer_params_t;

typedef struct umeshu_dxgi_swapchain_get_desc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    umeshu_dxgi_swapchain_desc_t desc;
} umeshu_dxgi_swapchain_get_desc_params_t;

typedef struct umeshu_dxgi_swapchain_resize_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    uint32_t buffer_count;
    uint32_t width;
    uint32_t height;
    uint32_t new_format;
    uint32_t swapchain_flags;
    uint32_t reserved;
} umeshu_dxgi_swapchain_resize_params_t;

typedef struct umeshu_dxgi_swapchain_fullscreen_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t swapchain;
    umeshu_dxmt_handle_t target_output;
    uint32_t fullscreen;
    uint32_t reserved;
} umeshu_dxgi_swapchain_fullscreen_params_t;

typedef struct umeshu_dxgi_get_parent_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t child;
    umeshu_dxmt_handle_t out_parent;
} umeshu_dxgi_get_parent_params_t;

/* GetDevice/GetParent validate the existing controlling device. The PE side
 * obtains the requested IID from that proxy, preserving IUnknown identity. */
typedef struct umeshu_dxgi_surface_info_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t texture;
    umeshu_dxmt_handle_t device;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t sample_count;
    uint32_t sample_quality;
    uint32_t reserved;
} umeshu_dxgi_surface_info_params_t;

typedef struct umeshu_dxgi_query_device_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device10;
    uint32_t feature_level;
    uint32_t flags;
    umeshu_dxmt_handle_t out_device;
} umeshu_dxgi_query_device_params_t;

/* Surface Map/Unmap reuse the context map records. HDC is a Win32
 * scalar handle. No native pointers or COM interfaces cross this boundary. */
typedef struct umeshu_dxgi_surface_dc_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t texture;
    uint32_t discard;
    uint32_t has_dirty_rect;
    int32_t dirty_rect[4];
    uint32_t out_dc;
    uint32_t reserved;
} umeshu_dxgi_surface_dc_params_t;

/* Top-down 32-bit DIB storage belongs to the caller. Only the PE side owns
 * the GDI handles. Native code consumes the pixels synchronously. */
typedef struct umeshu_dxmt_dib {
    uint64_t bits;
    uint32_t width;
    uint32_t height;
} umeshu_dxmt_dib_t;

typedef struct umeshu_dxgi_surface_dib_params {
    umeshu_dxgi_surface_dc_params_t dc;
    umeshu_dxmt_dib_t dib;
} umeshu_dxgi_surface_dib_params_t;


typedef struct umeshu_d3d11_create_context_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t flags;
    uint32_t sdk_version;
    uint32_t count;
    uint32_t chosen_level;
    uint32_t levels[8];
    uint8_t emulated_iid[16];
    umeshu_dxmt_handle_t out_state;
} umeshu_d3d11_create_context_state_params_t;

typedef struct umeshu_d3d11_swap_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t state;
    umeshu_dxmt_handle_t previous;
    uint32_t want_previous;
    uint32_t reserved;
} umeshu_d3d11_swap_state_params_t;

typedef struct umeshu_dxgi_output_get_modes_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t output;
    uint32_t enum_format;
    uint32_t flags;
    uint32_t num_modes;
    uint32_t capacity;
    uint64_t modes_ptr; /* umeshu_dxgi_mode_desc_t[capacity] or 0 to query count */
} umeshu_dxgi_output_get_modes_params_t;

typedef struct umeshu_dxgi_output_find_mode_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t output;
    umeshu_dxmt_handle_t device;
    umeshu_dxgi_mode_desc_t mode_to_match;
    umeshu_dxgi_mode_desc_t closest_match;
} umeshu_dxgi_output_find_mode_params_t;

/* D3D11 fixed-layout descriptors & parameters */

typedef struct umeshu_d3d11_buffer_desc {
    uint32_t byte_width;
    uint32_t usage;
    uint32_t bind_flags;
    uint32_t cpu_access_flags;
    uint32_t misc_flags;
    uint32_t structure_byte_stride;
} umeshu_d3d11_buffer_desc_t;

typedef struct umeshu_d3d11_texture2d_desc {
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;
    uint32_t array_size;
    uint32_t format;
    umeshu_dxgi_sample_desc_t sample_desc;
    uint32_t usage;
    uint32_t bind_flags;
    uint32_t cpu_access_flags;
    uint32_t misc_flags;
} umeshu_d3d11_texture2d_desc_t;

typedef struct umeshu_d3d11_texture1d_desc {
    uint32_t width;
    uint32_t mip_levels;
    uint32_t array_size;
    uint32_t format;
    uint32_t usage;
    uint32_t bind_flags;
    uint32_t cpu_access_flags;
    uint32_t misc_flags;
} umeshu_d3d11_texture1d_desc_t;

typedef struct umeshu_d3d11_texture3d_desc {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mip_levels;
    uint32_t format;
    uint32_t usage;
    uint32_t bind_flags;
    uint32_t cpu_access_flags;
    uint32_t misc_flags;
} umeshu_d3d11_texture3d_desc_t;

typedef struct umeshu_d3d11_uav_desc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t param0;
    uint32_t param1;
    uint32_t param2;
    uint32_t reserved;
} umeshu_d3d11_uav_desc_t;

typedef struct umeshu_d3d11_subresource_data {
    uint64_t sys_mem_ptr;
    uint32_t sys_mem_pitch;
    uint32_t sys_mem_slice_pitch;
} umeshu_d3d11_subresource_data_t;

typedef struct umeshu_d3d11_rtv_desc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t param0;
    uint32_t param1;
    uint32_t param2;
    uint32_t reserved;
} umeshu_d3d11_rtv_desc_t;

typedef struct umeshu_d3d11_dsv_desc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t flags;
    uint32_t param0;
    uint32_t param1;
    uint32_t param2;
} umeshu_d3d11_dsv_desc_t;

typedef struct umeshu_d3d11_srv_desc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t param0;
    uint32_t param1;
    uint32_t param2;
    uint32_t param3;
} umeshu_d3d11_srv_desc_t;

typedef struct umeshu_d3d11_input_element_desc {
    char     semantic_name[32];
    uint32_t semantic_index;
    uint32_t format;
    uint32_t input_slot;
    uint32_t aligned_byte_offset;
    uint32_t input_slot_class;
    uint32_t instance_data_step_rate;
} umeshu_d3d11_input_element_desc_t;

typedef struct umeshu_d3d11_viewport {
    float top_left_x;
    float top_left_y;
    float width;
    float height;
    float min_depth;
    float max_depth;
} umeshu_d3d11_viewport_t;

typedef struct umeshu_d3d11_box {
    uint32_t left;
    uint32_t top;
    uint32_t front;
    uint32_t right;
    uint32_t bottom;
    uint32_t back;
} umeshu_d3d11_box_t;

typedef struct umeshu_d3d11_rasterizer_desc {
    uint32_t fill_mode;
    uint32_t cull_mode;
    uint32_t front_counter_clockwise;
    int32_t  depth_bias;
    float    depth_bias_clamp;
    float    slope_scaled_depth_bias;
    uint32_t depth_clip_enable;
    uint32_t scissor_enable;
    uint32_t multisample_enable;
    uint32_t antialiased_line_enable;
} umeshu_d3d11_rasterizer_desc_t;

typedef struct umeshu_d3d11_rt_blend_desc {
    uint32_t blend_enable;
    uint32_t src_blend;
    uint32_t dest_blend;
    uint32_t blend_op;
    uint32_t src_blend_alpha;
    uint32_t dest_blend_alpha;
    uint32_t blend_op_alpha;
    uint32_t render_target_write_mask;
} umeshu_d3d11_rt_blend_desc_t;

typedef struct umeshu_d3d11_blend_desc {
    uint32_t alpha_to_coverage_enable;
    uint32_t independent_blend_enable;
    umeshu_d3d11_rt_blend_desc_t render_target[8];
} umeshu_d3d11_blend_desc_t;

typedef struct umeshu_d3d11_depth_stencilop_desc {
    uint32_t stencil_fail_op;
    uint32_t stencil_depth_fail_op;
    uint32_t stencil_pass_op;
    uint32_t stencil_func;
} umeshu_d3d11_depth_stencilop_desc_t;

typedef struct umeshu_d3d11_depth_stencil_desc {
    uint32_t depth_enable;
    uint32_t depth_write_mask;
    uint32_t depth_func;
    uint32_t stencil_enable;
    uint32_t stencil_read_mask;
    uint32_t stencil_write_mask;
    umeshu_d3d11_depth_stencilop_desc_t front_face;
    umeshu_d3d11_depth_stencilop_desc_t back_face;
} umeshu_d3d11_depth_stencil_desc_t;

typedef struct umeshu_d3d11_sampler_desc {
    uint32_t filter;
    uint32_t address_u;
    uint32_t address_v;
    uint32_t address_w;
    float    mip_lod_bias;
    uint32_t max_anisotropy;
    uint32_t comparison_func;
    float    border_color[4];
    float    min_lod;
    float    max_lod;
    uint32_t reserved;
} umeshu_d3d11_sampler_desc_t;

typedef struct umeshu_d3d11_query_desc {
    uint32_t query_type;
    uint32_t misc_flags;
} umeshu_d3d11_query_desc_t;

typedef struct umeshu_d3d11_create_device_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t adapter;
    uint32_t driver_type;
    uint32_t flags;
    uint32_t feature_level_count;
    uint32_t sdk_version;
    uint32_t feature_levels[8];
    uint32_t create_swapchain;
    uint32_t out_feature_level;
    umeshu_dxgi_swapchain_desc_t swapchain_desc;
    umeshu_dxmt_handle_t out_device;
    umeshu_dxmt_handle_t out_context;
    umeshu_dxmt_handle_t out_swapchain;
} umeshu_d3d11_create_device_params_t;

typedef struct umeshu_d3d11_device_query_u32_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t input_value;
    uint32_t output_value;
} umeshu_d3d11_device_query_u32_params_t;

typedef struct umeshu_d3d11_device_ms_quality_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t format;
    uint32_t sample_count;
    uint32_t out_quality_levels;
    uint32_t reserved;
} umeshu_d3d11_device_ms_quality_params_t;

typedef struct umeshu_d3d11_device_check_feature_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t feature;
    uint32_t data_size;
    uint64_t data_ptr;
} umeshu_d3d11_device_check_feature_params_t;

typedef struct umeshu_d3d11_create_texture1d_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_texture1d_desc_t desc;
    uint32_t initial_data_count;
    uint32_t reserved;
    uint64_t initial_data_ptr;
    umeshu_dxmt_handle_t out_texture;
} umeshu_d3d11_create_texture1d_params_t;

typedef struct umeshu_d3d11_create_texture3d_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_texture3d_desc_t desc;
    uint32_t initial_data_count;
    uint64_t initial_data_ptr;
    umeshu_dxmt_handle_t out_texture;
} umeshu_d3d11_create_texture3d_params_t;

typedef struct umeshu_d3d11_create_uav_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t resource;
    uint32_t has_desc;
    uint32_t reserved;
    umeshu_d3d11_uav_desc_t desc;
    umeshu_dxmt_handle_t out_uav;
} umeshu_d3d11_create_uav_params_t;

typedef struct umeshu_d3d11_device_context_out_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint32_t context_flags;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_context;
} umeshu_d3d11_device_context_out_params_t;

typedef struct umeshu_d3d11_create_buffer_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_buffer_desc_t desc;
    uint32_t has_initial_data;
    uint32_t reserved;
    umeshu_d3d11_subresource_data_t initial_data;
    umeshu_dxmt_handle_t out_buffer;
} umeshu_d3d11_create_buffer_params_t;

typedef struct umeshu_d3d11_create_texture2d_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_texture2d_desc_t desc;
    uint32_t initial_data_count;
    uint64_t initial_data_ptr; /* points to umeshu_d3d11_subresource_data_t[initial_data_count] */
    umeshu_dxmt_handle_t out_texture;
} umeshu_d3d11_create_texture2d_params_t;

typedef struct umeshu_d3d11_create_rtv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t resource;
    uint32_t has_desc;
    uint32_t reserved;
    umeshu_d3d11_rtv_desc_t desc;
    umeshu_dxmt_handle_t out_rtv;
} umeshu_d3d11_create_rtv_params_t;

typedef struct umeshu_d3d11_create_dsv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t resource;
    uint32_t has_desc;
    uint32_t reserved;
    umeshu_d3d11_dsv_desc_t desc;
    umeshu_dxmt_handle_t out_dsv;
} umeshu_d3d11_create_dsv_params_t;

typedef struct umeshu_d3d11_create_srv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_dxmt_handle_t resource;
    uint32_t has_desc;
    uint32_t reserved;
    umeshu_d3d11_srv_desc_t desc;
    umeshu_dxmt_handle_t out_srv;
} umeshu_d3d11_create_srv_params_t;

typedef struct umeshu_d3d11_create_shader_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t bytecode_ptr;
    uint64_t bytecode_length;
    umeshu_dxmt_handle_t out_shader;
} umeshu_d3d11_create_shader_params_t;

typedef struct umeshu_d3d11_create_input_layout_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t elements_ptr; /* umeshu_d3d11_input_element_desc_t[num_elements] */
    uint64_t bytecode_ptr;
    uint64_t bytecode_length;
    uint32_t num_elements;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_layout;
} umeshu_d3d11_create_input_layout_params_t;

typedef struct umeshu_d3d11_create_raster_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_rasterizer_desc_t desc;
    umeshu_dxmt_handle_t out_state;
} umeshu_d3d11_create_raster_state_params_t;

typedef struct umeshu_d3d11_create_blend_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_blend_desc_t desc;
    umeshu_dxmt_handle_t out_state;
} umeshu_d3d11_create_blend_state_params_t;

typedef struct umeshu_d3d11_create_depth_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_depth_stencil_desc_t desc;
    umeshu_dxmt_handle_t out_state;
} umeshu_d3d11_create_depth_state_params_t;

typedef struct umeshu_d3d11_create_sampler_state_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_sampler_desc_t desc;
    umeshu_dxmt_handle_t out_state;
} umeshu_d3d11_create_sampler_state_params_t;

typedef struct umeshu_d3d11_create_query_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    umeshu_d3d11_query_desc_t desc;
    umeshu_dxmt_handle_t out_query;
} umeshu_d3d11_create_query_params_t;

typedef struct umeshu_d3d11_resource_info_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t resource;
    uint32_t resource_kind; /* UMESHU_DXMT_KIND_D3D11_BUFFER or TEXTURE2D */
    uint32_t mapped_byte_size;
    umeshu_d3d11_buffer_desc_t buffer_desc;
    umeshu_d3d11_texture2d_desc_t texture2d_desc;
    uint32_t reserved;
} umeshu_d3d11_resource_info_params_t;

/* DeviceContext command parameter blocks */

typedef struct umeshu_d3d11_ctx_clear_rtv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t rtv;
    float color[4];
} umeshu_d3d11_ctx_clear_rtv_params_t;

typedef struct umeshu_d3d11_ctx_clear_dsv_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t dsv;
    uint32_t clear_flags;
    float    depth;
    uint32_t stencil;
    uint32_t reserved;
} umeshu_d3d11_ctx_clear_dsv_params_t;

typedef struct umeshu_d3d11_ctx_set_handle_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t object;
} umeshu_d3d11_ctx_set_handle_params_t;

typedef struct umeshu_d3d11_ctx_set_u32_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t value;
    uint32_t reserved;
} umeshu_d3d11_ctx_set_u32_params_t;

typedef struct umeshu_d3d11_ctx_ia_set_vb_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t start_slot;
    uint32_t num_buffers;
    umeshu_dxmt_handle_t buffers[16];
    uint32_t strides[16];
    uint32_t offsets[16];
} umeshu_d3d11_ctx_ia_set_vb_params_t;

typedef struct umeshu_d3d11_ctx_ia_set_ib_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t buffer;
    uint32_t format;
    uint32_t offset;
} umeshu_d3d11_ctx_ia_set_ib_params_t;

typedef struct umeshu_d3d11_ctx_set_slots_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t start_slot;
    uint32_t count;
    umeshu_dxmt_handle_t handles[16];
} umeshu_d3d11_ctx_set_slots_params_t;

typedef struct umeshu_d3d11_ctx_rs_set_viewports_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t num_viewports;
    uint32_t reserved;
    umeshu_d3d11_viewport_t viewports[16];
} umeshu_d3d11_ctx_rs_set_viewports_params_t;

typedef struct umeshu_d3d11_ctx_rs_set_scissors_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t num_rects;
    uint32_t reserved;
    umeshu_d3d11_rect_t rects[16];
} umeshu_d3d11_ctx_rs_set_scissors_params_t;

typedef struct umeshu_d3d11_ctx_om_set_rtvs_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t num_views;
    uint32_t reserved;
    umeshu_dxmt_handle_t rtvs[8];
    umeshu_dxmt_handle_t dsv;
} umeshu_d3d11_ctx_om_set_rtvs_params_t;

typedef struct umeshu_d3d11_ctx_om_set_blend_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t blend_state;
    float    blend_factor[4];
    uint32_t sample_mask;
    uint32_t reserved;
} umeshu_d3d11_ctx_om_set_blend_params_t;

typedef struct umeshu_d3d11_ctx_om_set_depth_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t depth_state;
    uint32_t stencil_ref;
    uint32_t reserved;
} umeshu_d3d11_ctx_om_set_depth_params_t;

typedef struct umeshu_d3d11_ctx_draw_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t count;
    uint32_t start_location;
    int32_t  base_vertex_location;
    uint32_t reserved;
} umeshu_d3d11_ctx_draw_params_t;

/*
 * Map / Unmap cross-architecture protocol:
 *  - Caller may supply a 32-bit-accessible guest bounce buffer in bounce_ptr /
 *    bounce_capacity (or 0 to query required_bytes first).
 *  - If the ARM64 backend's mapped VA fits in 32-bit guest address space
 *    (< 0x100000000ULL) and force_bounce is 0, Unix sets used_bounce = 0 and
 *    returns direct_ptr32 (zero-copy fast path).
 *  - Otherwise, if bounce_capacity >= required_bytes, Unix records the active
 *    bounce mapping, copies GPU data into bounce_ptr for READ/READ_WRITE maps,
 *    and sets used_bounce = 1.
 *  - If bounce_capacity < required_bytes, Unix returns E_OUTOFMEMORY with
 *    required_bytes populated so the x86 proxy can grow its bounce buffer and
 *    retry transparently.
 */
typedef struct umeshu_d3d11_ctx_map_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t resource;
    uint32_t subresource;
    uint32_t map_type;
    uint32_t map_flags;
    uint32_t force_bounce;
    uint64_t bounce_ptr;
    uint64_t bounce_capacity;
    uint64_t direct_ptr;
    uint64_t required_bytes;
    uint32_t row_pitch;
    uint32_t depth_pitch;
    uint32_t used_bounce;
    uint32_t reserved;
} umeshu_d3d11_ctx_map_params_t;

typedef struct umeshu_d3d11_ctx_unmap_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t resource;
    uint32_t subresource;
    uint32_t reserved;
} umeshu_d3d11_ctx_unmap_params_t;

typedef struct umeshu_d3d11_ctx_update_subresource_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t dst_resource;
    uint32_t dst_subresource;
    uint32_t has_dst_box;
    umeshu_d3d11_box_t dst_box;
    uint64_t src_data_ptr;
    uint32_t src_row_pitch;
    uint32_t src_depth_pitch;
} umeshu_d3d11_ctx_update_subresource_params_t;

typedef struct umeshu_d3d11_ctx_copy_resource_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t dst_resource;
    umeshu_dxmt_handle_t src_resource;
} umeshu_d3d11_ctx_copy_resource_params_t;

typedef struct umeshu_d3d11_ctx_copy_region_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t dst_resource;
    umeshu_dxmt_handle_t src_resource;
    uint32_t dst_subresource;
    uint32_t dst_x;
    uint32_t dst_y;
    uint32_t dst_z;
    uint32_t src_subresource;
    uint32_t has_src_box;
    umeshu_d3d11_box_t src_box;
} umeshu_d3d11_ctx_copy_region_params_t;

typedef struct umeshu_d3d11_ctx_get_data_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t async_obj;
    uint64_t data_ptr;
    uint32_t data_size;
    uint32_t get_data_flags;
} umeshu_d3d11_ctx_get_data_params_t;

typedef struct umeshu_d3d11_ctx_finish_cmdlist_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t restore_deferred_context_state;
    uint32_t reserved;
    umeshu_dxmt_handle_t out_command_list;
} umeshu_d3d11_ctx_finish_cmdlist_params_t;

typedef struct umeshu_d3d11_ctx_execute_cmdlist_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t command_list;
    uint32_t restore_context_state;
    uint32_t reserved;
} umeshu_d3d11_ctx_execute_cmdlist_params_t;

typedef struct umeshu_d3d11_ctx_draw_instanced_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t count_per_instance;
    uint32_t instance_count;
    uint32_t start_location;
    int32_t  base_vertex_location;
    uint32_t start_instance_location;
    uint32_t reserved;
} umeshu_d3d11_ctx_draw_instanced_params_t;

typedef struct umeshu_d3d11_ctx_set_uavs_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t start_slot;
    uint32_t count;
    umeshu_dxmt_handle_t handles[8];
    uint32_t initial_counts[8];
} umeshu_d3d11_ctx_set_uavs_params_t;

typedef struct umeshu_d3d11_ctx_dispatch_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t group_x;
    uint32_t group_y;
    uint32_t group_z;
    uint32_t reserved;
} umeshu_d3d11_ctx_dispatch_params_t;

typedef struct umeshu_d3d11_ctx_indirect_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t buffer;
    uint32_t aligned_byte_offset;
    uint32_t reserved;
} umeshu_d3d11_ctx_indirect_params_t;

typedef struct umeshu_d3d11_ctx_resolve_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t dst_resource;
    umeshu_dxmt_handle_t src_resource;
    uint32_t dst_subresource;
    uint32_t src_subresource;
    uint32_t format;
    uint32_t reserved;
} umeshu_d3d11_ctx_resolve_params_t;

typedef struct umeshu_d3d11_ctx_om_set_rtvs_uavs_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    uint32_t num_rtvs;
    uint32_t uav_start_slot;
    uint32_t num_uavs;
    uint32_t reserved;
    umeshu_dxmt_handle_t rtvs[8];
    umeshu_dxmt_handle_t dsv;
    umeshu_dxmt_handle_t uavs[8];
    uint32_t uav_initial_counts[8];
} umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t;

typedef struct umeshu_d3d11_ctx_clear_uav_uint_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t uav;
    uint32_t values[4];
} umeshu_d3d11_ctx_clear_uav_uint_params_t;

typedef struct umeshu_d3d11_ctx_min_lod_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t context;
    umeshu_dxmt_handle_t resource;
    float    min_lod;
    uint32_t reserved;
} umeshu_d3d11_ctx_min_lod_params_t;

typedef struct umeshu_d3d11_resource_shared_handle_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t resource;
    uint64_t out_shared_handle;
} umeshu_d3d11_resource_shared_handle_params_t;

typedef struct umeshu_d3d11_device_open_shared_params {
    umeshu_dxmt_call_header_t hdr;
    umeshu_dxmt_handle_t device;
    uint64_t shared_handle;
    umeshu_dxmt_handle_t out_resource;
    uint32_t out_resource_kind;
    uint32_t reserved;
} umeshu_d3d11_device_open_shared_params_t;

/* Direct C entry point exported by libwine_dxmt_native.dylib (used by host tests and Wine unixlib). */
#if defined(_WIN32)
#define UMESHU_DXMT_EXPORT __declspec(dllexport)
#else
#define UMESHU_DXMT_EXPORT __attribute__((visibility("default")))
#endif

int32_t umeshu_dxmt_native_dispatch(void* params);

/* Compile-time layout assertions guaranteeing 32-bit x86 == 64-bit ARM64 ABI parity. */
#if defined(__cplusplus)
#define UMESHU_DXMT_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define UMESHU_DXMT_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define UMESHU_DXMT_STATIC_ASSERT(cond, msg)
#endif

UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_surface_dib_params_t) == 72, "DXGI bitmap");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d_dirty_region_t) == 24, "dirty region");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d_dirty_region_t, bounds) == 8, "region bounds");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_swapchain_present_params_t) == 584, "DXGI present");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_dxgi_swapchain_present_params_t, dirty) == 40, "DXGI dirty list");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_dxgi_swapchain_present_params_t, scroll) == 560, "DXGI scroll");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d_clip_params_t) == 56, "clip state");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d_color_params_t) == 1576, "color state");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_surface_info_params_t) == 56, "DXGI surface info");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_query_device_params_t) == 40, "query device params");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_surface_dc_params_t) == 56, "surface DC params");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_create_context_state_params_t) == 96, "create context state params");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_swap_state_params_t) == 48, "swap context state params");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxmt_call_header_t) == 16, "call header size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxmt_ref_params_t) == 32, "ref params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxmt_stats_params_t) == 72, "stats params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_swapchain_desc_t) == 80, "swapchain desc size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_dxgi_swapchain_desc_t, output_window) == 48, "swapchain output_window offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_adapter_desc_t) == 312, "adapter desc size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_buffer_desc_t) == 24, "buffer desc size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_texture2d_desc_t) == 44, "texture2d desc size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_map_params_t) == 96, "map params size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_unmap_params_t) == 40, "unmap params size");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d11_ctx_map_params_t, bounce_ptr) == 48, "map bounce_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(offsetof(umeshu_d3d11_ctx_map_params_t, direct_ptr) == 64, "map direct_ptr offset");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_get_parent_params_t) == 32, "dxgi get_parent size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_output_get_modes_params_t) == 48, "dxgi output get_modes size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_dxgi_output_find_mode_params_t) == 88, "dxgi output find_mode size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_device_ms_quality_params_t) == 40, "ms quality size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_device_check_feature_params_t) == 40, "check feature size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_create_texture1d_params_t) == 80, "create tex1d size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_create_texture3d_params_t) == 80, "create tex3d size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_create_uav_params_t) == 72, "create uav size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_draw_instanced_params_t) == 48, "draw instanced size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_set_uavs_params_t) == 128, "set uavs size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_dispatch_params_t) == 40, "dispatch size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_indirect_params_t) == 40, "indirect size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_resolve_params_t) == 56, "resolve size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t) == 208, "om rtvs uavs size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_clear_uav_uint_params_t) == 48, "clear uav uint size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_ctx_min_lod_params_t) == 40, "min lod size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_resource_shared_handle_params_t) == 32, "shared handle size");
UMESHU_DXMT_STATIC_ASSERT(sizeof(umeshu_d3d11_device_open_shared_params_t) == 48, "open shared size");

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXMT_ABI_H */
