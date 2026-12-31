#ifndef UMESHU_DXMT_D3D11_DEFS_H
#define UMESHU_DXMT_D3D11_DEFS_H

/*
 * Self-contained Windows-ABI-exact COM, DXGI, and D3D11 definitions for the
 * x86 PE proxy DLLs and host-side E2E verification harness.
 *
 * Vtable slot ordering and IIDs match Windows SDK / Wine dxgi.idl & d3d11.idl.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  define UMESHU_STDCALL __stdcall
/* On Win32, DLL exports are declared explicitly in each proxy's .def file so
 * llvm-mingw does not reject dllexport added on redeclarations under -Werror. */
#  define UMESHU_DLL_EXPORT
typedef const GUID* UmeshuRefIID;
#else
#  define UMESHU_STDCALL
#  define UMESHU_DLL_EXPORT __attribute__((visibility("default")))
typedef int32_t  HRESULT;
typedef uint32_t ULONG;
typedef uint32_t UINT;
typedef int32_t  INT;
typedef int32_t  LONG;
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef uint8_t  BYTE;
typedef uint8_t  UINT8;
typedef uint16_t WCHAR;
typedef int32_t  BOOL;
typedef float    FLOAT;
typedef size_t   SIZE_T;
typedef void*    HWND;
typedef void*    HDC;
typedef void*    HMODULE;
typedef void*    HMONITOR;
typedef void*    HANDLE;
typedef const char* LPCSTR;
typedef struct UmeshuLuid {
    DWORD LowPart;
    LONG  HighPart;
} LUID;
typedef struct UmeshuRect {
    LONG left;
    LONG top;
    LONG right;
    LONG bottom;
} RECT;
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

typedef struct UmeshuGuid {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} GUID;
typedef const GUID* UmeshuRefIID;
#  define TRUE  1
#  define FALSE 0
#  ifndef S_OK
#    define S_OK                 ((HRESULT)0x00000000)
#    define S_FALSE              ((HRESULT)0x00000001)
#    define E_NOTIMPL            ((HRESULT)0x80004001)
#    define E_NOINTERFACE        ((HRESULT)0x80004002)
#    define E_POINTER            ((HRESULT)0x80004003)
#    define E_FAIL               ((HRESULT)0x80004005)
#    define E_OUTOFMEMORY        ((HRESULT)0x8007000E)
#    define E_INVALIDARG         ((HRESULT)0x80070057)
#  endif
#  define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#  define FAILED(hr)    (((HRESULT)(hr)) < 0)
#endif

#ifndef DXGI_ERROR_NOT_FOUND
#  define DXGI_ERROR_INVALID_CALL            ((HRESULT)0x887A0001)
#  define DXGI_ERROR_NOT_FOUND               ((HRESULT)0x887A0002)
#  define DXGI_ERROR_MORE_DATA               ((HRESULT)0x887A0003)
#  define DXGI_ERROR_UNSUPPORTED             ((HRESULT)0x887A0004)
#  define DXGI_ERROR_WAS_STILL_DRAWING       ((HRESULT)0x887A000A)
#  define DXGI_ERROR_ALREADY_EXISTS          ((HRESULT)0x887A0036)
#endif

/* Exact COM IIDs */
static const GUID UMESHU_IID_IDXGISurface           = {0xcafcb56c,0x6ac3,0x4889,{0xbf,0x47,0x9e,0x23,0xbb,0xd2,0x60,0xec}};
static const GUID UMESHU_IID_IDXGISurface1          = {0x4ae63092,0x6327,0x4c1b,{0x80,0xae,0xbf,0xe1,0x2e,0xa3,0x2b,0x86}};
static const GUID UMESHU_IID_ID3D11Device1         = {0xa04bfb29,0x08ef,0x43d6,{0xa4,0x9c,0xa9,0xbd,0xbd,0xcb,0xe6,0x86}};
static const GUID UMESHU_IID_ID3D11DeviceContext1  = {0xbb2c6faa,0xb5fb,0x4082,{0x8e,0x6b,0x38,0x8b,0x8c,0xfa,0x90,0xe1}};
static const GUID UMESHU_IID_ID3DDeviceContextState = {0x5c1e0d8a,0x7c23,0x48f9,{0x8c,0x59,0xa9,0x29,0x58,0xce,0xff,0x11}};
static const GUID UMESHU_IID_IUnknown               = {0x00000000,0x0000,0x0000,{0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID UMESHU_IID_IDXGIObject            = {0xaec22fb8,0x76f3,0x4639,{0x9b,0xe0,0x28,0xeb,0x43,0xa6,0x7a,0x2e}};
static const GUID UMESHU_IID_IDXGIDeviceSubObject   = {0x3d3e0379,0xf9de,0x4d58,{0xbb,0x6c,0x18,0xd6,0x29,0x92,0xf1,0xa6}};
static const GUID UMESHU_IID_IDXGIResource          = {0x035f3ab4,0x482e,0x4e50,{0xb4,0x1f,0x8a,0x7f,0x8b,0xd8,0x96,0x0b}};
static const GUID UMESHU_IID_IDXGIOutput            = {0xae02eedb,0xc735,0x4690,{0x8d,0x52,0x5a,0x8d,0xc2,0x02,0x13,0xaa}};
static const GUID UMESHU_IID_IDXGIAdapter           = {0x2411e7e1,0x12ac,0x4ccf,{0xbd,0x14,0x97,0x98,0xe8,0x53,0x4d,0xc0}};
static const GUID UMESHU_IID_IDXGIAdapter1          = {0x29038f61,0x3839,0x4626,{0x91,0xfd,0x08,0x68,0x79,0x01,0x1a,0x05}};
static const GUID UMESHU_IID_IDXGISwapChain         = {0x310d36a0,0xd2e7,0x4c0a,{0xaa,0x04,0x6a,0x9d,0x23,0xb8,0x88,0x6a}};
static const GUID UMESHU_IID_IDXGISwapChain1        = {0x790a45f7,0x0d42,0x4876,{0x98,0x3a,0x0a,0x55,0xcf,0xe6,0xf4,0xaa}};
static const GUID UMESHU_IID_IDXGIFactory           = {0x7b7166ec,0x21c7,0x44ae,{0xb2,0x1a,0xc9,0xae,0x32,0x1a,0xe3,0x69}};
static const GUID UMESHU_IID_IDXGIFactory1          = {0x770aae78,0xf26f,0x4dba,{0xa8,0x29,0x25,0x3c,0x83,0xd1,0xb3,0x87}};
static const GUID UMESHU_IID_IDXGIFactory2          = {0x50c83a1c,0xe072,0x4c48,{0x87,0xb0,0x36,0x30,0xfa,0x36,0xa6,0xd0}};
static const GUID UMESHU_IID_IDXGIDevice            = {0x54ec77fa,0x1377,0x44e6,{0x8c,0x32,0x88,0xfd,0x5f,0x44,0xc8,0x4c}};
static const GUID UMESHU_IID_IDXGIDevice1           = {0x77db970f,0x6276,0x48ba,{0xba,0x28,0x07,0x01,0x43,0xb4,0x39,0x2c}};
static const GUID UMESHU_IID_ID3D11DeviceChild      = {0x1841e5c8,0x16b0,0x489b,{0xbc,0xc8,0x44,0xcf,0xb0,0xd5,0xde,0xae}};
static const GUID UMESHU_IID_ID3D11Resource         = {0xdc8e63f3,0xd12b,0x4952,{0xb4,0x7b,0x5e,0x45,0x02,0x6a,0x86,0x2d}};
static const GUID UMESHU_IID_ID3D11Buffer           = {0x48570b85,0xd1ee,0x4fcd,{0xa2,0x50,0xeb,0x35,0x07,0x22,0xb0,0x37}};
static const GUID UMESHU_IID_ID3D11Texture1D        = {0xf8fb5c27,0xc6b3,0x4f75,{0xa4,0xc8,0x43,0x9a,0xf2,0xef,0x56,0x4c}};
static const GUID UMESHU_IID_ID3D11Texture2D        = {0x6f15aaf2,0xd208,0x4e89,{0x9a,0xb4,0x48,0x95,0x35,0xd3,0x4f,0x9c}};
static const GUID UMESHU_IID_ID3D11Texture3D        = {0x037e866e,0xf56d,0x4357,{0xa8,0xaf,0x9d,0xab,0xbe,0x6e,0x25,0x0e}};
static const GUID UMESHU_IID_ID3D11View             = {0x839d1216,0xbb2e,0x412b,{0xb7,0xf4,0xa9,0xdb,0xeb,0xe0,0x8e,0xd1}};
static const GUID UMESHU_IID_ID3D11RenderTargetView = {0xdfdba067,0x0b8d,0x4865,{0x87,0x5b,0xd7,0xb4,0x51,0x6c,0xc1,0x64}};
static const GUID UMESHU_IID_ID3D11DepthStencilView = {0x9fdac92a,0x1876,0x48c3,{0xaf,0xad,0x25,0xb9,0x4f,0x84,0xa9,0xb6}};
static const GUID UMESHU_IID_ID3D11ShaderResourceView = {0xb0e06fe0,0x8192,0x4e1a,{0xb1,0xca,0x36,0xd7,0x41,0x47,0x10,0xb2}};
static const GUID UMESHU_IID_ID3D11UnorderedAccessView = {0x28acf509,0x7f5c,0x48f6,{0x86,0x11,0xf3,0x16,0x01,0x0a,0x63,0x80}};
static const GUID UMESHU_IID_ID3D11VertexShader     = {0x3b301d64,0xd678,0x4289,{0x88,0x97,0x22,0xf8,0x92,0x8b,0x72,0xf3}};
static const GUID UMESHU_IID_ID3D11GeometryShader   = {0x38325b96,0xeffb,0x4022,{0xba,0x02,0x2e,0x79,0x5b,0x70,0x27,0x5c}};
static const GUID UMESHU_IID_ID3D11PixelShader      = {0xea82e40d,0x51dc,0x4f33,{0x93,0xd4,0xdb,0x7c,0x91,0x25,0xae,0x8c}};
static const GUID UMESHU_IID_ID3D11HullShader       = {0x8e5c6061,0x628a,0x4c8e,{0x82,0x64,0xbb,0xe4,0x5c,0xb3,0xd5,0xdd}};
static const GUID UMESHU_IID_ID3D11DomainShader     = {0xf582c508,0x0f36,0x490c,{0x99,0x77,0x31,0xee,0xce,0x26,0x8c,0xfa}};
static const GUID UMESHU_IID_ID3D11ComputeShader    = {0x4f5b196e,0xc2bd,0x495e,{0xbd,0x01,0x1f,0xde,0xd3,0x8e,0x49,0x69}};
static const GUID UMESHU_IID_ID3D11Multithread      = {0x9b7e4e00,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID UMESHU_IID_ID3D11InputLayout      = {0xe4819ddc,0x4cf0,0x4025,{0xbd,0x26,0x5d,0xe8,0x2a,0x3e,0x07,0xb7}};
static const GUID UMESHU_IID_ID3D11RasterizerState  = {0x9bb4ab81,0xab1a,0x4d8f,{0xb5,0x06,0xfc,0x04,0x20,0x0b,0x6e,0xe7}};
static const GUID UMESHU_IID_ID3D11BlendState       = {0x75b68faa,0x347d,0x4159,{0x8f,0x45,0xa0,0x64,0x0f,0x01,0xcd,0x9a}};
static const GUID UMESHU_IID_ID3D11DepthStencilState = {0x03823efb,0x8d8f,0x4e1c,{0x9a,0xa2,0xf6,0x4b,0xb2,0xcb,0xfd,0xf1}};
static const GUID UMESHU_IID_ID3D11SamplerState     = {0xda6fea51,0x564c,0x4487,{0x98,0x10,0xf0,0xd0,0xf9,0xb4,0xe3,0xa5}};
static const GUID UMESHU_IID_ID3D11Asynchronous     = {0x4b35d0cd,0x1e15,0x4258,{0x9c,0x98,0x1b,0x13,0x33,0xf6,0xdd,0x3b}};
static const GUID UMESHU_IID_ID3D11Query            = {0xd6c00747,0x87b7,0x425e,{0xb8,0x4d,0x44,0xd1,0x08,0x56,0x0a,0xfd}};
static const GUID UMESHU_IID_ID3D11CommandList      = {0xa24bc4d1,0x769e,0x43f7,{0x80,0x13,0x98,0xff,0x56,0x6c,0x18,0xe2}};
static const GUID UMESHU_IID_ID3D11DeviceContext    = {0xc0bfa96c,0xe089,0x44fb,{0x8e,0xaf,0x26,0xf8,0x79,0x61,0x90,0xda}};
static const GUID UMESHU_IID_ID3D11Device           = {0xdb6f6ddb,0xac77,0x4e88,{0x82,0x53,0x81,0x9d,0xf9,0xbb,0xf1,0x40}};

static inline int umeshu_guid_eq(const GUID* a, const GUID* b) {
    if (!a || !b) return 0;
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3) return 0;
    for (int i = 0; i < 8; i++) {
        if (a->Data4[i] != b->Data4[i]) return 0;
    }
    return 1;
}

/* Common DXGI & D3D11 constants */
#define UMESHU_DXGI_FORMAT_UNKNOWN             0u
#define UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT  2u
#define UMESHU_DXGI_FORMAT_R32G32B32_FLOAT     6u
#define UMESHU_DXGI_FORMAT_R32G32_FLOAT       16u
#define UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM     28u
#define UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM_SRGB 29u
#define UMESHU_DXGI_FORMAT_D24_UNORM_S8_UINT  45u
#define UMESHU_DXGI_FORMAT_R16_UINT           57u
#define UMESHU_DXGI_FORMAT_R32_UINT           42u
#define UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM     87u

#define UMESHU_DXGI_USAGE_SHADER_INPUT         0x00000010u
#define UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT 0x00000020u
#define UMESHU_DXGI_USAGE_UNORDERED_ACCESS     0x00000100u
#define UMESHU_DXGI_CPU_ACCESS_DYNAMIC         0x00000001u
#define UMESHU_DXGI_CPU_ACCESS_READ_WRITE      0x00000002u
#define UMESHU_DXGI_SWAP_EFFECT_DISCARD        0u

#define UMESHU_D3D_DRIVER_TYPE_UNKNOWN         0u
#define UMESHU_D3D_DRIVER_TYPE_HARDWARE        1u
#define UMESHU_D3D_FEATURE_LEVEL_9_1           0x9100u
#define UMESHU_D3D_FEATURE_LEVEL_9_2           0x9200u
#define UMESHU_D3D_FEATURE_LEVEL_9_3           0x9300u
#define UMESHU_D3D_FEATURE_LEVEL_10_0          0xa000u
#define UMESHU_D3D_FEATURE_LEVEL_10_1          0xa100u
#define UMESHU_D3D_FEATURE_LEVEL_11_0          0xb000u
#define UMESHU_D3D_FEATURE_LEVEL_11_1          0xb100u

#define UMESHU_D3D11_SDK_VERSION               7u
#define UMESHU_D3D11_USAGE_DEFAULT             0u
#define UMESHU_D3D11_USAGE_IMMUTABLE           1u
#define UMESHU_D3D11_USAGE_DYNAMIC             2u
#define UMESHU_D3D11_USAGE_STAGING             3u

#define UMESHU_D3D11_BIND_VERTEX_BUFFER        0x1u
#define UMESHU_D3D11_BIND_INDEX_BUFFER         0x2u
#define UMESHU_D3D11_BIND_CONSTANT_BUFFER      0x4u
#define UMESHU_D3D11_BIND_SHADER_RESOURCE      0x8u
#define UMESHU_D3D11_BIND_RENDER_TARGET        0x20u
#define UMESHU_D3D11_BIND_DEPTH_STENCIL        0x40u
#define UMESHU_D3D11_BIND_UNORDERED_ACCESS     0x80u

#define UMESHU_D3D11_RESOURCE_MISC_SHARED            0x0002u
#define UMESHU_D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX 0x0100u
#define UMESHU_D3D11_RESOURCE_MISC_SHARED_NTHANDLE   0x0800u

#define UMESHU_D3D11_CPU_ACCESS_WRITE          0x10000u
#define UMESHU_D3D11_CPU_ACCESS_READ           0x20000u

#define UMESHU_D3D11_MAP_READ                  1u
#define UMESHU_D3D11_MAP_WRITE                 2u
#define UMESHU_D3D11_MAP_READ_WRITE            3u
#define UMESHU_D3D11_MAP_WRITE_DISCARD         4u
#define UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE    5u

#define UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST 4u
#define UMESHU_D3D11_RESOURCE_DIMENSION_BUFFER    1u
#define UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE1D 2u
#define UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE2D 3u
#define UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE3D 4u
#define UMESHU_D3D11_QUERY_EVENT                  0u

/* Windows-ABI DXGI & D3D11 descriptor structs (exact field order & types) */

typedef struct UmeshuDxgiRational {
    UINT Numerator;
    UINT Denominator;
} UMESHU_DXGI_RATIONAL;

typedef struct UmeshuDxgiModeDesc {
    UINT Width;
    UINT Height;
    UMESHU_DXGI_RATIONAL RefreshRate;
    UINT Format;
    UINT ScanlineOrdering;
    UINT Scaling;
} UMESHU_DXGI_MODE_DESC;

typedef struct UmeshuDxgiSampleDesc {
    UINT Count;
    UINT Quality;
} UMESHU_DXGI_SAMPLE_DESC;

typedef struct UmeshuDxgiSwapChainDesc {
    UMESHU_DXGI_MODE_DESC BufferDesc;
    UMESHU_DXGI_SAMPLE_DESC SampleDesc;
    UINT BufferUsage;
    UINT BufferCount;
    HWND OutputWindow;
    BOOL Windowed;
    UINT SwapEffect;
    UINT Flags;
} UMESHU_DXGI_SWAP_CHAIN_DESC;

typedef struct UmeshuDxgiSwapChainDesc1 {
    UINT Width;
    UINT Height;
    UINT Format;
    BOOL Stereo;
    UMESHU_DXGI_SAMPLE_DESC SampleDesc;
    UINT BufferUsage;
    UINT BufferCount;
    UINT Scaling;
    UINT SwapEffect;
    UINT AlphaMode;
    UINT Flags;
} UMESHU_DXGI_SWAP_CHAIN_DESC1;

typedef struct UmeshuDxgiSwapChainFullscreenDesc {
    UMESHU_DXGI_RATIONAL RefreshRate;
    UINT ScanlineOrdering;
    UINT Scaling;
    BOOL Windowed;
} UMESHU_DXGI_SWAP_CHAIN_FULLSCREEN_DESC;

typedef struct UmeshuDxgiRgba {
    FLOAT r;
    FLOAT g;
    FLOAT b;
    FLOAT a;
} UMESHU_DXGI_RGBA;

typedef struct UmeshuDxgiAdapterDesc {
    WCHAR  Description[128];
    UINT   VendorId;
    UINT   DeviceId;
    UINT   SubSysId;
    UINT   Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID   AdapterLuid;
} UMESHU_DXGI_ADAPTER_DESC;

typedef struct UmeshuDxgiAdapterDesc1 {
    WCHAR  Description[128];
    UINT   VendorId;
    UINT   DeviceId;
    UINT   SubSysId;
    UINT   Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID   AdapterLuid;
    UINT   Flags;
} UMESHU_DXGI_ADAPTER_DESC1;

typedef struct UmeshuDxgiOutputDesc {
    WCHAR    DeviceName[32];
    RECT     DesktopCoordinates;
    BOOL     AttachedToDesktop;
    UINT     Rotation;
    HMONITOR Monitor;
} UMESHU_DXGI_OUTPUT_DESC;

typedef struct UmeshuD3d11BufferDesc {
    UINT ByteWidth;
    UINT Usage;
    UINT BindFlags;
    UINT CPUAccessFlags;
    UINT MiscFlags;
    UINT StructureByteStride;
} UMESHU_D3D11_BUFFER_DESC;

typedef struct UmeshuD3d11Texture2dDesc {
    UINT Width;
    UINT Height;
    UINT MipLevels;
    UINT ArraySize;
    UINT Format;
    UMESHU_DXGI_SAMPLE_DESC SampleDesc;
    UINT Usage;
    UINT BindFlags;
    UINT CPUAccessFlags;
    UINT MiscFlags;
} UMESHU_D3D11_TEXTURE2D_DESC;

typedef struct UmeshuD3d11Texture1dDesc {
    UINT Width;
    UINT MipLevels;
    UINT ArraySize;
    UINT Format;
    UINT Usage;
    UINT BindFlags;
    UINT CPUAccessFlags;
    UINT MiscFlags;
} UMESHU_D3D11_TEXTURE1D_DESC;

typedef struct UmeshuD3d11Texture3dDesc {
    UINT Width;
    UINT Height;
    UINT Depth;
    UINT MipLevels;
    UINT Format;
    UINT Usage;
    UINT BindFlags;
    UINT CPUAccessFlags;
    UINT MiscFlags;
} UMESHU_D3D11_TEXTURE3D_DESC;

typedef struct UmeshuD3d11UavDesc {
    UINT Format;
    UINT ViewDimension;
    UINT Param0;
    UINT Param1;
    UINT Param2;
} UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC;

typedef struct UmeshuD3d11SubresourceData {
    const void* pSysMem;
    UINT SysMemPitch;
    UINT SysMemSlicePitch;
} UMESHU_D3D11_SUBRESOURCE_DATA;

typedef struct UmeshuD3d11MappedSubresource {
    void* pData;
    UINT RowPitch;
    UINT DepthPitch;
} UMESHU_D3D11_MAPPED_SUBRESOURCE;

typedef struct UmeshuD3d11InputElementDesc {
    LPCSTR SemanticName;
    UINT   SemanticIndex;
    UINT   Format;
    UINT   InputSlot;
    UINT   AlignedByteOffset;
    UINT   InputSlotClass;
    UINT   InstanceDataStepRate;
} UMESHU_D3D11_INPUT_ELEMENT_DESC;

typedef struct UmeshuD3d11Viewport {
    FLOAT TopLeftX;
    FLOAT TopLeftY;
    FLOAT Width;
    FLOAT Height;
    FLOAT MinDepth;
    FLOAT MaxDepth;
} UMESHU_D3D11_VIEWPORT;

typedef struct UmeshuD3d11Box {
    UINT left;
    UINT top;
    UINT front;
    UINT right;
    UINT bottom;
    UINT back;
} UMESHU_D3D11_BOX;

typedef struct UmeshuD3d11RtvDesc {
    UINT Format;
    UINT ViewDimension;
    UINT Param0;
    UINT Param1;
    UINT Param2;
} UMESHU_D3D11_RENDER_TARGET_VIEW_DESC;

typedef struct UmeshuD3d11DsvDesc {
    UINT Format;
    UINT ViewDimension;
    UINT Flags;
    UINT Param0;
    UINT Param1;
    UINT Param2;
} UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC;

typedef struct UmeshuD3d11SrvDesc {
    UINT Format;
    UINT ViewDimension;
    UINT Param0;
    UINT Param1;
    UINT Param2;
    UINT Param3;
} UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC;

typedef struct UmeshuD3d11RasterizerDesc {
    UINT  FillMode;
    UINT  CullMode;
    BOOL  FrontCounterClockwise;
    INT   DepthBias;
    FLOAT DepthBiasClamp;
    FLOAT SlopeScaledDepthBias;
    BOOL  DepthClipEnable;
    BOOL  ScissorEnable;
    BOOL  MultisampleEnable;
    BOOL  AntialiasedLineEnable;
} UMESHU_D3D11_RASTERIZER_DESC;

typedef struct UmeshuD3d11RtBlendDesc {
    BOOL  BlendEnable;
    UINT  SrcBlend;
    UINT  DestBlend;
    UINT  BlendOp;
    UINT  SrcBlendAlpha;
    UINT  DestBlendAlpha;
    UINT  BlendOpAlpha;
    UINT8 RenderTargetWriteMask;
} UMESHU_D3D11_RENDER_TARGET_BLEND_DESC;

typedef struct UmeshuD3d11BlendDesc {
    BOOL AlphaToCoverageEnable;
    BOOL IndependentBlendEnable;
    UMESHU_D3D11_RENDER_TARGET_BLEND_DESC RenderTarget[8];
} UMESHU_D3D11_BLEND_DESC;

typedef struct UmeshuD3d11DepthStencilopDesc {
    UINT StencilFailOp;
    UINT StencilDepthFailOp;
    UINT StencilPassOp;
    UINT StencilFunc;
} UMESHU_D3D11_DEPTH_STENCILOP_DESC;

typedef struct UmeshuD3d11DepthStencilDesc {
    BOOL  DepthEnable;
    UINT  DepthWriteMask;
    UINT  DepthFunc;
    BOOL  StencilEnable;
    UINT8 StencilReadMask;
    UINT8 StencilWriteMask;
    UMESHU_D3D11_DEPTH_STENCILOP_DESC FrontFace;
    UMESHU_D3D11_DEPTH_STENCILOP_DESC BackFace;
} UMESHU_D3D11_DEPTH_STENCIL_DESC;

typedef struct UmeshuD3d11SamplerDesc {
    UINT  Filter;
    UINT  AddressU;
    UINT  AddressV;
    UINT  AddressW;
    FLOAT MipLODBias;
    UINT  MaxAnisotropy;
    UINT  ComparisonFunc;
    FLOAT BorderColor[4];
    FLOAT MinLOD;
    FLOAT MaxLOD;
} UMESHU_D3D11_SAMPLER_DESC;

typedef struct UmeshuD3d11QueryDesc {
    UINT Query;
    UINT MiscFlags;
} UMESHU_D3D11_QUERY_DESC;

/* Forward declarations of COM interfaces (C vtable style) */
typedef struct UmeshuIUnknown           UmeshuIUnknown;
typedef struct UmeshuIDXGIFactory1      UmeshuIDXGIFactory1;
typedef struct UmeshuIDXGIFactory2      UmeshuIDXGIFactory2;
typedef struct UmeshuIDXGIAdapter1      UmeshuIDXGIAdapter1;
typedef struct UmeshuIDXGIOutput        UmeshuIDXGIOutput;
typedef struct UmeshuIDXGISwapChain     UmeshuIDXGISwapChain;
typedef struct UmeshuIDXGISwapChain1    UmeshuIDXGISwapChain1;
typedef struct UmeshuIDXGIDevice1       UmeshuIDXGIDevice1;
typedef struct UmeshuIDXGIResource      UmeshuIDXGIResource;
typedef struct UmeshuID3D11Device       UmeshuID3D11Device;
typedef struct UmeshuID3D11DeviceContext UmeshuID3D11DeviceContext;
typedef struct UmeshuID3D11Multithread  UmeshuID3D11Multithread;
typedef struct UmeshuID3D11Resource     UmeshuID3D11Resource;
typedef struct UmeshuID3D11Buffer       UmeshuID3D11Buffer;
typedef struct UmeshuID3D11Texture1D    UmeshuID3D11Texture1D;
typedef struct UmeshuID3D11Texture2D    UmeshuID3D11Texture2D;
typedef struct UmeshuID3D11Texture3D    UmeshuID3D11Texture3D;
typedef struct UmeshuID3D11RenderTargetView UmeshuID3D11RenderTargetView;
typedef struct UmeshuID3D11DepthStencilView UmeshuID3D11DepthStencilView;
typedef struct UmeshuID3D11ShaderResourceView UmeshuID3D11ShaderResourceView;
typedef struct UmeshuID3D11UnorderedAccessView UmeshuID3D11UnorderedAccessView;
typedef struct UmeshuID3D11VertexShader UmeshuID3D11VertexShader;
typedef struct UmeshuID3D11PixelShader  UmeshuID3D11PixelShader;
typedef struct UmeshuID3D11InputLayout  UmeshuID3D11InputLayout;
typedef struct UmeshuID3D11RasterizerState UmeshuID3D11RasterizerState;
typedef struct UmeshuID3D11BlendState   UmeshuID3D11BlendState;
typedef struct UmeshuID3D11DepthStencilState UmeshuID3D11DepthStencilState;
typedef struct UmeshuID3D11SamplerState UmeshuID3D11SamplerState;
typedef struct UmeshuID3D11Query        UmeshuID3D11Query;
typedef struct UmeshuID3D11CommandList  UmeshuID3D11CommandList;

#define UMESHU_IUNKNOWN_METHODS(T) \
    HRESULT (UMESHU_STDCALL *QueryInterface)(T* self, UmeshuRefIID riid, void** ppv); \
    ULONG   (UMESHU_STDCALL *AddRef)(T* self); \
    ULONG   (UMESHU_STDCALL *Release)(T* self);

#define UMESHU_IDXGIOBJECT_METHODS(T) \
    UMESHU_IUNKNOWN_METHODS(T) \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(T* self, UmeshuRefIID name, UINT size, const void* data); \
    HRESULT (UMESHU_STDCALL *SetPrivateDataInterface)(T* self, UmeshuRefIID name, const void* unknown); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(T* self, UmeshuRefIID name, UINT* size, void* data); \
    HRESULT (UMESHU_STDCALL *GetParent)(T* self, UmeshuRefIID riid, void** parent);

#define UMESHU_ID3D11DEVICECHILD_METHODS(T) \
    UMESHU_IUNKNOWN_METHODS(T) \
    void    (UMESHU_STDCALL *GetDevice)(T* self, UmeshuID3D11Device** ppDevice); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(T* self, UmeshuRefIID guid, UINT* dataSize, void* data); \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(T* self, UmeshuRefIID guid, UINT dataSize, const void* data); \
    HRESULT (UMESHU_STDCALL *SetPrivateDataInterface)(T* self, UmeshuRefIID guid, const void* data);

#define UMESHU_ID3D11RESOURCE_METHODS(T) \
    UMESHU_ID3D11DEVICECHILD_METHODS(T) \
    void    (UMESHU_STDCALL *GetType)(T* self, UINT* pResourceDimension); \
    void    (UMESHU_STDCALL *SetEvictionPriority)(T* self, UINT priority); \
    UINT    (UMESHU_STDCALL *GetEvictionPriority)(T* self);

typedef struct UmeshuIUnknownVtbl {
    UMESHU_IUNKNOWN_METHODS(UmeshuIUnknown)
} UmeshuIUnknownVtbl;
struct UmeshuIUnknown { const UmeshuIUnknownVtbl* lpVtbl; };

typedef struct UmeshuIDXGIFactory1Vtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIFactory1)
    HRESULT (UMESHU_STDCALL *EnumAdapters)(UmeshuIDXGIFactory1* self, UINT adapter, UmeshuIDXGIAdapter1** ppAdapter);
    HRESULT (UMESHU_STDCALL *MakeWindowAssociation)(UmeshuIDXGIFactory1* self, HWND windowHandle, UINT flags);
    HRESULT (UMESHU_STDCALL *GetWindowAssociation)(UmeshuIDXGIFactory1* self, HWND* pWindowHandle);
    HRESULT (UMESHU_STDCALL *CreateSwapChain)(UmeshuIDXGIFactory1* self, void* pDevice, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc, UmeshuIDXGISwapChain** ppSwapChain);
    HRESULT (UMESHU_STDCALL *CreateSoftwareAdapter)(UmeshuIDXGIFactory1* self, HMODULE module, UmeshuIDXGIAdapter1** ppAdapter);
    HRESULT (UMESHU_STDCALL *EnumAdapters1)(UmeshuIDXGIFactory1* self, UINT adapter, UmeshuIDXGIAdapter1** ppAdapter);
    BOOL    (UMESHU_STDCALL *IsCurrent)(UmeshuIDXGIFactory1* self);
} UmeshuIDXGIFactory1Vtbl;
struct UmeshuIDXGIFactory1 { const UmeshuIDXGIFactory1Vtbl* lpVtbl; };

typedef struct UmeshuIDXGIFactory2Vtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIFactory2)
    HRESULT (UMESHU_STDCALL *EnumAdapters)(UmeshuIDXGIFactory2* self, UINT adapter, UmeshuIDXGIAdapter1** ppAdapter);
    HRESULT (UMESHU_STDCALL *MakeWindowAssociation)(UmeshuIDXGIFactory2* self, HWND windowHandle, UINT flags);
    HRESULT (UMESHU_STDCALL *GetWindowAssociation)(UmeshuIDXGIFactory2* self, HWND* pWindowHandle);
    HRESULT (UMESHU_STDCALL *CreateSwapChain)(UmeshuIDXGIFactory2* self, void* pDevice, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc, UmeshuIDXGISwapChain** ppSwapChain);
    HRESULT (UMESHU_STDCALL *CreateSoftwareAdapter)(UmeshuIDXGIFactory2* self, HMODULE module, UmeshuIDXGIAdapter1** ppAdapter);
    HRESULT (UMESHU_STDCALL *EnumAdapters1)(UmeshuIDXGIFactory2* self, UINT adapter, UmeshuIDXGIAdapter1** ppAdapter);
    BOOL    (UMESHU_STDCALL *IsCurrent)(UmeshuIDXGIFactory2* self);
    /* IDXGIFactory2 methods */
    BOOL    (UMESHU_STDCALL *IsWindowedStereoEnabled)(UmeshuIDXGIFactory2* self);
    HRESULT (UMESHU_STDCALL *CreateSwapChainForHwnd)(UmeshuIDXGIFactory2* self, void* pDevice, HWND hWnd, const UMESHU_DXGI_SWAP_CHAIN_DESC1* pDesc, const UMESHU_DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, UmeshuIDXGIOutput* pRestrictToOutput, UmeshuIDXGISwapChain1** ppSwapChain);
    HRESULT (UMESHU_STDCALL *CreateSwapChainForCoreWindow)(UmeshuIDXGIFactory2* self, void* pDevice, void* pWindow, const UMESHU_DXGI_SWAP_CHAIN_DESC1* pDesc, UmeshuIDXGIOutput* pRestrictToOutput, UmeshuIDXGISwapChain1** ppSwapChain);
    HRESULT (UMESHU_STDCALL *GetSharedResourceAdapterLuid)(UmeshuIDXGIFactory2* self, HANDLE hResource, LUID* pLuid);
    HRESULT (UMESHU_STDCALL *RegisterStereoStatusWindow)(UmeshuIDXGIFactory2* self, HWND windowHandle, UINT wMsg, DWORD* pdwCookie);
    HRESULT (UMESHU_STDCALL *RegisterStereoStatusEvent)(UmeshuIDXGIFactory2* self, HANDLE hEvent, DWORD* pdwCookie);
    void    (UMESHU_STDCALL *UnregisterStereoStatus)(UmeshuIDXGIFactory2* self, DWORD dwCookie);
    HRESULT (UMESHU_STDCALL *RegisterOcclusionStatusWindow)(UmeshuIDXGIFactory2* self, HWND windowHandle, UINT wMsg, DWORD* pdwCookie);
    HRESULT (UMESHU_STDCALL *RegisterOcclusionStatusEvent)(UmeshuIDXGIFactory2* self, HANDLE hEvent, DWORD* pdwCookie);
    void    (UMESHU_STDCALL *UnregisterOcclusionStatus)(UmeshuIDXGIFactory2* self, DWORD dwCookie);
    HRESULT (UMESHU_STDCALL *CreateSwapChainForComposition)(UmeshuIDXGIFactory2* self, void* pDevice, const UMESHU_DXGI_SWAP_CHAIN_DESC1* pDesc, UmeshuIDXGIOutput* pRestrictToOutput, UmeshuIDXGISwapChain1** ppSwapChain);
} UmeshuIDXGIFactory2Vtbl;
struct UmeshuIDXGIFactory2 { const UmeshuIDXGIFactory2Vtbl* lpVtbl; };

#define UMESHU_DXGI_MAP_READ    1u
#define UMESHU_DXGI_MAP_WRITE   2u
#define UMESHU_DXGI_MAP_DISCARD 4u
#define UMESHU_D3D11_RESOURCE_MISC_GDI_COMPATIBLE 0x200u

typedef struct {
    UINT Width, Height, Format;
    UMESHU_DXGI_SAMPLE_DESC SampleDesc;
} UMESHU_DXGI_SURFACE_DESC;

/* In-process COM layout only. Never sent as a Unix call record. */
typedef struct {
    INT Pitch;
#if UINTPTR_MAX > UINT32_MAX
    uint32_t reserved;
#endif
    BYTE* pBits;
} UMESHU_DXGI_MAPPED_RECT;

typedef struct UmeshuIDXGISurface1 UmeshuIDXGISurface1;
typedef UmeshuIDXGISurface1 UmeshuIDXGISurface;
#define UMESHU_IDXGISURFACE_METHODS(T) \
    UMESHU_IDXGIOBJECT_METHODS(T) \
    HRESULT (UMESHU_STDCALL *GetDevice)(T*, UmeshuRefIID, void**); \
    HRESULT (UMESHU_STDCALL *GetDesc)(T*, UMESHU_DXGI_SURFACE_DESC*); \
    HRESULT (UMESHU_STDCALL *Map)(T*, UMESHU_DXGI_MAPPED_RECT*, UINT); \
    HRESULT (UMESHU_STDCALL *Unmap)(T*);

typedef struct UmeshuIDXGISurfaceVtbl {
    UMESHU_IDXGISURFACE_METHODS(UmeshuIDXGISurface)
} UmeshuIDXGISurfaceVtbl;
typedef struct UmeshuIDXGISurface1Vtbl {
    UMESHU_IDXGISURFACE_METHODS(UmeshuIDXGISurface1)
    HRESULT (UMESHU_STDCALL *GetDC)(UmeshuIDXGISurface1*, BOOL, HDC*);
    HRESULT (UMESHU_STDCALL *ReleaseDC)(UmeshuIDXGISurface1*, RECT*);
} UmeshuIDXGISurface1Vtbl;
#undef UMESHU_IDXGISURFACE_METHODS
struct UmeshuIDXGISurface1 { const UmeshuIDXGISurface1Vtbl* lpVtbl; };

typedef struct UmeshuIDXGIDevice1Vtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIDevice1)
    HRESULT (UMESHU_STDCALL *GetAdapter)(UmeshuIDXGIDevice1* self, UmeshuIDXGIAdapter1** ppAdapter);
    HRESULT (UMESHU_STDCALL *CreateSurface)(UmeshuIDXGIDevice1* self, const void* pDesc, UINT numSurfaces, UINT usage, const void* pSharedResource, void** ppSurface);
    HRESULT (UMESHU_STDCALL *QueryResourceResidency)(UmeshuIDXGIDevice1* self, void* const* ppResources, UINT* pResidencyStatus, UINT numResources);
    HRESULT (UMESHU_STDCALL *SetGPUThreadPriority)(UmeshuIDXGIDevice1* self, INT priority);
    HRESULT (UMESHU_STDCALL *GetGPUThreadPriority)(UmeshuIDXGIDevice1* self, INT* pPriority);
    /* IDXGIDevice1 methods */
    HRESULT (UMESHU_STDCALL *SetMaximumFrameLatency)(UmeshuIDXGIDevice1* self, UINT maxLatency);
    HRESULT (UMESHU_STDCALL *GetMaximumFrameLatency)(UmeshuIDXGIDevice1* self, UINT* pMaxLatency);
} UmeshuIDXGIDevice1Vtbl;
struct UmeshuIDXGIDevice1 { const UmeshuIDXGIDevice1Vtbl* lpVtbl; };

typedef struct UmeshuIDXGIResourceVtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIResource)
    /* IDXGIDeviceSubObject */
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDXGIResource* self, UmeshuRefIID riid, void** ppDevice);
    /* IDXGIResource */
    HRESULT (UMESHU_STDCALL *GetSharedHandle)(UmeshuIDXGIResource* self, HANDLE* pSharedHandle);
    HRESULT (UMESHU_STDCALL *GetUsage)(UmeshuIDXGIResource* self, UINT* pUsage);
    HRESULT (UMESHU_STDCALL *SetEvictionPriority)(UmeshuIDXGIResource* self, UINT evictionPriority);
    HRESULT (UMESHU_STDCALL *GetEvictionPriority)(UmeshuIDXGIResource* self, UINT* pEvictionPriority);
} UmeshuIDXGIResourceVtbl;
struct UmeshuIDXGIResource { const UmeshuIDXGIResourceVtbl* lpVtbl; };

typedef struct UmeshuID3D11MultithreadVtbl {
    UMESHU_IUNKNOWN_METHODS(UmeshuID3D11Multithread)
    void (UMESHU_STDCALL *Enter)(UmeshuID3D11Multithread* self);
    void (UMESHU_STDCALL *Leave)(UmeshuID3D11Multithread* self);
    BOOL (UMESHU_STDCALL *SetMultithreadProtected)(UmeshuID3D11Multithread* self, BOOL bMTProtect);
    BOOL (UMESHU_STDCALL *GetMultithreadProtected)(UmeshuID3D11Multithread* self);
} UmeshuID3D11MultithreadVtbl;
struct UmeshuID3D11Multithread { const UmeshuID3D11MultithreadVtbl* lpVtbl; };

typedef struct UmeshuIDXGIAdapter1Vtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIAdapter1)
    HRESULT (UMESHU_STDCALL *EnumOutputs)(UmeshuIDXGIAdapter1* self, UINT output, UmeshuIDXGIOutput** ppOutput);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDXGIAdapter1* self, UMESHU_DXGI_ADAPTER_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *CheckInterfaceSupport)(UmeshuIDXGIAdapter1* self, UmeshuRefIID interfaceName, int64_t* pUmdVersion);
    HRESULT (UMESHU_STDCALL *GetDesc1)(UmeshuIDXGIAdapter1* self, UMESHU_DXGI_ADAPTER_DESC1* pDesc);
} UmeshuIDXGIAdapter1Vtbl;
struct UmeshuIDXGIAdapter1 { const UmeshuIDXGIAdapter1Vtbl* lpVtbl; };

typedef struct UmeshuIDXGIOutputVtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGIOutput)
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDXGIOutput* self, UMESHU_DXGI_OUTPUT_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *GetDisplayModeList)(UmeshuIDXGIOutput* self, UINT enumFormat, UINT flags, UINT* pNumModes, UMESHU_DXGI_MODE_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *FindClosestMatchingMode)(UmeshuIDXGIOutput* self, const UMESHU_DXGI_MODE_DESC* pModeToMatch, UMESHU_DXGI_MODE_DESC* pClosestMatch, void* pConcernedDevice);
    HRESULT (UMESHU_STDCALL *WaitForVBlank)(UmeshuIDXGIOutput* self);
    HRESULT (UMESHU_STDCALL *TakeOwnership)(UmeshuIDXGIOutput* self, void* pDevice, BOOL exclusive);
    void    (UMESHU_STDCALL *ReleaseOwnership)(UmeshuIDXGIOutput* self);
    HRESULT (UMESHU_STDCALL *GetGammaControlCapabilities)(UmeshuIDXGIOutput* self, void* pGammaCaps);
    HRESULT (UMESHU_STDCALL *SetGammaControl)(UmeshuIDXGIOutput* self, const void* pArray);
    HRESULT (UMESHU_STDCALL *GetGammaControl)(UmeshuIDXGIOutput* self, void* pArray);
    HRESULT (UMESHU_STDCALL *SetDisplaySurface)(UmeshuIDXGIOutput* self, void* pScanoutSurface);
    HRESULT (UMESHU_STDCALL *GetDisplaySurfaceData)(UmeshuIDXGIOutput* self, void* pDestination);
    HRESULT (UMESHU_STDCALL *GetFrameStatistics)(UmeshuIDXGIOutput* self, void* pStats);
} UmeshuIDXGIOutputVtbl;
struct UmeshuIDXGIOutput { const UmeshuIDXGIOutputVtbl* lpVtbl; };

typedef struct UmeshuIDXGISwapChainVtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGISwapChain)
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDXGISwapChain* self, UmeshuRefIID riid, void** ppDevice);
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDXGISwapChain* self, UINT syncInterval, UINT flags);
    HRESULT (UMESHU_STDCALL *GetBuffer)(UmeshuIDXGISwapChain* self, UINT buffer, UmeshuRefIID riid, void** ppSurface);
    HRESULT (UMESHU_STDCALL *SetFullscreenState)(UmeshuIDXGISwapChain* self, BOOL fullscreen, UmeshuIDXGIOutput* pTarget);
    HRESULT (UMESHU_STDCALL *GetFullscreenState)(UmeshuIDXGISwapChain* self, BOOL* pFullscreen, UmeshuIDXGIOutput** ppTarget);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDXGISwapChain* self, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *ResizeBuffers)(UmeshuIDXGISwapChain* self, UINT bufferCount, UINT width, UINT height, UINT newFormat, UINT swapChainFlags);
    HRESULT (UMESHU_STDCALL *ResizeTarget)(UmeshuIDXGISwapChain* self, const UMESHU_DXGI_MODE_DESC* pNewTargetParameters);
    HRESULT (UMESHU_STDCALL *GetContainingOutput)(UmeshuIDXGISwapChain* self, UmeshuIDXGIOutput** ppOutput);
    HRESULT (UMESHU_STDCALL *GetFrameStatistics)(UmeshuIDXGISwapChain* self, void* pStats);
    HRESULT (UMESHU_STDCALL *GetLastPresentCount)(UmeshuIDXGISwapChain* self, UINT* pLastPresentCount);
} UmeshuIDXGISwapChainVtbl;
struct UmeshuIDXGISwapChain { const UmeshuIDXGISwapChainVtbl* lpVtbl; };

/* Native COM arguments only. Pointers are copied into the fixed-width call record. */
typedef struct UmeshuDxgiPresentParameters {
    UINT DirtyRectsCount;
#if UINTPTR_MAX > UINT32_MAX
    uint32_t reserved;
#endif
    const RECT* pDirtyRects;
    const RECT* pScrollRect;
    const POINT* pScrollOffset;
} UMESHU_DXGI_PRESENT_PARAMETERS;

typedef struct UmeshuIDXGISwapChain1Vtbl {
    UMESHU_IDXGIOBJECT_METHODS(UmeshuIDXGISwapChain1)
    HRESULT (UMESHU_STDCALL *GetDevice)(UmeshuIDXGISwapChain1* self, UmeshuRefIID riid, void** ppDevice);
    HRESULT (UMESHU_STDCALL *Present)(UmeshuIDXGISwapChain1* self, UINT syncInterval, UINT flags);
    HRESULT (UMESHU_STDCALL *GetBuffer)(UmeshuIDXGISwapChain1* self, UINT buffer, UmeshuRefIID riid, void** ppSurface);
    HRESULT (UMESHU_STDCALL *SetFullscreenState)(UmeshuIDXGISwapChain1* self, BOOL fullscreen, UmeshuIDXGIOutput* pTarget);
    HRESULT (UMESHU_STDCALL *GetFullscreenState)(UmeshuIDXGISwapChain1* self, BOOL* pFullscreen, UmeshuIDXGIOutput** ppTarget);
    HRESULT (UMESHU_STDCALL *GetDesc)(UmeshuIDXGISwapChain1* self, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *ResizeBuffers)(UmeshuIDXGISwapChain1* self, UINT bufferCount, UINT width, UINT height, UINT newFormat, UINT swapChainFlags);
    HRESULT (UMESHU_STDCALL *ResizeTarget)(UmeshuIDXGISwapChain1* self, const UMESHU_DXGI_MODE_DESC* pNewTargetParameters);
    HRESULT (UMESHU_STDCALL *GetContainingOutput)(UmeshuIDXGISwapChain1* self, UmeshuIDXGIOutput** ppOutput);
    HRESULT (UMESHU_STDCALL *GetFrameStatistics)(UmeshuIDXGISwapChain1* self, void* pStats);
    HRESULT (UMESHU_STDCALL *GetLastPresentCount)(UmeshuIDXGISwapChain1* self, UINT* pLastPresentCount);
    /* IDXGISwapChain1 methods */
    HRESULT (UMESHU_STDCALL *GetDesc1)(UmeshuIDXGISwapChain1* self, UMESHU_DXGI_SWAP_CHAIN_DESC1* pDesc);
    HRESULT (UMESHU_STDCALL *GetFullscreenDesc)(UmeshuIDXGISwapChain1* self, UMESHU_DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc);
    HRESULT (UMESHU_STDCALL *GetHwnd)(UmeshuIDXGISwapChain1* self, HWND* pHwnd);
    HRESULT (UMESHU_STDCALL *GetCoreWindow)(UmeshuIDXGISwapChain1* self, UmeshuRefIID refiid, void** ppUnk);
    HRESULT (UMESHU_STDCALL *Present1)(UmeshuIDXGISwapChain1* self, UINT syncInterval, UINT presentFlags, const void* pPresentParameters);
    BOOL    (UMESHU_STDCALL *IsTemporaryMonoSupported)(UmeshuIDXGISwapChain1* self);
    HRESULT (UMESHU_STDCALL *GetRestrictToOutput)(UmeshuIDXGISwapChain1* self, UmeshuIDXGIOutput** ppRestrictToOutput);
    HRESULT (UMESHU_STDCALL *SetBackgroundColor)(UmeshuIDXGISwapChain1* self, const UMESHU_DXGI_RGBA* pColor);
    HRESULT (UMESHU_STDCALL *GetBackgroundColor)(UmeshuIDXGISwapChain1* self, UMESHU_DXGI_RGBA* pColor);
    HRESULT (UMESHU_STDCALL *SetRotation)(UmeshuIDXGISwapChain1* self, UINT rotation);
    HRESULT (UMESHU_STDCALL *GetRotation)(UmeshuIDXGISwapChain1* self, UINT* pRotation);
} UmeshuIDXGISwapChain1Vtbl;
struct UmeshuIDXGISwapChain1 { const UmeshuIDXGISwapChain1Vtbl* lpVtbl; };

typedef struct UmeshuID3D11ResourceVtbl {
    UMESHU_ID3D11RESOURCE_METHODS(UmeshuID3D11Resource)
} UmeshuID3D11ResourceVtbl;
struct UmeshuID3D11Resource { const UmeshuID3D11ResourceVtbl* lpVtbl; };

typedef struct UmeshuID3D11BufferVtbl {
    UMESHU_ID3D11RESOURCE_METHODS(UmeshuID3D11Buffer)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11Buffer* self, UMESHU_D3D11_BUFFER_DESC* pDesc);
} UmeshuID3D11BufferVtbl;
struct UmeshuID3D11Buffer { const UmeshuID3D11BufferVtbl* lpVtbl; };

typedef struct UmeshuID3D11Texture1DVtbl {
    UMESHU_ID3D11RESOURCE_METHODS(UmeshuID3D11Texture1D)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11Texture1D* self, UMESHU_D3D11_TEXTURE1D_DESC* pDesc);
} UmeshuID3D11Texture1DVtbl;
struct UmeshuID3D11Texture1D { const UmeshuID3D11Texture1DVtbl* lpVtbl; };

typedef struct UmeshuID3D11Texture2DVtbl {
    UMESHU_ID3D11RESOURCE_METHODS(UmeshuID3D11Texture2D)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11Texture2D* self, UMESHU_D3D11_TEXTURE2D_DESC* pDesc);
} UmeshuID3D11Texture2DVtbl;
struct UmeshuID3D11Texture2D { const UmeshuID3D11Texture2DVtbl* lpVtbl; };

typedef struct UmeshuID3D11Texture3DVtbl {
    UMESHU_ID3D11RESOURCE_METHODS(UmeshuID3D11Texture3D)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11Texture3D* self, UMESHU_D3D11_TEXTURE3D_DESC* pDesc);
} UmeshuID3D11Texture3DVtbl;
struct UmeshuID3D11Texture3D { const UmeshuID3D11Texture3DVtbl* lpVtbl; };

typedef struct UmeshuID3D11UnorderedAccessViewVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11UnorderedAccessView)
    void (UMESHU_STDCALL *GetResource)(UmeshuID3D11UnorderedAccessView* self, UmeshuID3D11Resource** ppResource);
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11UnorderedAccessView* self, UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC* pDesc);
} UmeshuID3D11UnorderedAccessViewVtbl;
struct UmeshuID3D11UnorderedAccessView { const UmeshuID3D11UnorderedAccessViewVtbl* lpVtbl; };

typedef struct UmeshuID3D11RenderTargetViewVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11RenderTargetView)
    void (UMESHU_STDCALL *GetResource)(UmeshuID3D11RenderTargetView* self, UmeshuID3D11Resource** ppResource);
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11RenderTargetView* self, UMESHU_D3D11_RENDER_TARGET_VIEW_DESC* pDesc);
} UmeshuID3D11RenderTargetViewVtbl;
struct UmeshuID3D11RenderTargetView { const UmeshuID3D11RenderTargetViewVtbl* lpVtbl; };

typedef struct UmeshuID3D11DepthStencilViewVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11DepthStencilView)
    void (UMESHU_STDCALL *GetResource)(UmeshuID3D11DepthStencilView* self, UmeshuID3D11Resource** ppResource);
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11DepthStencilView* self, UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC* pDesc);
} UmeshuID3D11DepthStencilViewVtbl;
struct UmeshuID3D11DepthStencilView { const UmeshuID3D11DepthStencilViewVtbl* lpVtbl; };

typedef struct UmeshuID3D11ShaderResourceViewVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11ShaderResourceView)
    void (UMESHU_STDCALL *GetResource)(UmeshuID3D11ShaderResourceView* self, UmeshuID3D11Resource** ppResource);
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11ShaderResourceView* self, UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc);
} UmeshuID3D11ShaderResourceViewVtbl;
struct UmeshuID3D11ShaderResourceView { const UmeshuID3D11ShaderResourceViewVtbl* lpVtbl; };

typedef struct UmeshuID3D11DeviceChildVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(void)
} UmeshuID3D11DeviceChildVtbl;
struct UmeshuID3D11VertexShader { const UmeshuID3D11DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D11PixelShader  { const UmeshuID3D11DeviceChildVtbl* lpVtbl; };
struct UmeshuID3D11InputLayout  { const UmeshuID3D11DeviceChildVtbl* lpVtbl; };

typedef struct UmeshuID3D11RasterizerStateVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11RasterizerState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11RasterizerState* self, UMESHU_D3D11_RASTERIZER_DESC* pDesc);
} UmeshuID3D11RasterizerStateVtbl;
struct UmeshuID3D11RasterizerState { const UmeshuID3D11RasterizerStateVtbl* lpVtbl; };

typedef struct UmeshuID3D11BlendStateVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11BlendState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11BlendState* self, UMESHU_D3D11_BLEND_DESC* pDesc);
} UmeshuID3D11BlendStateVtbl;
struct UmeshuID3D11BlendState { const UmeshuID3D11BlendStateVtbl* lpVtbl; };

typedef struct UmeshuID3D11DepthStencilStateVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11DepthStencilState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11DepthStencilState* self, UMESHU_D3D11_DEPTH_STENCIL_DESC* pDesc);
} UmeshuID3D11DepthStencilStateVtbl;
struct UmeshuID3D11DepthStencilState { const UmeshuID3D11DepthStencilStateVtbl* lpVtbl; };

typedef struct UmeshuID3D11SamplerStateVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11SamplerState)
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11SamplerState* self, UMESHU_D3D11_SAMPLER_DESC* pDesc);
} UmeshuID3D11SamplerStateVtbl;
struct UmeshuID3D11SamplerState { const UmeshuID3D11SamplerStateVtbl* lpVtbl; };

typedef struct UmeshuID3D11QueryVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11Query)
    UINT (UMESHU_STDCALL *GetDataSize)(UmeshuID3D11Query* self);
    void (UMESHU_STDCALL *GetDesc)(UmeshuID3D11Query* self, UMESHU_D3D11_QUERY_DESC* pDesc);
} UmeshuID3D11QueryVtbl;
struct UmeshuID3D11Query { const UmeshuID3D11QueryVtbl* lpVtbl; };

typedef struct UmeshuID3D11CommandListVtbl {
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11CommandList)
    UINT (UMESHU_STDCALL *GetContextFlags)(UmeshuID3D11CommandList* self);
} UmeshuID3D11CommandListVtbl;
struct UmeshuID3D11CommandList { const UmeshuID3D11CommandListVtbl* lpVtbl; };

typedef UmeshuID3D11Device UmeshuID3D11Device1;
typedef UmeshuID3D11DeviceContext UmeshuID3D11DeviceContext1;
typedef struct UmeshuID3DDeviceContextState {
    const UmeshuID3D11DeviceChildVtbl* lpVtbl;
} UmeshuID3DDeviceContextState;

#define UMESHU_ID3D11DEVICE_METHODS \
    UMESHU_IUNKNOWN_METHODS(UmeshuID3D11Device) \
    HRESULT (UMESHU_STDCALL *CreateBuffer)(UmeshuID3D11Device* self, const UMESHU_D3D11_BUFFER_DESC* pDesc, const UMESHU_D3D11_SUBRESOURCE_DATA* pInitialData, UmeshuID3D11Buffer** ppBuffer); \
    HRESULT (UMESHU_STDCALL *CreateTexture1D)(UmeshuID3D11Device* self, const void* pDesc, const UMESHU_D3D11_SUBRESOURCE_DATA* pInitialData, void** ppTexture1D); \
    HRESULT (UMESHU_STDCALL *CreateTexture2D)(UmeshuID3D11Device* self, const UMESHU_D3D11_TEXTURE2D_DESC* pDesc, const UMESHU_D3D11_SUBRESOURCE_DATA* pInitialData, UmeshuID3D11Texture2D** ppTexture2D); \
    HRESULT (UMESHU_STDCALL *CreateTexture3D)(UmeshuID3D11Device* self, const void* pDesc, const UMESHU_D3D11_SUBRESOURCE_DATA* pInitialData, void** ppTexture3D); \
    HRESULT (UMESHU_STDCALL *CreateShaderResourceView)(UmeshuID3D11Device* self, UmeshuID3D11Resource* pResource, const UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc, UmeshuID3D11ShaderResourceView** ppSRView); \
    HRESULT (UMESHU_STDCALL *CreateUnorderedAccessView)(UmeshuID3D11Device* self, UmeshuID3D11Resource* pResource, const void* pDesc, void** ppUAView); \
    HRESULT (UMESHU_STDCALL *CreateRenderTargetView)(UmeshuID3D11Device* self, UmeshuID3D11Resource* pResource, const UMESHU_D3D11_RENDER_TARGET_VIEW_DESC* pDesc, UmeshuID3D11RenderTargetView** ppRTView); \
    HRESULT (UMESHU_STDCALL *CreateDepthStencilView)(UmeshuID3D11Device* self, UmeshuID3D11Resource* pResource, const UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC* pDesc, UmeshuID3D11DepthStencilView** ppDSView); \
    HRESULT (UMESHU_STDCALL *CreateInputLayout)(UmeshuID3D11Device* self, const UMESHU_D3D11_INPUT_ELEMENT_DESC* pInputElementDescs, UINT numElements, const void* pShaderBytecodeWithInputSignature, SIZE_T bytecodeLength, UmeshuID3D11InputLayout** ppInputLayout); \
    HRESULT (UMESHU_STDCALL *CreateVertexShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, UmeshuID3D11VertexShader** ppVertexShader); \
    HRESULT (UMESHU_STDCALL *CreateGeometryShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, void** ppGeometryShader); \
    HRESULT (UMESHU_STDCALL *CreateGeometryShaderWithStreamOutput)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, const void* pSODeclaration, UINT numEntries, const UINT* pBufferStrides, UINT numStrides, UINT rasterizedStream, void* pClassLinkage, void** ppGeometryShader); \
    HRESULT (UMESHU_STDCALL *CreatePixelShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, UmeshuID3D11PixelShader** ppPixelShader); \
    HRESULT (UMESHU_STDCALL *CreateHullShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, void** ppHullShader); \
    HRESULT (UMESHU_STDCALL *CreateDomainShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, void** ppDomainShader); \
    HRESULT (UMESHU_STDCALL *CreateComputeShader)(UmeshuID3D11Device* self, const void* pShaderBytecode, SIZE_T bytecodeLength, void* pClassLinkage, void** ppComputeShader); \
    HRESULT (UMESHU_STDCALL *CreateClassLinkage)(UmeshuID3D11Device* self, void** ppLinkage); \
    HRESULT (UMESHU_STDCALL *CreateBlendState)(UmeshuID3D11Device* self, const UMESHU_D3D11_BLEND_DESC* pBlendStateDesc, UmeshuID3D11BlendState** ppBlendState); \
    HRESULT (UMESHU_STDCALL *CreateDepthStencilState)(UmeshuID3D11Device* self, const UMESHU_D3D11_DEPTH_STENCIL_DESC* pDepthStencilDesc, UmeshuID3D11DepthStencilState** ppDepthStencilState); \
    HRESULT (UMESHU_STDCALL *CreateRasterizerState)(UmeshuID3D11Device* self, const UMESHU_D3D11_RASTERIZER_DESC* pRasterizerDesc, UmeshuID3D11RasterizerState** ppRasterizerState); \
    HRESULT (UMESHU_STDCALL *CreateSamplerState)(UmeshuID3D11Device* self, const UMESHU_D3D11_SAMPLER_DESC* pSamplerDesc, UmeshuID3D11SamplerState** ppSamplerState); \
    HRESULT (UMESHU_STDCALL *CreateQuery)(UmeshuID3D11Device* self, const UMESHU_D3D11_QUERY_DESC* pQueryDesc, UmeshuID3D11Query** ppQuery); \
    HRESULT (UMESHU_STDCALL *CreatePredicate)(UmeshuID3D11Device* self, const UMESHU_D3D11_QUERY_DESC* pPredicateDesc, void** ppPredicate); \
    HRESULT (UMESHU_STDCALL *CreateCounter)(UmeshuID3D11Device* self, const void* pCounterDesc, void** ppCounter); \
    HRESULT (UMESHU_STDCALL *CreateDeferredContext)(UmeshuID3D11Device* self, UINT contextFlags, UmeshuID3D11DeviceContext** ppDeferredContext); \
    HRESULT (UMESHU_STDCALL *OpenSharedResource)(UmeshuID3D11Device* self, HANDLE hResource, UmeshuRefIID returnedInterface, void** ppResource); \
    HRESULT (UMESHU_STDCALL *CheckFormatSupport)(UmeshuID3D11Device* self, UINT format, UINT* pFormatSupport); \
    HRESULT (UMESHU_STDCALL *CheckMultisampleQualityLevels)(UmeshuID3D11Device* self, UINT format, UINT sampleCount, UINT* pNumQualityLevels); \
    void    (UMESHU_STDCALL *CheckCounterInfo)(UmeshuID3D11Device* self, void* pCounterInfo); \
    HRESULT (UMESHU_STDCALL *CheckCounter)(UmeshuID3D11Device* self, const void* pDesc, void* pType, void* pActiveCounters, char* szName, UINT* pNameLength, char* szUnits, UINT* pUnitsLength, char* szDescription, UINT* pDescriptionLength); \
    HRESULT (UMESHU_STDCALL *CheckFeatureSupport)(UmeshuID3D11Device* self, UINT feature, void* pFeatureSupportData, UINT featureSupportDataSize); \
    HRESULT (UMESHU_STDCALL *GetPrivateData)(UmeshuID3D11Device* self, UmeshuRefIID guid, UINT* pDataSize, void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateData)(UmeshuID3D11Device* self, UmeshuRefIID guid, UINT dataSize, const void* pData); \
    HRESULT (UMESHU_STDCALL *SetPrivateDataInterface)(UmeshuID3D11Device* self, UmeshuRefIID guid, const void* pData); \
    UINT    (UMESHU_STDCALL *GetFeatureLevel)(UmeshuID3D11Device* self); \
    UINT    (UMESHU_STDCALL *GetCreationFlags)(UmeshuID3D11Device* self); \
    HRESULT (UMESHU_STDCALL *GetDeviceRemovedReason)(UmeshuID3D11Device* self); \
    void    (UMESHU_STDCALL *GetImmediateContext)(UmeshuID3D11Device* self, UmeshuID3D11DeviceContext** ppImmediateContext); \
    HRESULT (UMESHU_STDCALL *SetExceptionMode)(UmeshuID3D11Device* self, UINT raiseFlags); \
    UINT    (UMESHU_STDCALL *GetExceptionMode)(UmeshuID3D11Device* self);

typedef struct UmeshuID3D11DeviceVtbl {
    UMESHU_ID3D11DEVICE_METHODS
} UmeshuID3D11DeviceVtbl;

typedef struct UmeshuID3D11Device1Vtbl {
    UMESHU_ID3D11DEVICE_METHODS
    /* ID3D11Device1, slots 43..49 */
    void (UMESHU_STDCALL *GetImmediateContext1)(UmeshuID3D11Device1*, UmeshuID3D11DeviceContext1**);
    HRESULT (UMESHU_STDCALL *CreateDeferredContext1)(UmeshuID3D11Device1*, UINT, UmeshuID3D11DeviceContext1**);
    HRESULT (UMESHU_STDCALL *CreateBlendState1)(UmeshuID3D11Device1*, const void*, void**);
    HRESULT (UMESHU_STDCALL *CreateRasterizerState1)(UmeshuID3D11Device1*, const void*, void**);
    HRESULT (UMESHU_STDCALL *CreateDeviceContextState)(UmeshuID3D11Device1*, UINT, const UINT*, UINT, UINT,
                                                      UmeshuRefIID, UINT*, UmeshuID3DDeviceContextState**);
    HRESULT (UMESHU_STDCALL *OpenSharedResource1)(UmeshuID3D11Device1*, HANDLE, UmeshuRefIID, void**);
    HRESULT (UMESHU_STDCALL *OpenSharedResourceByName)(UmeshuID3D11Device1*, const WCHAR*, DWORD, UmeshuRefIID, void**);
} UmeshuID3D11Device1Vtbl;
#undef UMESHU_ID3D11DEVICE_METHODS
struct UmeshuID3D11Device { const UmeshuID3D11Device1Vtbl* lpVtbl; };

#define UMESHU_ID3D11DEVICECONTEXT_METHODS \
    UMESHU_ID3D11DEVICECHILD_METHODS(UmeshuID3D11DeviceContext) \
    /* 0..19 */ \
    void    (UMESHU_STDCALL *VSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *PSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, UmeshuID3D11ShaderResourceView* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *PSSetShader)(UmeshuID3D11DeviceContext* self, UmeshuID3D11PixelShader* pPixelShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *PSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, UmeshuID3D11SamplerState* const* ppSamplers); \
    void    (UMESHU_STDCALL *VSSetShader)(UmeshuID3D11DeviceContext* self, UmeshuID3D11VertexShader* pVertexShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *DrawIndexed)(UmeshuID3D11DeviceContext* self, UINT indexCount, UINT startIndexLocation, INT baseVertexLocation); \
    void    (UMESHU_STDCALL *Draw)(UmeshuID3D11DeviceContext* self, UINT vertexCount, UINT startVertexLocation); \
    HRESULT (UMESHU_STDCALL *Map)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pResource, UINT subresource, UINT mapType, UINT mapFlags, UMESHU_D3D11_MAPPED_SUBRESOURCE* pMappedResource); \
    void    (UMESHU_STDCALL *Unmap)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pResource, UINT subresource); \
    void    (UMESHU_STDCALL *PSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *IASetInputLayout)(UmeshuID3D11DeviceContext* self, UmeshuID3D11InputLayout* pInputLayout); \
    void    (UMESHU_STDCALL *IASetVertexBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppVertexBuffers, const UINT* pStrides, const UINT* pOffsets); \
    void    (UMESHU_STDCALL *IASetIndexBuffer)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Buffer* pIndexBuffer, UINT format, UINT offset); \
    void    (UMESHU_STDCALL *DrawIndexedInstanced)(UmeshuID3D11DeviceContext* self, UINT indexCountPerInstance, UINT instanceCount, UINT startIndexLocation, INT baseVertexLocation, UINT startInstanceLocation); \
    void    (UMESHU_STDCALL *DrawInstanced)(UmeshuID3D11DeviceContext* self, UINT vertexCountPerInstance, UINT instanceCount, UINT startVertexLocation, UINT startInstanceLocation); \
    void    (UMESHU_STDCALL *GSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *GSSetShader)(UmeshuID3D11DeviceContext* self, void* pShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *IASetPrimitiveTopology)(UmeshuID3D11DeviceContext* self, UINT topology); \
    void    (UMESHU_STDCALL *VSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, void* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *VSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, void* const* ppSamplers); \
    /* 20..39 */ \
    void    (UMESHU_STDCALL *Begin)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Query* pAsync); \
    void    (UMESHU_STDCALL *End)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Query* pAsync); \
    HRESULT (UMESHU_STDCALL *GetData)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Query* pAsync, void* pData, UINT dataSize, UINT getDataFlags); \
    void    (UMESHU_STDCALL *SetPredication)(UmeshuID3D11DeviceContext* self, void* pPredicate, BOOL predicateValue); \
    void    (UMESHU_STDCALL *GSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, void* const* ppShaderResourceViews); \
    void    (UMESHU_STDCALL *GSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, void* const* ppSamplers); \
    void    (UMESHU_STDCALL *OMSetRenderTargets)(UmeshuID3D11DeviceContext* self, UINT numViews, UmeshuID3D11RenderTargetView* const* ppRenderTargetViews, UmeshuID3D11DepthStencilView* pDepthStencilView); \
    void    (UMESHU_STDCALL *OMSetRenderTargetsAndUnorderedAccessViews)(UmeshuID3D11DeviceContext* self, UINT numRTVs, UmeshuID3D11RenderTargetView* const* ppRenderTargetViews, UmeshuID3D11DepthStencilView* pDepthStencilView, UINT uavStartSlot, UINT numUAVs, void* const* ppUnorderedAccessViews, const UINT* pUAVInitialCounts); \
    void    (UMESHU_STDCALL *OMSetBlendState)(UmeshuID3D11DeviceContext* self, UmeshuID3D11BlendState* pBlendState, const FLOAT blendFactor[4], UINT sampleMask); \
    void    (UMESHU_STDCALL *OMSetDepthStencilState)(UmeshuID3D11DeviceContext* self, UmeshuID3D11DepthStencilState* pDepthStencilState, UINT stencilRef); \
    void    (UMESHU_STDCALL *SOSetTargets)(UmeshuID3D11DeviceContext* self, UINT numBuffers, UmeshuID3D11Buffer* const* ppSOTargets, const UINT* pOffsets); \
    void    (UMESHU_STDCALL *DrawAuto)(UmeshuID3D11DeviceContext* self); \
    void    (UMESHU_STDCALL *DrawIndexedInstancedIndirect)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Buffer* pBufferForArgs, UINT alignedByteOffsetForArgs); \
    void    (UMESHU_STDCALL *DrawInstancedIndirect)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Buffer* pBufferForArgs, UINT alignedByteOffsetForArgs); \
    void    (UMESHU_STDCALL *Dispatch)(UmeshuID3D11DeviceContext* self, UINT threadGroupCountX, UINT threadGroupCountY, UINT threadGroupCountZ); \
    void    (UMESHU_STDCALL *DispatchIndirect)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Buffer* pBufferForArgs, UINT alignedByteOffsetForArgs); \
    void    (UMESHU_STDCALL *RSSetState)(UmeshuID3D11DeviceContext* self, UmeshuID3D11RasterizerState* pRasterizerState); \
    void    (UMESHU_STDCALL *RSSetViewports)(UmeshuID3D11DeviceContext* self, UINT numViewports, const UMESHU_D3D11_VIEWPORT* pViewports); \
    void    (UMESHU_STDCALL *RSSetScissorRects)(UmeshuID3D11DeviceContext* self, UINT numRects, const RECT* pRects); \
    void    (UMESHU_STDCALL *CopySubresourceRegion)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pDstResource, UINT dstSubresource, UINT dstX, UINT dstY, UINT dstZ, UmeshuID3D11Resource* pSrcResource, UINT srcSubresource, const UMESHU_D3D11_BOX* pSrcBox); \
    /* 40..63 */ \
    void    (UMESHU_STDCALL *CopyResource)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pDstResource, UmeshuID3D11Resource* pSrcResource); \
    void    (UMESHU_STDCALL *UpdateSubresource)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pDstResource, UINT dstSubresource, const UMESHU_D3D11_BOX* pDstBox, const void* pSrcData, UINT srcRowPitch, UINT srcDepthPitch); \
    void    (UMESHU_STDCALL *CopyStructureCount)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Buffer* pDstBuffer, UINT dstAlignedByteOffset, void* pSrcView); \
    void    (UMESHU_STDCALL *ClearRenderTargetView)(UmeshuID3D11DeviceContext* self, UmeshuID3D11RenderTargetView* pRenderTargetView, const FLOAT colorRGBA[4]); \
    void    (UMESHU_STDCALL *ClearUnorderedAccessViewUint)(UmeshuID3D11DeviceContext* self, void* pUnorderedAccessView, const UINT values[4]); \
    void    (UMESHU_STDCALL *ClearUnorderedAccessViewFloat)(UmeshuID3D11DeviceContext* self, void* pUnorderedAccessView, const FLOAT values[4]); \
    void    (UMESHU_STDCALL *ClearDepthStencilView)(UmeshuID3D11DeviceContext* self, UmeshuID3D11DepthStencilView* pDepthStencilView, UINT clearFlags, FLOAT depth, UINT8 stencil); \
    void    (UMESHU_STDCALL *GenerateMips)(UmeshuID3D11DeviceContext* self, UmeshuID3D11ShaderResourceView* pShaderResourceView); \
    void    (UMESHU_STDCALL *SetResourceMinLOD)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pResource, FLOAT minLOD); \
    FLOAT   (UMESHU_STDCALL *GetResourceMinLOD)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pResource); \
    void    (UMESHU_STDCALL *ResolveSubresource)(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pDstResource, UINT dstSubresource, UmeshuID3D11Resource* pSrcResource, UINT srcSubresource, UINT format); \
    void    (UMESHU_STDCALL *ExecuteCommandList)(UmeshuID3D11DeviceContext* self, UmeshuID3D11CommandList* pCommandList, BOOL restoreContextState); \
    void    (UMESHU_STDCALL *HSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, void* const* ppSRVs); \
    void    (UMESHU_STDCALL *HSSetShader)(UmeshuID3D11DeviceContext* self, void* pHullShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *HSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, void* const* ppSamplers); \
    void    (UMESHU_STDCALL *HSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *DSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, void* const* ppSRVs); \
    void    (UMESHU_STDCALL *DSSetShader)(UmeshuID3D11DeviceContext* self, void* pDomainShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *DSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, void* const* ppSamplers); \
    void    (UMESHU_STDCALL *DSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    void    (UMESHU_STDCALL *CSSetShaderResources)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numViews, void* const* ppSRVs); \
    void    (UMESHU_STDCALL *CSSetUnorderedAccessViews)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numUAVs, void* const* ppUAVs, const UINT* pUAVInitialCounts); \
    void    (UMESHU_STDCALL *CSSetShader)(UmeshuID3D11DeviceContext* self, void* pComputeShader, void* const* ppClassInstances, UINT numClassInstances); \
    void    (UMESHU_STDCALL *CSSetSamplers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numSamplers, void* const* ppSamplers); \
    void    (UMESHU_STDCALL *CSSetConstantBuffers)(UmeshuID3D11DeviceContext* self, UINT startSlot, UINT numBuffers, UmeshuID3D11Buffer* const* ppConstantBuffers); \
    /* 64..101: Getters (placeholders preserving exact COM slot indices) */ \
    void*   _reserved_getters[38]; \
    /* 102..106 */ \
    void    (UMESHU_STDCALL *ClearState)(UmeshuID3D11DeviceContext* self); \
    void    (UMESHU_STDCALL *Flush)(UmeshuID3D11DeviceContext* self); \
    UINT    (UMESHU_STDCALL *GetType)(UmeshuID3D11DeviceContext* self); \
    UINT    (UMESHU_STDCALL *GetContextFlags)(UmeshuID3D11DeviceContext* self); \
    HRESULT (UMESHU_STDCALL *FinishCommandList)(UmeshuID3D11DeviceContext* self, BOOL restoreDeferredContextState, UmeshuID3D11CommandList** ppCommandList);

typedef struct UmeshuID3D11DeviceContextVtbl {
    UMESHU_ID3D11DEVICECONTEXT_METHODS
} UmeshuID3D11DeviceContextVtbl;

typedef struct UmeshuID3D11DeviceContext1Vtbl {
    UMESHU_ID3D11DEVICECONTEXT_METHODS
    /* ID3D11DeviceContext1 */
    void (UMESHU_STDCALL *CopySubresourceRegion1)(UmeshuID3D11DeviceContext1*, UmeshuID3D11Resource*, UINT,
        UINT, UINT, UINT, UmeshuID3D11Resource*, UINT, const UMESHU_D3D11_BOX*, UINT);
    void (UMESHU_STDCALL *UpdateSubresource1)(UmeshuID3D11DeviceContext1*, UmeshuID3D11Resource*, UINT,
        const UMESHU_D3D11_BOX*, const void*, UINT, UINT, UINT);
    void (UMESHU_STDCALL *DiscardResource)(UmeshuID3D11DeviceContext1*, UmeshuID3D11Resource*);
    void (UMESHU_STDCALL *DiscardView)(UmeshuID3D11DeviceContext1*, void*);
    void (UMESHU_STDCALL *VSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *HSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *DSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *GSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *PSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *CSSetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer* const*, const UINT*, const UINT*);
    void (UMESHU_STDCALL *VSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *HSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *DSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *GSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *PSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *CSGetConstantBuffers1)(UmeshuID3D11DeviceContext1*, UINT, UINT, UmeshuID3D11Buffer**, UINT*, UINT*);
    void (UMESHU_STDCALL *SwapDeviceContextState)(UmeshuID3D11DeviceContext1*, UmeshuID3DDeviceContextState*, UmeshuID3DDeviceContextState**);
    void (UMESHU_STDCALL *ClearView)(UmeshuID3D11DeviceContext1*, void*, const FLOAT*, const RECT*, UINT);
    void (UMESHU_STDCALL *DiscardView1)(UmeshuID3D11DeviceContext1*, void*, const RECT*, UINT);
} UmeshuID3D11DeviceContext1Vtbl;
#undef UMESHU_ID3D11DEVICECONTEXT_METHODS
struct UmeshuID3D11DeviceContext { const UmeshuID3D11DeviceContext1Vtbl* lpVtbl; };

/* Public DLL entry points (matched in dxgi.def and d3d11.def) */
HRESULT UMESHU_STDCALL CreateDXGIFactory(UmeshuRefIID riid, void** ppFactory);
HRESULT UMESHU_STDCALL CreateDXGIFactory1(UmeshuRefIID riid, void** ppFactory);
HRESULT UMESHU_STDCALL CreateDXGIFactory2(UINT flags, UmeshuRefIID riid, void** ppFactory);
HRESULT UMESHU_STDCALL D3D11CoreCreateDevice(
    UmeshuIDXGIFactory1* factory, UmeshuIDXGIAdapter1* adapter, UINT flags,
    const UINT* levels, UINT level_count, UmeshuID3D11Device** device);
HRESULT UMESHU_STDCALL D3D11CreateDevice(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    const UINT* pFeatureLevels,
    UINT featureLevels,
    UINT sdkVersion,
    UmeshuID3D11Device** ppDevice,
    UINT* pFeatureLevel,
    UmeshuID3D11DeviceContext** ppImmediateContext);
HRESULT UMESHU_STDCALL D3D11CreateDeviceAndSwapChain(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    const UINT* pFeatureLevels,
    UINT featureLevels,
    UINT sdkVersion,
    const UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D11Device** ppDevice,
    UINT* pFeatureLevel,
    UmeshuID3D11DeviceContext** ppImmediateContext);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXMT_D3D11_DEFS_H */
