#ifndef UMESHU_HOST_H
#define UMESHU_HOST_H

#include <stddef.h>
#include <stdint.h>
#include "umeshu_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Session diagnostics. Free returned JSON with umeshu_host_free_string.
 * open returns {"handle": uint64, "socket": string}, or NULL on failure.
 * read accepts a JSON object with supervisor context and returns a snapshot.
 * Pass finish=1 once to close, even on cancellation. Handle 0 is host-only. */
char *umeshu_host_diagnostics_open(const char *directory);
char *umeshu_host_diagnostics_read(uint64_t handle, const char *context, int32_t finish);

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
/* 更新缩放模式（0=Fit, 1=Integer, 2=Stretch, 3=Fill）。
 * Fill 等比居中铺满视图。目标矩形的 x 或 y 可为负数，由视图裁剪超出部分。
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
/* 规划前合并 LaunchOverrides。overrides_json 为 NULL 或空字符串时采用原始设置。
 * 返回码、JSON 格式和字符串释放约定与 umeshu_launch_plan_json 相同。 */
int32_t umeshu_launch_plan_with_overrides_json(const char *facts_json,
                                               const char *settings_json,
                                               const char *overrides_json,
                                               const char *caps_json,
                                               char **out_json);
/* 解析并校验 LaunchPlan JSON。
 * 有效时返回 0 并将非空 out_error 置为 NULL；
 * 失败时返回负值（-1 表示参数无效，-2 表示 JSON 解析失败，-3 表示校验失败）
 * 并向非空 out_error 写出由 umeshu_host_free_string 释放的 UTF-8 错误信息。 */
int32_t umeshu_launch_validate_plan_json(const char *plan_json, char **out_error);
/* 将 LaunchOverrides JSON 合并到 LaunchPlan JSON 并校验结果。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": <LaunchPlan>}；
 * 失败返回负值（-1 表示空指针或非 UTF-8 参数，-2 表示 JSON 解析失败，
 * -3 表示覆盖合并、校验或序列化失败）并写出 {"error": "<message>"}。 */
int32_t umeshu_launch_apply_overrides_json(const char *plan_json, const char *overrides_json,
                                           char **out_json);
/* 序列化设置表单模式清单（SettingsSchema）为 UTF-8 JSON，由 umeshu_host_free_string 释放。
 * 成功返回 0，out_json 为空时返回 -1。 */
int32_t umeshu_launch_settings_schema_json(char **out_json);
/* 按 umeshu-launch 的 resolve_display_plan 规则解析虚拟桌面像素尺寸与最大刷新率。
 * screen_width_px / screen_height_px / screen_refresh_mhz 为 0 时采用无显示器默认值；
 * virtual_width 与 virtual_height 均为 0 表示按屏幕自动推导，均大于 0 表示显式虚拟桌面；
 * 仅一侧为 0 或任一输出指针为空时返回 -1，成功返回 0。 */
int32_t umeshu_launch_resolve_display_plan(uint32_t screen_width_px, uint32_t screen_height_px,
                                           uint32_t screen_refresh_mhz, uint32_t virtual_width,
                                           uint32_t virtual_height, uint32_t *out_virtual_width,
                                           uint32_t *out_virtual_height,
                                           uint32_t *out_max_refresh_mhz);
/* 把 prefix 的 drive_c/windows 中与 wine_dll_dir 下 *-windows 模块逐字节相同的副本替换为
 * 指向共享模块的符号链接，并删除指向已不存在模块的旧链接。仅当 wineserver 可执行文件
 * 带有写时复制保护标记时执行；调用期间不得有使用该 prefix 的 Wine 进程。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"linked", "already_linked", "removed", "bytes_saved"}；
 * 失败返回负值（-1 表示参数无效，-2 表示 wineserver 不带保护且未修改 prefix，
 * -3 表示读写失败且已替换的链接保持有效）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_link_prefix_modules(const char *prefix, const char *wine_dll_dir,
                                        const char *wineserver, char **out_json);
/* 将 RegistryEntry JSON 数组离线写入 prefix 下的 system.reg / user.reg / userdef.reg。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-2 表示 JSON 解析失败，-3 表示 I/O 失败）
 * 并向非空 out_error 写出由 umeshu_host_free_string 释放的 UTF-8 错误信息。 */
int32_t umeshu_host_patch_registry_json(const char *prefix, const char *entries_json,
                                        char **out_error);
/* 在 system.reg 中禁用不需要的桌面后台服务并移除 winemenubuilder 启动项。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prune_desktop_services(const char *prefix, char **out_error);
/* 使用 safe_prefix_id 净化 prefix_id 并解析其在 prefix_root 下的目录路径。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": "<path>"}；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 或序列化失败）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_prefix_resolve_dir_json(const char *prefix_root, const char *prefix_id,
                                            char **out_json);
/* 列出 prefix_root 下所有安全命名的 prefix 元数据数组（PrefixInfo）。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": [<PrefixInfo>...]}；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 或序列化失败）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_prefix_list_json(const char *prefix_root, char **out_json);
/* 使用 safe_prefix_id 查询单个 prefix 的元数据（不存在时返回 null）。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": <PrefixInfo | null>}；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 或序列化失败）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_prefix_get_json(const char *prefix_root, const char *prefix_id,
                                    char **out_json);
/* 使用 safe_prefix_id 加锁并安全删除未使用的 prefix 目录树（不跟随符号链接）。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_delete(const char *prefix_root, const char *prefix_id,
                                  char **out_error);
/* 使用 safe_prefix_id 加锁并清空指定 prefix 目录以便下次启动重新初始化。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_reset(const char *prefix_root, const char *prefix_id,
                                 char **out_error);
/* 使用 safe_prefix_id 扫描指定 prefix 下 drive_c/users 中的存档目录路径列表。
 * 当 out_json 非空时总是写出由 umeshu_host_free_string 释放的 UTF-8 JSON：
 * 成功返回 0 并写出 {"ok": ["<path>", ...]}（目录不存在时为空数组）；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 或序列化失败）并写出 {"error": "<message>"}。 */
int32_t umeshu_host_prefix_discover_saves_json(const char *prefix_root, const char *prefix_id,
                                               char **out_json);
/* Include existing save folders under game_dir. Same result and ownership as above. */
int32_t umeshu_host_prefix_discover_saves_with_game_json(const char *prefix_root, const char *prefix_id,
                                                         const char *game_dir, char **out_json);
/* Both disc operations take an exclusive prefix lock. Stop wineserver first.
 * Inputs are nonempty UTF-8 paths. Return 0 on success, -1 on invalid arguments,
 * -3 on lock or I/O failure. Free returned strings with umeshu_host_free_string.
 * Mount requires out_json and writes {"ok":"D:"} or {"error":"..."}.
 * Unmount is idempotent and writes NULL or plain text to optional out_error. */
int32_t umeshu_host_mount_disc_image_json(const char *prefix, const char *source, char **out_json);
int32_t umeshu_host_unmount_prefix_discs(const char *prefix, char **out_error);
/* Return 1 for valid Wine hives, 0 otherwise. Set platform to "android" or
 * "macos" to additionally require a matching packaged template manifest. */
int32_t umeshu_host_prefix_valid_template(const char *directory, const char *platform);
/* Clone the template or refresh runtime files only when template_dir is NULL.
 * The caller must set WINE_DLL_DIR to wine_dir/lib/wine for wineserver.
 * Only a server with module COW support permits sharing. Other servers and
 * the legacy entry points below install private files. Free optional out_error
 * with umeshu_host_free_string. Returns 0, -1 (invalid paths) or -3 (I/O). */
int32_t umeshu_host_prefix_install_runtime(const char *template_dir, const char *prefix,
                                           const char *wine_dir, const char *wineserver,
                                           char **out_error);
/* 从已剥离二进制的模板目录克隆 prefix，创建标准目录与 dosdevices 链接，
 * 同步 Wine 运行时模块副本，原子复制基础注册表并禁用 Wine 自动更新。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_clone_template(const char *template_dir, const char *prefix,
                                          const char *wine_dir, char **out_error);
/* 将 wine_dir 中的 PE 模块、驱动、explorer.exe、NLS 与 WinMD 复制到 prefix。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_sync_runtime_links(const char *prefix, const char *wine_dir,
                                              char **out_error);
/* 向 prefix/.update-timestamp 原子写入 "disable\n" 以禁用 Wine 自动更新。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_disable_auto_update(const char *prefix, char **out_error);
/* 移除模板目录中的常规 PE/NLS 二进制文件（保留子目录与符号链接）。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_strip_template_binaries(const char *dir, char **out_error);
/* 按 LaunchPlan JSON 清理过期游戏字体、准备环境变量目录并原子写入计划文件。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-2 表示 JSON 解析失败，-3 表示 I/O 失败）
 * 并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_prepare_planned_files_json(const char *prefix, const char *plan_json,
                                                      char **out_error);
/* 将单个文件暂存到 prefix 内的 target_in_prefix（mode: 0=Copy, 1=SymlinkOrCopy；
 * force_copy 非零时强制覆盖相同内容文件）。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数或 mode 无效，-3 表示 I/O 失败）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_stage_file(const char *prefix, const char *source_path,
                                      const char *target_in_prefix, int32_t mode,
                                      int32_t force_copy, char **out_error);
/* 按 LaunchPlan JSON 原子更新 prefix 内的实时目标帧率控制文件（fps <= 0 表示不限帧 0，
 * 正值自动限幅到 15..=120）。
 * 成功返回 0 并将非空 out_error 置为 NULL；
 * 失败返回负值（-1 表示参数无效，-2 表示 JSON 解析失败，-3 表示 I/O 失败，
 * -4 表示当前方案不支持实时帧率控制）并向非空 out_error 写出错误信息。 */
int32_t umeshu_host_prefix_update_live_fps_json(const char *prefix, const char *plan_json,
                                                int32_t fps, char **out_error);
/* 解析 OpenType/TrueType/TTC 字体文件中的全部唯一族名列表并输出 UTF-8 JSON 数组，
 * 由 umeshu_host_free_string 释放。
 * 成功返回 0；参数无效返回 -1；读取或序列化失败返回 -3。 */
int32_t umeshu_host_font_families_json(const char *font_path, char **out_json);
/* 原样交还上述函数返回的堆分配字符串，每个字符串仅释放一次。允许传入 NULL。 */
void umeshu_host_free_string(char *ptr);
/* 返回 1 表示指定 DLL 具有 ARM64EC 可执行代码范围，否则返回 0。 */
int32_t umeshu_profile_is_arm64ec_dll(const char *path);
/* 返回 PE 架构位数 32 或 64。空指针、无效或未知的头部返回 0。 */
int32_t umeshu_profile_parse_pe_arch(const uint8_t *header, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* UMESHU_HOST_H */
