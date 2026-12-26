#pragma once

/*
 * Minimal Wine Unix library export ABI declarations.
 *
 * Matches upstream Wine 11.0 include/wine/unixlib.h so libwine_dxvk_native.so
 * can be built independently of the Wine build tree while remaining 100%
 * ABI-compatible with Wine's ntdll/wow64 unix call loader.
 */

#include <stdint.h>

extern "C" {

typedef int32_t wine_ntstatus_t;
typedef wine_ntstatus_t (*wine_unixlib_entry_t)(void* args);

#define WINE_STATUS_SUCCESS           ((wine_ntstatus_t)0x00000000)
#define WINE_STATUS_INVALID_PARAMETER ((wine_ntstatus_t)0xC000000D)

#if defined(__GNUC__) || defined(__clang__)
#  define WINE_UNIX_EXPORT __attribute__((visibility("default")))
#else
#  define WINE_UNIX_EXPORT
#endif

extern WINE_UNIX_EXPORT const wine_unixlib_entry_t __wine_unix_call_funcs[];
extern WINE_UNIX_EXPORT const wine_unixlib_entry_t __wine_unix_call_wow64_funcs[];

}
