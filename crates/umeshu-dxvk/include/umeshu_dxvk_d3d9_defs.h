#ifndef UMESHU_DXVK_D3D9_DEFS_H
#define UMESHU_DXVK_D3D9_DEFS_H

/*
 * Self-contained Windows-ABI-exact COM and Direct3D 9 / 9Ex definitions for
 * the x86 PE proxy DLL (d3d9.dll), ARM64 Unix native DXVK backend, and host
 * E2E verification tests.
 *
 * Vtable slot ordering, struct packing (pack(4) on 32-bit x86 only, natural
 * alignment on 64-bit ARM64/x86_64), and IIDs match Windows SDK / Wine /
 * DXVK mingw-directx-headers d3d9.h, d3d9types.h, d3d9caps.h.
 */

#include "umeshu_dxvk_d3d11_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(_WIN32)
typedef const WCHAR* LPCWSTR;

typedef struct UmeshuPoint {
    LONG x;
    LONG y;
} POINT;

typedef struct UmeshuPaletteEntry {
    BYTE peRed;
    BYTE peGreen;
    BYTE peBlue;
    BYTE peFlags;
} PALETTEENTRY;

typedef struct UmeshuRgnDataHeader {
    DWORD dwSize;
    DWORD iType;
    DWORD nCount;
    DWORD nRgnSize;
    RECT  rcBound;
} RGNDATAHEADER;

typedef struct UmeshuRgnData {
    RGNDATAHEADER rdh;
    char          Buffer[1];
} RGNDATA;

typedef union UmeshuLargeInteger {
    struct {
        DWORD LowPart;
        LONG  HighPart;
    } u;
    int64_t QuadPart;
} LARGE_INTEGER;
#endif

/* D3D9 HRESULT status and error codes */
#define UMESHU_D3D_OK                          ((HRESULT)0x00000000)
#define UMESHU_D3DOK_NOAUTOGEN                 ((HRESULT)0x08760867)
#define UMESHU_D3DERR_OUTOFVIDEOMEMORY         ((HRESULT)0x8876017C)
#define UMESHU_D3DERR_WRONGTEXTUREFORMAT       ((HRESULT)0x88760818)
#define UMESHU_D3DERR_DRIVERINTERNALERROR      ((HRESULT)0x88760827)
#define UMESHU_D3DERR_NOTFOUND                 ((HRESULT)0x88760866)
#define UMESHU_D3DERR_DEVICELOST               ((HRESULT)0x88760868)
#define UMESHU_D3DERR_DEVICENOTRESET           ((HRESULT)0x88760869)
#define UMESHU_D3DERR_NOTAVAILABLE             ((HRESULT)0x8876086A)
#define UMESHU_D3DERR_INVALIDCALL              ((HRESULT)0x8876086C)
#define UMESHU_D3DERR_MOREDATA                 ((HRESULT)0x8876086F)
#define UMESHU_D3DERR_WASSTILLDRAWING          ((HRESULT)0x8876021C)

/* D3D9 SDK & core constants */
#define UMESHU_D3D_SDK_VERSION                 32u
#define UMESHU_D3D9b_SDK_VERSION               31u
#define UMESHU_D3DADAPTER_DEFAULT              0u
#define UMESHU_D3DCURSOR_IMMEDIATE_UPDATE      0x00000001u

typedef DWORD UMESHU_D3DCOLOR;
#define UMESHU_D3DCOLOR_ARGB(a,r,g,b) \
    ((UMESHU_D3DCOLOR)((((DWORD)(a) & 0xFFu) << 24) | (((DWORD)(r) & 0xFFu) << 16) | \
                       (((DWORD)(g) & 0xFFu) << 8)  |  ((DWORD)(b) & 0xFFu)))
#define UMESHU_D3DCOLOR_RGBA(r,g,b,a) UMESHU_D3DCOLOR_ARGB(a,r,g,b)
#define UMESHU_D3DCOLOR_XRGB(r,g,b)   UMESHU_D3DCOLOR_ARGB(0xFFu,r,g,b)

/* D3DDEVTYPE */
#define UMESHU_D3DDEVTYPE_HAL                  1u
#define UMESHU_D3DDEVTYPE_REF                  2u
#define UMESHU_D3DDEVTYPE_SW                   3u
#define UMESHU_D3DDEVTYPE_NULLREF              4u

/* D3DFORMAT */
#define UMESHU_D3DFMT_UNKNOWN                  0u
#define UMESHU_D3DFMT_R8G8B8                   20u
#define UMESHU_D3DFMT_A8R8G8B8                 21u
#define UMESHU_D3DFMT_X8R8G8B8                 22u
#define UMESHU_D3DFMT_R5G6B5                   23u
#define UMESHU_D3DFMT_X1R5G5B5                 24u
#define UMESHU_D3DFMT_A1R5G5B5                 25u
#define UMESHU_D3DFMT_A4R4G4B4                 26u
#define UMESHU_D3DFMT_A8                       28u
#define UMESHU_D3DFMT_A2B10G10R10              31u
#define UMESHU_D3DFMT_A8B8G8R8                 32u
#define UMESHU_D3DFMT_X8B8G8R8                 33u
#define UMESHU_D3DFMT_G16R16                   34u
#define UMESHU_D3DFMT_A2R10G10B10              35u
#define UMESHU_D3DFMT_A16B16G16R16             36u
#define UMESHU_D3DFMT_L8                       50u
#define UMESHU_D3DFMT_A8L8                     51u
#define UMESHU_D3DFMT_D16_LOCKABLE             70u
#define UMESHU_D3DFMT_D32                      71u
#define UMESHU_D3DFMT_D15S1                    73u
#define UMESHU_D3DFMT_D24S8                    75u
#define UMESHU_D3DFMT_D24X8                    77u
#define UMESHU_D3DFMT_D24X4S4                  79u
#define UMESHU_D3DFMT_D16                      80u
#define UMESHU_D3DFMT_VERTEXDATA               100u
#define UMESHU_D3DFMT_INDEX16                  101u
#define UMESHU_D3DFMT_INDEX32                  102u
#define UMESHU_D3DFMT_R32F                     114u
#define UMESHU_D3DFMT_A16B16G16R16F            113u
#define UMESHU_D3DFMT_A32B32G32R32F            116u
#define UMESHU_D3DFMT_NV12                     0x3231564Eu
#define UMESHU_D3DFMT_YV12                     0x32315659u
#define UMESHU_D3DFMT_I420                     0x30323449u
#define UMESHU_D3DFMT_IYUV                     0x56555949u
#define UMESHU_D3DFMT_IMC1                     0x31434D49u
#define UMESHU_D3DFMT_IMC2                     0x32434D49u
#define UMESHU_D3DFMT_IMC3                     0x33434D49u
#define UMESHU_D3DFMT_IMC4                     0x34434D49u
#define UMESHU_D3DFMT_DXT1                     0x31545844u
#define UMESHU_D3DFMT_DXT2                     0x32545844u
#define UMESHU_D3DFMT_DXT3                     0x33545844u
#define UMESHU_D3DFMT_DXT4                     0x34545844u
#define UMESHU_D3DFMT_DXT5                     0x35545844u

/* D3DPOOL */
#define UMESHU_D3DPOOL_DEFAULT                 0u
#define UMESHU_D3DPOOL_MANAGED                 1u
#define UMESHU_D3DPOOL_SYSTEMMEM               2u
#define UMESHU_D3DPOOL_SCRATCH                 3u

/* D3DRESOURCETYPE */
#define UMESHU_D3DRTYPE_SURFACE                1u
#define UMESHU_D3DRTYPE_VOLUME                 2u
#define UMESHU_D3DRTYPE_TEXTURE                3u
#define UMESHU_D3DRTYPE_VOLUMETEXTURE          4u
#define UMESHU_D3DRTYPE_CUBETEXTURE            5u
#define UMESHU_D3DRTYPE_VERTEXBUFFER           6u
#define UMESHU_D3DRTYPE_INDEXBUFFER            7u

/* D3DMULTISAMPLE_TYPE */
#define UMESHU_D3DMULTISAMPLE_NONE             0u
#define UMESHU_D3DMULTISAMPLE_NONMASKABLE      1u
#define UMESHU_D3DMULTISAMPLE_2_SAMPLES        2u
#define UMESHU_D3DMULTISAMPLE_4_SAMPLES        4u
#define UMESHU_D3DMULTISAMPLE_8_SAMPLES        8u
#define UMESHU_D3DMULTISAMPLE_16_SAMPLES       16u

/* D3DSWAPEFFECT */
#define UMESHU_D3DSWAPEFFECT_DISCARD           1u
#define UMESHU_D3DSWAPEFFECT_FLIP              2u
#define UMESHU_D3DSWAPEFFECT_COPY              3u
#define UMESHU_D3DSWAPEFFECT_OVERLAY           4u
#define UMESHU_D3DSWAPEFFECT_FLIPEX            5u

/* D3DBACKBUFFER_TYPE */
#define UMESHU_D3DBACKBUFFER_TYPE_MONO         0u
#define UMESHU_D3DBACKBUFFER_TYPE_LEFT         1u
#define UMESHU_D3DBACKBUFFER_TYPE_RIGHT        2u

/* D3DCREATE flags */
#define UMESHU_D3DCREATE_FPU_PRESERVE                  0x00000002u
#define UMESHU_D3DCREATE_MULTITHREADED                 0x00000004u
#define UMESHU_D3DCREATE_PUREDEVICE                    0x00000010u
#define UMESHU_D3DCREATE_SOFTWARE_VERTEXPROCESSING     0x00000020u
#define UMESHU_D3DCREATE_HARDWARE_VERTEXPROCESSING     0x00000040u
#define UMESHU_D3DCREATE_MIXED_VERTEXPROCESSING        0x00000080u

/* D3DUSAGE flags */
#define UMESHU_D3DUSAGE_RENDERTARGET           0x00000001u
#define UMESHU_D3DUSAGE_DEPTHSTENCIL           0x00000002u
#define UMESHU_D3DUSAGE_WRITEONLY              0x00000008u
#define UMESHU_D3DUSAGE_SOFTWAREPROCESSING     0x00000010u
#define UMESHU_D3DUSAGE_DONOTCLIP              0x00000020u
#define UMESHU_D3DUSAGE_DYNAMIC                0x00000200u
#define UMESHU_D3DUSAGE_AUTOGENMIPMAP          0x00000400u

/* D3DLOCK flags */
#define UMESHU_D3DLOCK_READONLY                0x00000010u
#define UMESHU_D3DLOCK_NOSYSLOCK               0x00000800u
#define UMESHU_D3DLOCK_NOOVERWRITE             0x00001000u
#define UMESHU_D3DLOCK_DISCARD                 0x00002000u
#define UMESHU_D3DLOCK_DONOTWAIT               0x00004000u
#define UMESHU_D3DLOCK_NO_DIRTY_UPDATE         0x00008000u

/* D3DCLEAR flags */
#define UMESHU_D3DCLEAR_TARGET                 0x00000001u
#define UMESHU_D3DCLEAR_ZBUFFER                0x00000002u
#define UMESHU_D3DCLEAR_STENCIL                0x00000004u

/* D3DPRIMITIVETYPE */
#define UMESHU_D3DPT_POINTLIST                 1u
#define UMESHU_D3DPT_LINELIST                  2u
#define UMESHU_D3DPT_LINESTRIP                 3u
#define UMESHU_D3DPT_TRIANGLELIST              4u
#define UMESHU_D3DPT_TRIANGLESTRIP             5u
#define UMESHU_D3DPT_TRIANGLEFAN               6u

/* D3DFVF flags */
#define UMESHU_D3DFVF_POSITION_MASK            0x0000400Eu
#define UMESHU_D3DFVF_XYZ                      0x00000002u
#define UMESHU_D3DFVF_XYZRHW                   0x00000004u
#define UMESHU_D3DFVF_NORMAL                   0x00000010u
#define UMESHU_D3DFVF_PSIZE                    0x00000020u
#define UMESHU_D3DFVF_DIFFUSE                  0x00000040u
#define UMESHU_D3DFVF_SPECULAR                 0x00000080u
#define UMESHU_D3DFVF_TEXCOUNT_MASK            0x00000F00u
#define UMESHU_D3DFVF_TEXCOUNT_SHIFT           8u
#define UMESHU_D3DFVF_TEX0                     0x00000000u
#define UMESHU_D3DFVF_TEX1                     0x00000100u

/* D3DDECLTYPE / D3DDECLMETHOD / D3DDECLUSAGE */
#define UMESHU_D3DDECLTYPE_FLOAT1              0u
#define UMESHU_D3DDECLTYPE_FLOAT2              1u
#define UMESHU_D3DDECLTYPE_FLOAT3              2u
#define UMESHU_D3DDECLTYPE_FLOAT4              3u
#define UMESHU_D3DDECLTYPE_D3DCOLOR            4u
#define UMESHU_D3DDECLTYPE_UBYTE4              5u
#define UMESHU_D3DDECLTYPE_UNUSED              17u

#define UMESHU_D3DDECLMETHOD_DEFAULT           0u

#define UMESHU_D3DDECLUSAGE_POSITION           0u
#define UMESHU_D3DDECLUSAGE_BLENDWEIGHT        1u
#define UMESHU_D3DDECLUSAGE_BLENDINDICES       2u
#define UMESHU_D3DDECLUSAGE_NORMAL             3u
#define UMESHU_D3DDECLUSAGE_PSIZE              4u
#define UMESHU_D3DDECLUSAGE_TEXCOORD           5u
#define UMESHU_D3DDECLUSAGE_TANGENT            6u
#define UMESHU_D3DDECLUSAGE_BINORMAL           7u
#define UMESHU_D3DDECLUSAGE_TESSFACTOR         8u
#define UMESHU_D3DDECLUSAGE_POSITIONT          9u
#define UMESHU_D3DDECLUSAGE_COLOR              10u
#define UMESHU_D3DDECLUSAGE_FOG                11u

#define UMESHU_D3DDECL_END() { 0xFFu, 0u, UMESHU_D3DDECLTYPE_UNUSED, 0u, 0u, 0u }

/* Common D3DRENDERSTATETYPE values */
#define UMESHU_D3DRS_ZENABLE                   7u
#define UMESHU_D3DRS_FILLMODE                  8u
#define UMESHU_D3DRS_SHADEMODE                 9u
#define UMESHU_D3DRS_ZWRITEENABLE              14u
#define UMESHU_D3DRS_ALPHATESTENABLE           15u
#define UMESHU_D3DRS_SRCBLEND                  19u
#define UMESHU_D3DRS_DESTBLEND                 20u
#define UMESHU_D3DRS_CULLMODE                  22u
#define UMESHU_D3DRS_ZFUNC                     23u
#define UMESHU_D3DRS_ALPHABLENDENABLE          27u
#define UMESHU_D3DRS_LIGHTING                  137u
#define UMESHU_D3DRS_COLORWRITEENABLE          168u
#define UMESHU_D3DRS_SCISSORTESTENABLE         174u
#define UMESHU_D3DRS_SRGBWRITEENABLE           194u

#define UMESHU_D3DCULL_NONE                    1u
#define UMESHU_D3DCULL_CW                      2u
#define UMESHU_D3DCULL_CCW                     3u

/* D3DTRANSFORMSTATETYPE */
#define UMESHU_D3DTS_VIEW                      2u
#define UMESHU_D3DTS_PROJECTION                3u
#define UMESHU_D3DTS_TEXTURE0                  16u
#define UMESHU_D3DTS_WORLD                     256u

/* D3DSTATEBLOCKTYPE */
#define UMESHU_D3DSBT_ALL                      1u
#define UMESHU_D3DSBT_PIXELSTATE               2u
#define UMESHU_D3DSBT_VERTEXSTATE              3u

/* D3DQUERYTYPE & issue/getdata flags */
#define UMESHU_D3DQUERYTYPE_VCACHE             4u
#define UMESHU_D3DQUERYTYPE_RESOURCEMANAGER    5u
#define UMESHU_D3DQUERYTYPE_VERTEXSTATS        6u
#define UMESHU_D3DQUERYTYPE_EVENT              8u
#define UMESHU_D3DQUERYTYPE_OCCLUSION          9u
#define UMESHU_D3DQUERYTYPE_TIMESTAMP          10u
#define UMESHU_D3DQUERYTYPE_TIMESTAMPDISJOINT  11u
#define UMESHU_D3DQUERYTYPE_TIMESTAMPFREQ      12u

#define UMESHU_D3DISSUE_END                    (1u << 0)
#define UMESHU_D3DISSUE_BEGIN                  (1u << 1)
#define UMESHU_D3DGETDATA_FLUSH                (1u << 0)

/* D3DPRESENT_INTERVAL */
#define UMESHU_D3DPRESENT_INTERVAL_DEFAULT     0x00000000u
#define UMESHU_D3DPRESENT_INTERVAL_ONE         0x00000001u
#define UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE   0x80000000u

/* D3DTEXTUREFILTERTYPE */
#define UMESHU_D3DTEXF_NONE                    0u
#define UMESHU_D3DTEXF_POINT                   1u
#define UMESHU_D3DTEXF_LINEAR                  2u
#define UMESHU_D3DTEXF_ANISOTROPIC             3u

/* D3DSCANLINEORDERING & D3DDISPLAYROTATION */
#define UMESHU_D3DSCANLINEORDERING_UNKNOWN     0u
#define UMESHU_D3DSCANLINEORDERING_PROGRESSIVE 1u
#define UMESHU_D3DSCANLINEORDERING_INTERLACED  2u
#define UMESHU_D3DDISPLAYROTATION_IDENTITY     1u

/* Exact D3D9 COM IIDs (Windows SDK / Wine d3d9.h) */
static const GUID UMESHU_IID_IDirect3D9                  = {0x81bdcbca,0x64d4,0x426d,{0xae,0x8d,0xad,0x01,0x47,0xf4,0x27,0x5c}};
static const GUID UMESHU_IID_IDirect3D9Ex                = {0x02177241,0x69fc,0x400c,{0x8f,0xf1,0x93,0xa4,0x4d,0xf6,0x86,0x1d}};
static const GUID UMESHU_IID_IDirect3DDevice9            = {0xd0223b96,0xbf7a,0x43fd,{0x92,0xbd,0xa4,0x3b,0x0d,0x82,0xb9,0xeb}};
static const GUID UMESHU_IID_IDirect3DDevice9Ex          = {0xb18b10ce,0x2649,0x405a,{0x87,0x0f,0x95,0xf7,0x77,0xd4,0x31,0x3a}};
static const GUID UMESHU_IID_IDirect3DSwapChain9         = {0x794950f2,0xadfc,0x458a,{0x90,0x5e,0x10,0xa1,0x0b,0x0b,0x50,0x3b}};
static const GUID UMESHU_IID_IDirect3DSwapChain9Ex       = {0x91886caf,0x1c3d,0x4d2e,{0xa0,0xab,0x3e,0x4c,0x7d,0x8d,0x33,0x03}};
static const GUID UMESHU_IID_IDirect3DResource9          = {0x05eec05d,0x8f7d,0x4362,{0xb9,0x99,0xd1,0xba,0xf3,0x57,0xc7,0x04}};
static const GUID UMESHU_IID_IDirect3DSurface9           = {0x0cfbaf3a,0x9ff6,0x429a,{0x99,0xb3,0xa2,0x79,0x6a,0xf8,0xb8,0x9b}};
static const GUID UMESHU_IID_IDirect3DBaseTexture9       = {0x580ca87e,0x1d3c,0x4d54,{0x99,0x1d,0xb7,0xd3,0xe3,0xc2,0x98,0xce}};
static const GUID UMESHU_IID_IDirect3DTexture9           = {0x85c31227,0x3de5,0x4f00,{0x9b,0x3a,0xf1,0x1a,0xc3,0x8c,0x18,0xb5}};
static const GUID UMESHU_IID_IDirect3DVertexBuffer9      = {0xb64bb1b5,0xfd70,0x4df6,{0xbf,0x91,0x19,0xd0,0xa1,0x24,0x55,0xe3}};
static const GUID UMESHU_IID_IDirect3DIndexBuffer9       = {0x7c9dd65e,0xd3f7,0x4529,{0xac,0xee,0x78,0x58,0x30,0xac,0xde,0x35}};
static const GUID UMESHU_IID_IDirect3DVertexDeclaration9 = {0xdd13c59c,0x36fa,0x4098,{0xa8,0xfb,0xc7,0xed,0x39,0xdc,0x85,0x46}};
static const GUID UMESHU_IID_IDirect3DVertexShader9      = {0xefc5557e,0x6265,0x4613,{0x8a,0x94,0x43,0x85,0x78,0x89,0xeb,0x36}};
static const GUID UMESHU_IID_IDirect3DPixelShader9       = {0x6d3bdbdc,0x5b02,0x4415,{0xb8,0x52,0xce,0x5e,0x8b,0xcc,0xb2,0x89}};
static const GUID UMESHU_IID_IDirect3DStateBlock9        = {0xb07c4fe5,0x310d,0x4ba8,{0xa2,0x3c,0x4f,0x0f,0x20,0x6f,0x21,0x8b}};
static const GUID UMESHU_IID_IDirect3DQuery9             = {0xd9771460,0xa695,0x4f26,{0xbb,0xd3,0x27,0xb8,0x40,0xb5,0x41,0xcc}};

/*
 * Windows SDK / Wine / DXVK mingw-directx-headers d3d9types.h and d3d9caps.h
 * wrap struct definitions in `#ifdef __i386__ #include <pshpack4.h> #endif`.
 * 32-bit x86 uses 4-byte packing; 64-bit ARM64/x86_64 (libdxvk_d3d9.so) uses
 * natural alignment (e.g. D3DPRESENT_PARAMETERS::hDeviceWindow at offset 32,
 * Windowed at 40, PresentationInterval at 60; D3DLOCKED_RECT::pBits at 8).
 */
#if defined(__i386__) || defined(_M_IX86)
#pragma pack(push, 4)
#endif

typedef struct UmeshuD3dPresentParameters {
    UINT  BackBufferWidth;
    UINT  BackBufferHeight;
    UINT  BackBufferFormat;
    UINT  BackBufferCount;
    UINT  MultiSampleType;
    DWORD MultiSampleQuality;
    UINT  SwapEffect;
    HWND  hDeviceWindow;
    BOOL  Windowed;
    BOOL  EnableAutoDepthStencil;
    UINT  AutoDepthStencilFormat;
    DWORD Flags;
    UINT  FullScreen_RefreshRateInHz;
    UINT  PresentationInterval;
} UMESHU_D3DPRESENT_PARAMETERS;

typedef struct UmeshuD3dAdapterIdentifier9 {
    char          Driver[512];
    char          Description[512];
    char          DeviceName[32];
    LARGE_INTEGER DriverVersion;
    DWORD         VendorId;
    DWORD         DeviceId;
    DWORD         SubSysId;
    DWORD         Revision;
    GUID          DeviceIdentifier;
    DWORD         WHQLLevel;
} UMESHU_D3DADAPTER_IDENTIFIER9;

typedef struct UmeshuD3dDisplayMode {
    UINT Width;
    UINT Height;
    UINT RefreshRate;
    UINT Format;
} UMESHU_D3DDISPLAYMODE;

typedef struct UmeshuD3dDisplayModeEx {
    UINT Size;
    UINT Width;
    UINT Height;
    UINT RefreshRate;
    UINT Format;
    UINT ScanLineOrdering;
} UMESHU_D3DDISPLAYMODEEX;

typedef struct UmeshuD3dDisplayModeFilter {
    UINT Size;
    UINT Format;
    UINT ScanLineOrdering;
} UMESHU_D3DDISPLAYMODEFILTER;

typedef struct UmeshuD3dVShaderCaps20 {
    DWORD Caps;
    INT   DynamicFlowControlDepth;
    INT   NumTemps;
    INT   StaticFlowControlDepth;
} UMESHU_D3DVSHADERCAPS2_0;

typedef struct UmeshuD3dPShaderCaps20 {
    DWORD Caps;
    INT   DynamicFlowControlDepth;
    INT   NumTemps;
    INT   StaticFlowControlDepth;
    INT   NumInstructionSlots;
} UMESHU_D3DPSHADERCAPS2_0;

typedef struct UmeshuD3dCaps9 {
    UINT  DeviceType;
    UINT  AdapterOrdinal;
    DWORD Caps;
    DWORD Caps2;
    DWORD Caps3;
    DWORD PresentationIntervals;
    DWORD CursorCaps;
    DWORD DevCaps;
    DWORD PrimitiveMiscCaps;
    DWORD RasterCaps;
    DWORD ZCmpCaps;
    DWORD SrcBlendCaps;
    DWORD DestBlendCaps;
    DWORD AlphaCmpCaps;
    DWORD ShadeCaps;
    DWORD TextureCaps;
    DWORD TextureFilterCaps;
    DWORD CubeTextureFilterCaps;
    DWORD VolumeTextureFilterCaps;
    DWORD TextureAddressCaps;
    DWORD VolumeTextureAddressCaps;
    DWORD LineCaps;
    DWORD MaxTextureWidth;
    DWORD MaxTextureHeight;
    DWORD MaxVolumeExtent;
    DWORD MaxTextureRepeat;
    DWORD MaxTextureAspectRatio;
    DWORD MaxAnisotropy;
    FLOAT MaxVertexW;
    FLOAT GuardBandLeft;
    FLOAT GuardBandTop;
    FLOAT GuardBandRight;
    FLOAT GuardBandBottom;
    FLOAT ExtentsAdjust;
    DWORD StencilCaps;
    DWORD FVFCaps;
    DWORD TextureOpCaps;
    DWORD MaxTextureBlendStages;
    DWORD MaxSimultaneousTextures;
    DWORD VertexProcessingCaps;
    DWORD MaxActiveLights;
    DWORD MaxUserClipPlanes;
    DWORD MaxVertexBlendMatrices;
    DWORD MaxVertexBlendMatrixIndex;
    FLOAT MaxPointSize;
    DWORD MaxPrimitiveCount;
    DWORD MaxVertexIndex;
    DWORD MaxStreams;
    DWORD MaxStreamStride;
    DWORD VertexShaderVersion;
    DWORD MaxVertexShaderConst;
    DWORD PixelShaderVersion;
    FLOAT PixelShader1xMaxValue;
    DWORD DevCaps2;
    FLOAT MaxNpatchTessellationLevel;
    DWORD Reserved5;
    UINT  MasterAdapterOrdinal;
    UINT  AdapterOrdinalInGroup;
    UINT  NumberOfAdaptersInGroup;
    DWORD DeclTypes;
    DWORD NumSimultaneousRTs;
    DWORD StretchRectFilterCaps;
    UMESHU_D3DVSHADERCAPS2_0 VS20Caps;
    UMESHU_D3DPSHADERCAPS2_0 PS20Caps;
    DWORD VertexTextureFilterCaps;
    DWORD MaxVShaderInstructionsExecuted;
    DWORD MaxPShaderInstructionsExecuted;
    DWORD MaxVertexShader30InstructionSlots;
    DWORD MaxPixelShader30InstructionSlots;
} UMESHU_D3DCAPS9;

typedef struct UmeshuD3dDeviceCreationParameters {
    UINT  AdapterOrdinal;
    UINT  DeviceType;
    HWND  hFocusWindow;
    DWORD BehaviorFlags;
} UMESHU_D3DDEVICE_CREATION_PARAMETERS;

typedef struct UmeshuD3dViewport9 {
    DWORD X;
    DWORD Y;
    DWORD Width;
    DWORD Height;
    FLOAT MinZ;
    FLOAT MaxZ;
} UMESHU_D3DVIEWPORT9;

typedef struct UmeshuD3dMatrix {
    FLOAT m[4][4];
} UMESHU_D3DMATRIX;

typedef struct UmeshuD3dColorValue {
    FLOAT r;
    FLOAT g;
    FLOAT b;
    FLOAT a;
} UMESHU_D3DCOLORVALUE;

typedef struct UmeshuD3dVector {
    FLOAT x;
    FLOAT y;
    FLOAT z;
} UMESHU_D3DVECTOR;

typedef struct UmeshuD3dMaterial9 {
    UMESHU_D3DCOLORVALUE Diffuse;
    UMESHU_D3DCOLORVALUE Ambient;
    UMESHU_D3DCOLORVALUE Specular;
    UMESHU_D3DCOLORVALUE Emissive;
    FLOAT                Power;
} UMESHU_D3DMATERIAL9;

typedef struct UmeshuD3dLight9 {
    UINT                 Type;
    UMESHU_D3DCOLORVALUE Diffuse;
    UMESHU_D3DCOLORVALUE Specular;
    UMESHU_D3DCOLORVALUE Ambient;
    UMESHU_D3DVECTOR     Position;
    UMESHU_D3DVECTOR     Direction;
    FLOAT                Range;
    FLOAT                Falloff;
    FLOAT                Attenuation0;
    FLOAT                Attenuation1;
    FLOAT                Attenuation2;
    FLOAT                Theta;
    FLOAT                Phi;
} UMESHU_D3DLIGHT9;

typedef struct UmeshuD3dLockedRect {
    INT   Pitch;
    void* pBits;
} UMESHU_D3DLOCKED_RECT;

typedef struct UmeshuD3dSurfaceDesc {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  MultiSampleType;
    DWORD MultiSampleQuality;
    UINT  Width;
    UINT  Height;
} UMESHU_D3DSURFACE_DESC;

typedef struct UmeshuD3dVertexBufferDesc {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  Size;
    DWORD FVF;
} UMESHU_D3DVERTEXBUFFER_DESC;

typedef struct UmeshuD3dIndexBufferDesc {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  Size;
} UMESHU_D3DINDEXBUFFER_DESC;

typedef struct UmeshuD3dVertexElement9 {
    WORD Stream;
    WORD Offset;
    BYTE Type;
    BYTE Method;
    BYTE Usage;
    BYTE UsageIndex;
} UMESHU_D3DVERTEXELEMENT9;

typedef struct UmeshuD3dRect {
    LONG x1;
    LONG y1;
    LONG x2;
    LONG y2;
} UMESHU_D3DRECT;

typedef struct UmeshuD3dRasterStatus {
    BOOL InVBlank;
    UINT ScanLine;
} UMESHU_D3DRASTER_STATUS;

typedef struct UmeshuD3dGammaRamp {
    WORD red[256];
    WORD green[256];
    WORD blue[256];
} UMESHU_D3DGAMMARAMP;

typedef struct UmeshuD3dClipStatus9 {
    DWORD ClipUnion;
    DWORD ClipIntersection;
} UMESHU_D3DCLIPSTATUS9;

typedef struct UmeshuD3dPresentStats {
    UINT          PresentCount;
    UINT          PresentRefreshCount;
    UINT          SyncRefreshCount;
    LARGE_INTEGER SyncQPCTime;
    LARGE_INTEGER SyncGPUTime;
} UMESHU_D3DPRESENTSTATS;

#if defined(__i386__) || defined(_M_IX86)
#pragma pack(pop)
#endif

/* Forward COM interface declarations */
typedef struct UmeshuIDirect3D9                  UmeshuIDirect3D9;
typedef struct UmeshuIDirect3D9Ex                UmeshuIDirect3D9Ex;
typedef struct UmeshuIDirect3DDevice9            UmeshuIDirect3DDevice9;
typedef struct UmeshuIDirect3DDevice9Ex          UmeshuIDirect3DDevice9Ex;
typedef struct UmeshuIDirect3DSwapChain9         UmeshuIDirect3DSwapChain9;
typedef struct UmeshuIDirect3DSwapChain9Ex       UmeshuIDirect3DSwapChain9Ex;
typedef struct UmeshuIDirect3DResource9          UmeshuIDirect3DResource9;
typedef struct UmeshuIDirect3DSurface9           UmeshuIDirect3DSurface9;
typedef struct UmeshuIDirect3DBaseTexture9       UmeshuIDirect3DBaseTexture9;
typedef struct UmeshuIDirect3DTexture9           UmeshuIDirect3DTexture9;
typedef struct UmeshuIDirect3DVertexBuffer9      UmeshuIDirect3DVertexBuffer9;
typedef struct UmeshuIDirect3DIndexBuffer9       UmeshuIDirect3DIndexBuffer9;
typedef struct UmeshuIDirect3DVertexDeclaration9 UmeshuIDirect3DVertexDeclaration9;
typedef struct UmeshuIDirect3DVertexShader9      UmeshuIDirect3DVertexShader9;
typedef struct UmeshuIDirect3DPixelShader9       UmeshuIDirect3DPixelShader9;
typedef struct UmeshuIDirect3DStateBlock9        UmeshuIDirect3DStateBlock9;
typedef struct UmeshuIDirect3DQuery9             UmeshuIDirect3DQuery9;

/* ---------- IDirect3D9 (17 methods: slots 0..16) ---------- */
typedef struct UmeshuIDirect3D9Vtbl {
    HRESULT  (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3D9*, UmeshuRefIID, void**);
    ULONG    (UMESHU_STDCALL *AddRef)(UmeshuIDirect3D9*);
    ULONG    (UMESHU_STDCALL *Release)(UmeshuIDirect3D9*);
    HRESULT  (UMESHU_STDCALL *RegisterSoftwareDevice)(UmeshuIDirect3D9*, void*);
    UINT     (UMESHU_STDCALL *GetAdapterCount)(UmeshuIDirect3D9*);
    HRESULT  (UMESHU_STDCALL *GetAdapterIdentifier)(UmeshuIDirect3D9*, UINT, DWORD, UMESHU_D3DADAPTER_IDENTIFIER9*);
    UINT     (UMESHU_STDCALL *GetAdapterModeCount)(UmeshuIDirect3D9*, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *EnumAdapterModes)(UmeshuIDirect3D9*, UINT, UINT, UINT, UMESHU_D3DDISPLAYMODE*);
    HRESULT  (UMESHU_STDCALL *GetAdapterDisplayMode)(UmeshuIDirect3D9*, UINT, UMESHU_D3DDISPLAYMODE*);
    HRESULT  (UMESHU_STDCALL *CheckDeviceType)(UmeshuIDirect3D9*, UINT, UINT, UINT, UINT, BOOL);
    HRESULT  (UMESHU_STDCALL *CheckDeviceFormat)(UmeshuIDirect3D9*, UINT, UINT, UINT, DWORD, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *CheckDeviceMultiSampleType)(UmeshuIDirect3D9*, UINT, UINT, UINT, BOOL, UINT, DWORD*);
    HRESULT  (UMESHU_STDCALL *CheckDepthStencilMatch)(UmeshuIDirect3D9*, UINT, UINT, UINT, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *CheckDeviceFormatConversion)(UmeshuIDirect3D9*, UINT, UINT, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *GetDeviceCaps)(UmeshuIDirect3D9*, UINT, UINT, UMESHU_D3DCAPS9*);
    HMONITOR (UMESHU_STDCALL *GetAdapterMonitor)(UmeshuIDirect3D9*, UINT);
    HRESULT  (UMESHU_STDCALL *CreateDevice)(UmeshuIDirect3D9*, UINT, UINT, HWND, DWORD, UMESHU_D3DPRESENT_PARAMETERS*, UmeshuIDirect3DDevice9**);
} UmeshuIDirect3D9Vtbl;
struct UmeshuIDirect3D9 { const UmeshuIDirect3D9Vtbl* lpVtbl; };

/* ---------- IDirect3D9Ex (22 methods: slots 0..21) ---------- */
typedef struct UmeshuIDirect3D9ExVtbl {
    HRESULT  (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3D9Ex*, UmeshuRefIID, void**);
    ULONG    (UMESHU_STDCALL *AddRef)(UmeshuIDirect3D9Ex*);
    ULONG    (UMESHU_STDCALL *Release)(UmeshuIDirect3D9Ex*);
    HRESULT  (UMESHU_STDCALL *RegisterSoftwareDevice)(UmeshuIDirect3D9Ex*, void*);
    UINT     (UMESHU_STDCALL *GetAdapterCount)(UmeshuIDirect3D9Ex*);
    HRESULT  (UMESHU_STDCALL *GetAdapterIdentifier)(UmeshuIDirect3D9Ex*, UINT, DWORD, UMESHU_D3DADAPTER_IDENTIFIER9*);
    UINT     (UMESHU_STDCALL *GetAdapterModeCount)(UmeshuIDirect3D9Ex*, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *EnumAdapterModes)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, UMESHU_D3DDISPLAYMODE*);
    HRESULT  (UMESHU_STDCALL *GetAdapterDisplayMode)(UmeshuIDirect3D9Ex*, UINT, UMESHU_D3DDISPLAYMODE*);
    HRESULT  (UMESHU_STDCALL *CheckDeviceType)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, UINT, BOOL);
    HRESULT  (UMESHU_STDCALL *CheckDeviceFormat)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, DWORD, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *CheckDeviceMultiSampleType)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, BOOL, UINT, DWORD*);
    HRESULT  (UMESHU_STDCALL *CheckDepthStencilMatch)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *CheckDeviceFormatConversion)(UmeshuIDirect3D9Ex*, UINT, UINT, UINT, UINT);
    HRESULT  (UMESHU_STDCALL *GetDeviceCaps)(UmeshuIDirect3D9Ex*, UINT, UINT, UMESHU_D3DCAPS9*);
    HMONITOR (UMESHU_STDCALL *GetAdapterMonitor)(UmeshuIDirect3D9Ex*, UINT);
    HRESULT  (UMESHU_STDCALL *CreateDevice)(UmeshuIDirect3D9Ex*, UINT, UINT, HWND, DWORD, UMESHU_D3DPRESENT_PARAMETERS*, UmeshuIDirect3DDevice9**);
    /* Ex methods (slots 17..21) */
    UINT     (UMESHU_STDCALL *GetAdapterModeCountEx)(UmeshuIDirect3D9Ex*, UINT, const UMESHU_D3DDISPLAYMODEFILTER*);
    HRESULT  (UMESHU_STDCALL *EnumAdapterModesEx)(UmeshuIDirect3D9Ex*, UINT, const UMESHU_D3DDISPLAYMODEFILTER*, UINT, UMESHU_D3DDISPLAYMODEEX*);
    HRESULT  (UMESHU_STDCALL *GetAdapterDisplayModeEx)(UmeshuIDirect3D9Ex*, UINT, UMESHU_D3DDISPLAYMODEEX*, UINT*);
    HRESULT  (UMESHU_STDCALL *CreateDeviceEx)(UmeshuIDirect3D9Ex*, UINT, UINT, HWND, DWORD, UMESHU_D3DPRESENT_PARAMETERS*, UMESHU_D3DDISPLAYMODEEX*, UmeshuIDirect3DDevice9Ex**);
    HRESULT  (UMESHU_STDCALL *GetAdapterLUID)(UmeshuIDirect3D9Ex*, UINT, LUID*);
} UmeshuIDirect3D9ExVtbl;
struct UmeshuIDirect3D9Ex { const UmeshuIDirect3D9ExVtbl* lpVtbl; };

/* ---------- IDirect3DDevice9 (119 methods: slots 0..118) ---------- */
#define UMESHU_IDIRECT3DDEVICE9_METHODS(Self) \
    /* 0..2: IUnknown */ \
    HRESULT (UMESHU_STDCALL *QueryInterface)(Self*, UmeshuRefIID, void**); \
    ULONG   (UMESHU_STDCALL *AddRef)(Self*); \
    ULONG   (UMESHU_STDCALL *Release)(Self*); \
    /* 3..12 */ \
    HRESULT (UMESHU_STDCALL *TestCooperativeLevel)(Self*); \
    UINT    (UMESHU_STDCALL *GetAvailableTextureMem)(Self*); \
    HRESULT (UMESHU_STDCALL *EvictManagedResources)(Self*); \
    HRESULT (UMESHU_STDCALL *GetDirect3D)(Self*, UmeshuIDirect3D9**); \
    HRESULT (UMESHU_STDCALL *GetDeviceCaps)(Self*, UMESHU_D3DCAPS9*); \
    HRESULT (UMESHU_STDCALL *GetDisplayMode)(Self*, UINT, UMESHU_D3DDISPLAYMODE*); \
    HRESULT (UMESHU_STDCALL *GetCreationParameters)(Self*, UMESHU_D3DDEVICE_CREATION_PARAMETERS*); \
    HRESULT (UMESHU_STDCALL *SetCursorProperties)(Self*, UINT, UINT, UmeshuIDirect3DSurface9*); \
    void    (UMESHU_STDCALL *SetCursorPosition)(Self*, int, int, DWORD); \
    BOOL    (UMESHU_STDCALL *ShowCursor)(Self*, BOOL); \
    /* 13..22 */ \
    HRESULT (UMESHU_STDCALL *CreateAdditionalSwapChain)(Self*, UMESHU_D3DPRESENT_PARAMETERS*, UmeshuIDirect3DSwapChain9**); \
    HRESULT (UMESHU_STDCALL *GetSwapChain)(Self*, UINT, UmeshuIDirect3DSwapChain9**); \
    UINT    (UMESHU_STDCALL *GetNumberOfSwapChains)(Self*); \
    HRESULT (UMESHU_STDCALL *Reset)(Self*, UMESHU_D3DPRESENT_PARAMETERS*); \
    HRESULT (UMESHU_STDCALL *Present)(Self*, const RECT*, const RECT*, HWND, const RGNDATA*); \
    HRESULT (UMESHU_STDCALL *GetBackBuffer)(Self*, UINT, UINT, UINT, UmeshuIDirect3DSurface9**); \
    HRESULT (UMESHU_STDCALL *GetRasterStatus)(Self*, UINT, UMESHU_D3DRASTER_STATUS*); \
    HRESULT (UMESHU_STDCALL *SetDialogBoxMode)(Self*, BOOL); \
    void    (UMESHU_STDCALL *SetGammaRamp)(Self*, UINT, DWORD, const UMESHU_D3DGAMMARAMP*); \
    void    (UMESHU_STDCALL *GetGammaRamp)(Self*, UINT, UMESHU_D3DGAMMARAMP*); \
    /* 23..36: Resources & surfaces */ \
    HRESULT (UMESHU_STDCALL *CreateTexture)(Self*, UINT, UINT, UINT, DWORD, UINT, UINT, UmeshuIDirect3DTexture9**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateVolumeTexture)(Self*, UINT, UINT, UINT, UINT, DWORD, UINT, UINT, void**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateCubeTexture)(Self*, UINT, UINT, DWORD, UINT, UINT, void**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateVertexBuffer)(Self*, UINT, DWORD, DWORD, UINT, UmeshuIDirect3DVertexBuffer9**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateIndexBuffer)(Self*, UINT, DWORD, UINT, UINT, UmeshuIDirect3DIndexBuffer9**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateRenderTarget)(Self*, UINT, UINT, UINT, UINT, DWORD, BOOL, UmeshuIDirect3DSurface9**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *CreateDepthStencilSurface)(Self*, UINT, UINT, UINT, UINT, DWORD, BOOL, UmeshuIDirect3DSurface9**, HANDLE*); \
    HRESULT (UMESHU_STDCALL *UpdateSurface)(Self*, UmeshuIDirect3DSurface9*, const RECT*, UmeshuIDirect3DSurface9*, const POINT*); \
    HRESULT (UMESHU_STDCALL *UpdateTexture)(Self*, UmeshuIDirect3DBaseTexture9*, UmeshuIDirect3DBaseTexture9*); \
    HRESULT (UMESHU_STDCALL *GetRenderTargetData)(Self*, UmeshuIDirect3DSurface9*, UmeshuIDirect3DSurface9*); \
    HRESULT (UMESHU_STDCALL *GetFrontBufferData)(Self*, UINT, UmeshuIDirect3DSurface9*); \
    HRESULT (UMESHU_STDCALL *StretchRect)(Self*, UmeshuIDirect3DSurface9*, const RECT*, UmeshuIDirect3DSurface9*, const RECT*, UINT); \
    HRESULT (UMESHU_STDCALL *ColorFill)(Self*, UmeshuIDirect3DSurface9*, const RECT*, UMESHU_D3DCOLOR); \
    HRESULT (UMESHU_STDCALL *CreateOffscreenPlainSurface)(Self*, UINT, UINT, UINT, UINT, UmeshuIDirect3DSurface9**, HANDLE*); \
    /* 37..43: Targets & scene */ \
    HRESULT (UMESHU_STDCALL *SetRenderTarget)(Self*, DWORD, UmeshuIDirect3DSurface9*); \
    HRESULT (UMESHU_STDCALL *GetRenderTarget)(Self*, DWORD, UmeshuIDirect3DSurface9**); \
    HRESULT (UMESHU_STDCALL *SetDepthStencilSurface)(Self*, UmeshuIDirect3DSurface9*); \
    HRESULT (UMESHU_STDCALL *GetDepthStencilSurface)(Self*, UmeshuIDirect3DSurface9**); \
    HRESULT (UMESHU_STDCALL *BeginScene)(Self*); \
    HRESULT (UMESHU_STDCALL *EndScene)(Self*); \
    HRESULT (UMESHU_STDCALL *Clear)(Self*, DWORD, const UMESHU_D3DRECT*, DWORD, UMESHU_D3DCOLOR, FLOAT, DWORD); \
    /* 44..63: Fixed-function state & state blocks */ \
    HRESULT (UMESHU_STDCALL *SetTransform)(Self*, UINT, const UMESHU_D3DMATRIX*); \
    HRESULT (UMESHU_STDCALL *GetTransform)(Self*, UINT, UMESHU_D3DMATRIX*); \
    HRESULT (UMESHU_STDCALL *MultiplyTransform)(Self*, UINT, const UMESHU_D3DMATRIX*); \
    HRESULT (UMESHU_STDCALL *SetViewport)(Self*, const UMESHU_D3DVIEWPORT9*); \
    HRESULT (UMESHU_STDCALL *GetViewport)(Self*, UMESHU_D3DVIEWPORT9*); \
    HRESULT (UMESHU_STDCALL *SetMaterial)(Self*, const UMESHU_D3DMATERIAL9*); \
    HRESULT (UMESHU_STDCALL *GetMaterial)(Self*, UMESHU_D3DMATERIAL9*); \
    HRESULT (UMESHU_STDCALL *SetLight)(Self*, DWORD, const UMESHU_D3DLIGHT9*); \
    HRESULT (UMESHU_STDCALL *GetLight)(Self*, DWORD, UMESHU_D3DLIGHT9*); \
    HRESULT (UMESHU_STDCALL *LightEnable)(Self*, DWORD, BOOL); \
    HRESULT (UMESHU_STDCALL *GetLightEnable)(Self*, DWORD, BOOL*); \
    HRESULT (UMESHU_STDCALL *SetClipPlane)(Self*, DWORD, const FLOAT*); \
    HRESULT (UMESHU_STDCALL *GetClipPlane)(Self*, DWORD, FLOAT*); \
    HRESULT (UMESHU_STDCALL *SetRenderState)(Self*, UINT, DWORD); \
    HRESULT (UMESHU_STDCALL *GetRenderState)(Self*, UINT, DWORD*); \
    HRESULT (UMESHU_STDCALL *CreateStateBlock)(Self*, UINT, UmeshuIDirect3DStateBlock9**); \
    HRESULT (UMESHU_STDCALL *BeginStateBlock)(Self*); \
    HRESULT (UMESHU_STDCALL *EndStateBlock)(Self*, UmeshuIDirect3DStateBlock9**); \
    HRESULT (UMESHU_STDCALL *SetClipStatus)(Self*, const UMESHU_D3DCLIPSTATUS9*); \
    HRESULT (UMESHU_STDCALL *GetClipStatus)(Self*, UMESHU_D3DCLIPSTATUS9*); \
    /* 64..80: Textures, samplers, scissor, misc */ \
    HRESULT (UMESHU_STDCALL *GetTexture)(Self*, DWORD, UmeshuIDirect3DBaseTexture9**); \
    HRESULT (UMESHU_STDCALL *SetTexture)(Self*, DWORD, UmeshuIDirect3DBaseTexture9*); \
    HRESULT (UMESHU_STDCALL *GetTextureStageState)(Self*, DWORD, UINT, DWORD*); \
    HRESULT (UMESHU_STDCALL *SetTextureStageState)(Self*, DWORD, UINT, DWORD); \
    HRESULT (UMESHU_STDCALL *GetSamplerState)(Self*, DWORD, UINT, DWORD*); \
    HRESULT (UMESHU_STDCALL *SetSamplerState)(Self*, DWORD, UINT, DWORD); \
    HRESULT (UMESHU_STDCALL *ValidateDevice)(Self*, DWORD*); \
    HRESULT (UMESHU_STDCALL *SetPaletteEntries)(Self*, UINT, const PALETTEENTRY*); \
    HRESULT (UMESHU_STDCALL *GetPaletteEntries)(Self*, UINT, PALETTEENTRY*); \
    HRESULT (UMESHU_STDCALL *SetCurrentTexturePalette)(Self*, UINT); \
    HRESULT (UMESHU_STDCALL *GetCurrentTexturePalette)(Self*, UINT*); \
    HRESULT (UMESHU_STDCALL *SetScissorRect)(Self*, const RECT*); \
    HRESULT (UMESHU_STDCALL *GetScissorRect)(Self*, RECT*); \
    HRESULT (UMESHU_STDCALL *SetSoftwareVertexProcessing)(Self*, BOOL); \
    BOOL    (UMESHU_STDCALL *GetSoftwareVertexProcessing)(Self*); \
    HRESULT (UMESHU_STDCALL *SetNPatchMode)(Self*, FLOAT); \
    FLOAT   (UMESHU_STDCALL *GetNPatchMode)(Self*); \
    /* 81..85: Draw & ProcessVertices */ \
    HRESULT (UMESHU_STDCALL *DrawPrimitive)(Self*, UINT, UINT, UINT); \
    HRESULT (UMESHU_STDCALL *DrawIndexedPrimitive)(Self*, UINT, INT, UINT, UINT, UINT, UINT); \
    HRESULT (UMESHU_STDCALL *DrawPrimitiveUP)(Self*, UINT, UINT, const void*, UINT); \
    HRESULT (UMESHU_STDCALL *DrawIndexedPrimitiveUP)(Self*, UINT, UINT, UINT, UINT, const void*, UINT, const void*, UINT); \
    HRESULT (UMESHU_STDCALL *ProcessVertices)(Self*, UINT, UINT, UINT, UmeshuIDirect3DVertexBuffer9*, UmeshuIDirect3DVertexDeclaration9*, DWORD); \
    /* 86..99: Vertex decl, FVF, vertex shader & constants */ \
    HRESULT (UMESHU_STDCALL *CreateVertexDeclaration)(Self*, const UMESHU_D3DVERTEXELEMENT9*, UmeshuIDirect3DVertexDeclaration9**); \
    HRESULT (UMESHU_STDCALL *SetVertexDeclaration)(Self*, UmeshuIDirect3DVertexDeclaration9*); \
    HRESULT (UMESHU_STDCALL *GetVertexDeclaration)(Self*, UmeshuIDirect3DVertexDeclaration9**); \
    HRESULT (UMESHU_STDCALL *SetFVF)(Self*, DWORD); \
    HRESULT (UMESHU_STDCALL *GetFVF)(Self*, DWORD*); \
    HRESULT (UMESHU_STDCALL *CreateVertexShader)(Self*, const DWORD*, UmeshuIDirect3DVertexShader9**); \
    HRESULT (UMESHU_STDCALL *SetVertexShader)(Self*, UmeshuIDirect3DVertexShader9*); \
    HRESULT (UMESHU_STDCALL *GetVertexShader)(Self*, UmeshuIDirect3DVertexShader9**); \
    HRESULT (UMESHU_STDCALL *SetVertexShaderConstantF)(Self*, UINT, const FLOAT*, UINT); \
    HRESULT (UMESHU_STDCALL *GetVertexShaderConstantF)(Self*, UINT, FLOAT*, UINT); \
    HRESULT (UMESHU_STDCALL *SetVertexShaderConstantI)(Self*, UINT, const int*, UINT); \
    HRESULT (UMESHU_STDCALL *GetVertexShaderConstantI)(Self*, UINT, int*, UINT); \
    HRESULT (UMESHU_STDCALL *SetVertexShaderConstantB)(Self*, UINT, const BOOL*, UINT); \
    HRESULT (UMESHU_STDCALL *GetVertexShaderConstantB)(Self*, UINT, BOOL*, UINT); \
    /* 100..105: Streams & indices */ \
    HRESULT (UMESHU_STDCALL *SetStreamSource)(Self*, UINT, UmeshuIDirect3DVertexBuffer9*, UINT, UINT); \
    HRESULT (UMESHU_STDCALL *GetStreamSource)(Self*, UINT, UmeshuIDirect3DVertexBuffer9**, UINT*, UINT*); \
    HRESULT (UMESHU_STDCALL *SetStreamSourceFreq)(Self*, UINT, UINT); \
    HRESULT (UMESHU_STDCALL *GetStreamSourceFreq)(Self*, UINT, UINT*); \
    HRESULT (UMESHU_STDCALL *SetIndices)(Self*, UmeshuIDirect3DIndexBuffer9*); \
    HRESULT (UMESHU_STDCALL *GetIndices)(Self*, UmeshuIDirect3DIndexBuffer9**); \
    /* 106..118: Pixel shader, constants, patches, query */ \
    HRESULT (UMESHU_STDCALL *CreatePixelShader)(Self*, const DWORD*, UmeshuIDirect3DPixelShader9**); \
    HRESULT (UMESHU_STDCALL *SetPixelShader)(Self*, UmeshuIDirect3DPixelShader9*); \
    HRESULT (UMESHU_STDCALL *GetPixelShader)(Self*, UmeshuIDirect3DPixelShader9**); \
    HRESULT (UMESHU_STDCALL *SetPixelShaderConstantF)(Self*, UINT, const FLOAT*, UINT); \
    HRESULT (UMESHU_STDCALL *GetPixelShaderConstantF)(Self*, UINT, FLOAT*, UINT); \
    HRESULT (UMESHU_STDCALL *SetPixelShaderConstantI)(Self*, UINT, const int*, UINT); \
    HRESULT (UMESHU_STDCALL *GetPixelShaderConstantI)(Self*, UINT, int*, UINT); \
    HRESULT (UMESHU_STDCALL *SetPixelShaderConstantB)(Self*, UINT, const BOOL*, UINT); \
    HRESULT (UMESHU_STDCALL *GetPixelShaderConstantB)(Self*, UINT, BOOL*, UINT); \
    HRESULT (UMESHU_STDCALL *DrawRectPatch)(Self*, UINT, const FLOAT*, const void*); \
    HRESULT (UMESHU_STDCALL *DrawTriPatch)(Self*, UINT, const FLOAT*, const void*); \
    HRESULT (UMESHU_STDCALL *DeletePatch)(Self*, UINT); \
    HRESULT (UMESHU_STDCALL *CreateQuery)(Self*, UINT, UmeshuIDirect3DQuery9**)

typedef struct UmeshuIDirect3DDevice9Vtbl {
    UMESHU_IDIRECT3DDEVICE9_METHODS(UmeshuIDirect3DDevice9);
} UmeshuIDirect3DDevice9Vtbl;
struct UmeshuIDirect3DDevice9 { const UmeshuIDirect3DDevice9Vtbl* lpVtbl; };

/* ---------- IDirect3DDevice9Ex (134 methods: slots 0..133) ---------- */
typedef struct UmeshuIDirect3DDevice9ExVtbl {
    UMESHU_IDIRECT3DDEVICE9_METHODS(UmeshuIDirect3DDevice9Ex);
    /* 119..133: IDirect3DDevice9Ex methods (exact Windows SDK d3d9.h order) */
    HRESULT (UMESHU_STDCALL *SetConvolutionMonoKernel)(UmeshuIDirect3DDevice9Ex*, UINT, UINT, FLOAT*, FLOAT*);
    HRESULT (UMESHU_STDCALL *ComposeRects)(UmeshuIDirect3DDevice9Ex*, UmeshuIDirect3DSurface9*, UmeshuIDirect3DSurface9*, UmeshuIDirect3DVertexBuffer9*, UINT, UmeshuIDirect3DVertexBuffer9*, UINT, int, int);
    HRESULT (UMESHU_STDCALL *PresentEx)(UmeshuIDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
    HRESULT (UMESHU_STDCALL *GetGPUThreadPriority)(UmeshuIDirect3DDevice9Ex*, INT*);
    HRESULT (UMESHU_STDCALL *SetGPUThreadPriority)(UmeshuIDirect3DDevice9Ex*, INT);
    HRESULT (UMESHU_STDCALL *WaitForVBlank)(UmeshuIDirect3DDevice9Ex*, UINT);
    HRESULT (UMESHU_STDCALL *CheckResourceResidency)(UmeshuIDirect3DDevice9Ex*, UmeshuIDirect3DResource9**, UINT);
    HRESULT (UMESHU_STDCALL *SetMaximumFrameLatency)(UmeshuIDirect3DDevice9Ex*, UINT);
    HRESULT (UMESHU_STDCALL *GetMaximumFrameLatency)(UmeshuIDirect3DDevice9Ex*, UINT*);
    HRESULT (UMESHU_STDCALL *CheckDeviceState)(UmeshuIDirect3DDevice9Ex*, HWND);
    HRESULT (UMESHU_STDCALL *CreateRenderTargetEx)(UmeshuIDirect3DDevice9Ex*, UINT, UINT, UINT, UINT, DWORD, BOOL, UmeshuIDirect3DSurface9**, HANDLE*, DWORD);
    HRESULT (UMESHU_STDCALL *CreateOffscreenPlainSurfaceEx)(UmeshuIDirect3DDevice9Ex*, UINT, UINT, UINT, UINT, UmeshuIDirect3DSurface9**, HANDLE*, DWORD);
    HRESULT (UMESHU_STDCALL *CreateDepthStencilSurfaceEx)(UmeshuIDirect3DDevice9Ex*, UINT, UINT, UINT, UINT, DWORD, BOOL, UmeshuIDirect3DSurface9**, HANDLE*, DWORD);
    HRESULT (UMESHU_STDCALL *ResetEx)(UmeshuIDirect3DDevice9Ex*, UMESHU_D3DPRESENT_PARAMETERS*, UMESHU_D3DDISPLAYMODEEX*);
    HRESULT (UMESHU_STDCALL *GetDisplayModeEx)(UmeshuIDirect3DDevice9Ex*, UINT, UMESHU_D3DDISPLAYMODEEX*, UINT*);
} UmeshuIDirect3DDevice9ExVtbl;
struct UmeshuIDirect3DDevice9Ex { const UmeshuIDirect3DDevice9ExVtbl* lpVtbl; };

/* ---------- IDirect3DSwapChain9 (10 methods: slots 0..9) ---------- */
typedef struct UmeshuIDirect3DSwapChain9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DSwapChain9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DSwapChain9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DSwapChain9*);
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
    HRESULT (UMESHU_STDCALL *GetFrontBufferData)(UmeshuIDirect3DSwapChain9*, UmeshuIDirect3DSurface9*);
    HRESULT (UMESHU_STDCALL *GetBackBuffer)(UmeshuIDirect3DSwapChain9*, UINT, UINT, UmeshuIDirect3DSurface9**);
    HRESULT (UMESHU_STDCALL *GetRasterStatus)(UmeshuIDirect3DSwapChain9*, UMESHU_D3DRASTER_STATUS*);
    HRESULT (UMESHU_STDCALL *GetDisplayMode)(UmeshuIDirect3DSwapChain9*, UMESHU_D3DDISPLAYMODE*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DSwapChain9*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *GetPresentParameters)(UmeshuIDirect3DSwapChain9*, UMESHU_D3DPRESENT_PARAMETERS*);
} UmeshuIDirect3DSwapChain9Vtbl;
struct UmeshuIDirect3DSwapChain9 { const UmeshuIDirect3DSwapChain9Vtbl* lpVtbl; };

/* ---------- IDirect3DSwapChain9Ex (13 methods: slots 0..12) ---------- */
typedef struct UmeshuIDirect3DSwapChain9ExVtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DSwapChain9Ex*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DSwapChain9Ex*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DSwapChain9Ex*);
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDirect3DSwapChain9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
    HRESULT (UMESHU_STDCALL *GetFrontBufferData)(UmeshuIDirect3DSwapChain9Ex*, UmeshuIDirect3DSurface9*);
    HRESULT (UMESHU_STDCALL *GetBackBuffer)(UmeshuIDirect3DSwapChain9Ex*, UINT, UINT, UmeshuIDirect3DSurface9**);
    HRESULT (UMESHU_STDCALL *GetRasterStatus)(UmeshuIDirect3DSwapChain9Ex*, UMESHU_D3DRASTER_STATUS*);
    HRESULT (UMESHU_STDCALL *GetDisplayMode)(UmeshuIDirect3DSwapChain9Ex*, UMESHU_D3DDISPLAYMODE*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DSwapChain9Ex*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *GetPresentParameters)(UmeshuIDirect3DSwapChain9Ex*, UMESHU_D3DPRESENT_PARAMETERS*);
    HRESULT (UMESHU_STDCALL *GetLastPresentCount)(UmeshuIDirect3DSwapChain9Ex*, UINT*);
    HRESULT (UMESHU_STDCALL *GetPresentStats)(UmeshuIDirect3DSwapChain9Ex*, UMESHU_D3DPRESENTSTATS*);
    HRESULT (UMESHU_STDCALL *GetDisplayModeEx)(UmeshuIDirect3DSwapChain9Ex*, UMESHU_D3DDISPLAYMODEEX*, UINT*);
} UmeshuIDirect3DSwapChain9ExVtbl;
struct UmeshuIDirect3DSwapChain9Ex { const UmeshuIDirect3DSwapChain9ExVtbl* lpVtbl; };

/* ---------- IDirect3DResource9 (11 methods: slots 0..10) ---------- */
#define UMESHU_IDIRECT3DRESOURCE9_METHODS(Self) \
    HRESULT (UMESHU_STDCALL *QueryInterface)(Self*, UmeshuRefIID, void**); \
    ULONG   (UMESHU_STDCALL *AddRef)(Self*); \
    ULONG   (UMESHU_STDCALL *Release)(Self*); \
    HRESULT (UMESHU_STDCALL *GetDevice)(Self*, UmeshuIDirect3DDevice9**); \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(Self*, UmeshuRefIID, const void*, DWORD, DWORD); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(Self*, UmeshuRefIID, void*, DWORD*); \
    HRESULT (UMESHU_STDCALL *FreePrivateData)(Self*, UmeshuRefIID); \
    DWORD   (UMESHU_STDCALL *SetPriority)(Self*, DWORD); \
    DWORD   (UMESHU_STDCALL *GetPriority)(Self*); \
    void    (UMESHU_STDCALL *PreLoad)(Self*); \
    UINT    (UMESHU_STDCALL *GetType)(Self*)

typedef struct UmeshuIDirect3DResource9Vtbl {
    UMESHU_IDIRECT3DRESOURCE9_METHODS(UmeshuIDirect3DResource9);
} UmeshuIDirect3DResource9Vtbl;
struct UmeshuIDirect3DResource9 { const UmeshuIDirect3DResource9Vtbl* lpVtbl; };

/* ---------- IDirect3DSurface9 (17 methods: slots 0..16) ---------- */
typedef struct UmeshuIDirect3DSurface9Vtbl {
    UMESHU_IDIRECT3DRESOURCE9_METHODS(UmeshuIDirect3DSurface9);
    HRESULT (UMESHU_STDCALL *GetContainer)(UmeshuIDirect3DSurface9*, UmeshuRefIID, void**);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DSurface9*, UMESHU_D3DSURFACE_DESC*);
    HRESULT (UMESHU_STDCALL *LockRect)(UmeshuIDirect3DSurface9*, UMESHU_D3DLOCKED_RECT*, const RECT*, DWORD);
    HRESULT (UMESHU_STDCALL *UnlockRect)(UmeshuIDirect3DSurface9*);
    HRESULT (UMESHU_STDCALL *GetDC)(UmeshuIDirect3DSurface9*, HDC*);
    HRESULT (UMESHU_STDCALL *ReleaseDC)(UmeshuIDirect3DSurface9*, HDC);
} UmeshuIDirect3DSurface9Vtbl;
struct UmeshuIDirect3DSurface9 { const UmeshuIDirect3DSurface9Vtbl* lpVtbl; };

/* ---------- IDirect3DBaseTexture9 (17 methods: slots 0..16) ---------- */
#define UMESHU_IDIRECT3DBASETEXTURE9_METHODS(Self) \
    UMESHU_IDIRECT3DRESOURCE9_METHODS(Self); \
    DWORD   (UMESHU_STDCALL *SetLOD)(Self*, DWORD); \
    DWORD   (UMESHU_STDCALL *GetLOD)(Self*); \
    DWORD   (UMESHU_STDCALL *GetLevelCount)(Self*); \
    HRESULT (UMESHU_STDCALL *SetAutoGenFilterType)(Self*, UINT); \
    UINT    (UMESHU_STDCALL *GetAutoGenFilterType)(Self*); \
    void    (UMESHU_STDCALL *GenerateMipSubLevels)(Self*)

typedef struct UmeshuIDirect3DBaseTexture9Vtbl {
    UMESHU_IDIRECT3DBASETEXTURE9_METHODS(UmeshuIDirect3DBaseTexture9);
} UmeshuIDirect3DBaseTexture9Vtbl;
struct UmeshuIDirect3DBaseTexture9 { const UmeshuIDirect3DBaseTexture9Vtbl* lpVtbl; };

/* ---------- IDirect3DTexture9 (22 methods: slots 0..21) ---------- */
typedef struct UmeshuIDirect3DTexture9Vtbl {
    UMESHU_IDIRECT3DBASETEXTURE9_METHODS(UmeshuIDirect3DTexture9);
    HRESULT (UMESHU_STDCALL *GetLevelDesc)(UmeshuIDirect3DTexture9*, UINT, UMESHU_D3DSURFACE_DESC*);
    HRESULT (UMESHU_STDCALL *GetSurfaceLevel)(UmeshuIDirect3DTexture9*, UINT, UmeshuIDirect3DSurface9**);
    HRESULT (UMESHU_STDCALL *LockRect)(UmeshuIDirect3DTexture9*, UINT, UMESHU_D3DLOCKED_RECT*, const RECT*, DWORD);
    HRESULT (UMESHU_STDCALL *UnlockRect)(UmeshuIDirect3DTexture9*, UINT);
    HRESULT (UMESHU_STDCALL *AddDirtyRect)(UmeshuIDirect3DTexture9*, const RECT*);
} UmeshuIDirect3DTexture9Vtbl;
struct UmeshuIDirect3DTexture9 { const UmeshuIDirect3DTexture9Vtbl* lpVtbl; };

/* ---------- IDirect3DVertexBuffer9 (14 methods: slots 0..13) ---------- */
typedef struct UmeshuIDirect3DVertexBuffer9Vtbl {
    UMESHU_IDIRECT3DRESOURCE9_METHODS(UmeshuIDirect3DVertexBuffer9);
    HRESULT (UMESHU_STDCALL *Lock)(UmeshuIDirect3DVertexBuffer9*, UINT, UINT, void**, DWORD);
    HRESULT (UMESHU_STDCALL *Unlock)(UmeshuIDirect3DVertexBuffer9*);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DVertexBuffer9*, UMESHU_D3DVERTEXBUFFER_DESC*);
} UmeshuIDirect3DVertexBuffer9Vtbl;
struct UmeshuIDirect3DVertexBuffer9 { const UmeshuIDirect3DVertexBuffer9Vtbl* lpVtbl; };

/* ---------- IDirect3DIndexBuffer9 (14 methods: slots 0..13) ---------- */
typedef struct UmeshuIDirect3DIndexBuffer9Vtbl {
    UMESHU_IDIRECT3DRESOURCE9_METHODS(UmeshuIDirect3DIndexBuffer9);
    HRESULT (UMESHU_STDCALL *Lock)(UmeshuIDirect3DIndexBuffer9*, UINT, UINT, void**, DWORD);
    HRESULT (UMESHU_STDCALL *Unlock)(UmeshuIDirect3DIndexBuffer9*);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DIndexBuffer9*, UMESHU_D3DINDEXBUFFER_DESC*);
} UmeshuIDirect3DIndexBuffer9Vtbl;
struct UmeshuIDirect3DIndexBuffer9 { const UmeshuIDirect3DIndexBuffer9Vtbl* lpVtbl; };

/* ---------- IDirect3DVertexDeclaration9 (5 methods: slots 0..4) ---------- */
typedef struct UmeshuIDirect3DVertexDeclaration9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DVertexDeclaration9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DVertexDeclaration9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DVertexDeclaration9*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DVertexDeclaration9*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *GetDeclaration)(UmeshuIDirect3DVertexDeclaration9*, UMESHU_D3DVERTEXELEMENT9*, UINT*);
} UmeshuIDirect3DVertexDeclaration9Vtbl;
struct UmeshuIDirect3DVertexDeclaration9 { const UmeshuIDirect3DVertexDeclaration9Vtbl* lpVtbl; };

/* ---------- IDirect3DVertexShader9 (5 methods: slots 0..4) ---------- */
typedef struct UmeshuIDirect3DVertexShader9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DVertexShader9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DVertexShader9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DVertexShader9*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DVertexShader9*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *GetFunction)(UmeshuIDirect3DVertexShader9*, void*, UINT*);
} UmeshuIDirect3DVertexShader9Vtbl;
struct UmeshuIDirect3DVertexShader9 { const UmeshuIDirect3DVertexShader9Vtbl* lpVtbl; };

/* ---------- IDirect3DPixelShader9 (5 methods: slots 0..4) ---------- */
typedef struct UmeshuIDirect3DPixelShader9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DPixelShader9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DPixelShader9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DPixelShader9*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DPixelShader9*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *GetFunction)(UmeshuIDirect3DPixelShader9*, void*, UINT*);
} UmeshuIDirect3DPixelShader9Vtbl;
struct UmeshuIDirect3DPixelShader9 { const UmeshuIDirect3DPixelShader9Vtbl* lpVtbl; };

/* ---------- IDirect3DStateBlock9 (6 methods: slots 0..5) ---------- */
typedef struct UmeshuIDirect3DStateBlock9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DStateBlock9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DStateBlock9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DStateBlock9*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DStateBlock9*, UmeshuIDirect3DDevice9**);
    HRESULT (UMESHU_STDCALL *Capture)(UmeshuIDirect3DStateBlock9*);
    HRESULT (UMESHU_STDCALL *Apply)(UmeshuIDirect3DStateBlock9*);
} UmeshuIDirect3DStateBlock9Vtbl;
struct UmeshuIDirect3DStateBlock9 { const UmeshuIDirect3DStateBlock9Vtbl* lpVtbl; };

/* ---------- IDirect3DQuery9 (8 methods: slots 0..7) ---------- */
typedef struct UmeshuIDirect3DQuery9Vtbl {
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DQuery9*, UmeshuRefIID, void**);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DQuery9*);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DQuery9*);
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DQuery9*, UmeshuIDirect3DDevice9**);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DQuery9*);
    DWORD   (UMESHU_STDCALL *GetDataSize)(UmeshuIDirect3DQuery9*);
    HRESULT (UMESHU_STDCALL *Issue)(UmeshuIDirect3DQuery9*, DWORD);
    HRESULT (UMESHU_STDCALL *GetData)(UmeshuIDirect3DQuery9*, void*, DWORD, DWORD);
} UmeshuIDirect3DQuery9Vtbl;
struct UmeshuIDirect3DQuery9 { const UmeshuIDirect3DQuery9Vtbl* lpVtbl; };

/* D3D9 DLL entry point declarations (matched in d3d9.def) */
UmeshuIDirect3D9* UMESHU_STDCALL Direct3DCreate9(UINT SDKVersion);
HRESULT UMESHU_STDCALL Direct3DCreate9Ex(UINT SDKVersion, UmeshuIDirect3D9Ex** ppD3D);
int UMESHU_STDCALL D3DPERF_BeginEvent(UMESHU_D3DCOLOR col, LPCWSTR wszName);
int UMESHU_STDCALL D3DPERF_EndEvent(void);
void UMESHU_STDCALL D3DPERF_SetMarker(UMESHU_D3DCOLOR col, LPCWSTR wszName);
void UMESHU_STDCALL D3DPERF_SetRegion(UMESHU_D3DCOLOR col, LPCWSTR wszName);
BOOL UMESHU_STDCALL D3DPERF_QueryRepeatFrame(void);
void UMESHU_STDCALL D3DPERF_SetOptions(DWORD dwOptions);
DWORD UMESHU_STDCALL D3DPERF_GetStatus(void);
void UMESHU_STDCALL DebugSetMute(void);
int UMESHU_STDCALL DebugSetLevel(void);

/* Compile-time vtable slot & Windows ABI struct size assertions */
#if defined(__cplusplus)
#define UMESHU_D3D9_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define UMESHU_D3D9_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define UMESHU_D3D9_STATIC_ASSERT(cond, msg)
#endif

UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DCAPS9) == 304, "D3DCAPS9 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DDISPLAYMODE) == 16, "D3DDISPLAYMODE size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DDISPLAYMODEEX) == 24, "D3DDISPLAYMODEEX size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DSURFACE_DESC) == 32, "D3DSURFACE_DESC size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DVERTEXBUFFER_DESC) == 24, "D3DVERTEXBUFFER_DESC size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DINDEXBUFFER_DESC) == 20, "D3DINDEXBUFFER_DESC size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DVERTEXELEMENT9) == 8, "D3DVERTEXELEMENT9 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DVIEWPORT9) == 24, "D3DVIEWPORT9 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DMATRIX) == 64, "D3DMATRIX size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DMATERIAL9) == 68, "D3DMATERIAL9 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DLIGHT9) == 104, "D3DLIGHT9 size");
#if defined(__i386__) || defined(_M_IX86)
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DADAPTER_IDENTIFIER9) == 1100, "D3DADAPTER_IDENTIFIER9 x86 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DLOCKED_RECT) == 8, "D3DLOCKED_RECT x86 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DPRESENT_PARAMETERS) == 56, "D3DPRESENT_PARAMETERS x86 size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DDEVICE_CREATION_PARAMETERS) == 16, "D3DDEVICE_CREATION_PARAMETERS x86 size");
#else
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DADAPTER_IDENTIFIER9) == 1104, "D3DADAPTER_IDENTIFIER9 64-bit size");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DLOCKED_RECT) == 16, "D3DLOCKED_RECT 64-bit size");
UMESHU_D3D9_STATIC_ASSERT(offsetof(UMESHU_D3DLOCKED_RECT, pBits) == 8, "D3DLOCKED_RECT 64-bit pBits offset");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DPRESENT_PARAMETERS) == 64, "D3DPRESENT_PARAMETERS 64-bit size");
UMESHU_D3D9_STATIC_ASSERT(offsetof(UMESHU_D3DPRESENT_PARAMETERS, hDeviceWindow) == 32, "D3DPRESENT_PARAMETERS 64-bit hDeviceWindow offset");
UMESHU_D3D9_STATIC_ASSERT(offsetof(UMESHU_D3DPRESENT_PARAMETERS, Windowed) == 40, "D3DPRESENT_PARAMETERS 64-bit Windowed offset");
UMESHU_D3D9_STATIC_ASSERT(offsetof(UMESHU_D3DPRESENT_PARAMETERS, PresentationInterval) == 60, "D3DPRESENT_PARAMETERS 64-bit PresentationInterval offset");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UMESHU_D3DDEVICE_CREATION_PARAMETERS) == 24, "D3DDEVICE_CREATION_PARAMETERS 64-bit size");
#endif

UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3D9Vtbl) == 17 * sizeof(void*), "IDirect3D9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3D9ExVtbl) == 22 * sizeof(void*), "IDirect3D9Ex vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DDevice9Vtbl) == 119 * sizeof(void*), "IDirect3DDevice9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DDevice9ExVtbl) == 134 * sizeof(void*), "IDirect3DDevice9Ex vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DSwapChain9Vtbl) == 10 * sizeof(void*), "IDirect3DSwapChain9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DSwapChain9ExVtbl) == 13 * sizeof(void*), "IDirect3DSwapChain9Ex vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DResource9Vtbl) == 11 * sizeof(void*), "IDirect3DResource9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DSurface9Vtbl) == 17 * sizeof(void*), "IDirect3DSurface9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DBaseTexture9Vtbl) == 17 * sizeof(void*), "IDirect3DBaseTexture9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DTexture9Vtbl) == 22 * sizeof(void*), "IDirect3DTexture9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DVertexBuffer9Vtbl) == 14 * sizeof(void*), "IDirect3DVertexBuffer9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DIndexBuffer9Vtbl) == 14 * sizeof(void*), "IDirect3DIndexBuffer9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DVertexDeclaration9Vtbl) == 5 * sizeof(void*), "IDirect3DVertexDeclaration9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DVertexShader9Vtbl) == 5 * sizeof(void*), "IDirect3DVertexShader9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DPixelShader9Vtbl) == 5 * sizeof(void*), "IDirect3DPixelShader9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DStateBlock9Vtbl) == 6 * sizeof(void*), "IDirect3DStateBlock9 vtable slots");
UMESHU_D3D9_STATIC_ASSERT(sizeof(UmeshuIDirect3DQuery9Vtbl) == 8 * sizeof(void*), "IDirect3DQuery9 vtable slots");

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXVK_D3D9_DEFS_H */
