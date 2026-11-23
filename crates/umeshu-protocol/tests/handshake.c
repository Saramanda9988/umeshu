#include "umeshu_protocol.h"
#include <stdio.h>

/* Emit a handshake plus v2 surface delivery, release, and ack packets using the public C header. */
static int write_packet(uint16_t kind, const void *payload, uint32_t payload_len)
{
    const struct umeshu_packet_header header = {
        .magic = UMESHU_PROTOCOL_MAGIC,
        .version = UMESHU_PROTOCOL_VERSION,
        .kind = kind,
        .attached_fds = 0,
        .payload_len = payload_len,
    };
    return fwrite(&header, sizeof header, 1, stdout) != 1 ||
           fwrite(payload, payload_len, 1, stdout) != 1;
}

int main(void)
{
    const struct umeshu_handshake_payload hello = {
        .pid = 0x12345678u,
        .client_role = UMESHU_ROLE_WINEANDROID_DRV,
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

    if (write_packet(UMESHU_MSG_HANDSHAKE, &hello, sizeof hello)) {
        return 1;
    }
    if (write_packet(UMESHU_MSG_SURFACE_DELIVERED, &delivered, sizeof delivered)) {
        return 2;
    }
    if (write_packet(UMESHU_MSG_SURFACE_RELEASE, &release, sizeof release)) {
        return 3;
    }
    if (write_packet(UMESHU_MSG_SURFACE_ACK, &ack, sizeof ack)) {
        return 4;
    }
    if (write_packet(UMESHU_MSG_PRODUCER_SWITCH, &sw, sizeof sw)) {
        return 5;
    }
    return 0;
}
