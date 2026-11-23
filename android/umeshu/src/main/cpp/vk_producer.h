#ifndef UMESHU_STAGE0_VK_PRODUCER_H
#define UMESHU_STAGE0_VK_PRODUCER_H

#include <android/native_window.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct vk_producer;
struct umeshu_stage0_frame;

/* The producer retains its own window reference. Serialize calls on a producer. */
int vk_producer_create(struct vk_producer **out, ANativeWindow *window,
                       int32_t width, int32_t height, const char *turnip_path);
int vk_producer_render(struct vk_producer *producer, const struct umeshu_stage0_frame *frame);
void vk_producer_destroy(struct vk_producer *producer);

#ifdef __cplusplus
}
#endif
#endif
