#include "cpu_producer.h"

#include <errno.h>
#include <stdlib.h>

struct cpu_producer {
    ANativeWindow *window;
    int32_t width, height;
    int32_t previous_tile;
    int has_frame;
};

int cpu_producer_create(struct cpu_producer **out, ANativeWindow *window,
                        int32_t width, int32_t height) {
    if (!out) return -EINVAL;
    *out = NULL;
    if (!window || width <= 0 || height <= 0) return -EINVAL;
    struct cpu_producer *p = calloc(1, sizeof(*p));
    if (!p) return -ENOMEM;
    int rc = ANativeWindow_setBuffersGeometry(window, width, height, WINDOW_FORMAT_RGBA_8888);
    if (rc != 0) { free(p); return rc; }
    ANativeWindow_acquire(window);
    p->window = window;
    p->width = width;
    p->height = height;
    *out = p;
    return 0;
}

static int32_t clamp_edge(int32_t edge, int32_t limit) {
    if (edge < 0) return 0;
    return edge > limit ? limit : edge;
}

int cpu_producer_render(struct cpu_producer *p, const struct umeshu_stage0_frame *frame) {
    if (!p || !frame) return -EINVAL;
    ARect dirty = {0, 0, p->width, p->height};
    /* With vertical letterboxing, tile row boundaries are relative to the viewport. */
    int full_height = !frame->content_width || !frame->content_height ||
        (uint64_t)p->width * frame->content_height >= (uint64_t)p->height * frame->content_width;
    if (p->has_frame && full_height) {
        /* The header is contained in row zero. Redraw through the last tile
           whose highlight changed, including the previous selection. */
        int last_row = 0;
        if (frame->active_tile != p->previous_tile) {
            if (p->previous_tile >= 0 && p->previous_tile < 16) last_row = p->previous_tile / 4;
            if (frame->active_tile >= 0 && frame->active_tile < 16 &&
                frame->active_tile / 4 > last_row) last_row = frame->active_tile / 4;
        }
        dirty.bottom = (int32_t)(((int64_t)p->height * (last_row + 1) + 3) / 4);
    }
    ANativeWindow_Buffer buffer;
    int rc = ANativeWindow_lock(p->window, &buffer, &dirty);
    if (rc != 0) return rc;
    int valid = buffer.bits && buffer.width > 0 && buffer.height > 0 &&
                buffer.stride >= buffer.width && buffer.format == WINDOW_FORMAT_RGBA_8888;
    if (valid) {
        const int32_t clip[4] = {clamp_edge(dirty.left, buffer.width),
                                 clamp_edge(dirty.top, buffer.height),
                                 clamp_edge(dirty.right, buffer.width),
                                 clamp_edge(dirty.bottom, buffer.height)};
        umeshu_stage0_render_tiles(buffer.bits, (uint32_t)buffer.stride,
                                  (uint32_t)buffer.width, (uint32_t)buffer.height, frame, clip);
    }
    rc = ANativeWindow_unlockAndPost(p->window);
    p->has_frame = valid && rc == 0 && buffer.width == p->width && buffer.height == p->height;
    if (p->has_frame) p->previous_tile = frame->active_tile;
    return rc != 0 ? rc : valid ? 0 : -EINVAL;
}

void cpu_producer_destroy(struct cpu_producer *p) {
    if (!p) return;
    ANativeWindow_release(p->window);
    free(p);
}
