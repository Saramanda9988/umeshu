#import "umeshu_macos.h"
#include <array>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include "umeshu_socket.h"
#include <cassert>
#include <vector>

static umeshu_macos_stats stats(UmeshuMacHost *host) {
    umeshu_macos_stats s{};
    assert(umeshu_macos_host_get_stats(host, &s));
    return s;
}

static uint32_t pixel(CALayer *layer, unsigned x, unsigned y) {
    if (CFGetTypeID((__bridge CFTypeRef)layer.contents) == CGImageGetTypeID()) {
        CGImageRef bitmap = (__bridge CGImageRef)layer.contents;
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(bitmap));
        uint32_t pixel;
        memcpy(&pixel, CFDataGetBytePtr(data) + y * CGImageGetBytesPerRow(bitmap) + x * 4, 4);
        CFRelease(data);
        return pixel;
    }
    IOSurfaceRef image = (__bridge IOSurfaceRef)layer.contents;
    assert(image && IOSurfaceGetPixelFormat(image) == 'BGRA' && IOSurfaceGetBytesPerRow(image) % 64 == 0);
    assert(!IOSurfaceLock(image, kIOSurfaceLockReadOnly, nullptr));
    auto bytes = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(image));
    uint32_t value;
    memcpy(&value, bytes + y * IOSurfaceGetBytesPerRow(image) + x * 4, 4);
    assert(!IOSurfaceUnlock(image, kIOSurfaceLockReadOnly, nullptr));
    return value;
}

template <class T> static T receive(int fd, uint16_t kind) {
    umeshu_sock_reader r{};
    assert(umeshu_sock_receive(fd, &r, umeshu_sock_deadline(3000)) == 1);
    assert(r.header.kind == kind && r.header.payload_len == sizeof(T) && !r.fd_count);
    T payload;
    memcpy(&payload, r.payload, sizeof(payload));
    return payload;
}

template <class T> static void sendPacket(int fd, uint16_t kind, const T &data) {
    assert(!umeshu_sock_send(fd, kind, &data, sizeof(data)));
}

static void registerFd(int fd, int file, umeshu_buffer_register_payload r) {
    umeshu_packet_header h{UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, UMESHU_MSG_BUFFER_REGISTER, 1,
                           sizeof(r)};
    iovec vec[] = {{&h, sizeof(h)}, {&r, sizeof(r)}};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(file))]{};
    msghdr msg{};
    msg.msg_iov = vec;
    msg.msg_iovlen = 2;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    auto c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(file));
    memcpy(CMSG_DATA(c), &file, sizeof(file));
    assert(sendmsg(fd, &msg, 0) == ssize_t(sizeof(h) + sizeof(r)));
}

static void waitFrame(UmeshuMacHost *host, uint64_t expected) {
    auto deadline = umeshu_sock_deadline(3000);
    while (stats(host).presented_frames < expected && umeshu_sock_now_ms() < deadline)
        usleep(1000);
    assert(stats(host).presented_frames == expected);
}

static void socketTest(UmeshuMacHost *host, CALayer *layer, IOSurfaceRef surface) {
    char dir[] = "/tmp/umeshu-host.XXXXXX";
    assert(mkdtemp(dir));
    char path[104];
    snprintf(path, sizeof(path), "%s/socket", dir);
    int status = umeshu_macos_host_start_socket(host, path, 640, 480, 120000);
    int pending, fd, vk;
    if (status == -EPERM || status == -EACCES) {
        fprintf(stderr, "Named socket unavailable (%s), testing Unix socket pairs\n", strerror(-status));
        std::array<int, 3> peers;
        int index = 0;
        for (int *client : {&pending, &fd, &vk}) {
            int pair[2];
            assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
            *client = pair[0];
            peers[index++] = pair[1];
        }
        extern void startSocketPairs(UmeshuMacHost *, const std::array<int, 3> &);
        startSocketPairs(host, peers);
    } else {
        assert(!status);
        pending = umeshu_sock_connect(path);
        fd = umeshu_sock_connect(path);
        vk = umeshu_sock_connect(path);
    }
    assert(pending >= 0 && fd >= 0);
    sendPacket(fd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_EXTERNAL_RENDERER});
    auto ack = receive<umeshu_handshake_ack_payload>(fd, UMESHU_MSG_HANDSHAKE_ACK);
    assert(ack.display_width == 640 && ack.display_height == 480 && ack.max_refresh_mhz == 120000);
    auto delivery = receive<umeshu_surface_delivered_payload>(fd, UMESHU_MSG_SURFACE_DELIVERED);
    uint32_t gen = delivery.surface_generation;
    assert(gen && delivery.delivery_mode == UMESHU_DELIVERY_SHARED_AHB_FALLBACK);
    sendPacket(fd, UMESHU_MSG_WINDOW_GEOMETRY,
               umeshu_window_geometry_payload{7, 0, 0, 16, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0});
    char file[] = "/tmp/umeshu-map.XXXXXX";
    int buffer = mkstemp(file);
    assert(buffer >= 0 && !unlink(file));
    uint32_t pixels[16 * 16] = {0xff112233};
    assert(write(buffer, pixels, sizeof(pixels)) == sizeof(pixels));
    registerFd(fd, buffer, {7, 0, gen, 16, 16, 16, 1});
    close(buffer);
    auto n = stats(host).presented_frames;
    umeshu_frame_present_payload frame{7, 0, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    // A delayed packet from an old generation must never reach the compositor.
    auto stale = frame;
    stale.generation--;
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, stale);
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
    waitFrame(host, ++n);
    assert(pixel(layer, 0, 0) == 0xff332211);
    auto skipped = stats(host).deduplicated_frames;
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
    auto deadline = umeshu_sock_deadline(3000);
    while (stats(host).deduplicated_frames == skipped && umeshu_sock_now_ms() < deadline)
        usleep(1000);
    assert(stats(host).deduplicated_frames == skipped + 1 && stats(host).presented_frames == n);
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_MOUSE_DOWN, 3, 5, UMESHU_MOUSE_LEFT, 0));
    auto input = receive<umeshu_input_event_payload>(fd, UMESHU_MSG_INPUT_EVENT);
    assert(input.x == 3 && input.y == 5 && input.window_id == 7 && input.code == UMESHU_MOUSE_LEFT);
    assert(vk >= 0);
    assert(!umeshu_sock_handshake(vk, UMESHU_ROLE_VULKAN_WSI));
    assert(receive<umeshu_surface_delivered_payload>(vk, UMESHU_MSG_SURFACE_DELIVERED).surface_generation ==
           gen);
    if (surface) {
        sendPacket(vk, UMESHU_MSG_BUFFER_REGISTER,
                   umeshu_buffer_register_payload{7, 1, gen, 16, 16, IOSurfaceGetID(surface), 0x494F5346u});
        frame.slot_index = 1;
        frame.backend = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
        sendPacket(vk, UMESHU_MSG_FRAME_PRESENT, frame);
        waitFrame(host, ++n);
        assert(pixel(layer, 0, 0) == 0xffabcdef);
    }
    assert(!umeshu_macos_host_send_lifecycle(host, UMESHU_LIFECYCLE_REQUEST_SHUTDOWN, 42));
    for (int client : {vk, fd})
        assert(receive<umeshu_lifecycle_cmd_payload>(client, UMESHU_MSG_LIFECYCLE_CMD).epoch == 42);
    umeshu_macos_host_stop_socket(host);
    for (int client : {pending, vk, fd})
        close(client);
    if (!status) assert(!umeshu_macos_host_start_socket(host, path, 640, 480, 60000));
    umeshu_macos_host_free(host);
    assert(!rmdir(dir));
    puts("live v2 socket passed");
}

int main() {
    @autoreleasepool {
        assert(!umeshu_macos_host_new(0, 13));
        auto host = umeshu_macos_host_new(19, 13);
        CALayer *layer = [CALayer layer];
        assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
        int32_t r[4], x, y;
        assert(umeshu_macos_host_set_view_size(host, 100, 52, 2, r));
        assert(r[0] == 12 && r[1] == 0 && r[2] == 76 && r[3] == 52);
        assert(CGRectEqualToRect(layer.frame, CGRectMake(6, 0, 38, 26)));
        assert(umeshu_macos_host_map_pointer(host, 32, 20, &x, &y) && x == 5 && y == 5);
        assert(umeshu_macos_host_set_view_size(host, 100, 51, 2, r));
        assert(umeshu_macos_host_set_scaling_mode(host, 1, r) && r[2] == 57 && r[3] == 39);
        assert([layer.magnificationFilter isEqual:kCAFilterNearest]);
        assert(umeshu_macos_host_set_scaling_mode(host, 2, r) && r[2] == 100 && r[3] == 51);
        assert(!umeshu_macos_host_set_scaling_mode(host, 3, r));
        assert(!umeshu_macos_host_set_upscaler_mode(host, 9));
        std::vector<uint32_t> data(22 * 13, 0xff102030);
        const auto bytes = reinterpret_cast<const uint8_t *>(data.data());
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 18, nullptr, 0) < 0);
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, nullptr, 1) < 0);
        assert(umeshu_macos_host_present_iosurface(host, 0, 19, 13, nullptr, 0) < 0);
        auto present = [&] {
            return umeshu_macos_host_present_rgba(host, reinterpret_cast<uint8_t *>(data.data()), 19, 13, 22,
                                                  nullptr, 0);
        };
        assert(present() == 1 && pixel(layer, 18, 12) == 0xff302010);
        id original = layer.contents;
        data[20]++; // Padding is outside the image.
        assert(!present() && layer.contents == original);
        data[12 * 22 + 18]++;
        umeshu_dirty_rect hint{18, 12, 1, 1};
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, &hint, 1) == 1);
        assert(pixel(layer, 18, 12) == 0xff312010);
        auto s = stats(host);
        assert(s.full_frames == 1 && s.incremental_frames == 1 && s.deduplicated_frames == 1);
        assert(s.last_dirty_tiles == 1 && s.last_total_tiles == 6);
        for (unsigned i = 0; i < 10; ++i) {
            data[i]++;
            assert(present() == 1);
            for (unsigned j = 0; j <= i; ++j)
                assert(pixel(layer, j, 0) == 0xff312010);
        }
        assert(umeshu_macos_host_set_damage_overlay(host, 1));
        data[1]++;
        assert(present() == 1 && pixel(layer, 0, 0) == 0xffff0000);
        assert(umeshu_macos_host_set_damage_overlay(host, 0));
        assert(present() == 1 && pixel(layer, 0, 0) == 0xff312010);
        assert(umeshu_macos_host_set_dedup_enabled(host, 0) && present() == 1);
        assert(umeshu_macos_host_set_dedup_enabled(host, 1) && !present());
        assert(umeshu_macos_host_set_upscaler_mode(host, 2) && present() == 1);
        NSDictionary *props = @{
            (__bridge id)kIOSurfaceWidth : @16,
            (__bridge id)kIOSurfaceHeight : @16,
            (__bridge id)kIOSurfaceBytesPerElement : @4,
            (__bridge id)kIOSurfacePixelFormat : @(uint32_t('BGRA'))
        };
        IOSurfaceRef io = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (!io) {
            assert(CFGetTypeID((__bridge CFTypeRef)layer.contents) == CGImageGetTypeID());
            fprintf(stderr, "SKIP IOSurfaceLookup: IOSurface service unavailable\n");
        } else {
            auto imported = [&] {
                return umeshu_macos_host_present_iosurface(host, IOSurfaceGetID(io), 16, 16, nullptr, 0);
            };
            assert(imported() == 1 && !imported());
            assert(!IOSurfaceLock(io, 0, nullptr));
            *static_cast<uint32_t *>(IOSurfaceGetBaseAddress(io)) = 0xffabcdef;
            assert(!IOSurfaceUnlock(io, 0, nullptr));
            assert(imported() == 1 && pixel(layer, 0, 0) == 0xffabcdef);
        }
        assert(stats(host).metal_active == bool(MTLCreateSystemDefaultDevice()));
        socketTest(host, layer, io);
        if (io) CFRelease(io);
        printf("macOS compositor passed (Metal %u)\n", s.metal_active);
    }
}
