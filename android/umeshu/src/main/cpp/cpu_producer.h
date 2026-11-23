#ifndef UMESHU_CPU_PRODUCER_H
#define UMESHU_CPU_PRODUCER_H

#include <android/native_window.h>
#include "umeshu_stage0_tiles.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cpu_producer;
/* On success the producer owns a window reference until destroy. */
int cpu_producer_create(struct cpu_producer **out, ANativeWindow *window,
                        int32_t width, int32_t height);
int cpu_producer_render(struct cpu_producer *producer, const struct umeshu_stage0_frame *frame);
void cpu_producer_destroy(struct cpu_producer *producer);

#ifdef __cplusplus
}
#endif
#endif
