// Exercise the sender's unlock-to-poll boundary in an isolated translation unit.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <functional>
#include <poll.h>
#include <thread>
#include <utility>

static thread_local std::function<void()> before_poll;
static thread_local int last_poll = -1;

static int test_poll(pollfd *fds, nfds_t count, int timeout) {
    if (count == 2 && before_poll) {
        // Run the competing reader after the waiter unlocks but before
        // poll sees readiness. The socket will be empty when it returns.
        std::thread reader(std::exchange(before_poll, nullptr));
        reader.join();
        assert(::poll(fds, count, 0) == 1);
        assert(!fds[0].revents && (fds[1].revents & POLLIN));
    }
    return last_poll = ::poll(fds, count, timeout);
}

#define poll test_poll
#include "macos_frame_sender.hpp"
#undef poll

template<typename Packet>
static void send_packet(int fd, uint16_t kind, const Packet &payload) {
    umeshu_packet_header header{UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, kind, 0, sizeof(payload)};
    assert(::write(fd, &header, sizeof(header)) == ssize_t(sizeof(header)));
    assert(::write(fd, &payload, sizeof(payload)) == ssize_t(sizeof(payload)));
}

int main() {
    int pair[2];
    assert(!::socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    send_packet(pair[1], UMESHU_MSG_HANDSHAKE_ACK,
                umeshu_handshake_ack_payload{1920, 1080, 60000, UMESHU_FEATURE_FRAME_RELEASE});
    send_packet(pair[1], UMESHU_MSG_SURFACE_DELIVERED,
                umeshu_surface_delivered_payload{1, 7, 1920, 1080, UMESHU_BACKEND_VULKAN_SWAPCHAIN,
                                                 UMESHU_DELIVERY_SHARED_AHB_FALLBACK, 0});
    umeshu_display::MacosFrameSender sender;
    assert(!sender.connectFd(pair[0], 1000));
    uint8_t pixels[32 * 16 * 4]{};
    for (bool forget : {false, true}) {
        uint64_t digest = 0;
        assert(!sender.submitRgba(1, pixels, 32, 16, 32 * 4, nullptr, 0, &digest));
        assert(!sender.pollAcks(2)); // Drain the submission wakeup.
        before_poll = [&] {
            if (forget) {
                sender.forgetWindow(1, 0);
                return;
            }
            umeshu_surface_ack_payload ack{};
            ack.window_id = 1;
            ack.surface_generation = 7;
            ack.frame_number = digest;
            ack.state = UMESHU_SURFACE_ACK_FRAME_PRESENTED;
            ack.producer = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
            send_packet(pair[1], UMESHU_MSG_SURFACE_ACK, ack);
            assert(!sender.pollAcks(0) && sender.stats().acks_received == 1);
        };
        assert(sender.waitFrameAck(1, digest, 1000) == (forget ? -ENOENT : 0));
        assert(!before_poll);
        last_poll = -1;
        assert(!sender.pollAcks(2) && last_poll == 0); // No idle wakeup loop.
    }
    sender.disconnect();
    ::close(pair[1]);
    std::puts("PASS concurrent receipt, window removal and idle sender poll");
}
