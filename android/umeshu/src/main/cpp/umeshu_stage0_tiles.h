#ifndef UMESHU_STAGE0_TILES_H
#define UMESHU_STAGE0_TILES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct umeshu_stage0_frame {
    const char *producer_tag;
    uint32_t pid, generation;
    uint64_t frame_number;
    int32_t active_tile;
    uint32_t content_width, content_height; /* Zero uses the whole buffer. */
};

/* Coordinates in a black bar clamp to the nearest edge. Empty grids return -1. */
int32_t umeshu_stage0_tile_at(int32_t cx, int32_t cy, uint32_t width, uint32_t height);

/* Pixels are RGBA bytes in memory. A null clip repaints the entire buffer. */
void umeshu_stage0_render_tiles(uint32_t *pixels, uint32_t stride_pixels,
                               uint32_t width, uint32_t height,
                               const struct umeshu_stage0_frame *frame,
                               const int32_t clip[4]);

#ifdef __cplusplus
}
#endif
#endif
