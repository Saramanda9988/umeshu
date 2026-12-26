/*
 * dxvk_native.dll — Wine builtin PE bridge for Umeshu ARM64 native DXVK.
 *
 * Stamped with Wine's 32-byte "Wine builtin DLL" DOS stub signature and placed
 * under <WINEDLLPATH>/i386-windows/dxvk_native.dll so Wine pairs it with
 * libwine_dxvk_native.so (Android WINEUNIXLIBDIR) or aarch64-unix/dxvk_native.so
 * (Linux AArch64).
 *
 * Runs inside the game process: installs no signal handlers and has zero
 * runtime dependencies beyond ntdll.dll and kernel32.dll.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#include "umeshu_dxvk_abi.h"

#define UMESHU_MEMORY_WINE_UNIX_FUNCS 1000u

typedef LONG NTSTATUS;
typedef uint64_t wine_unixlib_handle_t;

typedef NTSTATUS (WINAPI *pfn_nt_query_virtual_memory_t)(
    HANDLE process_handle,
    const void* base_address,
    uint32_t info_class,
    void* buffer,
    SIZE_T length,
    SIZE_T* result_length);

typedef NTSTATUS (WINAPI *pfn_wine_unix_call_dispatcher_t)(
    wine_unixlib_handle_t handle,
    unsigned int code,
    void* args);

static HMODULE g_self_module = NULL;
static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static wine_unixlib_handle_t g_unixlib_handle = 0;
static pfn_wine_unix_call_dispatcher_t g_unix_dispatcher = NULL;
static NTSTATUS g_init_status = (NTSTATUS)0xC0000135L; /* STATUS_DLL_NOT_FOUND */

static BOOL CALLBACK init_unix_bridge_once(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once;
    (void)param;
    (void)ctx;

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        g_init_status = (NTSTATUS)0xC0000135L;
        return TRUE;
    }

    pfn_nt_query_virtual_memory_t nt_qvm =
        (pfn_nt_query_virtual_memory_t)(void*)GetProcAddress(ntdll, "NtQueryVirtualMemory");
    void** dispatcher_slot =
        (void**)(void*)GetProcAddress(ntdll, "__wine_unix_call_dispatcher");

    if (!nt_qvm || !dispatcher_slot || !*dispatcher_slot || !g_self_module) {
        g_init_status = (NTSTATUS)0xC0000139L; /* STATUS_ENTRYPOINT_NOT_FOUND */
        return TRUE;
    }

    g_unix_dispatcher = (pfn_wine_unix_call_dispatcher_t)(*dispatcher_slot);
    g_init_status = nt_qvm(
        GetCurrentProcess(),
        (const void*)g_self_module,
        UMESHU_MEMORY_WINE_UNIX_FUNCS,
        &g_unixlib_handle,
        sizeof(g_unixlib_handle),
        NULL);
    return TRUE;
}

__declspec(dllexport) int32_t __cdecl umeshu_dxvk_bridge_init(void) {
    InitOnceExecuteOnce(&g_init_once, init_unix_bridge_once, NULL, NULL);
    return (g_init_status == 0 && g_unixlib_handle != 0 && g_unix_dispatcher != NULL) ? 0 : -1;
}

__declspec(dllexport) int32_t __cdecl umeshu_dxvk_bridge_call(void* params) {
    if (!params) {
        return (int32_t)0x80070057u; /* E_INVALIDARG */
    }
    if (umeshu_dxvk_bridge_init() != 0) {
        umeshu_dxvk_call_header_t* hdr = (umeshu_dxvk_call_header_t*)params;
        hdr->hresult = (int32_t)0x80004005u; /* E_FAIL */
        return hdr->hresult;
    }
    NTSTATUS st = g_unix_dispatcher(g_unixlib_handle, UMESHU_DXVK_UNIX_DISPATCH, params);
    umeshu_dxvk_call_header_t* hdr = (umeshu_dxvk_call_header_t*)params;
    if (st != 0) {
        hdr->hresult = (int32_t)0x80004005u;
        return hdr->hresult;
    }
    return hdr->hresult;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_self_module = (HMODULE)instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
