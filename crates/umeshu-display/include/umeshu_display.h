#ifndef UMESHU_DISPLAY_H
#define UMESHU_DISPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_DISPLAY_TILE_SIZE 8u
#define UMESHU_DISPLAY_UPSCALER_OFF 0u
#define UMESHU_DISPLAY_UPSCALER_FSR1 1u
#define UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST 2u
#define UMESHU_DISPLAY_ACTION_SKIP 0u
#define UMESHU_DISPLAY_ACTION_INCREMENTAL 1u
#define UMESHU_DISPLAY_ACTION_FULL_FRAME 2u

typedef struct UmeshuDisplayDamageTracker UmeshuDisplayDamageTracker;

struct umeshu_display_rect {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

struct umeshu_display_decision {
    uint32_t action;
    uint32_t output_slot; /* 跳帧时保留下一次提交的编号。 */
    uint32_t scale_factor;
    uint32_t expand_radius_tiles;
    uint32_t dirty_tiles;
    uint32_t total_tiles;
    struct umeshu_display_rect input_damage;
    struct umeshu_display_rect expanded_input_damage;
    struct umeshu_display_rect output_copy_rect;   /* 包含当前槽位需补拷的历史变化。 */
    struct umeshu_display_rect output_damage_rect; /* 提交给合成器的变化区域。 */
};

struct umeshu_display_stats {
    uint64_t deduplicated_frames;
    uint64_t incremental_frames;
    uint64_t full_frames;
    uint32_t last_dirty_tiles;
    uint32_t last_total_tiles;
};

/* 调用方负责同步访问，输出缓冲须独立且对齐。槽位数限制在 2 到 8 之间。
 * 本组 int32_t 函数成功返回 1，参数无效时返回 0。dedup_enabled 非零表示跳过静止帧。 */
UmeshuDisplayDamageTracker *umeshu_display_damage_tracker_new(uint32_t slot_count);
/* 允许传入空指针。 */
void umeshu_display_damage_tracker_free(UmeshuDisplayDamageTracker *tracker);
/* 首次规划前须配置非零内容尺寸。尺寸或滤镜变化时，下一帧完整重算。 */
int32_t umeshu_display_damage_tracker_reconfigure(UmeshuDisplayDamageTracker *tracker,
                                                  uint32_t content_w, uint32_t content_h,
                                                  uint32_t upscaler_mode, int32_t dedup_enabled);
int32_t umeshu_display_damage_tracker_set_upscaler(UmeshuDisplayDamageTracker *tracker,
                                                   uint32_t upscaler_mode);
int32_t umeshu_display_damage_tracker_set_dedup(UmeshuDisplayDamageTracker *tracker,
                                                int32_t dedup_enabled);
/* 表面重建、视口变化或提交失败后调用。 */
int32_t umeshu_display_damage_tracker_invalidate(UmeshuDisplayDamageTracker *tracker);
/* 配置前返回 0。 */
int32_t umeshu_display_damage_tracker_output_size(const UmeshuDisplayDamageTracker *tracker,
                                                  uint32_t *out_w, uint32_t *out_h);
/* 分块坐标含首尾，零脏块时忽略坐标。配置前返回 0。跳帧时返回 1，action 为 SKIP。 */
int32_t umeshu_display_damage_tracker_plan_frame(UmeshuDisplayDamageTracker *tracker,
                                                 uint32_t dirty_tiles, uint32_t min_tx,
                                                 uint32_t min_ty, uint32_t max_tx, uint32_t max_ty,
                                                 struct umeshu_display_decision *out_decision);
int32_t umeshu_display_damage_tracker_get_stats(const UmeshuDisplayDamageTracker *tracker,
                                                struct umeshu_display_stats *out_stats);

#ifdef __cplusplus
}
#endif
#endif /* UMESHU_DISPLAY_H */
