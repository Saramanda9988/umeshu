#include "umeshu_dxmt_d3d10_defs.h"

#include <stddef.h>

#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
typedef HRESULT (UMESHU_STDCALL *pfn_create_dxgi_factory1_t)(UmeshuRefIID, void**);
typedef HRESULT (UMESHU_STDCALL *pfn_d3d10_core_create_device_t)(
    UmeshuIDXGIFactory1*, UmeshuIDXGIAdapter1*, UINT, UINT, UmeshuID3D10Device**);

static HRESULT call_create_dxgi_factory1(UmeshuRefIID riid, void** ppFactory) {
    HMODULE mod = GetModuleHandleA("dxgi.dll");
    if (!mod) mod = LoadLibraryA("dxgi.dll");
    if (!mod) return E_FAIL;
    pfn_create_dxgi_factory1_t fn =
        (pfn_create_dxgi_factory1_t)(void*)GetProcAddress(mod, "CreateDXGIFactory1");
    if (!fn) return E_FAIL;
    return fn(riid, ppFactory);
}

static HRESULT call_d3d10_core_create_device(
    UmeshuIDXGIFactory1* pFactory,
    UmeshuIDXGIAdapter1* pAdapter,
    UINT flags,
    UINT featureLevel,
    UmeshuID3D10Device** ppDevice)
{
    HMODULE mod = GetModuleHandleA("d3d10core.dll");
    if (!mod) mod = LoadLibraryA("d3d10core.dll");
    if (!mod) return E_FAIL;
    pfn_d3d10_core_create_device_t fn =
        (pfn_d3d10_core_create_device_t)(void*)GetProcAddress(mod, "D3D10CoreCreateDevice");
    if (!fn) return E_FAIL;
    return fn(pFactory, pAdapter, flags, featureLevel, ppDevice);
}
#else
static HRESULT call_create_dxgi_factory1(UmeshuRefIID riid, void** ppFactory) {
    return CreateDXGIFactory1(riid, ppFactory);
}

static HRESULT call_d3d10_core_create_device(
    UmeshuIDXGIFactory1* pFactory,
    UmeshuIDXGIAdapter1* pAdapter,
    UINT flags,
    UINT featureLevel,
    UmeshuID3D10Device** ppDevice)
{
    return D3D10CoreCreateDevice(pFactory, pAdapter, flags, featureLevel, ppDevice);
}
#endif

static HRESULT d3d10_create_device_common(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT featureLevel,
    UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D10Device** ppDevice,
    int want_device1)
{
    (void)driverType;
    (void)software;

    if (ppSwapChain) *ppSwapChain = NULL;
    if (ppDevice) *ppDevice = NULL;

    if (ppSwapChain && !pSwapChainDesc) return E_INVALIDARG;
    if (!featureLevel) return E_INVALIDARG;

    UmeshuIDXGIFactory1* factory = NULL;
    HRESULT hr = call_create_dxgi_factory1(&UMESHU_IID_IDXGIFactory1, (void**)&factory);
    if (FAILED(hr) || !factory) return hr;

    UmeshuIDXGIAdapter1* owned_adapter = NULL;
    UmeshuIDXGIAdapter1* use_adapter = pAdapter;
    if (!use_adapter) {
        hr = factory->lpVtbl->EnumAdapters1(factory, 0, &owned_adapter);
        if (FAILED(hr) || !owned_adapter) {
            factory->lpVtbl->Release(factory);
            return hr;
        }
        use_adapter = owned_adapter;
    }

    UmeshuID3D10Device* dev = NULL;
    hr = call_d3d10_core_create_device(factory, use_adapter, flags, featureLevel, &dev);
    if (owned_adapter) {
        owned_adapter->lpVtbl->Release(owned_adapter);
        owned_adapter = NULL;
    }
    if (FAILED(hr) || !dev) {
        factory->lpVtbl->Release(factory);
        return hr;
    }

    if (ppSwapChain && pSwapChainDesc) {
        hr = factory->lpVtbl->CreateSwapChain(factory, dev, pSwapChainDesc, ppSwapChain);
        if (FAILED(hr) || !*ppSwapChain) {
            dev->lpVtbl->Release(dev);
            factory->lpVtbl->Release(factory);
            return hr;
        }
    }

    factory->lpVtbl->Release(factory);

    if (ppDevice) {
        if (want_device1) {
            void* dev1 = NULL;
            hr = dev->lpVtbl->QueryInterface(dev, &UMESHU_IID_ID3D10Device1, &dev1);
            dev->lpVtbl->Release(dev);
            if (FAILED(hr) || !dev1) {
                if (ppSwapChain && *ppSwapChain) {
                    (*ppSwapChain)->lpVtbl->Release(*ppSwapChain);
                    *ppSwapChain = NULL;
                }
                return hr;
            }
            *ppDevice = (UmeshuID3D10Device*)dev1;
        } else {
            *ppDevice = dev;
        }
    } else {
        dev->lpVtbl->Release(dev);
    }

    return S_OK;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CreateDevice(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT sdkVersion,
    UmeshuID3D10Device** ppDevice)
{
    if (sdkVersion != UMESHU_D3D10_SDK_VERSION) return E_INVALIDARG;
    return d3d10_create_device_common(
        pAdapter, driverType, software, flags, UMESHU_D3D10_FEATURE_LEVEL_10_0,
        NULL, NULL, ppDevice, 0);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CreateDeviceAndSwapChain(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT sdkVersion,
    UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D10Device** ppDevice)
{
    if (sdkVersion != UMESHU_D3D10_SDK_VERSION) return E_INVALIDARG;
    return d3d10_create_device_common(
        pAdapter, driverType, software, flags, UMESHU_D3D10_FEATURE_LEVEL_10_0,
        pSwapChainDesc, ppSwapChain, ppDevice, 0);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CreateDevice1(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT hardwareLevel,
    UINT sdkVersion,
    UmeshuID3D10Device1** ppDevice)
{
    (void)sdkVersion;
    if (!ppDevice) return E_INVALIDARG;
    return d3d10_create_device_common(
        pAdapter, driverType, software, flags, hardwareLevel,
        NULL, NULL, (UmeshuID3D10Device**)ppDevice, 1);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CreateDeviceAndSwapChain1(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    UINT hardwareLevel,
    UINT sdkVersion,
    UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D10Device1** ppDevice)
{
    (void)sdkVersion;
    if (!ppDevice) return E_INVALIDARG;
    return d3d10_create_device_common(
        pAdapter, driverType, software, flags, hardwareLevel,
        pSwapChainDesc, ppSwapChain, (UmeshuID3D10Device**)ppDevice, 1);
}

UMESHU_DLL_EXPORT LPCSTR UMESHU_STDCALL D3D10GetVertexShaderProfile(UmeshuID3D10Device* pDevice) {
    (void)pDevice;
    return "vs_4_0";
}

UMESHU_DLL_EXPORT LPCSTR UMESHU_STDCALL D3D10GetPixelShaderProfile(UmeshuID3D10Device* pDevice) {
    (void)pDevice;
    return "ps_4_0";
}

UMESHU_DLL_EXPORT LPCSTR UMESHU_STDCALL D3D10GetGeometryShaderProfile(UmeshuID3D10Device* pDevice) {
    (void)pDevice;
    return "gs_4_0";
}

#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
#endif
