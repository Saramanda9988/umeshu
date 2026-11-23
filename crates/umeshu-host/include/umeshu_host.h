#ifndef UMESHU_HOST_H
#define UMESHU_HOST_H

#include "umeshu_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 不透明会话句柄。调用方负责同步访问，所有输出缓冲须独立且对齐。 */
typedef struct UmeshuHostSession UmeshuHostSession;

/* 按游戏内容像素尺寸创建会话。 */
UmeshuHostSession *umeshu_host_session_new(uint32_t content_w, uint32_t content_h);
/* 释放句柄，允许传入空指针。 */
void umeshu_host_session_free(UmeshuHostSession *session);
/* 成功写出 [x, y, 宽, 高] 时返回 1，否则返回 0。 */
int32_t umeshu_host_session_set_view_size(UmeshuHostSession *session, uint32_t view_w,
                                          uint32_t view_h, int32_t *out_rect4);
/* 成功写出游戏坐标与色块编号时返回 1，否则返回 0。 */
int32_t umeshu_host_session_map_touch(const UmeshuHostSession *session, float view_x, float view_y,
                                      int32_t *out_cx, int32_t *out_cy, int32_t *out_tile);
/* 成功写出交付负载时返回 0，参数无效或代号耗尽时返回负值。 */
int32_t umeshu_host_session_begin_surface(UmeshuHostSession *session, uint32_t view_w,
                                          uint32_t view_h, uint32_t producer, uint32_t delivery_mode,
                                          uint32_t flags, struct umeshu_surface_delivered_payload *out_payload);
/* 成功写出释放负载时返回 1，已分离时返回 0，参数无效时返回负值。 */
int32_t umeshu_host_session_begin_release(UmeshuHostSession *session, uint32_t reason,
                                          struct umeshu_surface_release_payload *out_payload);
/* 接受确认返回 1，忽略旧代返回 2，参数或确认无效返回负值。 */
int32_t umeshu_host_session_handle_ack(UmeshuHostSession *session, const struct umeshu_surface_ack_payload *ack);
/* 返回最近交付的代号，空句柄或未交付时返回 0。 */
uint32_t umeshu_host_session_current_generation(const UmeshuHostSession *session);

#ifdef __cplusplus
}
#endif
#endif /* UMESHU_HOST_H */
