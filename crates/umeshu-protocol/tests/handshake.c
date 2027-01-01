#include "umeshu_protocol.h"
#include "umeshu_diagnostic_unix.h"
#include <stddef.h>
_Static_assert(sizeof(struct umeshu_diagnostic) == 256, "diagnostic ABI");
_Static_assert(offsetof(struct umeshu_diagnostic, magic) == 0, "magic offset");
_Static_assert(offsetof(struct umeshu_diagnostic, version) == 4, "version offset");
_Static_assert(offsetof(struct umeshu_diagnostic, kind) == 6, "kind offset");
_Static_assert(offsetof(struct umeshu_diagnostic, pid) == 8, "pid offset");
_Static_assert(offsetof(struct umeshu_diagnostic, guest_pid) == 12, "guest_pid offset");
_Static_assert(offsetof(struct umeshu_diagnostic, guest_tid) == 16, "guest_tid offset");
_Static_assert(offsetof(struct umeshu_diagnostic, parent_guest_pid) == 20, "parent_guest_pid offset");
_Static_assert(offsetof(struct umeshu_diagnostic, status) == 24, "status offset");
_Static_assert(offsetof(struct umeshu_diagnostic, flags) == 28, "flags offset");
_Static_assert(offsetof(struct umeshu_diagnostic, address) == 32, "address offset");
_Static_assert(offsetof(struct umeshu_diagnostic, module) == 40, "module offset");
_Static_assert(offsetof(struct umeshu_diagnostic, detail) == 136, "detail offset");
_Static_assert(UMESHU_DIAG_GUEST_WINDOW == 16u, "guest window flag");
_Static_assert(UMESHU_DIAG_GUEST_RELOCATED == 32u, "guest relocated flag");
_Static_assert(UMESHU_DIAG_GUEST_32 == 64u, "guest 32 flag");
_Static_assert(UMESHU_DIAG_GUEST_64 == 128u, "guest 64 flag");
_Static_assert(UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE == 16, "guest address space kind");
_Static_assert(UMESHU_DIAG_GUEST_LAYOUT == 19, "guest layout kind");
_Static_assert(UMESHU_ROLE_FLAG_FRAME_RELEASE == 0x80000000u, "client release bit");
_Static_assert(UMESHU_FEATURE_FRAME_RELEASE == 4, "host release bit");
#include <stdio.h>

/* Emit wire bytes only. attached_fds describes the ancillary data on a real socket. */
static int write_packet(uint16_t kind, uint16_t attached_fds, const void *payload, uint32_t payload_len)
{
    const struct umeshu_packet_header header = {
        .magic = UMESHU_PROTOCOL_MAGIC,
        .version = UMESHU_PROTOCOL_VERSION,
        .kind = kind,
        .attached_fds = attached_fds,
        .payload_len = payload_len,
    };
    return fwrite(&header, sizeof header, 1, stdout) != 1 ||
           fwrite(payload, payload_len, 1, stdout) != 1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--diagnostic"))
    {
        errno = EDOM;
        umeshu_diagnostic_send(UMESHU_DIAG_PRESENT_FAILED, (uint32_t)-4, UMESHU_DIAGNOSTIC_VK_RESULT,
                               "renderer", "vkQueuePresentKHR");
        return errno != EDOM;
    }
    if (argc == 2 && !strcmp(argv[1], "--diagnostic-guest"))
    {
        struct umeshu_diagnostic fail = {0};
        errno = ERANGE;
        umeshu_diagnostic_send(UMESHU_DIAG_GUEST_LAYOUT, 16384u,
                               UMESHU_DIAG_GUEST_WINDOW | UMESHU_DIAG_GUEST_RELOCATED,
                               "ntdll", "requested");
        if (errno != ERANGE) return 1;
        fail.kind = UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE;
        fail.status = 0xc0000017u;
        fail.address = UINT64_C(0x7ffe0000);
        memcpy(fail.module, "ntdll", 5);
        memcpy(fail.detail, "guest_window_alias", 18);
        umeshu_diagnostic_emit(&fail);
        if (errno != ERANGE) return 1;
        umeshu_diagnostic_send(UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE, 0xc0000141u, 0,
                               "ntdll", "guest_address_range");
        return errno != ERANGE;
    }
    const struct umeshu_handshake_payload hello = {
        .pid = 0x12345678u,
        .client_role = UMESHU_ROLE_WINEANDROID_DRV,
    };
    const struct umeshu_handshake_ack_payload hello_ack = {
        .display_width = 1920, .display_height = 1080, .max_refresh_mhz = 120000,
        .feature_flags = UMESHU_FEATURE_PRESENT_PACER,
    };
    const uint64_t window_id = UINT64_C(0x123456789abcdef0);
    const struct umeshu_buffer_register_payload buffer = {
        .window_id = window_id, .slot_index = 3, .generation = 9,
        .width = 800, .height = 600, .stride_pixels = 832, .ahb_format = 1,
    };
    const struct umeshu_frame_present_payload frame = {
        .window_id = window_id, .frame_digest = UINT64_C(0xfedcba9876543210),
        .slot_index = 3, .generation = 9, .width = 800, .height = 600,
        .backend = UMESHU_BACKEND_GDI_SURFACE, .dirty_count = 2,
        .dirty_rects = {
            {.x = 4, .y = 8, .width = 12, .height = 16},
            {.x = 301, .y = 207, .width = 33, .height = 51},
        },
    };
    const struct umeshu_window_geometry_payload geometry = {
        .window_id = window_id, .client_x = -14, .client_y = 27,
        .width = 800, .height = 600, .state = UMESHU_WINDOW_RESIZED,
    };
    const struct umeshu_input_event_payload mouse = {
        .window_id = window_id, .x = 317, .y = 123, .code = UMESHU_MOUSE_RIGHT,
        .value = 0, .kind = UMESHU_INPUT_MOUSE_DOWN,
    };
    const struct umeshu_input_event_payload key = {
        .window_id = 0, .x = 0, .y = 0, .code = 0x20, .value = 1, .kind = UMESHU_INPUT_KEY_DOWN,
    };
    const struct umeshu_input_event_payload ime = {
        .window_id = 1, .x = 0, .y = 0, .code = 0x3042u, .value = 1, .kind = UMESHU_INPUT_UNICODE_CHAR,
    };
    const struct umeshu_lifecycle_cmd_payload lifecycle = {
        .command = UMESHU_LIFECYCLE_PREPARE_BACKGROUND, .epoch = 17,
    };
    const struct umeshu_surface_delivered_payload delivered = {
        .window_id = 1u,
        .surface_generation = 3u,
        .width = 1920u,
        .height = 1080u,
        .producer = UMESHU_BACKEND_VULKAN_SWAPCHAIN,
        .delivery_mode = UMESHU_DELIVERY_BINDER_APARCEL,
        .flags = UMESHU_SURFACE_FLAG_USE_TURNIP,
    };
    const struct umeshu_surface_release_payload release = {
        .window_id = 1u,
        .surface_generation = 3u,
        .reason = UMESHU_RELEASE_PRODUCER_SWITCH,
    };
    const struct umeshu_surface_ack_payload ack = {
        .window_id = 1u,
        .frame_number = 77u,
        .surface_generation = 3u,
        .state = UMESHU_SURFACE_ACK_FRAME_PRESENTED,
        .producer = UMESHU_BACKEND_GDI_SURFACE,
        .renderer_pid = 4321u,
        .active_tile = 5,
        .status_code = 0,
    };
    const struct umeshu_producer_switch_payload sw = {
        .window_id = 1u,
        .surface_generation = 4u,
        .target_producer = UMESHU_BACKEND_GDI_SURFACE,
        .flags = 0u,
        .reserved = 0u,
    };

    const struct umeshu_diagnostic diag = {
        .magic = UMESHU_DIAGNOSTIC_MAGIC, .version = UMESHU_DIAGNOSTIC_VERSION,
        .kind = UMESHU_DIAG_UNHANDLED_EXCEPTION,
        .pid = 1, .guest_pid = 2, .guest_tid = 3, .parent_guest_pid = 4,
        .status = 0xc0000005, .flags = UMESHU_DIAGNOSTIC_TRUNCATED,
        .address = UINT64_C(0xfedcba9876543210), .module = "game.exe", .detail = "read"
    };
    const struct umeshu_diagnostic guest_layout = {
        .magic = UMESHU_DIAGNOSTIC_MAGIC, .version = UMESHU_DIAGNOSTIC_VERSION,
        .kind = UMESHU_DIAG_GUEST_LAYOUT,
        .pid = 10, .guest_pid = 20, .guest_tid = 30, .parent_guest_pid = 40,
        .status = 16384u,
        .flags = UMESHU_DIAG_GUEST_WINDOW | UMESHU_DIAG_GUEST_RELOCATED | UMESHU_DIAG_GUEST_32,
        .address = 0, .module = "ntdll", .detail = "active"
    };
    const uint16_t kinds[] = {
        UMESHU_DIAG_PROCESS_STARTED, UMESHU_DIAG_PROCESS_EXITED, UMESHU_DIAG_DLL_LOAD_FAILED,
        UMESHU_DIAG_LOADER_INIT_FAILED, UMESHU_DIAG_MISSING_EXPORT_CALLED,
        UMESHU_DIAG_UNHANDLED_EXCEPTION, UMESHU_DIAG_FAIL_FAST, UMESHU_DIAG_FEX_ASSERT,
        UMESHU_DIAG_FEX_UNIMPLEMENTED, UMESHU_DIAG_ERROR_DIALOG, UMESHU_DIAG_AAUDIO_FAILED,
        UMESHU_DIAG_COREAUDIO_FAILED, UMESHU_DIAG_MEDIA_DECODER_FAILED,
        UMESHU_DIAG_GRAPHICS_FAILED, UMESHU_DIAG_PRESENT_FAILED,
        UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE, UMESHU_DIAG_WINDOW_SHOWN,
        UMESHU_DIAG_AUDIO_METRICS, UMESHU_DIAG_GUEST_LAYOUT
    };
    const uint32_t flags[] = {
        UMESHU_DIAGNOSTIC_SYSTEM_PROCESS, UMESHU_DIAGNOSTIC_TRUNCATED,
        UMESHU_DIAGNOSTIC_VK_RESULT, UMESHU_DIAGNOSTIC_AUDIO_UNDERRUNS,
        UMESHU_DIAG_GUEST_WINDOW, UMESHU_DIAG_GUEST_RELOCATED,
        UMESHU_DIAG_GUEST_32, UMESHU_DIAG_GUEST_64
    };
    return write_packet(UMESHU_MSG_HANDSHAKE, 0, &hello, sizeof hello) ||
           write_packet(UMESHU_MSG_HANDSHAKE_ACK, 0, &hello_ack, sizeof hello_ack) ||
           write_packet(UMESHU_MSG_BUFFER_REGISTER, 1, &buffer, sizeof buffer) ||
           write_packet(UMESHU_MSG_FRAME_PRESENT, 0, &frame, sizeof frame) ||
           write_packet(UMESHU_MSG_WINDOW_GEOMETRY, 0, &geometry, sizeof geometry) ||
           write_packet(UMESHU_MSG_INPUT_EVENT, 0, &mouse, sizeof mouse) ||
           write_packet(UMESHU_MSG_INPUT_EVENT, 0, &key, sizeof key) ||
           write_packet(UMESHU_MSG_INPUT_EVENT, 0, &ime, sizeof ime) ||
           write_packet(UMESHU_MSG_LIFECYCLE_CMD, 0, &lifecycle, sizeof lifecycle) ||
           write_packet(UMESHU_MSG_SURFACE_DELIVERED, 0, &delivered, sizeof delivered) ||
           write_packet(UMESHU_MSG_SURFACE_RELEASE, 0, &release, sizeof release) ||
           write_packet(UMESHU_MSG_SURFACE_ACK, 0, &ack, sizeof ack) ||
           write_packet(UMESHU_MSG_PRODUCER_SWITCH, 0, &sw, sizeof sw) ||
           fwrite(&diag, sizeof diag, 1, stdout) != 1 ||
           fwrite(&guest_layout, sizeof guest_layout, 1, stdout) != 1 ||
           fwrite(kinds, sizeof kinds, 1, stdout) != 1 ||
           fwrite(flags, sizeof flags, 1, stdout) != 1;
}
