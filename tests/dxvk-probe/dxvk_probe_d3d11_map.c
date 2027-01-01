/*
 * dxvk_probe_d3d11_map.c — Standalone x86/x64 Windows PE probe exercising all
 * CPU-mappable Direct3D 11 resource classes:
 *   1. D3D11_USAGE_DYNAMIC buffer (multi-discard past suballocation wrap + NO_OVERWRITE)
 *   2. D3D11_USAGE_STAGING buffer (WRITE, READ_WRITE, READ)
 *   3. D3D11_USAGE_DYNAMIC linear 2D texture -> GPU CopyResource -> staging READ
 *   4. D3D11_USAGE_DYNAMIC non-linear 3D texture -> GPU CopyResource -> staging READ
 *   5. Clean COM teardown of all mapped resources
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "arm64ec.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../crates/umeshu-dxvk/include/umeshu_dxvk_d3d11_defs.h"

typedef HRESULT (WINAPI *pfn_create_dxgi_factory1_t)(UmeshuRefIID, void**);
typedef HRESULT (WINAPI *pfn_d3d11_create_dev_t)(
    UmeshuIDXGIAdapter1*, UINT, HMODULE, UINT, const UINT*, UINT, UINT,
    UmeshuID3D11Device**, UINT*, UmeshuID3D11DeviceContext**);

static void utf16_to_ascii(const WCHAR* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap && src[i] != 0; i++) {
        WCHAR c = src[i];
        dst[i] = (c >= 32 && c < 127 && c != '"' && c != '\\') ? (char)c : '?';
    }
    dst[i] = '\0';
}

int main(void) {
    int created = 0;
    int released = 0;
    int exit_code = 1;
    const char* error_stage = "none";

    HMODULE dxgi_mod = LoadLibraryA("dxgi.dll");
    HMODULE d3d11_mod = LoadLibraryA("d3d11.dll");
    HMODULE bridge_mod = GetModuleHandleA("dxvk_native.dll");

    HRESULT hr_factory = E_FAIL;
    HRESULT hr_adapter = E_FAIL;
    HRESULT hr_device = E_FAIL;
    HRESULT hr_dyn_buf = E_FAIL;
    HRESULT hr_stg_buf = E_FAIL;
    HRESULT hr_stg_rw = E_FAIL;
    HRESULT hr_dyn_tex2d = E_FAIL;
    HRESULT hr_stg_tex2d = E_FAIL;
    HRESULT hr_dyn_tex3d = E_FAIL;
    HRESULT hr_stg_tex3d = E_FAIL;

    int dyn_buf_ok = 0;
    int stg_rw_ok = 0;
    int dyn_tex2d_ok = 0;
    int dyn_tex3d_ok = 0;

    char adapter_name[128] = "";
    UINT vendor_id = 0, device_id = 0, feature_level = 0;

    UmeshuIDXGIFactory1* factory = NULL;
    UmeshuIDXGIAdapter1* adapter = NULL;
    UmeshuID3D11Device* device = NULL;
    UmeshuID3D11DeviceContext* ctx = NULL;
    UmeshuID3D11Buffer* dyn_buf = NULL;
    UmeshuID3D11Buffer* stg_buf = NULL;
    UmeshuID3D11Buffer* stg_rw = NULL;
    UmeshuID3D11Texture2D* dyn_tex2d = NULL;
    UmeshuID3D11Texture2D* stg_tex2d = NULL;
    UmeshuID3D11Resource* dyn_tex3d = NULL;
    UmeshuID3D11Resource* stg_tex3d = NULL;

    if (!dxgi_mod || !d3d11_mod) {
        error_stage = "load_dll";
        goto report;
    }

    pfn_create_dxgi_factory1_t fn_factory =
        (pfn_create_dxgi_factory1_t)(void*)GetProcAddress(dxgi_mod, "CreateDXGIFactory1");
    pfn_d3d11_create_dev_t fn_create_dev =
        (pfn_d3d11_create_dev_t)(void*)GetProcAddress(d3d11_mod, "D3D11CreateDevice");
    if (!fn_factory || !fn_create_dev) {
        error_stage = "get_proc_address";
        goto report;
    }

    hr_factory = fn_factory(&UMESHU_IID_IDXGIFactory1, (void**)&factory);
    if (FAILED(hr_factory) || !factory) { error_stage = "CreateDXGIFactory1"; goto report; }
    created++;

    hr_adapter = factory->lpVtbl->EnumAdapters1(factory, 0, &adapter);
    if (FAILED(hr_adapter) || !adapter) { error_stage = "EnumAdapters1"; goto report; }
    created++;

    {
        UMESHU_DXGI_ADAPTER_DESC1 adesc;
        memset(&adesc, 0, sizeof(adesc));
        if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &adesc))) {
            utf16_to_ascii(adesc.Description, adapter_name, sizeof(adapter_name));
            vendor_id = adesc.VendorId;
            device_id = adesc.DeviceId;
        }
    }

    {
        const UINT levels[] = {
            UMESHU_D3D_FEATURE_LEVEL_11_0,
            UMESHU_D3D_FEATURE_LEVEL_10_1,
            UMESHU_D3D_FEATURE_LEVEL_10_0
        };
        hr_device = fn_create_dev(
            adapter, UMESHU_D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
            levels, 3, UMESHU_D3D11_SDK_VERSION,
            &device, &feature_level, &ctx);
        if (FAILED(hr_device) || !device || !ctx) {
            error_stage = "D3D11CreateDevice";
            goto report;
        }
        created += 2;
    }

    /* 1. Dynamic buffer: 20x WRITE_DISCARD (wraps 16 suballocs/page) + WRITE_NO_OVERWRITE */
    {
        const UINT buf_size = 96u;
        UMESHU_D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = buf_size;
        bd.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
        bd.BindFlags = UMESHU_D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
        hr_dyn_buf = device->lpVtbl->CreateBuffer(device, &bd, NULL, &dyn_buf);
        if (FAILED(hr_dyn_buf) || !dyn_buf) { error_stage = "CreateBuffer(dynamic)"; goto report; }
        created++;

        bd.Usage = UMESHU_D3D11_USAGE_STAGING;
        bd.BindFlags = 0;
        bd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        hr_stg_buf = device->lpVtbl->CreateBuffer(device, &bd, NULL, &stg_buf);
        if (FAILED(hr_stg_buf) || !stg_buf) { error_stage = "CreateBuffer(staging_read)"; goto report; }
        created++;

        uint8_t expected[96];
        for (UINT iter = 0; iter < 20u; iter++) {
            UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
            memset(&mapped, 0, sizeof(mapped));
            HRESULT hr = ctx->lpVtbl->Map(
                ctx, (UmeshuID3D11Resource*)dyn_buf, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &mapped);
            if (FAILED(hr) || !mapped.pData) { error_stage = "Map(dyn_buf,DISCARD)"; goto report; }
            for (UINT i = 0; i < buf_size; i++) {
                expected[i] = (uint8_t)((iter * 17u + i * 3u + 5u) & 0xffu);
            }
            memcpy(mapped.pData, expected, buf_size);
            ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_buf, 0);
        }

        {
            UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
            memset(&mapped, 0, sizeof(mapped));
            HRESULT hr = ctx->lpVtbl->Map(
                ctx, (UmeshuID3D11Resource*)dyn_buf, 0, UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped);
            if (FAILED(hr) || !mapped.pData) { error_stage = "Map(dyn_buf,NO_OVERWRITE)"; goto report; }
            for (UINT i = 64u; i < buf_size; i++) {
                expected[i] ^= 0x5au;
                ((uint8_t*)mapped.pData)[i] = expected[i];
            }
            ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_buf, 0);
        }

        ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)stg_buf, (UmeshuID3D11Resource*)dyn_buf);
        {
            UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
            memset(&mapped, 0, sizeof(mapped));
            HRESULT hr = ctx->lpVtbl->Map(
                ctx, (UmeshuID3D11Resource*)stg_buf, 0, UMESHU_D3D11_MAP_READ, 0, &mapped);
            if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_buf,READ)"; goto report; }
            dyn_buf_ok = (memcmp(mapped.pData, expected, buf_size) == 0);
            ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_buf, 0);
            if (!dyn_buf_ok) { error_stage = "verify(dyn_buf)"; goto report; }
        }
    }

    /* 2. Staging buffer: WRITE -> READ_WRITE -> READ across full 4096-byte page */
    {
        const UINT rw_size = 4096u;
        UMESHU_D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = rw_size;
        bd.Usage = UMESHU_D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ | UMESHU_D3D11_CPU_ACCESS_WRITE;
        hr_stg_rw = device->lpVtbl->CreateBuffer(device, &bd, NULL, &stg_rw);
        if (FAILED(hr_stg_rw) || !stg_rw) { error_stage = "CreateBuffer(staging_rw)"; goto report; }
        created++;

        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
        memset(&mapped, 0, sizeof(mapped));
        HRESULT hr = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)stg_rw, 0, UMESHU_D3D11_MAP_WRITE, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_rw,WRITE)"; goto report; }
        for (UINT i = 0; i < rw_size; i++) {
            ((uint8_t*)mapped.pData)[i] = (uint8_t)((i * 7u + 13u) & 0xffu);
        }
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_rw, 0);

        memset(&mapped, 0, sizeof(mapped));
        hr = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)stg_rw, 0, UMESHU_D3D11_MAP_READ_WRITE, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_rw,READ_WRITE)"; goto report; }
        for (UINT i = 0; i < rw_size; i++) {
            if (((uint8_t*)mapped.pData)[i] != (uint8_t)((i * 7u + 13u) & 0xffu)) {
                ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_rw, 0);
                error_stage = "verify(stg_rw,READ_WRITE)";
                goto report;
            }
        }
        for (UINT i = rw_size - 64u; i < rw_size; i++) {
            ((uint8_t*)mapped.pData)[i] ^= 0xa5u;
        }
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_rw, 0);

        memset(&mapped, 0, sizeof(mapped));
        hr = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)stg_rw, 0, UMESHU_D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_rw,READ)"; goto report; }
        stg_rw_ok = 1;
        for (UINT i = 0; i < rw_size; i++) {
            uint8_t exp = (uint8_t)((i * 7u + 13u) & 0xffu);
            if (i >= rw_size - 64u) exp ^= 0xa5u;
            if (((const uint8_t*)mapped.pData)[i] != exp) {
                stg_rw_ok = 0;
                break;
            }
        }
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_rw, 0);
        if (!stg_rw_ok) { error_stage = "verify(stg_rw,READ)"; goto report; }
    }

    /* 3. Dynamic linear 2D texture (TDynamicLinearTexture) -> CopyResource -> staging READ */
    {
        const UINT tw = 16u, th = 16u;
        UMESHU_D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof(td));
        td.Width = tw;
        td.Height = th;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
        td.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
        hr_dyn_tex2d = device->lpVtbl->CreateTexture2D(device, &td, NULL, &dyn_tex2d);
        if (FAILED(hr_dyn_tex2d) || !dyn_tex2d) { error_stage = "CreateTexture2D(dynamic)"; goto report; }
        created++;

        td.Usage = UMESHU_D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        hr_stg_tex2d = device->lpVtbl->CreateTexture2D(device, &td, NULL, &stg_tex2d);
        if (FAILED(hr_stg_tex2d) || !stg_tex2d) { error_stage = "CreateTexture2D(staging)"; goto report; }
        created++;

        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
        memset(&mapped, 0, sizeof(mapped));
        HRESULT hr = ctx->lpVtbl->Map(
            ctx, (UmeshuID3D11Resource*)dyn_tex2d, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(dyn_tex2d,DISCARD)"; goto report; }
        for (UINT y = 0; y < th; y++) {
            uint8_t* row = (uint8_t*)mapped.pData + (size_t)y * mapped.RowPitch;
            for (UINT x = 0; x < tw; x++) {
                row[x * 4u + 0u] = (uint8_t)(x * 16u + 1u);
                row[x * 4u + 1u] = (uint8_t)(y * 16u + 2u);
                row[x * 4u + 2u] = (uint8_t)((x ^ y) * 11u);
                row[x * 4u + 3u] = 255u;
            }
        }
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)dyn_tex2d, 0);

        ctx->lpVtbl->CopyResource(ctx, (UmeshuID3D11Resource*)stg_tex2d, (UmeshuID3D11Resource*)dyn_tex2d);
        memset(&mapped, 0, sizeof(mapped));
        hr = ctx->lpVtbl->Map(ctx, (UmeshuID3D11Resource*)stg_tex2d, 0, UMESHU_D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_tex2d,READ)"; goto report; }
        dyn_tex2d_ok = 1;
        for (UINT y = 0; y < th && dyn_tex2d_ok; y++) {
            const uint8_t* row = (const uint8_t*)mapped.pData + (size_t)y * mapped.RowPitch;
            for (UINT x = 0; x < tw; x++) {
                if (row[x * 4u + 0u] != (uint8_t)(x * 16u + 1u) ||
                    row[x * 4u + 1u] != (uint8_t)(y * 16u + 2u) ||
                    row[x * 4u + 2u] != (uint8_t)((x ^ y) * 11u) ||
                    row[x * 4u + 3u] != 255u) {
                    dyn_tex2d_ok = 0;
                    break;
                }
            }
        }
        ctx->lpVtbl->Unmap(ctx, (UmeshuID3D11Resource*)stg_tex2d, 0);
        if (!dyn_tex2d_ok) { error_stage = "verify(dyn_tex2d)"; goto report; }
    }

    /* 4. Dynamic 3D texture (DynamicTexture non-linear buffer path) -> CopyResource -> staging READ */
    {
        const UINT tw = 4u, th = 4u, td3 = 2u;
        UMESHU_D3D11_TEXTURE3D_DESC desc3;
        memset(&desc3, 0, sizeof(desc3));
        desc3.Width = tw;
        desc3.Height = th;
        desc3.Depth = td3;
        desc3.MipLevels = 1;
        desc3.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
        desc3.Usage = UMESHU_D3D11_USAGE_DYNAMIC;
        desc3.BindFlags = UMESHU_D3D11_BIND_SHADER_RESOURCE;
        desc3.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_WRITE;
        hr_dyn_tex3d = device->lpVtbl->CreateTexture3D(device, &desc3, NULL, (void**)&dyn_tex3d);
        if (FAILED(hr_dyn_tex3d) || !dyn_tex3d) { error_stage = "CreateTexture3D(dynamic)"; goto report; }
        created++;

        desc3.Usage = UMESHU_D3D11_USAGE_STAGING;
        desc3.BindFlags = 0;
        desc3.CPUAccessFlags = UMESHU_D3D11_CPU_ACCESS_READ;
        hr_stg_tex3d = device->lpVtbl->CreateTexture3D(device, &desc3, NULL, (void**)&stg_tex3d);
        if (FAILED(hr_stg_tex3d) || !stg_tex3d) { error_stage = "CreateTexture3D(staging)"; goto report; }
        created++;

        UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
        memset(&mapped, 0, sizeof(mapped));
        HRESULT hr = ctx->lpVtbl->Map(ctx, dyn_tex3d, 0, UMESHU_D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(dyn_tex3d,DISCARD)"; goto report; }
        for (UINT z = 0; z < td3; z++) {
            for (UINT y = 0; y < th; y++) {
                uint8_t* row = (uint8_t*)mapped.pData + (size_t)z * mapped.DepthPitch + (size_t)y * mapped.RowPitch;
                for (UINT x = 0; x < tw; x++) {
                    row[x * 4u + 0u] = (uint8_t)(0x20u + z * 0x40u + x);
                    row[x * 4u + 1u] = (uint8_t)(0x10u + y * 0x20u);
                    row[x * 4u + 2u] = (uint8_t)(0x90u + z * 7u + x + y);
                    row[x * 4u + 3u] = 255u;
                }
            }
        }
        ctx->lpVtbl->Unmap(ctx, dyn_tex3d, 0);

        ctx->lpVtbl->CopyResource(ctx, stg_tex3d, dyn_tex3d);
        memset(&mapped, 0, sizeof(mapped));
        hr = ctx->lpVtbl->Map(ctx, stg_tex3d, 0, UMESHU_D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) { error_stage = "Map(stg_tex3d,READ)"; goto report; }
        dyn_tex3d_ok = 1;
        for (UINT z = 0; z < td3 && dyn_tex3d_ok; z++) {
            for (UINT y = 0; y < th && dyn_tex3d_ok; y++) {
                const uint8_t* row =
                    (const uint8_t*)mapped.pData + (size_t)z * mapped.DepthPitch + (size_t)y * mapped.RowPitch;
                for (UINT x = 0; x < tw; x++) {
                    if (row[x * 4u + 0u] != (uint8_t)(0x20u + z * 0x40u + x) ||
                        row[x * 4u + 1u] != (uint8_t)(0x10u + y * 0x20u) ||
                        row[x * 4u + 2u] != (uint8_t)(0x90u + z * 7u + x + y) ||
                        row[x * 4u + 3u] != 255u) {
                        dyn_tex3d_ok = 0;
                        break;
                    }
                }
            }
        }
        ctx->lpVtbl->Unmap(ctx, stg_tex3d, 0);
        if (!dyn_tex3d_ok) { error_stage = "verify(dyn_tex3d)"; goto report; }
    }

    ctx->lpVtbl->Flush(ctx);
    exit_code = 0;

report:
    if (!bridge_mod) bridge_mod = GetModuleHandleA("dxvk_native.dll");
    if (stg_tex3d)  { stg_tex3d->lpVtbl->Release(stg_tex3d); released++; }
    if (dyn_tex3d)  { dyn_tex3d->lpVtbl->Release(dyn_tex3d); released++; }
    if (stg_tex2d)  { stg_tex2d->lpVtbl->Release(stg_tex2d); released++; }
    if (dyn_tex2d)  { dyn_tex2d->lpVtbl->Release(dyn_tex2d); released++; }
    if (stg_rw)     { stg_rw->lpVtbl->Release(stg_rw); released++; }
    if (stg_buf)    { stg_buf->lpVtbl->Release(stg_buf); released++; }
    if (dyn_buf)    { dyn_buf->lpVtbl->Release(dyn_buf); released++; }
    if (ctx)        { ctx->lpVtbl->Release(ctx); released++; }
    if (device)     { device->lpVtbl->Release(device); released++; }
    if (adapter)    { adapter->lpVtbl->Release(adapter); released++; }
    if (factory)    { factory->lpVtbl->Release(factory); released++; }

    printf(
        "{\n"
        "  \"probe\": \"dxvk_probe_d3d11_map\",\n"
        "  \"arch\": \"%s\",\n"
        "  \"ok\": %s,\n"
        "  \"error_stage\": \"%s\",\n"
        "  \"dlls\": {\"dxgi\": %s, \"d3d11\": %s, \"dxvk_native_bridge\": %s, \"d3d_arm64ec\": %s},\n"
        "  \"adapter\": {\"name\": \"%s\", \"vendor_id\": \"0x%04x\", \"device_id\": \"0x%04x\"},\n"
        "  \"feature_level\": \"0x%04x\",\n"
        "  \"checks\": {\"dynamic_buffer\": %s, \"staging_buffer_rw\": %s, \"dynamic_linear_tex2d\": %s, \"dynamic_tex3d\": %s},\n"
        "  \"hresults\": {\n"
        "    \"CreateDXGIFactory1\": \"0x%08x\",\n"
        "    \"EnumAdapters1\": \"0x%08x\",\n"
        "    \"D3D11CreateDevice\": \"0x%08x\",\n"
        "    \"CreateDynBuf\": \"0x%08x\",\n"
        "    \"CreateStgBuf\": \"0x%08x\",\n"
        "    \"CreateStgRW\": \"0x%08x\",\n"
        "    \"CreateDynTex2D\": \"0x%08x\",\n"
        "    \"CreateStgTex2D\": \"0x%08x\",\n"
        "    \"CreateDynTex3D\": \"0x%08x\",\n"
        "    \"CreateStgTex3D\": \"0x%08x\"\n"
        "  },\n"
        "  \"resources\": {\"created\": %d, \"released\": %d}\n"
        "}\n",
        (sizeof(void*) == 4 ? "x86" : "x64"),
        (exit_code == 0 ? "true" : "false"),
        error_stage,
        dxgi_mod ? "true" : "false",
        d3d11_mod ? "true" : "false",
        bridge_mod ? "true" : "false", probe_arm64ec(d3d11_mod),
        adapter_name, vendor_id, device_id,
        feature_level,
        dyn_buf_ok ? "true" : "false",
        stg_rw_ok ? "true" : "false",
        dyn_tex2d_ok ? "true" : "false",
        dyn_tex3d_ok ? "true" : "false",
        (unsigned)hr_factory, (unsigned)hr_adapter, (unsigned)hr_device,
        (unsigned)hr_dyn_buf, (unsigned)hr_stg_buf, (unsigned)hr_stg_rw,
        (unsigned)hr_dyn_tex2d, (unsigned)hr_stg_tex2d,
        (unsigned)hr_dyn_tex3d, (unsigned)hr_stg_tex3d,
        created, released);
    return exit_code;
}
