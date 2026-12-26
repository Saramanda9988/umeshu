#ifndef UMESHU_DXVK_D3D10_DEFS_H
#define UMESHU_DXVK_D3D10_DEFS_H

/*
 * Self-contained Windows-ABI-exact COM and Direct3D 10 / 10.1 definitions for
 * the x86 PE proxy DLLs (d3d10core.dll, d3d10.dll, d3d10_1.dll), the ARM64
 * native DXVK backend, and host-side E2E verification tests.
 *
 * Vtable slot ordering, struct layouts, and IIDs match Windows SDK / Wine
 * d3d10.idl & d3d10_1.idl.
 */

#include "umeshu_dxvk_d3d11_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Exact D3D10 / D3D10.1 COM IIDs */
static const GUID UMESHU_IID_ID3D10DeviceChild        = {0x9b7e4c00,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Resource           = {0x9b7e4c01,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Buffer             = {0x9b7e4c02,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Texture1D          = {0x9b7e4c03,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Texture2D          = {0x9b7e4c04,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Texture3D          = {0x9b7e4c05,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10View               = {0xc902b03f,0x60a7,0x49ba,{0x99,0x36,0x2a,0x3a,0xb3,0x7a,0x7e,0x33}};
static const GUID UMESHU_IID_ID3D10ShaderResourceView = {0x9b7e4c07,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10ShaderResourceView1= {0x9b7e4c87,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10RenderTargetView   = {0x9b7e4c08,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10DepthStencilView   = {0x9b7e4c09,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10VertexShader       = {0x9b7e4c0a,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10InputLayout        = {0x9b7e4c0b,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10SamplerState       = {0x9b7e4c0c,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Asynchronous       = {0x9b7e4c0d,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Query              = {0x9b7e4c0e,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Device             = {0x9b7e4c0f,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Device1            = {0x9b7e4c8f,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Predicate          = {0x9b7e4c10,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10Counter            = {0x9b7e4c11,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D10BlendState         = {0xedad8d19,0x8a35,0x4d6d,{0x85,0x66,0x2e,0xa2,0x76,0xcd,0xe1,0x61}};
static const GUID UMESHU_IID_ID3D10BlendState1        = {0xedad8d99,0x8a35,0x4d6d,{0x85,0x66,0x2e,0xa2,0x76,0xcd,0xe1,0x61}};
static const GUID UMESHU_IID_ID3D10DepthStencilState  = {0x2b4b1cc8,0xa4ad,0x41f8,{0x83,0x22,0xca,0x86,0xfc,0x3e,0xc6,0x75}};
static const GUID UMESHU_IID_ID3D10GeometryShader     = {0x6316be88,0x54cd,0x4040,{0xab,0x44,0x20,0x46,0x1b,0xc8,0x1f,0x68}};
static const GUID UMESHU_IID_ID3D10PixelShader        = {0x4968b601,0x9d00,0x4cde,{0x83,0x46,0x8e,0x7f,0x67,0x58,0x19,0xb6}};
static const GUID UMESHU_IID_ID3D10RasterizerState    = {0xa2a07292,0x89af,0x4345,{0xbe,0x2e,0xc5,0x3d,0x9f,0xbb,0x6e,0x9f}};
static const GUID UMESHU_IID_ID3D10Multithread        = {0x9b7e4e00,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};

/* D3D10 / D3D10.1 constants */
#define UMESHU_D3D10_SDK_VERSION                   29u
#define UMESHU_D3D10_1_SDK_VERSION                 0x20u

#define UMESHU_D3D10_DRIVER_TYPE_HARDWARE          0u
#define UMESHU_D3D10_DRIVER_TYPE_REFERENCE         1u
#define UMESHU_D3D10_DRIVER_TYPE_NULL              2u
#define UMESHU_D3D10_DRIVER_TYPE_SOFTWARE          3u
#define UMESHU_D3D10_DRIVER_TYPE_WARP              5u

#define UMESHU_D3D10_FEATURE_LEVEL_10_0            0xa000u
#define UMESHU_D3D10_FEATURE_LEVEL_10_1            0xa100u
#define UMESHU_D3D10_FEATURE_LEVEL_9_1             0x9100u
#define UMESHU_D3D10_FEATURE_LEVEL_9_2             0x9200u
#define UMESHU_D3D10_FEATURE_LEVEL_9_3             0x9300u

#define UMESHU_D3D10_USAGE_DEFAULT                 0u
#define UMESHU_D3D10_USAGE_IMMUTABLE               1u
#define UMESHU_D3D10_USAGE_DYNAMIC                 2u
#define UMESHU_D3D10_USAGE_STAGING                 3u

#define UMESHU_D3D10_BIND_VERTEX_BUFFER            0x1u
#define UMESHU_D3D10_BIND_INDEX_BUFFER             0x2u
#define UMESHU_D3D10_BIND_CONSTANT_BUFFER          0x4u
#define UMESHU_D3D10_BIND_SHADER_RESOURCE          0x8u
#define UMESHU_D3D10_BIND_STREAM_OUTPUT            0x10u
#define UMESHU_D3D10_BIND_RENDER_TARGET            0x20u
#define UMESHU_D3D10_BIND_DEPTH_STENCIL            0x40u

#define UMESHU_D3D10_CPU_ACCESS_WRITE              0x10000u
#define UMESHU_D3D10_CPU_ACCESS_READ               0x20000u

#define UMESHU_D3D10_MAP_READ                      1u
#define UMESHU_D3D10_MAP_WRITE                     2u
#define UMESHU_D3D10_MAP_READ_WRITE                3u
#define UMESHU_D3D10_MAP_WRITE_DISCARD             4u
#define UMESHU_D3D10_MAP_WRITE_NO_OVERWRITE        5u

#define UMESHU_D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST 4u
#define UMESHU_D3D10_RESOURCE_DIMENSION_BUFFER     1u
#define UMESHU_D3D10_RESOURCE_DIMENSION_TEXTURE2D  3u
#define UMESHU_D3D10_QUERY_EVENT                   0u

/* Windows-ABI D3D10 descriptor structs (exact field order & types) */

typedef struct UmeshuD3d10BufferDesc {
    UINT ByteWidth;
    UINT Usage;
    UINT BindFlags;
    UINT CPUAccessFlags;
    UINT MiscFlags;
} UMESHU_D3D10_BUFFER_DESC;

typedef UMESHU_D3D11_TEXTURE2D_DESC              UMESHU_D3D10_TEXTURE2D_DESC;
typedef UMESHU_D3D11_SUBRESOURCE_DATA            UMESHU_D3D10_SUBRESOURCE_DATA;
typedef UMESHU_D3D11_INPUT_ELEMENT_DESC          UMESHU_D3D10_INPUT_ELEMENT_DESC;
typedef UMESHU_D3D11_BOX                         UMESHU_D3D10_BOX;
typedef UMESHU_D3D11_RENDER_TARGET_VIEW_DESC     UMESHU_D3D10_RENDER_TARGET_VIEW_DESC;
typedef UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC   UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC;
typedef UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC   UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1;
typedef UMESHU_D3D11_RASTERIZER_DESC             UMESHU_D3D10_RASTERIZER_DESC;
typedef UMESHU_D3D11_DEPTH_STENCILOP_DESC        UMESHU_D3D10_DEPTH_STENCILOP_DESC;
typedef UMESHU_D3D11_DEPTH_STENCIL_DESC          UMESHU_D3D10_DEPTH_STENCIL_DESC;
typedef UMESHU_D3D11_SAMPLER_DESC                UMESHU_D3D10_SAMPLER_DESC;
typedef UMESHU_D3D11_QUERY_DESC                  UMESHU_D3D10_QUERY_DESC;
typedef UMESHU_D3D11_RENDER_TARGET_BLEND_DESC    UMESHU_D3D10_RENDER_TARGET_BLEND_DESC1;
typedef UMESHU_D3D11_BLEND_DESC                  UMESHU_D3D10_BLEND_DESC1;

typedef struct UmeshuD3d10DsvDesc {
    UINT Format;
    UINT ViewDimension;
    UINT Param0;
    UINT Param1;
    UINT Param2;
} UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC;

typedef struct UmeshuD3d10BlendDesc {
    BOOL  AlphaToCoverageEnable;
    BOOL  BlendEnable[8];
    UINT  SrcBlend;
    UINT  DestBlend;
    UINT  BlendOp;
    UINT  SrcBlendAlpha;
    UINT  DestBlendAlpha;
    UINT  BlendOpAlpha;
    UINT8 RenderTargetWriteMask[8];
} UMESHU_D3D10_BLEND_DESC;

typedef struct UmeshuD3d10Viewport {
    INT   TopLeftX;
    INT   TopLeftY;
    UINT  Width;
    UINT  Height;
    FLOAT MinDepth;
    FLOAT MaxDepth;
} UMESHU_D3D10_VIEWPORT;

typedef struct UmeshuD3d10MappedTexture2d {
    void* pData;
    UINT  RowPitch;
} UMESHU_D3D10_MAPPED_TEXTURE2D;

/* Forward declarations of D3D10 COM interfaces */
typedef struct UmeshuID3D10Device             UmeshuID3D10Device;
typedef struct UmeshuID3D10Device1            UmeshuID3D10Device1;
typedef struct UmeshuID3D10DeviceChild        UmeshuID3D10DeviceChild;
typedef struct UmeshuID3D10Resource           UmeshuID3D10Resource;
typedef struct UmeshuID3D10Buffer             UmeshuID3D10Buffer;
typedef struct UmeshuID3D10Texture2D          UmeshuID3D10Texture2D;
typedef struct UmeshuID3D10View               UmeshuID3D10View;
typedef struct UmeshuID3D10RenderTargetView   UmeshuID3D10RenderTargetView;
typedef struct UmeshuID3D10DepthStencilView   UmeshuID3D10DepthStencilView;
typedef struct UmeshuID3D10ShaderResourceView UmeshuID3D10ShaderResourceView;
typedef struct UmeshuID3D10ShaderResourceView1 UmeshuID3D10ShaderResourceView1;
typedef struct UmeshuID3D10VertexShader       UmeshuID3D10VertexShader;
typedef struct UmeshuID3D10PixelShader        UmeshuID3D10PixelShader;
typedef struct UmeshuID3D10GeometryShader     UmeshuID3D10GeometryShader;
typedef struct UmeshuID3D10InputLayout        UmeshuID3D10InputLayout;
typedef struct UmeshuID3D10RasterizerState    UmeshuID3D10RasterizerState;
typedef struct UmeshuID3D10BlendState         UmeshuID3D10BlendState;
typedef struct UmeshuID3D10BlendState1        UmeshuID3D10BlendState1;
typedef struct UmeshuID3D10DepthStencilState  UmeshuID3D10DepthStencilState;
typedef struct UmeshuID3D10SamplerState       UmeshuID3D10SamplerState;
typedef struct UmeshuID3D10Asynchronous       UmeshuID3D10Asynchronous;
typedef struct UmeshuID3D10Query              UmeshuID3D10Query;

/* Reusable base COM method macros */
#define UMESHU_ID3D10DEVICECHILD_METHODS(T) \
    UMESHU_IUNKNOWN_METHODS(T) \
    void    (UMESHU_STDCALL *GetDevice)(T* self, UmeshuID3D10Device** ppDevice); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(T* self, UmeshuRefIID guid, UINT* pDataSize, void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(T* self, UmeshuRefIID guid, UINT dataSize, const void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateDataInterface)(T* self, UmeshuRefIID guid, const void* pData);

#define UMESHU_ID3D10RESOURCE_METHODS(T) \
    UMESHU_ID3D10DEVICECHILD_METHODS(T) \
    void    (UMESHU_STDCALL *GetType)(T* self, UINT* rType); \
    void    (UMESHU_STDCALL *SetEvictionPriority)(T* self, UINT evictionPriority); \
    UINT    (UMESHU_STDCALL *GetEvictionPriority)(T* self);

#define UMESHU_ID3D10VIEW_METHODS(T) \
    UMESHU_ID3D10DEVICECHILD_METHODS(T) \
    void    (UMESHU_STDCALL *GetResource)(T* self, UmeshuID3D10Resource** ppResource);

#define UMESHU_ID3D10ASYNCHRONOUS_METHODS(T) \
    UMESHU_ID3D10DEVICECHILD_METHODS(T) \
    void    (UMESHU_STDCALL *Begin)(T* self); \
    void    (UMESHU_STDCALL *End)(T* self); \
    HRESULT (UMESHU_STDCALL *GetData)(T* self, void* pData, UINT dataSize, UINT getDataFlags); \
    UINT    (UMESHU_STDCALL *GetDataSize)(T* self);

/* ID3D10DeviceChild (7 slots) */
typedef struct UmeshuID3D10DeviceChildVtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(void)
} UmeshuID3D10DeviceChildVtbl;
struct UmeshuID3D10DeviceChild    { const UmeshuID3D10DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D10VertexShader   { const UmeshuID3D10DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D10PixelShader    { const UmeshuID3D10DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D10GeometryShader { const UmeshuID3D10DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D10InputLayout    { const UmeshuID3D10DeviceChildVtbl* lpVtbl; };

/* ID3D10Resource (10 slots) */
typedef struct UmeshuID3D10ResourceVtbl {
    UMESHU_ID3D10RESOURCE_METHODS(UmeshuID3D10Resource)
} UmeshuID3D10ResourceVtbl;
struct UmeshuID3D10Resource { const UmeshuID3D10ResourceVtbl* lpVtbl; };

/* ID3D10Buffer (13 slots) */
typedef struct UmeshuID3D10BufferVtbl {
    UMESHU_ID3D10RESOURCE_METHODS(UmeshuID3D10Buffer)
    HRESULT (UMESHU_STDCALL *Map)(UmeshuID3D10Buffer* self, UINT mapType, UINT mapFlags, void** ppData);
    void    (UMESHU_STDCALL *Unmap)(UmeshuID3D10Buffer* self);
    void    (UMESHU_STDCALL *GetDesc)(UmeshuID3D10Buffer* self, UMESHU_D3D10_BUFFER_DESC* pDesc);
} UmeshuID3D10BufferVtbl;
struct UmeshuID3D10Buffer { const UmeshuID3D10BufferVtbl* lpVtbl; };

/* ID3D10Texture2D (13 slots) */
typedef struct UmeshuID3D10Texture2DVtbl {
    UMESHU_ID3D10RESOURCE_METHODS(UmeshuID3D10Texture2D)
    HRESULT (UMESHU_STDCALL *Map)(UmeshuID3D10Texture2D* self, UINT subresource, UINT mapType, UINT mapFlags, UMESHU_D3D10_MAPPED_TEXTURE2D* pMappedTex2D);
    void    (UMESHU_STDCALL *Unmap)(UmeshuID3D10Texture2D* self, UINT subresource);
    void    (UMESHU_STDCALL *GetDesc)(UmeshuID3D10Texture2D* self, UMESHU_D3D10_TEXTURE2D_DESC* pDesc);
} UmeshuID3D10Texture2DVtbl;
struct UmeshuID3D10Texture2D { const UmeshuID3D10Texture2DVtbl* lpVtbl; };

/* ID3D10View (8 slots) */
typedef struct UmeshuID3D10ViewVtbl {
    UMESHU_ID3D10VIEW_METHODS(UmeshuID3D10View)
} UmeshuID3D10ViewVtbl;
struct UmeshuID3D10View { const UmeshuID3D10ViewVtbl* lpVtbl; };

/* ID3D10RenderTargetView (9 slots) */
typedef struct UmeshuID3D10RenderTargetViewVtbl {
    UMESHU_ID3D10VIEW_METHODS(UmeshuID3D10RenderTargetView)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10RenderTargetView* self, UMESHU_D3D10_RENDER_TARGET_VIEW_DESC* pDesc);
} UmeshuID3D10RenderTargetViewVtbl;
struct UmeshuID3D10RenderTargetView { const UmeshuID3D10RenderTargetViewVtbl* lpVtbl; };

/* ID3D10DepthStencilView (9 slots) */
typedef struct UmeshuID3D10DepthStencilViewVtbl {
    UMESHU_ID3D10VIEW_METHODS(UmeshuID3D10DepthStencilView)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10DepthStencilView* self, UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC* pDesc);
} UmeshuID3D10DepthStencilViewVtbl;
struct UmeshuID3D10DepthStencilView { const UmeshuID3D10DepthStencilViewVtbl* lpVtbl; };

/* ID3D10ShaderResourceView (9 slots) & ID3D10ShaderResourceView1 (10 slots) */
typedef struct UmeshuID3D10ShaderResourceViewVtbl {
    UMESHU_ID3D10VIEW_METHODS(UmeshuID3D10ShaderResourceView)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10ShaderResourceView* self, UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC* pDesc);
} UmeshuID3D10ShaderResourceViewVtbl;
struct UmeshuID3D10ShaderResourceView { const UmeshuID3D10ShaderResourceViewVtbl* lpVtbl; };

typedef struct UmeshuID3D10ShaderResourceView1Vtbl {
    UMESHU_ID3D10VIEW_METHODS(UmeshuID3D10ShaderResourceView1)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10ShaderResourceView1* self, UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC* pDesc);
    void (UMESHU_STDCALL *GetDesc1)(UmeshuID3D10ShaderResourceView1* self, UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1* pDesc);
} UmeshuID3D10ShaderResourceView1Vtbl;
struct UmeshuID3D10ShaderResourceView1 { const UmeshuID3D10ShaderResourceView1Vtbl* lpVtbl; };

/* ID3D10RasterizerState (8 slots) */
typedef struct UmeshuID3D10RasterizerStateVtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(UmeshuID3D10RasterizerState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10RasterizerState* self, UMESHU_D3D10_RASTERIZER_DESC* pDesc);
} UmeshuID3D10RasterizerStateVtbl;
struct UmeshuID3D10RasterizerState { const UmeshuID3D10RasterizerStateVtbl* lpVtbl; };

/* ID3D10BlendState (8 slots) & ID3D10BlendState1 (9 slots) */
typedef struct UmeshuID3D10BlendStateVtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(UmeshuID3D10BlendState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10BlendState* self, UMESHU_D3D10_BLEND_DESC* pDesc);
} UmeshuID3D10BlendStateVtbl;
struct UmeshuID3D10BlendState { const UmeshuID3D10BlendStateVtbl* lpVtbl; };

typedef struct UmeshuID3D10BlendState1Vtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(UmeshuID3D10BlendState1)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10BlendState1* self, UMESHU_D3D10_BLEND_DESC* pDesc);
    void (UMESHU_STDCALL *GetDesc1)(UmeshuID3D10BlendState1* self, UMESHU_D3D10_BLEND_DESC1* pDesc);
} UmeshuID3D10BlendState1Vtbl;
struct UmeshuID3D10BlendState1 { const UmeshuID3D10BlendState1Vtbl* lpVtbl; };

/* ID3D10DepthStencilState (8 slots) */
typedef struct UmeshuID3D10DepthStencilStateVtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(UmeshuID3D10DepthStencilState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10DepthStencilState* self, UMESHU_D3D10_DEPTH_STENCIL_DESC* pDesc);
} UmeshuID3D10DepthStencilStateVtbl;
struct UmeshuID3D10DepthStencilState { const UmeshuID3D10DepthStencilStateVtbl* lpVtbl; };

/* ID3D10SamplerState (8 slots) */
typedef struct UmeshuID3D10SamplerStateVtbl {
    UMESHU_ID3D10DEVICECHILD_METHODS(UmeshuID3D10SamplerState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10SamplerState* self, UMESHU_D3D10_SAMPLER_DESC* pDesc);
} UmeshuID3D10SamplerStateVtbl;
struct UmeshuID3D10SamplerState { const UmeshuID3D10SamplerStateVtbl* lpVtbl; };

/* ID3D10Asynchronous (11 slots) & ID3D10Query (12 slots) */
typedef struct UmeshuID3D10AsynchronousVtbl {
    UMESHU_ID3D10ASYNCHRONOUS_METHODS(UmeshuID3D10Asynchronous)
} UmeshuID3D10AsynchronousVtbl;
struct UmeshuID3D10Asynchronous { const UmeshuID3D10AsynchronousVtbl* lpVtbl; };

typedef struct UmeshuID3D10QueryVtbl {
    UMESHU_ID3D10ASYNCHRONOUS_METHODS(UmeshuID3D10Query)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D10Query* self, UMESHU_D3D10_QUERY_DESC* pDesc);
} UmeshuID3D10QueryVtbl;
struct UmeshuID3D10Query { const UmeshuID3D10QueryVtbl* lpVtbl; };

/* ID3D10Device (98 slots: 0..97) and ID3D10Device1 (101 slots: 0..100) */
#define UMESHU_ID3D10DEVICE_METHODS(T) \
    /* 0..2: IUnknown */ \
    UMESHU_IUNKNOWN_METHODS(T) \
    /* 3..38: Pipeline state setters & draw/copy/clear commands */ \
    void    (UMESHU_STDCALL *VSSetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *PSSetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *PSSetShader)(T* self, UmeshuID3D10PixelShader* pPixelShader); \
    void    (UMESHU_STDCALL *PSSetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState* const* ppSamplers); \
    void    (UMESHU_STDCALL *VSSetShader)(T* self, UmeshuID3D10VertexShader* pVertexShader); \
    void    (UMESHU_STDCALL *DrawIndexed)(T* self, UINT indexCount, UINT startIndexLocation, INT baseVertexLocation); \
    void    (UMESHU_STDCALL *Draw)(T* self, UINT vertexCount, UINT startVertexLocation); \
    void    (UMESHU_STDCALL *PSSetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *IASetInputLayout)(T* self, UmeshuID3D10InputLayout* pInputLayout); \
    void    (UMESHU_STDCALL *IASetVertexBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer* const* ppVertexBuffers, const UINT* pStrides, const UINT* pOffsets); \
    void    (UMESHU_STDCALL *IASetIndexBuffer)(T* self, UmeshuID3D10Buffer* pIndexBuffer, UINT format, UINT offset); \
    void    (UMESHU_STDCALL *DrawIndexedInstanced)(T* self, UINT indexCountPerInstance, UINT instanceCount, UINT startIndexLocation, INT baseVertexLocation, UINT startInstanceLocation); \
    void    (UMESHU_STDCALL *DrawInstanced)(T* self, UINT vertexCountPerInstance, UINT instanceCount, UINT startVertexLocation, UINT startInstanceLocation); \
    void    (UMESHU_STDCALL *GSSetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *GSSetShader)(T* self, UmeshuID3D10GeometryShader* pShader); \
    void    (UMESHU_STDCALL *IASetPrimitiveTopology)(T* self, UINT topology); \
    void    (UMESHU_STDCALL *VSSetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *VSSetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState* const* ppSamplers); \
    void    (UMESHU_STDCALL *SetPredication)(T* self, void* pPredicate, BOOL predicateValue); \
    void    (UMESHU_STDCALL *GSSetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *GSSetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState* const* ppSamplers); \
    void    (UMESHU_STDCALL *OMSetRenderTargets)(T* self, UINT numViews, UmeshuID3D10RenderTargetView* const* ppRenderTargetViews, UmeshuID3D10DepthStencilView* pDepthStencilView); \
    void    (UMESHU_STDCALL *OMSetBlendState)(T* self, UmeshuID3D10BlendState* pBlendState, const FLOAT blendFactor[4], UINT sampleMask); \
    void    (UMESHU_STDCALL *OMSetDepthStencilState)(T* self, UmeshuID3D10DepthStencilState* pDepthStencilState, UINT stencilRef); \
    void    (UMESHU_STDCALL *SOSetTargets)(T* self, UINT numBuffers, UmeshuID3D10Buffer* const* ppSOTargets, const UINT* pOffsets); \
    void    (UMESHU_STDCALL *DrawAuto)(T* self); \
    void    (UMESHU_STDCALL *RSSetState)(T* self, UmeshuID3D10RasterizerState* pRasterizerState); \
    void    (UMESHU_STDCALL *RSSetViewports)(T* self, UINT numViewports, const UMESHU_D3D10_VIEWPORT* pViewports); \
    void    (UMESHU_STDCALL *RSSetScissorRects)(T* self, UINT numRects, const RECT* pRects); \
    void    (UMESHU_STDCALL *CopySubresourceRegion)(T* self, UmeshuID3D10Resource* pDstResource, UINT dstSubresource, UINT dstX, UINT dstY, UINT dstZ, UmeshuID3D10Resource* pSrcResource, UINT srcSubresource, const UMESHU_D3D10_BOX* pSrcBox); \
    void    (UMESHU_STDCALL *CopyResource)(T* self, UmeshuID3D10Resource* pDstResource, UmeshuID3D10Resource* pSrcResource); \
    void    (UMESHU_STDCALL *UpdateSubresource)(T* self, UmeshuID3D10Resource* pDstResource, UINT dstSubresource, const UMESHU_D3D10_BOX* pDstBox, const void* pSrcData, UINT srcRowPitch, UINT srcDepthPitch); \
    void    (UMESHU_STDCALL *ClearRenderTargetView)(T* self, UmeshuID3D10RenderTargetView* pRenderTargetView, const FLOAT colorRGBA[4]); \
    void    (UMESHU_STDCALL *ClearDepthStencilView)(T* self, UmeshuID3D10DepthStencilView* pDepthStencilView, UINT clearFlags, FLOAT depth, UINT8 stencil); \
    void    (UMESHU_STDCALL *GenerateMips)(T* self, UmeshuID3D10ShaderResourceView* pShaderResourceView); \
    void    (UMESHU_STDCALL *ResolveSubresource)(T* self, UmeshuID3D10Resource* pDstResource, UINT dstSubresource, UmeshuID3D10Resource* pSrcResource, UINT srcSubresource, UINT format); \
    /* 39..62: Pipeline state getters */ \
    void    (UMESHU_STDCALL *VSGetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer** ppConstantBuffers); \
    void    (UMESHU_STDCALL *PSGetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView** ppShaderResourceViews); \
    void    (UMESHU_STDCALL *PSGetShader)(T* self, UmeshuID3D10PixelShader** ppPixelShader); \
    void    (UMESHU_STDCALL *PSGetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState** ppSamplers); \
    void    (UMESHU_STDCALL *VSGetShader)(T* self, UmeshuID3D10VertexShader** ppVertexShader); \
    void    (UMESHU_STDCALL *PSGetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer** ppConstantBuffers); \
    void    (UMESHU_STDCALL *IAGetInputLayout)(T* self, UmeshuID3D10InputLayout** ppInputLayout); \
    void    (UMESHU_STDCALL *IAGetVertexBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer** ppVertexBuffers, UINT* pStrides, UINT* pOffsets); \
    void    (UMESHU_STDCALL *IAGetIndexBuffer)(T* self, UmeshuID3D10Buffer** ppIndexBuffer, UINT* pFormat, UINT* pOffset); \
    void    (UMESHU_STDCALL *GSGetConstantBuffers)(T* self, UINT startSlot, UINT numBuffers, UmeshuID3D10Buffer** ppConstantBuffers); \
    void    (UMESHU_STDCALL *GSGetShader)(T* self, UmeshuID3D10GeometryShader** ppGeometryShader); \
    void    (UMESHU_STDCALL *IAGetPrimitiveTopology)(T* self, UINT* pTopology); \
    void    (UMESHU_STDCALL *VSGetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView** ppShaderResourceViews); \
    void    (UMESHU_STDCALL *VSGetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState** ppSamplers); \
    void    (UMESHU_STDCALL *GetPredication)(T* self, void** ppPredicate, BOOL* pPredicateValue); \
    void    (UMESHU_STDCALL *GSGetShaderResources)(T* self, UINT startSlot, UINT numViews, UmeshuID3D10ShaderResourceView** ppShaderResourceViews); \
    void    (UMESHU_STDCALL *GSGetSamplers)(T* self, UINT startSlot, UINT numSamplers, UmeshuID3D10SamplerState** ppSamplers); \
    void    (UMESHU_STDCALL *OMGetRenderTargets)(T* self, UINT numViews, UmeshuID3D10RenderTargetView** ppRenderTargetViews, UmeshuID3D10DepthStencilView** ppDepthStencilView); \
    void    (UMESHU_STDCALL *OMGetBlendState)(T* self, UmeshuID3D10BlendState** ppBlendState, FLOAT blendFactor[4], UINT* pSampleMask); \
    void    (UMESHU_STDCALL *OMGetDepthStencilState)(T* self, UmeshuID3D10DepthStencilState** ppDepthStencilState, UINT* pStencilRef); \
    void    (UMESHU_STDCALL *SOGetTargets)(T* self, UINT numBuffers, UmeshuID3D10Buffer** ppSOTargets, UINT* pOffsets); \
    void    (UMESHU_STDCALL *RSGetState)(T* self, UmeshuID3D10RasterizerState** ppRasterizerState); \
    void    (UMESHU_STDCALL *RSGetViewports)(T* self, UINT* pNumViewports, UMESHU_D3D10_VIEWPORT* pViewports); \
    void    (UMESHU_STDCALL *RSGetScissorRects)(T* self, UINT* pNumRects, RECT* pRects); \
    /* 63..70: Device error, private data, state control */ \
    HRESULT (UMESHU_STDCALL *GetDeviceRemovedReason)(T* self); \
    HRESULT (UMESHU_STDCALL *SetExceptionMode)(T* self, UINT raiseFlags); \
    UINT    (UMESHU_STDCALL *GetExceptionMode)(T* self); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(T* self, UmeshuRefIID guid, UINT* pDataSize, void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(T* self, UmeshuRefIID guid, UINT dataSize, const void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateDataInterface)(T* self, UmeshuRefIID guid, const void* pData); \
    void    (UMESHU_STDCALL *ClearState)(T* self); \
    void    (UMESHU_STDCALL *Flush)(T* self); \
    /* 71..89: Object creation */ \
    HRESULT (UMESHU_STDCALL *CreateBuffer)(T* self, const UMESHU_D3D10_BUFFER_DESC* pDesc, const UMESHU_D3D10_SUBRESOURCE_DATA* pInitialData, UmeshuID3D10Buffer** ppBuffer); \
    HRESULT (UMESHU_STDCALL *CreateTexture1D)(T* self, const void* pDesc, const UMESHU_D3D10_SUBRESOURCE_DATA* pInitialData, void** ppTexture1D); \
    HRESULT (UMESHU_STDCALL *CreateTexture2D)(T* self, const UMESHU_D3D10_TEXTURE2D_DESC* pDesc, const UMESHU_D3D10_SUBRESOURCE_DATA* pInitialData, UmeshuID3D10Texture2D** ppTexture2D); \
    HRESULT (UMESHU_STDCALL *CreateTexture3D)(T* self, const void* pDesc, const UMESHU_D3D10_SUBRESOURCE_DATA* pInitialData, void** ppTexture3D); \
    HRESULT (UMESHU_STDCALL *CreateShaderResourceView)(T* self, UmeshuID3D10Resource* pResource, const UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC* pDesc, UmeshuID3D10ShaderResourceView** ppSRView); \
    HRESULT (UMESHU_STDCALL *CreateRenderTargetView)(T* self, UmeshuID3D10Resource* pResource, const UMESHU_D3D10_RENDER_TARGET_VIEW_DESC* pDesc, UmeshuID3D10RenderTargetView** ppRTView); \
    HRESULT (UMESHU_STDCALL *CreateDepthStencilView)(T* self, UmeshuID3D10Resource* pResource, const UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC* pDesc, UmeshuID3D10DepthStencilView** ppDepthStencilView); \
    HRESULT (UMESHU_STDCALL *CreateInputLayout)(T* self, const UMESHU_D3D10_INPUT_ELEMENT_DESC* pInputElementDescs, UINT numElements, const void* pShaderBytecodeWithInputSignature, SIZE_T bytecodeLength, UmeshuID3D10InputLayout** ppInputLayout); \
    HRESULT (UMESHU_STDCALL *CreateVertexShader)(T* self, const void* pShaderBytecode, SIZE_T bytecodeLength, UmeshuID3D10VertexShader** ppVertexShader); \
    HRESULT (UMESHU_STDCALL *CreateGeometryShader)(T* self, const void* pShaderBytecode, SIZE_T bytecodeLength, UmeshuID3D10GeometryShader** ppGeometryShader); \
    HRESULT (UMESHU_STDCALL *CreateGeometryShaderWithStreamOutput)(T* self, const void* pShaderBytecode, SIZE_T bytecodeLength, const void* pSODeclaration, UINT numEntries, UINT outputStreamStride, UmeshuID3D10GeometryShader** ppGeometryShader); \
    HRESULT (UMESHU_STDCALL *CreatePixelShader)(T* self, const void* pShaderBytecode, SIZE_T bytecodeLength, UmeshuID3D10PixelShader** ppPixelShader); \
    HRESULT (UMESHU_STDCALL *CreateBlendState)(T* self, const UMESHU_D3D10_BLEND_DESC* pBlendStateDesc, UmeshuID3D10BlendState** ppBlendState); \
    HRESULT (UMESHU_STDCALL *CreateDepthStencilState)(T* self, const UMESHU_D3D10_DEPTH_STENCIL_DESC* pDepthStencilDesc, UmeshuID3D10DepthStencilState** ppDepthStencilState); \
    HRESULT (UMESHU_STDCALL *CreateRasterizerState)(T* self, const UMESHU_D3D10_RASTERIZER_DESC* pRasterizerDesc, UmeshuID3D10RasterizerState** ppRasterizerState); \
    HRESULT (UMESHU_STDCALL *CreateSamplerState)(T* self, const UMESHU_D3D10_SAMPLER_DESC* pSamplerDesc, UmeshuID3D10SamplerState** ppSamplerState); \
    HRESULT (UMESHU_STDCALL *CreateQuery)(T* self, const UMESHU_D3D10_QUERY_DESC* pQueryDesc, UmeshuID3D10Query** ppQuery); \
    HRESULT (UMESHU_STDCALL *CreatePredicate)(T* self, const UMESHU_D3D10_QUERY_DESC* pPredicateDesc, void** ppPredicate); \
    HRESULT (UMESHU_STDCALL *CreateCounter)(T* self, const void* pCounterDesc, void** ppCounter); \
    /* 90..97: Capabilities & misc */ \
    HRESULT (UMESHU_STDCALL *CheckFormatSupport)(T* self, UINT format, UINT* pFormatSupport); \
    HRESULT (UMESHU_STDCALL *CheckMultisampleQualityLevels)(T* self, UINT format, UINT sampleCount, UINT* pNumQualityLevels); \
    void    (UMESHU_STDCALL *CheckCounterInfo)(T* self, void* pCounterInfo); \
    HRESULT (UMESHU_STDCALL *CheckCounter)(T* self, const void* pDesc, void* pType, void* pActiveCounters, char* name, UINT* pNameLength, char* units, UINT* pUnitsLength, char* description, UINT* pDescriptionLength); \
    UINT    (UMESHU_STDCALL *GetCreationFlags)(T* self); \
    HRESULT (UMESHU_STDCALL *OpenSharedResource)(T* self, HANDLE hResource, UmeshuRefIID returnedInterface, void** ppResource); \
    void    (UMESHU_STDCALL *SetTextFilterSize)(T* self, UINT width, UINT height); \
    void    (UMESHU_STDCALL *GetTextFilterSize)(T* self, UINT* pWidth, UINT* pHeight);

typedef struct UmeshuID3D10DeviceVtbl {
    UMESHU_ID3D10DEVICE_METHODS(UmeshuID3D10Device)
} UmeshuID3D10DeviceVtbl;
struct UmeshuID3D10Device { const UmeshuID3D10DeviceVtbl* lpVtbl; };

typedef struct UmeshuID3D10Device1Vtbl {
    UMESHU_ID3D10DEVICE_METHODS(UmeshuID3D10Device1)
    /* 98..100: ID3D10Device1 extensions */
    HRESULT (UMESHU_STDCALL *CreateShaderResourceView1)(UmeshuID3D10Device1* self, UmeshuID3D10Resource* pResource, const UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1* pDesc, UmeshuID3D10ShaderResourceView1** ppSRView);
    HRESULT (UMESHU_STDCALL *CreateBlendState1)(UmeshuID3D10Device1* self, const UMESHU_D3D10_BLEND_DESC1* pBlendStateDesc, UmeshuID3D10BlendState1** ppBlendState);
    UINT    (UMESHU_STDCALL *GetFeatureLevel)(UmeshuID3D10Device1* self);
} UmeshuID3D10Device1Vtbl;
struct UmeshuID3D10Device1 { const UmeshuID3D10Device1Vtbl* lpVtbl; };

/* Compile-time COM vtable slot count assertions */
#if defined(__cplusplus)
#  define UMESHU_D3D10_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#  define UMESHU_D3D10_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#  define UMESHU_D3D10_STATIC_ASSERT(cond, msg)
#endif

UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10DeviceChildVtbl)        == 7u   * sizeof(void*), "ID3D10DeviceChild vtable = 7 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10ResourceVtbl)           == 10u  * sizeof(void*), "ID3D10Resource vtable = 10 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10BufferVtbl)             == 13u  * sizeof(void*), "ID3D10Buffer vtable = 13 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10Texture2DVtbl)          == 13u  * sizeof(void*), "ID3D10Texture2D vtable = 13 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10ViewVtbl)               == 8u   * sizeof(void*), "ID3D10View vtable = 8 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10RenderTargetViewVtbl)   == 9u   * sizeof(void*), "ID3D10RenderTargetView vtable = 9 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10DepthStencilViewVtbl)   == 9u   * sizeof(void*), "ID3D10DepthStencilView vtable = 9 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10ShaderResourceViewVtbl) == 9u   * sizeof(void*), "ID3D10ShaderResourceView vtable = 9 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10ShaderResourceView1Vtbl)== 10u  * sizeof(void*), "ID3D10ShaderResourceView1 vtable = 10 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10RasterizerStateVtbl)    == 8u   * sizeof(void*), "ID3D10RasterizerState vtable = 8 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10BlendStateVtbl)         == 8u   * sizeof(void*), "ID3D10BlendState vtable = 8 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10BlendState1Vtbl)        == 9u   * sizeof(void*), "ID3D10BlendState1 vtable = 9 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10DepthStencilStateVtbl)  == 8u   * sizeof(void*), "ID3D10DepthStencilState vtable = 8 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10SamplerStateVtbl)       == 8u   * sizeof(void*), "ID3D10SamplerState vtable = 8 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10AsynchronousVtbl)       == 11u  * sizeof(void*), "ID3D10Asynchronous vtable = 11 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10QueryVtbl)              == 12u  * sizeof(void*), "ID3D10Query vtable = 12 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10DeviceVtbl)             == 98u  * sizeof(void*), "ID3D10Device vtable = 98 slots");
UMESHU_D3D10_STATIC_ASSERT(sizeof(UmeshuID3D10Device1Vtbl)            == 101u * sizeof(void*), "ID3D10Device1 vtable = 101 slots");

/* Public DLL entry points */

/* d3d10core.dll */
HRESULT  UMESHU_STDCALL D3D10CoreCreateDevice(
    UmeshuIDXGIFactory1* pFactory,
    UmeshuIDXGIAdapter1* pAdapter,
    UINT flags,
    UINT featureLevel,
    UmeshuID3D10Device** ppDevice);
uint64_t UMESHU_STDCALL D3D10CoreGetVersion(void);
HRESULT  UMESHU_STDCALL D3D10CoreRegisterLayers(void);

/* d3d10.dll */
HRESULT  UMESHU_STDCALL D3D10CreateDevice(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT sdkVersion,
    UmeshuID3D10Device** ppDevice);
HRESULT  UMESHU_STDCALL D3D10CreateDeviceAndSwapChain(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT sdkVersion,
    UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D10Device** ppDevice);

/* d3d10_1.dll */
HRESULT  UMESHU_STDCALL D3D10CreateDevice1(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT hardwareLevel,
    UINT sdkVersion,
    UmeshuID3D10Device1** ppDevice);
HRESULT  UMESHU_STDCALL D3D10CreateDeviceAndSwapChain1(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT hardwareLevel,
    UINT sdkVersion,
    UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D10Device1** ppDevice);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXVK_D3D10_DEFS_H */
