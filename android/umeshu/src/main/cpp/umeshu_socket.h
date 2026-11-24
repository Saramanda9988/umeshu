#ifndef UMESHU_SOCKET_H
#define UMESHU_SOCKET_H

#include "umeshu_protocol.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#if UMESHU_PROTOCOL_VERSION != 2
#error Review umeshu_socket.h framing before changing the protocol version
#endif

static inline int umeshu_sock_address(const char *path, struct sockaddr_un *addr) {
    if (!path || !*path) return -EINVAL;
    if (strlen(path) >= sizeof(addr->sun_path)) return -ENAMETOOLONG;
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    strcpy(addr->sun_path, path);
    return 0;
}

static inline int umeshu_sock_connect(const char *path) {
    struct sockaddr_un addr;
    int rc = umeshu_sock_address(path, &addr);
    if (rc < 0) return rc;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        rc = -errno;
        close(fd);
        return rc;
    }
    return fd;
}

static inline int64_t umeshu_sock_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static inline int64_t umeshu_sock_deadline(int timeout_ms) {
    return timeout_ms < 0 ? -1 : umeshu_sock_now_ms() + timeout_ms;
}

/* Return 1 when ready, 0 on timeout, negative errno on failure. */
static inline int umeshu_sock_wait(int fd, short events, int64_t deadline) {
    struct pollfd p = {fd, events, 0};
    for (;;) {
        int64_t left = deadline - umeshu_sock_now_ms();
        int timeout = deadline < 0 ? -1 : left <= 0 ? 0 : left > INT_MAX ? INT_MAX : (int)left;
        int rc = poll(&p, 1, timeout);
        if (rc >= 0) return (p.revents & POLLNVAL) ? -EBADF : rc;
        if (errno != EINTR) return -errno;
    }
}

static inline size_t umeshu_sock_payload_size(uint16_t kind) {
    switch (kind) {
    case UMESHU_MSG_HANDSHAKE: return sizeof(struct umeshu_handshake_payload);
    case UMESHU_MSG_HANDSHAKE_ACK: return sizeof(struct umeshu_handshake_ack_payload);
    case UMESHU_MSG_SURFACE_DELIVERED: return sizeof(struct umeshu_surface_delivered_payload);
    case UMESHU_MSG_SURFACE_RELEASE: return sizeof(struct umeshu_surface_release_payload);
    case UMESHU_MSG_PRODUCER_SWITCH: return sizeof(struct umeshu_producer_switch_payload);
    case UMESHU_MSG_WINDOW_GEOMETRY: return sizeof(struct umeshu_window_geometry_payload);
    case UMESHU_MSG_INPUT_EVENT: return sizeof(struct umeshu_input_event_payload);
    case UMESHU_MSG_LIFECYCLE_CMD: return sizeof(struct umeshu_lifecycle_cmd_payload);
    case UMESHU_MSG_SURFACE_ACK: return sizeof(struct umeshu_surface_ack_payload);
    default: return 0;
    }
}

struct umeshu_sock_reader {
    struct umeshu_packet_header header;
    unsigned char payload[sizeof(struct umeshu_surface_ack_payload)];
    size_t used;
};

/* A timeout preserves partial frames for the next call. Protocol errors are terminal. */
static inline int umeshu_sock_receive(int fd, struct umeshu_sock_reader *r, int64_t deadline) {
    const size_t h = sizeof(r->header);
    for (;;) {
        unsigned char *dst;
        size_t left;
        if (r->used < h) {
            dst = (unsigned char *)&r->header + r->used;
            left = h - r->used;
        } else {
            size_t n = umeshu_sock_payload_size(r->header.kind);
            if (r->header.magic != UMESHU_PROTOCOL_MAGIC || r->header.version != UMESHU_PROTOCOL_VERSION ||
                r->header.attached_fds || !n || n > sizeof(r->payload) || r->header.payload_len != n)
                return -EPROTO;
            left = h + n - r->used;
            if (!left) { r->used = 0; return 1; }
            dst = r->payload + (r->used - h);
        }
        int rc = umeshu_sock_wait(fd, POLLIN, deadline);
        if (rc <= 0) return rc;
        ssize_t n = recv(fd, dst, left, MSG_DONTWAIT);
        if (n > 0) r->used += (size_t)n;
        else if (!n) return -ECONNRESET;
        else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) return -errno;
    }
}

static inline int umeshu_sock_send(int fd, uint16_t kind, const void *payload, size_t size) {
    struct umeshu_packet_header h = {UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, kind, 0, (uint32_t)size};
    unsigned char bytes[sizeof(h) + sizeof(struct umeshu_surface_ack_payload)];
    if (!size || size != umeshu_sock_payload_size(kind) || size > sizeof(bytes) - sizeof(h)) return -EINVAL;
    memcpy(bytes, &h, sizeof(h));
    memcpy(bytes + sizeof(h), payload, size);
    size_t sent = 0;
    int64_t deadline = umeshu_sock_deadline(3000);
    while (sent < sizeof(h) + size) {
        ssize_t n = send(fd, bytes + sent, sizeof(h) + size - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) { sent += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        int rc = n == 0 ? -EPIPE : -errno;
        if (rc == -EAGAIN || rc == -EWOULDBLOCK) {
            rc = umeshu_sock_wait(fd, POLLOUT, deadline);
            if (rc > 0) continue;
            if (!rc) rc = -ETIMEDOUT;
        }
        shutdown(fd, SHUT_RDWR); /* A partially sent frame cannot be retried. */
        return rc;
    }
    return 0;
}

static inline int umeshu_sock_handshake(int fd, uint32_t role) {
    struct umeshu_handshake_payload hello = {(uint32_t)getpid(), role};
    int rc = umeshu_sock_send(fd, UMESHU_MSG_HANDSHAKE, &hello, sizeof(hello));
    if (rc < 0) return rc;
    struct umeshu_sock_reader reader;
    reader.used = 0;
    rc = umeshu_sock_receive(fd, &reader, umeshu_sock_deadline(5000));
    if (rc <= 0) return rc ? rc : -ETIMEDOUT;
    return reader.header.kind == UMESHU_MSG_HANDSHAKE_ACK ? 0 : -EPROTO;
}
#endif
