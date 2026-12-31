#pragma once

#include "umeshu_macos.h"

// Internal socket worker to compositor interface. The compositor owns all
// layer state, including layout changes initiated by the view thread.
void updatePopup(UmeshuMacHost *, uint32_t pid, const umeshu_window_geometry_payload &);
void removePopup(UmeshuMacHost *, uint32_t pid, uint64_t window);
int presentPopup(UmeshuMacHost *, uint32_t pid, uint64_t window, const uint8_t *rgba,
                 uint32_t surface, uint32_t width, uint32_t height, uint32_t stride,
                 const umeshu_dirty_rect *, uint32_t count);
