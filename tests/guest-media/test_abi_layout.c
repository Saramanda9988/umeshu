/* Cross-target ABI layout verification: compiled with i686-w64-mingw32-clang (PE32),
 * macOS ARM64 clang, and Android aarch64-linux-android33-clang to prove exact size and
 * field offset agreement across 32-bit Windows PE and 64-bit Unix bridges.
 */
#include <stddef.h>
#include <stdint.h>

#include "umeshu_guest.h"

#define ABI_ASSERT(cond) _Static_assert((cond), #cond)

/* umeshu_guest_layout_v1 must have identical ABI across i386, arm64, x64 */
ABI_ASSERT(sizeof(umeshu_guest_layout_v1) == 72);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, abi_version) == 0);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, struct_size) == 4);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, instance_id) == 8);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, generation) == 16);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, base) == 24);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, guest_end) == 32);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, shared_data) == 40);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, guest_bits) == 48);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, guest32_mode) == 52);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, shared_data_mode) == 56);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, host_page_size) == 60);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, guest_page_size) == 64);
ABI_ASSERT(offsetof(umeshu_guest_layout_v1, allocation_granularity) == 68);

/* WoW64 wire structures shared between PE32 callers and 64-bit Unix handlers */
typedef uint32_t ptr32_t;
typedef uint64_t handle64_t;
typedef int64_t ref_time_t;

struct abi_guid
{
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
};

struct abi_wg_sample
{
    int64_t pts;
    uint64_t duration;
    int32_t refcount;
    uint32_t flags;
    uint32_t max_size;
    uint32_t size;
    int32_t stride;
    uint64_t data;
};
ABI_ASSERT(sizeof(struct abi_wg_sample) == 48);
ABI_ASSERT(offsetof(struct abi_wg_sample, pts) == 0);
ABI_ASSERT(offsetof(struct abi_wg_sample, duration) == 8);
ABI_ASSERT(offsetof(struct abi_wg_sample, refcount) == 16);
ABI_ASSERT(offsetof(struct abi_wg_sample, flags) == 20);
ABI_ASSERT(offsetof(struct abi_wg_sample, max_size) == 24);
ABI_ASSERT(offsetof(struct abi_wg_sample, size) == 28);
ABI_ASSERT(offsetof(struct abi_wg_sample, stride) == 32);
ABI_ASSERT(offsetof(struct abi_wg_sample, data) == 40);

struct abi_wg_media_type32
{
    struct abi_guid major;
    uint32_t format_size;
    ptr32_t format;
};
ABI_ASSERT(sizeof(struct abi_wg_media_type32) == 24);
ABI_ASSERT(offsetof(struct abi_wg_media_type32, format_size) == 16);
ABI_ASSERT(offsetof(struct abi_wg_media_type32, format) == 20);

struct abi_wg_transform_sample_params32
{
    handle64_t transform;
    ptr32_t sample;
    int32_t result;
};
ABI_ASSERT(sizeof(struct abi_wg_transform_sample_params32) == 16);
ABI_ASSERT(offsetof(struct abi_wg_transform_sample_params32, sample) == 8);
ABI_ASSERT(offsetof(struct abi_wg_transform_sample_params32, result) == 12);

struct abi_get_render_buffer_params32
{
    handle64_t stream;
    uint32_t frames;
    int32_t result;
    ptr32_t data;
};
ABI_ASSERT(sizeof(struct abi_get_render_buffer_params32) == 24);
ABI_ASSERT(offsetof(struct abi_get_render_buffer_params32, frames) == 8);
ABI_ASSERT(offsetof(struct abi_get_render_buffer_params32, result) == 12);
ABI_ASSERT(offsetof(struct abi_get_render_buffer_params32, data) == 16);

struct abi_get_capture_buffer_params32
{
    handle64_t stream;
    int32_t result;
    ptr32_t data;
    ptr32_t frames;
    ptr32_t flags;
    ptr32_t devpos;
    ptr32_t qpcpos;
};
ABI_ASSERT(sizeof(struct abi_get_capture_buffer_params32) == 32);
ABI_ASSERT(offsetof(struct abi_get_capture_buffer_params32, data) == 12);
ABI_ASSERT(offsetof(struct abi_get_capture_buffer_params32, qpcpos) == 28);

struct abi_create_stream_params32
{
    ptr32_t name;
    ptr32_t device;
    uint32_t flow;
    uint32_t share;
    uint32_t flags;
    ref_time_t duration;
    ref_time_t period;
    ptr32_t fmt;
    int32_t result;
    ptr32_t channel_count;
    ptr32_t stream;
};
ABI_ASSERT(sizeof(struct abi_create_stream_params32) == 56);
ABI_ASSERT(offsetof(struct abi_create_stream_params32, duration) == 24);
ABI_ASSERT(offsetof(struct abi_create_stream_params32, period) == 32);
ABI_ASSERT(offsetof(struct abi_create_stream_params32, fmt) == 40);
ABI_ASSERT(offsetof(struct abi_create_stream_params32, stream) == 52);

struct abi_propvariant32
{
    uint16_t vt;
    uint16_t pad1, pad2, pad3;
    union
    {
        uint32_t ulVal;
        ptr32_t ptr;
        uint64_t uhVal;
    };
};
ABI_ASSERT(sizeof(struct abi_propvariant32) == 16);
ABI_ASSERT(offsetof(struct abi_propvariant32, ulVal) == 8);

struct abi_notify_context32
{
    int32_t send_notify;
    uint16_t dev_id;
    uint16_t msg;
    uint32_t param_1;
    uint32_t param_2;
    uint32_t callback;
    uint32_t flags;
    ptr32_t device;
    uint32_t instance;
};
ABI_ASSERT(sizeof(struct abi_notify_context32) == 32);
ABI_ASSERT(offsetof(struct abi_notify_context32, param_1) == 8);
ABI_ASSERT(offsetof(struct abi_notify_context32, device) == 24);

int umeshu_guest_media_abi_ok(void)
{
    return 1;
}
