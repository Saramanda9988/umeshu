#ifndef UMESHU_HOST_H
#define UMESHU_HOST_H

#include <stddef.h>
#include <stdint.h>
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
/* 更新内容尺寸并重新计算当前视口。成功返回 1，空句柄或零尺寸返回 0。 */
int32_t umeshu_host_session_set_content_size(UmeshuHostSession *session, uint32_t content_w,
                                             uint32_t content_h);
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

/* 扫描以 NUL 结尾的 UTF-8 路径。成功返回 0 并写出 UTF-8 JSON，由 umeshu_host_free_string 释放。
 * 失败时输出置空。-1 表示参数无效，-2 表示未找到主程序，-3 表示文件系统错误。 */
int32_t umeshu_profile_detect_dir_json(const char *game_dir, char **out_json);
/* 原样交还检测函数返回的字符串，每个字符串仅释放一次。允许传入 NULL。 */
void umeshu_host_free_string(char *ptr);
/* 返回 PE 架构位数 32 或 64。空指针、无效或未知的头部返回 0。 */
int32_t umeshu_profile_parse_pe_arch(const uint8_t *header, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* UMESHU_HOST_H */
