#pragma once
#include <cstdint>

#if __has_include("../../../upstream/dxmt/src/winemetal/umeshu_wsi.h")
#include "../../../upstream/dxmt/src/winemetal/umeshu_wsi.h"
#else
// Standalone host builds without submodules.
struct umeshu_macdrv_metal_api_v1 {
  uint32_t version;
  uint32_t struct_size;
  void *(*acquire_surface)(void *hwnd, void *mtl_device, void **out_metal_layer);
  void (*release_surface)(void *surface_handle);
  void *(*get_metal_layer)(void *surface_handle);
  int (*resize_surface)(void *surface_handle, uint32_t width, uint32_t height);
  int (*get_client_size)(void *hwnd, uint32_t *out_width, uint32_t *out_height);
};

struct DxmtUmeshuWsiCallbacks {
  uint32_t struct_size;
  uint32_t version; /* = 1 */
  void (*get_display_mode)(uint32_t *width, uint32_t *height, uint32_t *refresh_mhz);
  void (*get_window_size)(uint64_t hwnd, uint32_t *width, uint32_t *height);
  int (*is_window)(uint64_t hwnd);
  void *(*create_metal_surface)(uint64_t hwnd, void *mtl_device, void **out_metal_layer);
  void (*destroy_metal_surface)(void *surface_handle);
  void (*resize_window)(uint64_t hwnd, uint32_t width, uint32_t height);
};

#endif

namespace umeshu::dxmt_native {
static_assert(sizeof(DxmtUmeshuWsiCallbacks) == 8 + 6 * sizeof(void*));
static_assert(sizeof(umeshu_macdrv_metal_api_v1) == 8 + 5 * sizeof(void*));
const umeshu_macdrv_metal_api_v1* macdrvMetal();

} // namespace umeshu::dxmt_native
