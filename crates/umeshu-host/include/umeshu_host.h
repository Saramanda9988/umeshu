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
/* 更新缩放模式（0=Fit, 1=Integer, 2=Stretch）。
 * 返回值：1 表示已更新模式并向非空 out_rect4 写出有效视口 [x, y, 宽, 高]；
 * 0 表示模式已更新但未写出矩形（out_rect4 为 NULL 或视图/内容尺寸尚未就绪）；
 * -1 表示 session 为空或 mode 无效。 */
int32_t umeshu_host_session_set_scaling_mode(UmeshuHostSession *session, uint32_t mode,
                                             int32_t *out_rect4);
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

/* 扫描以 NUL 结尾的 UTF-8 路径。成功返回 0 并写出 GameFacts v1 UTF-8 JSON，
 * 由 umeshu_host_free_string 释放。失败时输出置空。
 * -1 表示参数无效，-2 表示未找到主程序，-3 表示 I/O 或其他错误。 */
int32_t umeshu_profile_detect_dir_json(const char *game_dir, char **out_json);
/* 迁移旧版 LaunchProfile JSON 或解析 v1 组合 JSON 为 MigratedProfile UTF-8 JSON。
 * 成功返回 0 并写出由 umeshu_host_free_string 释放的字符串；失败时输出置空。
 * -1 表示参数无效，-2 表示不支持的 schema_version，-3 表示解析或迁移错误。 */
int32_t umeshu_profile_migrate_legacy_json(const char *legacy_json, char **out_json);
/* 合并 GameFacts / GameSettings / DeviceCaps JSON 并生成 LaunchPlan。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": <LaunchPlan>}；
 * 失败返回负值（-1 表示空指针或非 UTF-8 参数，-2 表示 JSON 解析失败，-3 表示规划或校验失败）
 * 并写出 {"error": "<message>"}。 */
int32_t umeshu_launch_plan_json(const char *facts_json, const char *settings_json,
                                const char *caps_json, char **out_json);
/* 解析并校验 LaunchPlan JSON。
 * 有效时返回 0 并将非空 out_error 置为 NULL；
 * 失败时返回负值（-1 表示参数无效，-2 表示 JSON 解析失败，-3 表示校验失败）
 * 并向非空 out_error 写出由 umeshu_host_free_string 释放的 UTF-8 错误信息。 */
int32_t umeshu_launch_validate_plan_json(const char *plan_json, char **out_error);
/* 序列化设置表单模式清单（SettingsSchema）为 UTF-8 JSON，由 umeshu_host_free_string 释放。
 * 成功返回 0，out_json 为空时返回 -1。 */
int32_t umeshu_launch_settings_schema_json(char **out_json);
/* 把 prefix 的 drive_c/windows 中与 wine_dll_dir 下 *-windows 模块逐字节相同的副本替换为
 * 指向共享模块的符号链接，并删除指向已不存在模块的旧链接。仅当 wineserver 可执行文件
 * 带有写时复制保护标记时执行；调用期间不得有使用该 prefix 的 Wine 进程。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"linked", "already_linked", "removed", "bytes_saved"}；
 * 失败返回负值（-1 表示参数无效，-2 表示 wineserver 不带保护且未修改 prefix，
 * -3 表示读写失败且已替换的链接保持有效）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_link_prefix_modules(const char *prefix, const char *wine_dll_dir,
                                        const char *wineserver, char **out_json);
/* 原样交还上述函数返回的堆分配字符串，每个字符串仅释放一次。允许传入 NULL。 */
void umeshu_host_free_string(char *ptr);
/* 返回 PE 架构位数 32 或 64。空指针、无效或未知的头部返回 0。 */
int32_t umeshu_profile_parse_pe_arch(const uint8_t *header, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* UMESHU_HOST_H */
