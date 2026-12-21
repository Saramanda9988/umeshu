#ifndef UMESHU_DXVK_D3D8_DEFS_H
#define UMESHU_DXVK_D3D8_DEFS_H

/*
 * Self-contained Windows-ABI-exact COM and Direct3D 8 definitions for the
 * x86 PE proxy DLL (d3d8.dll), ARM64 native DXVK Unix backend, and host-side
 * E2E verification harness.
 *
 * Vtable slot ordering, struct layouts, enums, and IIDs match Windows SDK /
 * Wine upstream/src/wine/include/d3d8.h, d3d8types.h, d3d8caps.h and DXVK
 * upstream/src/dxvk/src/d3d8/.
 */

#include "umeshu_dxvk_d3d11_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(_WIN32)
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

typedef struct UmeshuRgnData RGNDATA;
#endif

/* Direct3D 8 SDK & core constants */
#define UMESHU_D3D8_SDK_VERSION                   220u
#define UMESHU_D3DADAPTER_DEFAULT                 0u
#define UMESHU_D3DENUM_NO_WHQL_LEVEL              2u
#define UMESHU_D3D8_MAX_DEVICE_IDENTIFIER_STRING  512u

/* Direct3D 8 HRESULTs (_FACD3D = 0x876) */
#define UMESHU_D3D_OK                             ((HRESULT)0x00000000)
#define UMESHU_D3DERR_OUTOFVIDEOMEMORY            ((HRESULT)0x8876017C)
#define UMESHU_D3DERR_WRONGTEXTUREFORMAT          ((HRESULT)0x88760818)
#define UMESHU_D3DERR_DRIVERINTERNALERROR         ((HRESULT)0x88760827)
#define UMESHU_D3DERR_NOTFOUND                    ((HRESULT)0x88760866)
#define UMESHU_D3DERR_MOREDATA                    ((HRESULT)0x88760867)
#define UMESHU_D3DERR_DEVICELOST                  ((HRESULT)0x88760868)
#define UMESHU_D3DERR_DEVICENOTRESET              ((HRESULT)0x88760869)
#define UMESHU_D3DERR_NOTAVAILABLE                ((HRESULT)0x8876086A)
#define UMESHU_D3DERR_INVALIDDEVICE               ((HRESULT)0x8876086B)
#define UMESHU_D3DERR_INVALIDCALL                 ((HRESULT)0x8876086C)
#define UMESHU_D3DERR_DRIVERINVALIDCALL           ((HRESULT)0x8876086D)

/* Exact Direct3D 8 COM IIDs */
static const GUID UMESHU_IID_IDirect3D8              = {0x1DD9E8DA,0x1C77,0x4D40,{0xB0,0xCF,0x98,0xFE,0xFD,0xFF,0x95,0x12}};
static const GUID UMESHU_IID_IDirect3DDevice8        = {0x7385E5DF,0x8FE8,0x41D5,{0x86,0xB6,0xD7,0xB4,0x85,0x47,0xB6,0xCF}};
static const GUID UMESHU_IID_IDirect3DResource8      = {0x1B36BB7B,0x09B7,0x410A,{0xB4,0x45,0x7D,0x14,0x30,0xD7,0xB3,0x3F}};
static const GUID UMESHU_IID_IDirect3DVertexBuffer8  = {0x8AEEEAC7,0x05F9,0x44D4,{0xB5,0x91,0x00,0x0B,0x0D,0xF1,0xCB,0x95}};
static const GUID UMESHU_IID_IDirect3DVolume8        = {0xBD7349F5,0x14F1,0x42E4,{0x9C,0x79,0x97,0x23,0x80,0xDB,0x40,0xC0}};
static const GUID UMESHU_IID_IDirect3DSwapChain8     = {0x928C088B,0x76B9,0x4C6B,{0xA5,0x36,0xA5,0x90,0x85,0x38,0x76,0xCD}};
static const GUID UMESHU_IID_IDirect3DSurface8       = {0xB96EEBCA,0xB326,0x4EA5,{0x88,0x2F,0x2F,0xF5,0xBA,0xE0,0x21,0xDD}};
static const GUID UMESHU_IID_IDirect3DIndexBuffer8   = {0x0E689C9A,0x053D,0x44A0,{0x9D,0x92,0xDB,0x0E,0x3D,0x75,0x0F,0x86}};
static const GUID UMESHU_IID_IDirect3DBaseTexture8   = {0xB4211CFA,0x51B9,0x4A9F,{0xAB,0x78,0xDB,0x99,0xB2,0xBB,0x67,0x8E}};
static const GUID UMESHU_IID_IDirect3DTexture8       = {0xE4CDD575,0x2866,0x4F01,{0xB1,0x2E,0x7E,0xEC,0xE1,0xEC,0x93,0x58}};
static const GUID UMESHU_IID_IDirect3DCubeTexture8   = {0x3EE5B968,0x2ACA,0x4C34,{0x8B,0xB5,0x7E,0x0C,0x3D,0x19,0xB7,0x50}};
static const GUID UMESHU_IID_IDirect3DVolumeTexture8 = {0x4B8AAAFA,0x140F,0x42BA,{0x91,0x31,0x59,0x7E,0xAF,0xAA,0x2E,0xAD}};

/* D3DCREATE behavior flags */
#define UMESHU_D3D8_CREATE_FPU_PRESERVE              0x00000002u
#define UMESHU_D3D8_CREATE_MULTITHREADED             0x00000004u
#define UMESHU_D3D8_CREATE_PUREDEVICE                0x00000010u
#define UMESHU_D3D8_CREATE_SOFTWARE_VERTEXPROCESSING 0x00000020u
#define UMESHU_D3D8_CREATE_HARDWARE_VERTEXPROCESSING 0x00000040u
#define UMESHU_D3D8_CREATE_MIXED_VERTEXPROCESSING    0x00000080u

/* D3DDEVTYPE */
#define UMESHU_D3D8_DEVTYPE_HAL                      1u
#define UMESHU_D3D8_DEVTYPE_REF                      2u
#define UMESHU_D3D8_DEVTYPE_SW                       3u

/* D3DFORMAT */
#define UMESHU_D3D8_FMT_UNKNOWN                      0u
#define UMESHU_D3D8_FMT_R8G8B8                       20u
#define UMESHU_D3D8_FMT_A8R8G8B8                     21u
#define UMESHU_D3D8_FMT_X8R8G8B8                     22u
#define UMESHU_D3D8_FMT_R5G6B5                       23u
#define UMESHU_D3D8_FMT_X1R5G5B5                     24u
#define UMESHU_D3D8_FMT_A1R5G5B5                     25u
#define UMESHU_D3D8_FMT_A4R4G4B4                     26u
#define UMESHU_D3D8_FMT_A8                           28u
#define UMESHU_D3D8_FMT_D16_LOCKABLE                 70u
#define UMESHU_D3D8_FMT_D32                          71u
#define UMESHU_D3D8_FMT_D15S1                        73u
#define UMESHU_D3D8_FMT_D24S8                        75u
#define UMESHU_D3D8_FMT_D24X8                        77u
#define UMESHU_D3D8_FMT_D24X4S4                      79u
#define UMESHU_D3D8_FMT_D16                          80u
#define UMESHU_D3D8_FMT_VERTEXDATA                   100u
#define UMESHU_D3D8_FMT_INDEX16                      101u
#define UMESHU_D3D8_FMT_INDEX32                      102u

/* D3DRESOURCETYPE */
#define UMESHU_D3D8_RTYPE_SURFACE                    1u
#define UMESHU_D3D8_RTYPE_VOLUME                     2u
#define UMESHU_D3D8_RTYPE_TEXTURE                    3u
#define UMESHU_D3D8_RTYPE_VOLUMETEXTURE              4u
#define UMESHU_D3D8_RTYPE_CUBETEXTURE                5u
#define UMESHU_D3D8_RTYPE_VERTEXBUFFER               6u
#define UMESHU_D3D8_RTYPE_INDEXBUFFER                7u

/* D3DPOOL */
#define UMESHU_D3D8_POOL_DEFAULT                     0u
#define UMESHU_D3D8_POOL_MANAGED                     1u
#define UMESHU_D3D8_POOL_SYSTEMMEM                   2u
#define UMESHU_D3D8_POOL_SCRATCH                     3u

/* D3DSWAPEFFECT */
#define UMESHU_D3D8_SWAPEFFECT_DISCARD               1u
#define UMESHU_D3D8_SWAPEFFECT_FLIP                  2u
#define UMESHU_D3D8_SWAPEFFECT_COPY                  3u
#define UMESHU_D3D8_SWAPEFFECT_COPY_VSYNC            4u

/* D3DBACKBUFFER_TYPE */
#define UMESHU_D3D8_BACKBUFFER_TYPE_MONO             0u
#define UMESHU_D3D8_BACKBUFFER_TYPE_LEFT             1u
#define UMESHU_D3D8_BACKBUFFER_TYPE_RIGHT            2u

/* D3DPRESENT_INTERVAL & flags */
#define UMESHU_D3D8_PRESENT_INTERVAL_DEFAULT         0x00000000u
#define UMESHU_D3D8_PRESENT_INTERVAL_ONE             0x00000001u
#define UMESHU_D3D8_PRESENT_INTERVAL_IMMEDIATE       0x80000000u
#define UMESHU_D3D8_PRESENTFLAG_LOCKABLE_BACKBUFFER  0x00000001u

/* D3DUSAGE */
#define UMESHU_D3D8_USAGE_RENDERTARGET               0x00000001u
#define UMESHU_D3D8_USAGE_DEPTHSTENCIL               0x00000002u
#define UMESHU_D3D8_USAGE_WRITEONLY                  0x00000008u
#define UMESHU_D3D8_USAGE_SOFTWAREPROCESSING         0x00000010u
#define UMESHU_D3D8_USAGE_DONOTCLIP                  0x00000020u
#define UMESHU_D3D8_USAGE_POINTS                     0x00000040u
#define UMESHU_D3D8_USAGE_RTPATCHES                  0x00000080u
#define UMESHU_D3D8_USAGE_NPATCHES                   0x00000100u
#define UMESHU_D3D8_USAGE_DYNAMIC                    0x00000200u

/* D3DLOCK */
#define UMESHU_D3D8_LOCK_READONLY                    0x00000010u
#define UMESHU_D3D8_LOCK_NOSYSLOCK                   0x00000800u
#define UMESHU_D3D8_LOCK_NOOVERWRITE                 0x00001000u
#define UMESHU_D3D8_LOCK_DISCARD                     0x00002000u
#define UMESHU_D3D8_LOCK_NO_DIRTY_UPDATE             0x00008000u

/* D3DCLEAR */
#define UMESHU_D3D8_CLEAR_TARGET                     0x00000001u
#define UMESHU_D3D8_CLEAR_ZBUFFER                    0x00000002u
#define UMESHU_D3D8_CLEAR_STENCIL                    0x00000004u

/* D3DPRIMITIVETYPE */
#define UMESHU_D3D8_PT_POINTLIST                     1u
#define UMESHU_D3D8_PT_LINELIST                      2u
#define UMESHU_D3D8_PT_LINESTRIP                     3u
#define UMESHU_D3D8_PT_TRIANGLELIST                  4u
#define UMESHU_D3D8_PT_TRIANGLESTRIP                 5u
#define UMESHU_D3D8_PT_TRIANGLEFAN                   6u

/* D3DFVF */
#define UMESHU_D3D8_FVF_RESERVED0                    0x0001u
#define UMESHU_D3D8_FVF_POSITION_MASK                0x000Eu
#define UMESHU_D3D8_FVF_XYZ                          0x0002u
#define UMESHU_D3D8_FVF_XYZRHW                       0x0004u
#define UMESHU_D3D8_FVF_NORMAL                       0x0010u
#define UMESHU_D3D8_FVF_PSIZE                        0x0020u
#define UMESHU_D3D8_FVF_DIFFUSE                      0x0040u
#define UMESHU_D3D8_FVF_SPECULAR                     0x0080u
#define UMESHU_D3D8_FVF_TEXCOUNT_MASK                0x0F00u
#define UMESHU_D3D8_FVF_TEXCOUNT_SHIFT               8u
#define UMESHU_D3D8_FVF_TEX0                         0x0000u
#define UMESHU_D3D8_FVF_TEX1                         0x0100u

/* D3DSTATEBLOCKTYPE */
#define UMESHU_D3D8_SBT_ALL                          1u
#define UMESHU_D3D8_SBT_PIXELSTATE                   2u
#define UMESHU_D3D8_SBT_VERTEXSTATE                  3u

/* D3DTRANSFORMSTATETYPE */
#define UMESHU_D3D8_TS_VIEW                          2u
#define UMESHU_D3D8_TS_PROJECTION                    3u
#define UMESHU_D3D8_TS_TEXTURE0                      16u
#define UMESHU_D3D8_TS_WORLD                         256u

/* Common D3DRENDERSTATETYPE */
#define UMESHU_D3D8_RS_ZENABLE                       7u
#define UMESHU_D3D8_RS_FILLMODE                      8u
#define UMESHU_D3D8_RS_SHADEMODE                     9u
#define UMESHU_D3D8_RS_ZWRITEENABLE                  14u
#define UMESHU_D3D8_RS_ALPHATESTENABLE               15u
#define UMESHU_D3D8_RS_SRCBLEND                      19u
#define UMESHU_D3D8_RS_DESTBLEND                     20u
#define UMESHU_D3D8_RS_CULLMODE                      22u
#define UMESHU_D3D8_RS_ZFUNC                         23u
#define UMESHU_D3D8_RS_ALPHABLENDENABLE              27u
#define UMESHU_D3D8_RS_LIGHTING                      137u
#define UMESHU_D3D8_RS_COLORVERTEX                   141u

/* D3DCULL */
#define UMESHU_D3D8_CULL_NONE                        1u
#define UMESHU_D3D8_CULL_CW                          2u
#define UMESHU_D3D8_CULL_CCW                         3u

/* D3DMULTISAMPLE_TYPE */
#define UMESHU_D3D8_MULTISAMPLE_NONE                 0u

/* D3DTEXTURESTAGESTATETYPE */
#define UMESHU_D3D8_TSS_COLOROP                      1u
#define UMESHU_D3D8_TSS_COLORARG1                    2u
#define UMESHU_D3D8_TSS_COLORARG2                    3u
#define UMESHU_D3D8_TSS_ALPHAOP                      4u
#define UMESHU_D3D8_TSS_ALPHAARG1                    5u
#define UMESHU_D3D8_TSS_ALPHAARG2                    6u

/* D3DTEXTUREOP */
#define UMESHU_D3D8_TOP_DISABLE                      1u
#define UMESHU_D3D8_TOP_SELECTARG1                   2u
#define UMESHU_D3D8_TOP_SELECTARG2                   3u
#define UMESHU_D3D8_TOP_MODULATE                     4u

/* D3DCOLOR helpers */
typedef DWORD UMESHU_D3DCOLOR8;
#define UMESHU_D3D8_COLOR_ARGB(a, r, g, b) \
    ((UMESHU_D3DCOLOR8)((((DWORD)(a) & 0xFFu) << 24) | (((DWORD)(r) & 0xFFu) << 16) | (((DWORD)(g) & 0xFFu) << 8) | ((DWORD)(b) & 0xFFu)))
#define UMESHU_D3D8_COLOR_RGBA(r, g, b, a) UMESHU_D3D8_COLOR_ARGB(a, r, g, b)
#define UMESHU_D3D8_COLOR_XRGB(r, g, b)    UMESHU_D3D8_COLOR_ARGB(0xFFu, r, g, b)

/* D3DSHADER version helpers */
#define UMESHU_D3D8_SHADER_VERSION_MAJOR(v) (((v) >> 8) & 0xFFu)
#define UMESHU_D3D8_SHADER_VERSION_MINOR(v) ((v) & 0xFFu)
#define UMESHU_D3D8_VS_VERSION(maj, min)    (0xFFFE0000u | (((maj) & 0xFFu) << 8) | ((min) & 0xFFu))
#define UMESHU_D3D8_PS_VERSION(maj, min)    (0xFFFF0000u | (((maj) & 0xFFu) << 8) | ((min) & 0xFFu))

/*
 * D3D8 structs use 4-byte packing unconditionally across all architectures
 * (matching pshpack4.h / Wine d3d8types.h & d3d8caps.h / DXVK Native).
 */
/*
 * DXVK mingw-directx-headers d3d8types.h / d3d8caps.h guard <pshpack4.h> with
 * `#ifdef __i386__`. 32-bit x86 uses 4-byte packing; 64-bit ARM64/x86_64
 * (libdxvk_d3d8.so) uses natural alignment (e.g. D3DLOCKED_RECT::pBits at 8).
 */
#if defined(__i386__) || defined(_M_IX86)
#pragma pack(push, 4)
#endif

typedef struct UMESHU_D3DADAPTER_IDENTIFIER8 {
    char     Driver[UMESHU_D3D8_MAX_DEVICE_IDENTIFIER_STRING];
    char     Description[UMESHU_D3D8_MAX_DEVICE_IDENTIFIER_STRING];
    int64_t  DriverVersion;
    DWORD    VendorId;
    DWORD    DeviceId;
    DWORD    SubSysId;
    DWORD    Revision;
    GUID     DeviceIdentifier;
    DWORD    WHQLLevel;
} UMESHU_D3DADAPTER_IDENTIFIER8;

typedef struct UMESHU_D3DDISPLAYMODE8 {
    UINT  Width;
    UINT  Height;
    UINT  RefreshRate;
    UINT  Format;
} UMESHU_D3DDISPLAYMODE8;

typedef struct UMESHU_D3DCAPS8 {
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
    FLOAT MaxPixelShaderValue;
} UMESHU_D3DCAPS8;

typedef struct UMESHU_D3DPRESENT_PARAMETERS8 {
    UINT  BackBufferWidth;
    UINT  BackBufferHeight;
    UINT  BackBufferFormat;
    UINT  BackBufferCount;

    UINT  MultiSampleType;

    UINT  SwapEffect;
    HWND  hDeviceWindow;
    BOOL  Windowed;
    BOOL  EnableAutoDepthStencil;
    UINT  AutoDepthStencilFormat;
    DWORD Flags;

    UINT  FullScreen_RefreshRateInHz;
    UINT  FullScreen_PresentationInterval;
} UMESHU_D3DPRESENT_PARAMETERS8;

typedef struct UMESHU_D3DDEVICE_CREATION_PARAMETERS8 {
    UINT  AdapterOrdinal;
    UINT  DeviceType;
    HWND  hFocusWindow;
    DWORD BehaviorFlags;
} UMESHU_D3DDEVICE_CREATION_PARAMETERS8;

typedef struct UMESHU_D3DRASTER_STATUS8 {
    BOOL InVBlank;
    UINT ScanLine;
} UMESHU_D3DRASTER_STATUS8;

typedef struct UMESHU_D3DGAMMARAMP8 {
    WORD red[256];
    WORD green[256];
    WORD blue[256];
} UMESHU_D3DGAMMARAMP8;

typedef struct UMESHU_D3DSURFACE_DESC8 {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  Size;
    UINT  MultiSampleType;
    UINT  Width;
    UINT  Height;
} UMESHU_D3DSURFACE_DESC8;

typedef struct UMESHU_D3DVERTEXBUFFER_DESC8 {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  Size;
    DWORD FVF;
} UMESHU_D3DVERTEXBUFFER_DESC8;

typedef struct UMESHU_D3DINDEXBUFFER_DESC8 {
    UINT  Format;
    UINT  Type;
    DWORD Usage;
    UINT  Pool;
    UINT  Size;
} UMESHU_D3DINDEXBUFFER_DESC8;

typedef struct UMESHU_D3DLOCKED_RECT8 {
    INT   Pitch;
    void* pBits;
} UMESHU_D3DLOCKED_RECT8;

typedef struct UMESHU_D3DRECT8 {
    LONG x1;
    LONG y1;
    LONG x2;
    LONG y2;
} UMESHU_D3DRECT8;

typedef struct UMESHU_D3DMATRIX8 {
    FLOAT m[4][4];
} UMESHU_D3DMATRIX8;

typedef struct UMESHU_D3DVIEWPORT8 {
    DWORD X;
    DWORD Y;
    DWORD Width;
    DWORD Height;
    FLOAT MinZ;
    FLOAT MaxZ;
} UMESHU_D3DVIEWPORT8;

typedef struct UMESHU_D3DCOLORVALUE8 {
    FLOAT r;
    FLOAT g;
    FLOAT b;
    FLOAT a;
} UMESHU_D3DCOLORVALUE8;

typedef struct UMESHU_D3DVECTOR8 {
    FLOAT x;
    FLOAT y;
    FLOAT z;
} UMESHU_D3DVECTOR8;

typedef struct UMESHU_D3DMATERIAL8 {
    UMESHU_D3DCOLORVALUE8 Diffuse;
    UMESHU_D3DCOLORVALUE8 Ambient;
    UMESHU_D3DCOLORVALUE8 Specular;
    UMESHU_D3DCOLORVALUE8 Emissive;
    FLOAT                 Power;
} UMESHU_D3DMATERIAL8;

typedef struct UMESHU_D3DLIGHT8 {
    UINT                  Type;
    UMESHU_D3DCOLORVALUE8 Diffuse;
    UMESHU_D3DCOLORVALUE8 Specular;
    UMESHU_D3DCOLORVALUE8 Ambient;
    UMESHU_D3DVECTOR8     Position;
    UMESHU_D3DVECTOR8     Direction;
    FLOAT                 Range;
    FLOAT                 Falloff;
    FLOAT                 Attenuation0;
    FLOAT                 Attenuation1;
    FLOAT                 Attenuation2;
    FLOAT                 Theta;
    FLOAT                 Phi;
} UMESHU_D3DLIGHT8;

typedef struct UMESHU_D3DCLIPSTATUS8 {
    DWORD ClipUnion;
    DWORD ClipIntersection;
} UMESHU_D3DCLIPSTATUS8;

typedef struct UMESHU_D3DRECTPATCH_INFO8 {
    UINT StartVertexOffsetWidth;
    UINT StartVertexOffsetHeight;
    UINT Width;
    UINT Height;
    UINT Stride;
    UINT Basis;
    UINT Order;
} UMESHU_D3DRECTPATCH_INFO8;

typedef struct UMESHU_D3DTRIPATCH_INFO8 {
    UINT StartVertexOffset;
    UINT NumVertices;
    UINT Basis;
    UINT Order;
} UMESHU_D3DTRIPATCH_INFO8;

#if defined(__i386__) || defined(_M_IX86)
#pragma pack(pop)
#endif

/* Compile-time ABI parity checks against DXVK Native on 32-bit x86 & 64-bit ARM64 */
#if defined(__cplusplus)
#  define UMESHU_D3D8_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#  define UMESHU_D3D8_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#  define UMESHU_D3D8_STATIC_ASSERT(cond, msg)
#endif

UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DCAPS8) == 212, "D3DCAPS8 size");
UMESHU_D3D8_STATIC_ASSERT(offsetof(UMESHU_D3DPRESENT_PARAMETERS8, hDeviceWindow) == 24, "D3DPRESENT_PARAMETERS8 hDeviceWindow offset");
#if defined(__i386__) || defined(_M_IX86)
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DLOCKED_RECT8) == 8, "D3DLOCKED_RECT8 x86 size");
UMESHU_D3D8_STATIC_ASSERT(offsetof(UMESHU_D3DLOCKED_RECT8, pBits) == 4, "D3DLOCKED_RECT8 x86 pBits offset");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DPRESENT_PARAMETERS8) == 52, "D3DPRESENT_PARAMETERS8 x86 size");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DDEVICE_CREATION_PARAMETERS8) == 16, "D3DDEVICE_CREATION_PARAMETERS8 x86 size");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DADAPTER_IDENTIFIER8) == 1068, "D3DADAPTER_IDENTIFIER8 x86 size");
#else
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DLOCKED_RECT8) == 16, "D3DLOCKED_RECT8 64-bit size");
UMESHU_D3D8_STATIC_ASSERT(offsetof(UMESHU_D3DLOCKED_RECT8, pBits) == 8, "D3DLOCKED_RECT8 64-bit pBits offset");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DPRESENT_PARAMETERS8) == 56, "D3DPRESENT_PARAMETERS8 64-bit size");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DDEVICE_CREATION_PARAMETERS8) == 24, "D3DDEVICE_CREATION_PARAMETERS8 64-bit size");
UMESHU_D3D8_STATIC_ASSERT(sizeof(UMESHU_D3DADAPTER_IDENTIFIER8) == 1072, "D3DADAPTER_IDENTIFIER8 64-bit size");
#endif

/* Forward declarations for COM interfaces */
typedef struct UmeshuIDirect3D8              UmeshuIDirect3D8;
typedef struct UmeshuIDirect3DDevice8        UmeshuIDirect3DDevice8;
typedef struct UmeshuIDirect3DSwapChain8     UmeshuIDirect3DSwapChain8;
typedef struct UmeshuIDirect3DSurface8       UmeshuIDirect3DSurface8;
typedef struct UmeshuIDirect3DResource8      UmeshuIDirect3DResource8;
typedef struct UmeshuIDirect3DBaseTexture8   UmeshuIDirect3DBaseTexture8;
typedef struct UmeshuIDirect3DTexture8       UmeshuIDirect3DTexture8;
typedef struct UmeshuIDirect3DCubeTexture8   UmeshuIDirect3DCubeTexture8;
typedef struct UmeshuIDirect3DVolumeTexture8 UmeshuIDirect3DVolumeTexture8;
typedef struct UmeshuIDirect3DVolume8        UmeshuIDirect3DVolume8;
typedef struct UmeshuIDirect3DVertexBuffer8  UmeshuIDirect3DVertexBuffer8;
typedef struct UmeshuIDirect3DIndexBuffer8   UmeshuIDirect3DIndexBuffer8;

/* =========================================================================
 * IDirect3D8 (16 methods: slots 0..15)
 * ========================================================================= */
typedef struct UmeshuIDirect3D8Vtbl {
    /* 0..2: IUnknown */
    HRESULT  (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3D8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG    (UMESHU_STDCALL *AddRef)(UmeshuIDirect3D8* self);
    ULONG    (UMESHU_STDCALL *Release)(UmeshuIDirect3D8* self);
    /* 3..15: IDirect3D8 */
    HRESULT  (UMESHU_STDCALL *RegisterSoftwareDevice)(UmeshuIDirect3D8* self, void* pInitializeFunction);
    UINT     (UMESHU_STDCALL *GetAdapterCount)(UmeshuIDirect3D8* self);
    HRESULT  (UMESHU_STDCALL *GetAdapterIdentifier)(UmeshuIDirect3D8* self, UINT Adapter, DWORD Flags, UMESHU_D3DADAPTER_IDENTIFIER8* pIdentifier);
    UINT     (UMESHU_STDCALL *GetAdapterModeCount)(UmeshuIDirect3D8* self, UINT Adapter);
    HRESULT  (UMESHU_STDCALL *EnumAdapterModes)(UmeshuIDirect3D8* self, UINT Adapter, UINT Mode, UMESHU_D3DDISPLAYMODE8* pMode);
    HRESULT  (UMESHU_STDCALL *GetAdapterDisplayMode)(UmeshuIDirect3D8* self, UINT Adapter, UMESHU_D3DDISPLAYMODE8* pMode);
    HRESULT  (UMESHU_STDCALL *CheckDeviceType)(UmeshuIDirect3D8* self, UINT Adapter, UINT CheckType, UINT DisplayFormat, UINT BackBufferFormat, BOOL Windowed);
    HRESULT  (UMESHU_STDCALL *CheckDeviceFormat)(UmeshuIDirect3D8* self, UINT Adapter, UINT DeviceType, UINT AdapterFormat, DWORD Usage, UINT RType, UINT CheckFormat);
    HRESULT  (UMESHU_STDCALL *CheckDeviceMultiSampleType)(UmeshuIDirect3D8* self, UINT Adapter, UINT DeviceType, UINT SurfaceFormat, BOOL Windowed, UINT MultiSampleType);
    HRESULT  (UMESHU_STDCALL *CheckDepthStencilMatch)(UmeshuIDirect3D8* self, UINT Adapter, UINT DeviceType, UINT AdapterFormat, UINT RenderTargetFormat, UINT DepthStencilFormat);
    HRESULT  (UMESHU_STDCALL *GetDeviceCaps)(UmeshuIDirect3D8* self, UINT Adapter, UINT DeviceType, UMESHU_D3DCAPS8* pCaps);
    HMONITOR (UMESHU_STDCALL *GetAdapterMonitor)(UmeshuIDirect3D8* self, UINT Adapter);
    HRESULT  (UMESHU_STDCALL *CreateDevice)(UmeshuIDirect3D8* self, UINT Adapter, UINT DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, UMESHU_D3DPRESENT_PARAMETERS8* pPresentationParameters, UmeshuIDirect3DDevice8** ppReturnedDeviceInterface);
} UmeshuIDirect3D8Vtbl;
struct UmeshuIDirect3D8 { const UmeshuIDirect3D8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DSwapChain8 (5 methods: slots 0..4)
 * ========================================================================= */
typedef struct UmeshuIDirect3DSwapChain8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DSwapChain8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DSwapChain8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DSwapChain8* self);
    /* 3..4: IDirect3DSwapChain8 */
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDirect3DSwapChain8* self, const RECT* pSourceRect, const RECT* pDestRect, HWND hDestWindowOverride, const RGNDATA* pDirtyRegion);
    HRESULT (UMESHU_STDCALL *GetBackBuffer)(UmeshuIDirect3DSwapChain8* self, UINT BackBuffer, UINT Type, UmeshuIDirect3DSurface8** ppBackBuffer);
} UmeshuIDirect3DSwapChain8Vtbl;
struct UmeshuIDirect3DSwapChain8 { const UmeshuIDirect3DSwapChain8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DSurface8 (11 methods: slots 0..10)
 * NOTE: In Direct3D 8, IDirect3DSurface8 inherits IUnknown directly (NOT IDirect3DResource8).
 * ========================================================================= */
typedef struct UmeshuIDirect3DSurface8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DSurface8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DSurface8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DSurface8* self);
    /* 3..10: IDirect3DSurface8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DSurface8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DSurface8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DSurface8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DSurface8* self, UmeshuRefIID refguid);
    HRESULT (UMESHU_STDCALL *GetContainer)(UmeshuIDirect3DSurface8* self, UmeshuRefIID riid, void** ppContainer);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DSurface8* self, UMESHU_D3DSURFACE_DESC8* pDesc);
    HRESULT (UMESHU_STDCALL *LockRect)(UmeshuIDirect3DSurface8* self, UMESHU_D3DLOCKED_RECT8* pLockedRect, const RECT* pRect, DWORD Flags);
    HRESULT (UMESHU_STDCALL *UnlockRect)(UmeshuIDirect3DSurface8* self);
} UmeshuIDirect3DSurface8Vtbl;
struct UmeshuIDirect3DSurface8 { const UmeshuIDirect3DSurface8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DResource8 (11 methods: slots 0..10)
 * ========================================================================= */
typedef struct UmeshuIDirect3DResource8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DResource8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DResource8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DResource8* self);
    /* 3..10: IDirect3DResource8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DResource8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DResource8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DResource8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DResource8* self, UmeshuRefIID refguid);
    DWORD   (UMESHU_STDCALL *SetPriority)(UmeshuIDirect3DResource8* self, DWORD PriorityNew);
    DWORD   (UMESHU_STDCALL *GetPriority)(UmeshuIDirect3DResource8* self);
    void    (UMESHU_STDCALL *PreLoad)(UmeshuIDirect3DResource8* self);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DResource8* self);
} UmeshuIDirect3DResource8Vtbl;
struct UmeshuIDirect3DResource8 { const UmeshuIDirect3DResource8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DBaseTexture8 (14 methods: slots 0..13)
 * ========================================================================= */
typedef struct UmeshuIDirect3DBaseTexture8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DBaseTexture8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DBaseTexture8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DBaseTexture8* self);
    /* 3..10: IDirect3DResource8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DBaseTexture8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DBaseTexture8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DBaseTexture8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DBaseTexture8* self, UmeshuRefIID refguid);
    DWORD   (UMESHU_STDCALL *SetPriority)(UmeshuIDirect3DBaseTexture8* self, DWORD PriorityNew);
    DWORD   (UMESHU_STDCALL *GetPriority)(UmeshuIDirect3DBaseTexture8* self);
    void    (UMESHU_STDCALL *PreLoad)(UmeshuIDirect3DBaseTexture8* self);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DBaseTexture8* self);
    /* 11..13: IDirect3DBaseTexture8 */
    DWORD   (UMESHU_STDCALL *SetLOD)(UmeshuIDirect3DBaseTexture8* self, DWORD LODNew);
    DWORD   (UMESHU_STDCALL *GetLOD)(UmeshuIDirect3DBaseTexture8* self);
    DWORD   (UMESHU_STDCALL *GetLevelCount)(UmeshuIDirect3DBaseTexture8* self);
} UmeshuIDirect3DBaseTexture8Vtbl;
struct UmeshuIDirect3DBaseTexture8 { const UmeshuIDirect3DBaseTexture8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DTexture8 (19 methods: slots 0..18)
 * ========================================================================= */
typedef struct UmeshuIDirect3DTexture8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DTexture8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DTexture8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DTexture8* self);
    /* 3..10: IDirect3DResource8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DTexture8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DTexture8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DTexture8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DTexture8* self, UmeshuRefIID refguid);
    DWORD   (UMESHU_STDCALL *SetPriority)(UmeshuIDirect3DTexture8* self, DWORD PriorityNew);
    DWORD   (UMESHU_STDCALL *GetPriority)(UmeshuIDirect3DTexture8* self);
    void    (UMESHU_STDCALL *PreLoad)(UmeshuIDirect3DTexture8* self);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DTexture8* self);
    /* 11..13: IDirect3DBaseTexture8 */
    DWORD   (UMESHU_STDCALL *SetLOD)(UmeshuIDirect3DTexture8* self, DWORD LODNew);
    DWORD   (UMESHU_STDCALL *GetLOD)(UmeshuIDirect3DTexture8* self);
    DWORD   (UMESHU_STDCALL *GetLevelCount)(UmeshuIDirect3DTexture8* self);
    /* 14..18: IDirect3DTexture8 */
    HRESULT (UMESHU_STDCALL *GetLevelDesc)(UmeshuIDirect3DTexture8* self, UINT Level, UMESHU_D3DSURFACE_DESC8* pDesc);
    HRESULT (UMESHU_STDCALL *GetSurfaceLevel)(UmeshuIDirect3DTexture8* self, UINT Level, UmeshuIDirect3DSurface8** ppSurfaceLevel);
    HRESULT (UMESHU_STDCALL *LockRect)(UmeshuIDirect3DTexture8* self, UINT Level, UMESHU_D3DLOCKED_RECT8* pLockedRect, const RECT* pRect, DWORD Flags);
    HRESULT (UMESHU_STDCALL *UnlockRect)(UmeshuIDirect3DTexture8* self, UINT Level);
    HRESULT (UMESHU_STDCALL *AddDirtyRect)(UmeshuIDirect3DTexture8* self, const RECT* pDirtyRect);
} UmeshuIDirect3DTexture8Vtbl;
struct UmeshuIDirect3DTexture8 { const UmeshuIDirect3DTexture8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DVertexBuffer8 (14 methods: slots 0..13)
 * ========================================================================= */
typedef struct UmeshuIDirect3DVertexBuffer8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DVertexBuffer8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DVertexBuffer8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DVertexBuffer8* self);
    /* 3..10: IDirect3DResource8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DVertexBuffer8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DVertexBuffer8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DVertexBuffer8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DVertexBuffer8* self, UmeshuRefIID refguid);
    DWORD   (UMESHU_STDCALL *SetPriority)(UmeshuIDirect3DVertexBuffer8* self, DWORD PriorityNew);
    DWORD   (UMESHU_STDCALL *GetPriority)(UmeshuIDirect3DVertexBuffer8* self);
    void    (UMESHU_STDCALL *PreLoad)(UmeshuIDirect3DVertexBuffer8* self);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DVertexBuffer8* self);
    /* 11..13: IDirect3DVertexBuffer8 */
    HRESULT (UMESHU_STDCALL *Lock)(UmeshuIDirect3DVertexBuffer8* self, UINT OffsetToLock, UINT SizeToLock, BYTE** ppbData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *Unlock)(UmeshuIDirect3DVertexBuffer8* self);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DVertexBuffer8* self, UMESHU_D3DVERTEXBUFFER_DESC8* pDesc);
} UmeshuIDirect3DVertexBuffer8Vtbl;
struct UmeshuIDirect3DVertexBuffer8 { const UmeshuIDirect3DVertexBuffer8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DIndexBuffer8 (14 methods: slots 0..13)
 * ========================================================================= */
typedef struct UmeshuIDirect3DIndexBuffer8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DIndexBuffer8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DIndexBuffer8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DIndexBuffer8* self);
    /* 3..10: IDirect3DResource8 */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDirect3DIndexBuffer8* self, UmeshuIDirect3DDevice8** ppDevice);
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuIDirect3DIndexBuffer8* self, UmeshuRefIID refguid, const void* pData, DWORD SizeOfData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuIDirect3DIndexBuffer8* self, UmeshuRefIID refguid, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *FreePrivateData)(UmeshuIDirect3DIndexBuffer8* self, UmeshuRefIID refguid);
    DWORD   (UMESHU_STDCALL *SetPriority)(UmeshuIDirect3DIndexBuffer8* self, DWORD PriorityNew);
    DWORD   (UMESHU_STDCALL *GetPriority)(UmeshuIDirect3DIndexBuffer8* self);
    void    (UMESHU_STDCALL *PreLoad)(UmeshuIDirect3DIndexBuffer8* self);
    UINT    (UMESHU_STDCALL *GetType)(UmeshuIDirect3DIndexBuffer8* self);
    /* 11..13: IDirect3DIndexBuffer8 */
    HRESULT (UMESHU_STDCALL *Lock)(UmeshuIDirect3DIndexBuffer8* self, UINT OffsetToLock, UINT SizeToLock, BYTE** ppbData, DWORD Flags);
    HRESULT (UMESHU_STDCALL *Unlock)(UmeshuIDirect3DIndexBuffer8* self);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDirect3DIndexBuffer8* self, UMESHU_D3DINDEXBUFFER_DESC8* pDesc);
} UmeshuIDirect3DIndexBuffer8Vtbl;
struct UmeshuIDirect3DIndexBuffer8 { const UmeshuIDirect3DIndexBuffer8Vtbl* lpVtbl; };

/* =========================================================================
 * IDirect3DDevice8 (97 methods: slots 0..96)
 * Verified slot-for-slot against upstream/src/wine/include/d3d8.h.
 * ========================================================================= */
typedef struct UmeshuIDirect3DDevice8Vtbl {
    /* 0..2: IUnknown */
    HRESULT (UMESHU_STDCALL *QueryInterface)(UmeshuIDirect3DDevice8* self, UmeshuRefIID riid, void** ppvObject);
    ULONG   (UMESHU_STDCALL *AddRef)(UmeshuIDirect3DDevice8* self);
    ULONG   (UMESHU_STDCALL *Release)(UmeshuIDirect3DDevice8* self);
    /* 3..19: Device management, cursor, swapchain, gamma */
    HRESULT (UMESHU_STDCALL *TestCooperativeLevel)(UmeshuIDirect3DDevice8* self);
    UINT    (UMESHU_STDCALL *GetAvailableTextureMem)(UmeshuIDirect3DDevice8* self);
    HRESULT (UMESHU_STDCALL *ResourceManagerDiscardBytes)(UmeshuIDirect3DDevice8* self, DWORD Bytes);
    HRESULT (UMESHU_STDCALL *GetDirect3D)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3D8** ppD3D8);
    HRESULT (UMESHU_STDCALL *GetDeviceCaps)(UmeshuIDirect3DDevice8* self, UMESHU_D3DCAPS8* pCaps);
    HRESULT (UMESHU_STDCALL *GetDisplayMode)(UmeshuIDirect3DDevice8* self, UMESHU_D3DDISPLAYMODE8* pMode);
    HRESULT (UMESHU_STDCALL *GetCreationParameters)(UmeshuIDirect3DDevice8* self, UMESHU_D3DDEVICE_CREATION_PARAMETERS8* pParameters);
    HRESULT (UMESHU_STDCALL *SetCursorProperties)(UmeshuIDirect3DDevice8* self, UINT XHotSpot, UINT YHotSpot, UmeshuIDirect3DSurface8* pCursorBitmap);
    void    (UMESHU_STDCALL *SetCursorPosition)(UmeshuIDirect3DDevice8* self, UINT XScreenSpace, UINT YScreenSpace, DWORD Flags);
    BOOL    (UMESHU_STDCALL *ShowCursor)(UmeshuIDirect3DDevice8* self, BOOL bShow);
    HRESULT (UMESHU_STDCALL *CreateAdditionalSwapChain)(UmeshuIDirect3DDevice8* self, UMESHU_D3DPRESENT_PARAMETERS8* pPresentationParameters, UmeshuIDirect3DSwapChain8** pSwapChain);
    HRESULT (UMESHU_STDCALL *Reset)(UmeshuIDirect3DDevice8* self, UMESHU_D3DPRESENT_PARAMETERS8* pPresentationParameters);
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDirect3DDevice8* self, const RECT* pSourceRect, const RECT* pDestRect, HWND hDestWindowOverride, const RGNDATA* pDirtyRegion);
    HRESULT (UMESHU_STDCALL *GetBackBuffer)(UmeshuIDirect3DDevice8* self, UINT BackBuffer, UINT Type, UmeshuIDirect3DSurface8** ppBackBuffer);
    HRESULT (UMESHU_STDCALL *GetRasterStatus)(UmeshuIDirect3DDevice8* self, UMESHU_D3DRASTER_STATUS8* pRasterStatus);
    void    (UMESHU_STDCALL *SetGammaRamp)(UmeshuIDirect3DDevice8* self, DWORD Flags, const UMESHU_D3DGAMMARAMP8* pRamp);
    void    (UMESHU_STDCALL *GetGammaRamp)(UmeshuIDirect3DDevice8* self, UMESHU_D3DGAMMARAMP8* pRamp);
    /* 20..33: Resource creation, surface transfer, render targets */
    HRESULT (UMESHU_STDCALL *CreateTexture)(UmeshuIDirect3DDevice8* self, UINT Width, UINT Height, UINT Levels, DWORD Usage, UINT Format, UINT Pool, UmeshuIDirect3DTexture8** ppTexture);
    HRESULT (UMESHU_STDCALL *CreateVolumeTexture)(UmeshuIDirect3DDevice8* self, UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, UINT Format, UINT Pool, UmeshuIDirect3DVolumeTexture8** ppVolumeTexture);
    HRESULT (UMESHU_STDCALL *CreateCubeTexture)(UmeshuIDirect3DDevice8* self, UINT EdgeLength, UINT Levels, DWORD Usage, UINT Format, UINT Pool, UmeshuIDirect3DCubeTexture8** ppCubeTexture);
    HRESULT (UMESHU_STDCALL *CreateVertexBuffer)(UmeshuIDirect3DDevice8* self, UINT Length, DWORD Usage, DWORD FVF, UINT Pool, UmeshuIDirect3DVertexBuffer8** ppVertexBuffer);
    HRESULT (UMESHU_STDCALL *CreateIndexBuffer)(UmeshuIDirect3DDevice8* self, UINT Length, DWORD Usage, UINT Format, UINT Pool, UmeshuIDirect3DIndexBuffer8** ppIndexBuffer);
    HRESULT (UMESHU_STDCALL *CreateRenderTarget)(UmeshuIDirect3DDevice8* self, UINT Width, UINT Height, UINT Format, UINT MultiSample, BOOL Lockable, UmeshuIDirect3DSurface8** ppSurface);
    HRESULT (UMESHU_STDCALL *CreateDepthStencilSurface)(UmeshuIDirect3DDevice8* self, UINT Width, UINT Height, UINT Format, UINT MultiSample, UmeshuIDirect3DSurface8** ppSurface);
    HRESULT (UMESHU_STDCALL *CreateImageSurface)(UmeshuIDirect3DDevice8* self, UINT Width, UINT Height, UINT Format, UmeshuIDirect3DSurface8** ppSurface);
    HRESULT (UMESHU_STDCALL *CopyRects)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DSurface8* pSourceSurface, const RECT* pSourceRectsArray, UINT cRects, UmeshuIDirect3DSurface8* pDestinationSurface, const POINT* pDestPointsArray);
    HRESULT (UMESHU_STDCALL *UpdateTexture)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DBaseTexture8* pSourceTexture, UmeshuIDirect3DBaseTexture8* pDestinationTexture);
    HRESULT (UMESHU_STDCALL *GetFrontBuffer)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DSurface8* pDestSurface);
    HRESULT (UMESHU_STDCALL *SetRenderTarget)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DSurface8* pRenderTarget, UmeshuIDirect3DSurface8* pNewZStencil);
    HRESULT (UMESHU_STDCALL *GetRenderTarget)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DSurface8** ppRenderTarget);
    HRESULT (UMESHU_STDCALL *GetDepthStencilSurface)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DSurface8** ppZStencilSurface);
    /* 34..51: Scene, clear, transforms, viewport, material, lights, clip planes, render states */
    HRESULT (UMESHU_STDCALL *BeginScene)(UmeshuIDirect3DDevice8* self);
    HRESULT (UMESHU_STDCALL *EndScene)(UmeshuIDirect3DDevice8* self);
    HRESULT (UMESHU_STDCALL *Clear)(UmeshuIDirect3DDevice8* self, DWORD Count, const UMESHU_D3DRECT8* pRects, DWORD Flags, UMESHU_D3DCOLOR8 Color, FLOAT Z, DWORD Stencil);
    HRESULT (UMESHU_STDCALL *SetTransform)(UmeshuIDirect3DDevice8* self, UINT State, const UMESHU_D3DMATRIX8* pMatrix);
    HRESULT (UMESHU_STDCALL *GetTransform)(UmeshuIDirect3DDevice8* self, UINT State, UMESHU_D3DMATRIX8* pMatrix);
    HRESULT (UMESHU_STDCALL *MultiplyTransform)(UmeshuIDirect3DDevice8* self, UINT State, const UMESHU_D3DMATRIX8* pMatrix);
    HRESULT (UMESHU_STDCALL *SetViewport)(UmeshuIDirect3DDevice8* self, const UMESHU_D3DVIEWPORT8* pViewport);
    HRESULT (UMESHU_STDCALL *GetViewport)(UmeshuIDirect3DDevice8* self, UMESHU_D3DVIEWPORT8* pViewport);
    HRESULT (UMESHU_STDCALL *SetMaterial)(UmeshuIDirect3DDevice8* self, const UMESHU_D3DMATERIAL8* pMaterial);
    HRESULT (UMESHU_STDCALL *GetMaterial)(UmeshuIDirect3DDevice8* self, UMESHU_D3DMATERIAL8* pMaterial);
    HRESULT (UMESHU_STDCALL *SetLight)(UmeshuIDirect3DDevice8* self, DWORD Index, const UMESHU_D3DLIGHT8* pLight);
    HRESULT (UMESHU_STDCALL *GetLight)(UmeshuIDirect3DDevice8* self, DWORD Index, UMESHU_D3DLIGHT8* pLight);
    HRESULT (UMESHU_STDCALL *LightEnable)(UmeshuIDirect3DDevice8* self, DWORD Index, BOOL Enable);
    HRESULT (UMESHU_STDCALL *GetLightEnable)(UmeshuIDirect3DDevice8* self, DWORD Index, BOOL* pEnable);
    HRESULT (UMESHU_STDCALL *SetClipPlane)(UmeshuIDirect3DDevice8* self, DWORD Index, const FLOAT* pPlane);
    HRESULT (UMESHU_STDCALL *GetClipPlane)(UmeshuIDirect3DDevice8* self, DWORD Index, FLOAT* pPlane);
    HRESULT (UMESHU_STDCALL *SetRenderState)(UmeshuIDirect3DDevice8* self, UINT State, DWORD Value);
    HRESULT (UMESHU_STDCALL *GetRenderState)(UmeshuIDirect3DDevice8* self, UINT State, DWORD* pValue);
    /* 52..57: State blocks (DWORD token based in D3D8) */
    HRESULT (UMESHU_STDCALL *BeginStateBlock)(UmeshuIDirect3DDevice8* self);
    HRESULT (UMESHU_STDCALL *EndStateBlock)(UmeshuIDirect3DDevice8* self, DWORD* pToken);
    HRESULT (UMESHU_STDCALL *ApplyStateBlock)(UmeshuIDirect3DDevice8* self, DWORD Token);
    HRESULT (UMESHU_STDCALL *CaptureStateBlock)(UmeshuIDirect3DDevice8* self, DWORD Token);
    HRESULT (UMESHU_STDCALL *DeleteStateBlock)(UmeshuIDirect3DDevice8* self, DWORD Token);
    HRESULT (UMESHU_STDCALL *CreateStateBlock)(UmeshuIDirect3DDevice8* self, UINT Type, DWORD* pToken);
    /* 58..69: Clip status, textures, texture stages, validation, palettes */
    HRESULT (UMESHU_STDCALL *SetClipStatus)(UmeshuIDirect3DDevice8* self, const UMESHU_D3DCLIPSTATUS8* pClipStatus);
    HRESULT (UMESHU_STDCALL *GetClipStatus)(UmeshuIDirect3DDevice8* self, UMESHU_D3DCLIPSTATUS8* pClipStatus);
    HRESULT (UMESHU_STDCALL *GetTexture)(UmeshuIDirect3DDevice8* self, DWORD Stage, UmeshuIDirect3DBaseTexture8** ppTexture);
    HRESULT (UMESHU_STDCALL *SetTexture)(UmeshuIDirect3DDevice8* self, DWORD Stage, UmeshuIDirect3DBaseTexture8* pTexture);
    HRESULT (UMESHU_STDCALL *GetTextureStageState)(UmeshuIDirect3DDevice8* self, DWORD Stage, UINT Type, DWORD* pValue);
    HRESULT (UMESHU_STDCALL *SetTextureStageState)(UmeshuIDirect3DDevice8* self, DWORD Stage, UINT Type, DWORD Value);
    HRESULT (UMESHU_STDCALL *ValidateDevice)(UmeshuIDirect3DDevice8* self, DWORD* pNumPasses);
    HRESULT (UMESHU_STDCALL *GetInfo)(UmeshuIDirect3DDevice8* self, DWORD DevInfoID, void* pDevInfoStruct, DWORD DevInfoStructSize);
    HRESULT (UMESHU_STDCALL *SetPaletteEntries)(UmeshuIDirect3DDevice8* self, UINT PaletteNumber, const PALETTEENTRY* pEntries);
    HRESULT (UMESHU_STDCALL *GetPaletteEntries)(UmeshuIDirect3DDevice8* self, UINT PaletteNumber, PALETTEENTRY* pEntries);
    HRESULT (UMESHU_STDCALL *SetCurrentTexturePalette)(UmeshuIDirect3DDevice8* self, UINT PaletteNumber);
    HRESULT (UMESHU_STDCALL *GetCurrentTexturePalette)(UmeshuIDirect3DDevice8* self, UINT* PaletteNumber);
    /* 70..74: Draw calls & vertex processing */
    HRESULT (UMESHU_STDCALL *DrawPrimitive)(UmeshuIDirect3DDevice8* self, UINT PrimitiveType, UINT StartVertex, UINT PrimitiveCount);
    HRESULT (UMESHU_STDCALL *DrawIndexedPrimitive)(UmeshuIDirect3DDevice8* self, UINT PrimitiveType, UINT MinVertexIndex, UINT NumVertices, UINT StartIndex, UINT PrimitiveCount);
    HRESULT (UMESHU_STDCALL *DrawPrimitiveUP)(UmeshuIDirect3DDevice8* self, UINT PrimitiveType, UINT PrimitiveCount, const void* pVertexStreamZeroData, UINT VertexStreamZeroStride);
    HRESULT (UMESHU_STDCALL *DrawIndexedPrimitiveUP)(UmeshuIDirect3DDevice8* self, UINT PrimitiveType, UINT MinVertexIndex, UINT NumVertices, UINT PrimitiveCount, const void* pIndexData, UINT IndexDataFormat, const void* pVertexStreamZeroData, UINT VertexStreamZeroStride);
    HRESULT (UMESHU_STDCALL *ProcessVertices)(UmeshuIDirect3DDevice8* self, UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, UmeshuIDirect3DVertexBuffer8* pDestBuffer, DWORD Flags);
    /* 75..82: Vertex shaders (DWORD handles / FVF in D3D8) */
    HRESULT (UMESHU_STDCALL *CreateVertexShader)(UmeshuIDirect3DDevice8* self, const DWORD* pDeclaration, const DWORD* pFunction, DWORD* pHandle, DWORD Usage);
    HRESULT (UMESHU_STDCALL *SetVertexShader)(UmeshuIDirect3DDevice8* self, DWORD Handle);
    HRESULT (UMESHU_STDCALL *GetVertexShader)(UmeshuIDirect3DDevice8* self, DWORD* pHandle);
    HRESULT (UMESHU_STDCALL *DeleteVertexShader)(UmeshuIDirect3DDevice8* self, DWORD Handle);
    HRESULT (UMESHU_STDCALL *SetVertexShaderConstant)(UmeshuIDirect3DDevice8* self, DWORD Register, const void* pConstantData, DWORD ConstantCount);
    HRESULT (UMESHU_STDCALL *GetVertexShaderConstant)(UmeshuIDirect3DDevice8* self, DWORD Register, void* pConstantData, DWORD ConstantCount);
    HRESULT (UMESHU_STDCALL *GetVertexShaderDeclaration)(UmeshuIDirect3DDevice8* self, DWORD Handle, void* pData, DWORD* pSizeOfData);
    HRESULT (UMESHU_STDCALL *GetVertexShaderFunction)(UmeshuIDirect3DDevice8* self, DWORD Handle, void* pData, DWORD* pSizeOfData);
    /* 83..86: Streams & indices */
    HRESULT (UMESHU_STDCALL *SetStreamSource)(UmeshuIDirect3DDevice8* self, UINT StreamNumber, UmeshuIDirect3DVertexBuffer8* pStreamData, UINT Stride);
    HRESULT (UMESHU_STDCALL *GetStreamSource)(UmeshuIDirect3DDevice8* self, UINT StreamNumber, UmeshuIDirect3DVertexBuffer8** ppStreamData, UINT* pStride);
    HRESULT (UMESHU_STDCALL *SetIndices)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DIndexBuffer8* pIndexData, UINT BaseVertexIndex);
    HRESULT (UMESHU_STDCALL *GetIndices)(UmeshuIDirect3DDevice8* self, UmeshuIDirect3DIndexBuffer8** ppIndexData, UINT* pBaseVertexIndex);
    /* 87..93: Pixel shaders (DWORD handles in D3D8) */
    HRESULT (UMESHU_STDCALL *CreatePixelShader)(UmeshuIDirect3DDevice8* self, const DWORD* pFunction, DWORD* pHandle);
    HRESULT (UMESHU_STDCALL *SetPixelShader)(UmeshuIDirect3DDevice8* self, DWORD Handle);
    HRESULT (UMESHU_STDCALL *GetPixelShader)(UmeshuIDirect3DDevice8* self, DWORD* pHandle);
    HRESULT (UMESHU_STDCALL *DeletePixelShader)(UmeshuIDirect3DDevice8* self, DWORD Handle);
    HRESULT (UMESHU_STDCALL *SetPixelShaderConstant)(UmeshuIDirect3DDevice8* self, DWORD Register, const void* pConstantData, DWORD ConstantCount);
    HRESULT (UMESHU_STDCALL *GetPixelShaderConstant)(UmeshuIDirect3DDevice8* self, DWORD Register, void* pConstantData, DWORD ConstantCount);
    HRESULT (UMESHU_STDCALL *GetPixelShaderFunction)(UmeshuIDirect3DDevice8* self, DWORD Handle, void* pData, DWORD* pSizeOfData);
    /* 94..96: Higher-order patches */
    HRESULT (UMESHU_STDCALL *DrawRectPatch)(UmeshuIDirect3DDevice8* self, UINT Handle, const FLOAT* pNumSegs, const UMESHU_D3DRECTPATCH_INFO8* pRectPatchInfo);
    HRESULT (UMESHU_STDCALL *DrawTriPatch)(UmeshuIDirect3DDevice8* self, UINT Handle, const FLOAT* pNumSegs, const UMESHU_D3DTRIPATCH_INFO8* pTriPatchInfo);
    HRESULT (UMESHU_STDCALL *DeletePatch)(UmeshuIDirect3DDevice8* self, UINT Handle);
} UmeshuIDirect3DDevice8Vtbl;
struct UmeshuIDirect3DDevice8 { const UmeshuIDirect3DDevice8Vtbl* lpVtbl; };

/* Public d3d8.dll exports */
UMESHU_DLL_EXPORT UmeshuIDirect3D8* UMESHU_STDCALL Direct3DCreate8(UINT SDKVersion);
UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL ValidatePixelShader(const DWORD* pPixelShader, const UMESHU_D3DCAPS8* pCaps, BOOL ErrorReturn, char** pErrorString);
UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL ValidateVertexShader(const DWORD* pVertexShader, const DWORD* pVertexDecl, const UMESHU_D3DCAPS8* pCaps, BOOL ErrorReturn, char** pErrorString);
UMESHU_DLL_EXPORT void UMESHU_STDCALL DebugSetMute(void);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXVK_D3D8_DEFS_H */
