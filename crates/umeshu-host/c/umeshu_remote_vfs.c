/*
 * umeshu_remote_vfs.c — Zero-root LD_PRELOAD sparse-file block fetcher for Bionic Wine.
 *
 * When UMESHU_REMOTE_DIR and UMESHU_REMOTE_URL are set in the process environment,
 * intercepts file reads/mmaps targeting sparse placeholder files in UMESHU_REMOTE_DIR
 * (identified by stable (st_dev, st_ino) so SCM_RIGHTS FD passing from wineserver works
 * transparently), fetches missing 256 KiB chunks over persistent HTTP/1.1 Range requests,
 * writes them into the local sparse file, and updates a MAP_SHARED cross-process bitmap.
 *
 * Rules upheld:
 * - No signal handlers installed.
 * - Pure C11 + POSIX/Bionic libc only (no C++/Rust/libcurl runtime).
 * - Zero overhead when UMESHU_REMOTE_DIR is unset or for non-remote FDs.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#define VFS_LOGE(fmt, ...) \
    __android_log_print(ANDROID_LOG_ERROR, "UmeshuRemoteVFS", fmt, ##__VA_ARGS__)
#define VFS_LOGI(fmt, ...) \
    __android_log_print(ANDROID_LOG_INFO, "UmeshuRemoteVFS", fmt, ##__VA_ARGS__)
#else
#define VFS_LOGE(fmt, ...) fprintf(stderr, "[UmeshuRemoteVFS] ERROR: " fmt "\n", ##__VA_ARGS__)
#define VFS_LOGI(fmt, ...) fprintf(stderr, "[UmeshuRemoteVFS] " fmt "\n", ##__VA_ARGS__)
#endif

#define VFS_CHUNK_SIZE      (256u * 1024u)
#define VFS_MAX_FETCH_CHUNKS 4u /* 1 MiB max per Range request */
#define VFS_MAX_FILES       2048

typedef ssize_t (*fn_pread_t)(int, void *, size_t, off_t);
typedef ssize_t (*fn_read_t)(int, void *, size_t);
typedef ssize_t (*fn_readv_t)(int, const struct iovec *, int);
typedef ssize_t (*fn_preadv_t)(int, const struct iovec *, int, off_t);
typedef ssize_t (*fn_write_t)(int, const void *, size_t);
typedef ssize_t (*fn_pwrite_t)(int, const void *, size_t, off_t);
typedef void   *(*fn_mmap_t)(void *, size_t, int, int, int, off_t);

static fn_pread_t  real_pread;
static fn_read_t   real_read;
static fn_readv_t  real_readv;
static fn_preadv_t real_preadv;
static fn_write_t  real_write;
static fn_pwrite_t real_pwrite;
static fn_mmap_t   real_mmap;

typedef struct {
    dev_t dev;
    ino_t ino;
    uint64_t size;
    uint32_t num_chunks;
    char *local_path;
    char *url_path; /* percent-encoded path starting with "/api/v1/..." */
    int bm_fd;
    uint8_t *bm;
    int write_fd;
    int logged_first;
    pthread_mutex_t lock;
} RemoteFile;

extern char **environ;

static pthread_once_t g_syms_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_vfs_init_done = 0;
static int g_enabled = 0;
static dev_t g_remote_dev = 0;
static char g_host[256];
static char g_port[16];
static char g_base_path[512];

static RemoteFile g_files[VFS_MAX_FILES];
static size_t g_file_count = 0;

static pthread_mutex_t g_http_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_http_sock = -1;
static uint8_t g_fetch_buf[VFS_CHUNK_SIZE * VFS_MAX_FETCH_CHUNKS];

static __thread int t_in_hook = 0;

static void on_fork_prepare(void) {
    pthread_mutex_lock(&g_http_lock);
}

static void on_fork_parent(void) {
    pthread_mutex_unlock(&g_http_lock);
}

static void on_fork_child(void) {
    if (g_http_sock >= 0) {
        close(g_http_sock);
    }
    g_http_sock = -1;
    pthread_mutex_unlock(&g_http_lock);
}

static void resolve_real_syms(void) {
    real_pread  = (fn_pread_t)dlsym(RTLD_NEXT, "pread");
    real_read   = (fn_read_t)dlsym(RTLD_NEXT, "read");
    real_readv  = (fn_readv_t)dlsym(RTLD_NEXT, "readv");
    real_preadv = (fn_preadv_t)dlsym(RTLD_NEXT, "preadv");
    real_write  = (fn_write_t)dlsym(RTLD_NEXT, "write");
    real_pwrite = (fn_pwrite_t)dlsym(RTLD_NEXT, "pwrite");
    real_mmap   = (fn_mmap_t)dlsym(RTLD_NEXT, "mmap");
}

static int parse_base_url(const char *url) {
    if (strncmp(url, "http://", 7) != 0) return -1;
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(host_end - p));
    if (colon) {
        size_t hlen = (size_t)(colon - p);
        size_t plen = (size_t)(host_end - (colon + 1));
        if (hlen == 0 || hlen >= sizeof(g_host) || plen == 0 || plen >= sizeof(g_port)) return -1;
        memcpy(g_host, p, hlen);
        g_host[hlen] = '\0';
        memcpy(g_port, colon + 1, plen);
        g_port[plen] = '\0';
    } else {
        size_t hlen = (size_t)(host_end - p);
        if (hlen == 0 || hlen >= sizeof(g_host)) return -1;
        memcpy(g_host, p, hlen);
        g_host[hlen] = '\0';
        strcpy(g_port, "80");
    }
    if (slash) {
        size_t blen = strlen(slash);
        while (blen > 1 && slash[blen - 1] == '/') blen--;
        if (blen >= sizeof(g_base_path)) return -1;
        memcpy(g_base_path, slash, blen);
        g_base_path[blen] = '\0';
    } else {
        g_base_path[0] = '\0';
    }
    return 0;
}

static char *encode_file_url_path(const char *rel_path) {
    static const char hex[] = "0123456789ABCDEF";
    size_t base_len = strlen(g_base_path);
    size_t rel_len = strlen(rel_path);
    /* Worst case: every char becomes %XX */
    char *out = (char *)malloc(base_len + 6 + rel_len * 3 + 2);
    if (!out) return NULL;
    char *w = out;
    memcpy(w, g_base_path, base_len);
    w += base_len;
    memcpy(w, "/file/", 6);
    w += 6;
    for (size_t i = 0; i < rel_len; i++) {
        unsigned char c = (unsigned char)rel_path[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
            *w++ = (char)c;
        } else {
            *w++ = '%';
            *w++ = hex[c >> 4];
            *w++ = hex[c & 0x0F];
        }
    }
    *w = '\0';
    return out;
}

static void ensure_syms(void) {
    pthread_once(&g_syms_once, resolve_real_syms);
}

static void init_vfs_impl(void) {
    t_in_hook = 1;
    ensure_syms();

    const char *remote_dir = getenv("UMESHU_REMOTE_DIR");
    const char *remote_url = getenv("UMESHU_REMOTE_URL");
    if (!remote_dir || !remote_dir[0] || !remote_url || !remote_url[0]) {
        t_in_hook = 0;
        return;
    }
    VFS_LOGI("Init: dir=%s url=%s real_pread=%p real_mmap=%p",
             remote_dir, remote_url, (void *)real_pread, (void *)real_mmap);
    if (parse_base_url(remote_url) != 0) {
        VFS_LOGE("Invalid UMESHU_REMOTE_URL: %s", remote_url);
        t_in_hook = 0;
        return;
    }

    char index_path[1024];
    int n = snprintf(index_path, sizeof(index_path), "%s/.umeshu_sparse_index", remote_dir);
    if (n <= 0 || (size_t)n >= sizeof(index_path)) {
        t_in_hook = 0;
        return;
    }

    FILE *fp = fopen(index_path, "r");
    if (!fp) {
        VFS_LOGE("Cannot open index %s: errno=%d", index_path, errno);
        t_in_hook = 0;
        return;
    }

    char line[2048];
    while (fgets(line, sizeof(line), fp) && g_file_count < VFS_MAX_FILES) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0) continue;

        char *tab1 = strchr(line, '\t');
        if (!tab1) continue;
        *tab1 = '\0';
        char *tab2 = strchr(tab1 + 1, '\t');
        if (!tab2) continue;
        *tab2 = '\0';

        const char *id_str = line;
        uint64_t size = strtoull(tab1 + 1, NULL, 10);
        const char *rel_path = tab2 + 1;
        if (size == 0 || !rel_path[0]) continue;

        char local_path[1024];
        int ln = snprintf(local_path, sizeof(local_path), "%s/%s", remote_dir, rel_path);
        if (ln <= 0 || (size_t)ln >= sizeof(local_path)) continue;

        struct stat st;
        if (stat(local_path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        char bm_path[1024];
        int bn = snprintf(bm_path, sizeof(bm_path), "%s/.umeshu_bitmaps/%s.bm", remote_dir, id_str);
        if (bn <= 0 || (size_t)bn >= sizeof(bm_path)) continue;

        uint32_t num_chunks = (uint32_t)((size + VFS_CHUNK_SIZE - 1) / VFS_CHUNK_SIZE);
        int bm_fd = open(bm_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (bm_fd < 0) continue;
        struct stat bm_st;
        if (fstat(bm_fd, &bm_st) != 0 || (uint64_t)bm_st.st_size < (uint64_t)num_chunks) {
            if (ftruncate(bm_fd, (off_t)num_chunks) != 0) {
                close(bm_fd);
                continue;
            }
        }
        void *bm_map = real_mmap(NULL, num_chunks, PROT_READ | PROT_WRITE, MAP_SHARED, bm_fd, 0);
        if (bm_map == MAP_FAILED) {
            close(bm_fd);
            continue;
        }

        RemoteFile *rf = &g_files[g_file_count];
        rf->dev = st.st_dev;
        rf->ino = st.st_ino;
        rf->size = size;
        rf->num_chunks = num_chunks;
        rf->local_path = strdup(local_path);
        rf->url_path = encode_file_url_path(rel_path);
        rf->bm_fd = bm_fd;
        rf->bm = (uint8_t *)bm_map;
        rf->write_fd = -1;
        rf->logged_first = 0;
        pthread_mutex_init(&rf->lock, NULL);

        if (!rf->local_path || !rf->url_path) {
            munmap(bm_map, num_chunks);
            close(bm_fd);
            free(rf->local_path);
            free(rf->url_path);
            continue;
        }
        if (g_file_count == 0) {
            g_remote_dev = st.st_dev;
        }
        g_file_count++;
    }
    fclose(fp);

    if (g_file_count > 0) {
        pthread_atfork(on_fork_prepare, on_fork_parent, on_fork_child);
        g_enabled = 1;
        VFS_LOGI("Active: %zu sparse file(s) from http://%s:%s%s",
                 g_file_count, g_host, g_port, g_base_path);
    } else {
        VFS_LOGI("No sparse files active in %s", remote_dir);
    }
    t_in_hook = 0;
}

static inline void ensure_init(void) {
    ensure_syms();
    if (t_in_hook) return;
    if (__atomic_load_n(&g_vfs_init_done, __ATOMIC_ACQUIRE)) return;
    /* Do NOT latch initialization before libc has populated environ (early bionic init). */
    if (!environ) return;
    pthread_mutex_lock(&g_init_lock);
    if (!__atomic_load_n(&g_vfs_init_done, __ATOMIC_RELAXED)) {
        init_vfs_impl();
        __atomic_store_n(&g_vfs_init_done, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_init_lock);
}

__attribute__((constructor))
static void vfs_ctor(void) {
    ensure_init();
}

static void close_http_sock_locked(void) {
    if (g_http_sock >= 0) {
        close(g_http_sock);
        g_http_sock = -1;
    }
}

static int connect_http_sock_locked(void) {
    if (g_http_sock >= 0) return g_http_sock;

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(g_host, g_port, &hints, &res) != 0 || !res) {
        return -1;
    }

    int sock = -1;
    for (struct addrinfo *it = res; it != NULL; it = it->ai_next) {
        int s = socket(it->ai_family, it->ai_socktype | SOCK_CLOEXEC, it->ai_protocol);
        if (s < 0) continue;
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        struct timeval tv;
        tv.tv_sec = 8;
        tv.tv_usec = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(s, it->ai_addr, it->ai_addrlen) == 0) {
            sock = s;
            break;
        }
        close(s);
    }
    freeaddrinfo(res);
    g_http_sock = sock;
    return sock;
}

static int send_all(int sock, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int recv_exact(int sock, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(sock, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int http_fetch_range_locked(const char *url_path, uint64_t start, uint64_t end,
                                   uint8_t *out_buf, size_t expected_len) {
    char req[2048];
    int req_len = snprintf(
        req, sizeof(req),
        "GET %s HTTP/1.1\r\n"
        "Host: %s:%s\r\n"
        "Range: bytes=%llu-%llu\r\n"
        "Connection: keep-alive\r\n\r\n",
        url_path, g_host, g_port,
        (unsigned long long)start, (unsigned long long)end);
    if (req_len <= 0 || (size_t)req_len >= sizeof(req)) return -1;

    int rc = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        int sock = connect_http_sock_locked();
        if (sock < 0) break;

        if (send_all(sock, (const uint8_t *)req, (size_t)req_len) != 0) {
            close_http_sock_locked();
            continue;
        }

        /* Read HTTP response headers up to \r\n\r\n. */
        char hdr[4096];
        size_t hdr_len = 0;
        char *hdr_end = NULL;
        while (hdr_len + 1 < sizeof(hdr)) {
            ssize_t n = recv(sock, hdr + hdr_len, sizeof(hdr) - 1 - hdr_len, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            hdr_len += (size_t)n;
            hdr[hdr_len] = '\0';
            hdr_end = strstr(hdr, "\r\n\r\n");
            if (hdr_end) break;
        }
        if (!hdr_end) {
            close_http_sock_locked();
            continue;
        }

        int status_code = 0;
        if (sscanf(hdr, "HTTP/%*d.%*d %d", &status_code) != 1 ||
            (status_code != 206 && status_code != 200)) {
            VFS_LOGE("HTTP status %d for %s [%llu-%llu]", status_code, url_path,
                     (unsigned long long)start, (unsigned long long)end);
            close_http_sock_locked();
            break;
        }

        size_t content_length = expected_len;
        int conn_close = 0;
        const char *line = hdr;
        while (line < hdr_end) {
            const char *eol = strstr(line, "\r\n");
            if (!eol || eol > hdr_end) break;
            if (strncasecmp(line, "Content-Length:", 15) == 0) {
                content_length = (size_t)strtoull(line + 15, NULL, 10);
            } else if (strncasecmp(line, "Connection:", 11) == 0 &&
                       (strstr(line, "close") != NULL || strstr(line, "Close") != NULL)) {
                conn_close = 1;
            }
            line = eol + 2;
        }

        if (content_length != expected_len) {
            VFS_LOGE("Unexpected Content-Length %zu (expected %zu)", content_length, expected_len);
            close_http_sock_locked();
            break;
        }

        size_t header_total = (size_t)((hdr_end + 4) - hdr);
        size_t already = hdr_len - header_total;
        if (already > expected_len) {
            close_http_sock_locked();
            break;
        }
        if (already > 0) {
            memcpy(out_buf, hdr + header_total, already);
        }
        if (already < expected_len) {
            if (recv_exact(sock, out_buf + already, expected_len - already) != 0) {
                close_http_sock_locked();
                continue;
            }
        }
        if (conn_close) close_http_sock_locked();
        rc = 0;
        break;
    }
    return rc;
}

static int write_all_pwrite(int fd, const uint8_t *buf, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = real_pwrite(fd, buf + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int ensure_range(RemoteFile *rf, off_t offset, size_t len) {
    if (offset < 0 || len == 0) return 0;
    uint64_t uoff = (uint64_t)offset;
    if (uoff >= rf->size) return 0;
    uint64_t uend = uoff + (uint64_t)len;
    if (uend > rf->size || uend < uoff) uend = rf->size;

    uint32_t c0 = (uint32_t)(uoff / VFS_CHUNK_SIZE);
    uint32_t c1 = (uint32_t)((uend - 1) / VFS_CHUNK_SIZE);

    /* Lock-free fast path: check if all chunks are already materialized locally. */
    int all_present = 1;
    for (uint32_t c = c0; c <= c1; c++) {
        if (__atomic_load_n(&rf->bm[c], __ATOMIC_ACQUIRE) == 0) {
            all_present = 0;
            break;
        }
    }
    if (all_present) return 0;

    pthread_mutex_lock(&rf->lock);
    flock(rf->bm_fd, LOCK_EX);

    if (rf->write_fd < 0) {
        rf->write_fd = open(rf->local_path, O_RDWR | O_CLOEXEC);
        if (rf->write_fd < 0) {
            VFS_LOGE("open(O_RDWR) failed for %s: errno=%d", rf->local_path, errno);
        }
    }
    int rc = (rf->write_fd < 0) ? -1 : 0;

    /* Mild sequential read-ahead (+1 chunk = +256 KiB) to cut HTTP round-trips. */
    uint32_t fetch_limit = c1;
    if (fetch_limit + 1 < rf->num_chunks &&
        __atomic_load_n(&rf->bm[fetch_limit + 1], __ATOMIC_ACQUIRE) == 0) {
        fetch_limit++;
    }

    uint32_t cur = c0;
    while (rc == 0 && cur <= fetch_limit) {
        if (__atomic_load_n(&rf->bm[cur], __ATOMIC_ACQUIRE) != 0) {
            cur++;
            continue;
        }
        uint32_t run_end = cur;
        while (run_end + 1 <= fetch_limit &&
               (run_end - cur + 1) < VFS_MAX_FETCH_CHUNKS &&
               __atomic_load_n(&rf->bm[run_end + 1], __ATOMIC_ACQUIRE) == 0) {
            run_end++;
        }

        uint64_t b0 = (uint64_t)cur * VFS_CHUNK_SIZE;
        uint64_t b1 = (uint64_t)(run_end + 1) * VFS_CHUNK_SIZE - 1;
        if (b1 >= rf->size) b1 = rf->size - 1;
        size_t blen = (size_t)(b1 - b0 + 1);

        pthread_mutex_lock(&g_http_lock);
        int fetch_rc = http_fetch_range_locked(rf->url_path, b0, b1, g_fetch_buf, blen);
        if (fetch_rc == 0) {
            fetch_rc = write_all_pwrite(rf->write_fd, g_fetch_buf, blen, (off_t)b0);
        }
        pthread_mutex_unlock(&g_http_lock);
        if (fetch_rc != 0) {
            rc = -1;
            break;
        }
        if (!rf->logged_first) {
            rf->logged_first = 1;
            VFS_LOGI("Streamed first chunk(s) of %s [%llu..%llu]",
                     rf->local_path, (unsigned long long)b0, (unsigned long long)b1);
        }
        for (uint32_t c = cur; c <= run_end; c++) {
            __atomic_store_n(&rf->bm[c], 1, __ATOMIC_RELEASE);
        }
        cur = run_end + 1;
    }

    flock(rf->bm_fd, LOCK_UN);
    pthread_mutex_unlock(&rf->lock);
    return rc;
}

static RemoteFile *lookup_fd(int fd) {
    if (!g_enabled || fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_dev != g_remote_dev) {
        return NULL;
    }
    for (size_t i = 0; i < g_file_count; i++) {
        if (g_files[i].ino == st.st_ino && g_files[i].dev == st.st_dev) {
            return &g_files[i];
        }
    }
    return NULL;
}

/* --------------------- Interposed POSIX / Bionic symbols --------------------- */

ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    ensure_init();
    if (!t_in_hook && g_enabled) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf && ensure_range(rf, offset, count) != 0) {
            t_in_hook = 0;
            errno = EIO;
            return -1;
        }
        t_in_hook = 0;
    }
    return real_pread(fd, buf, count, offset);
}

#if defined(__LP64__) || defined(__ANDROID__)
ssize_t pread64(int fd, void *buf, size_t count, off64_t offset) {
    return pread(fd, buf, count, (off_t)offset);
}
#endif

ssize_t read(int fd, void *buf, size_t count) {
    ensure_init();
    if (!t_in_hook && g_enabled) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf) {
            off_t cur = lseek(fd, 0, SEEK_CUR);
            if (cur >= 0 && ensure_range(rf, cur, count) != 0) {
                t_in_hook = 0;
                errno = EIO;
                return -1;
            }
        }
        t_in_hook = 0;
    }
    return real_read(fd, buf, count);
}

ssize_t readv(int fd, const struct iovec *iov, int iovcnt) {
    ensure_init();
    if (!t_in_hook && g_enabled && iovcnt > 0) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf) {
            size_t total = 0;
            for (int i = 0; i < iovcnt; i++) total += iov[i].iov_len;
            off_t cur = lseek(fd, 0, SEEK_CUR);
            if (cur >= 0 && ensure_range(rf, cur, total) != 0) {
                t_in_hook = 0;
                errno = EIO;
                return -1;
            }
        }
        t_in_hook = 0;
    }
    return real_readv(fd, iov, iovcnt);
}

ssize_t preadv(int fd, const struct iovec *iov, int iovcnt, off_t offset) {
    ensure_init();
    if (!t_in_hook && g_enabled && iovcnt > 0) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf) {
            size_t total = 0;
            for (int i = 0; i < iovcnt; i++) total += iov[i].iov_len;
            if (ensure_range(rf, offset, total) != 0) {
                t_in_hook = 0;
                errno = EIO;
                return -1;
            }
        }
        t_in_hook = 0;
    }
    return real_preadv(fd, iov, iovcnt, offset);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    ensure_init();
    if (!t_in_hook && g_enabled && fd >= 0 && (flags & MAP_ANONYMOUS) == 0) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf) {
            if (length > 16u * 1024u * 1024u) {
                VFS_LOGI("Large mmap %zu bytes at %lld on %s",
                         length, (long long)offset, rf->local_path);
            }
            if (ensure_range(rf, offset, length) != 0) {
                t_in_hook = 0;
                errno = EIO;
                return MAP_FAILED;
            }
        }
        t_in_hook = 0;
    }
    return real_mmap(addr, length, prot, flags, fd, offset);
}

#if defined(__LP64__) || defined(__ANDROID__)
void *mmap64(void *addr, size_t length, int prot, int flags, int fd, off64_t offset) {
    return mmap(addr, length, prot, flags, fd, (off_t)offset);
}
#endif

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset) {
    ensure_init();
    if (!t_in_hook && g_enabled) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        /* Fetch touched chunks first so partial-chunk writes preserve surrounding bytes. */
        if (rf && ensure_range(rf, offset, count) != 0) {
            t_in_hook = 0;
            errno = EIO;
            return -1;
        }
        t_in_hook = 0;
    }
    return real_pwrite(fd, buf, count, offset);
}

#if defined(__LP64__) || defined(__ANDROID__)
ssize_t pwrite64(int fd, const void *buf, size_t count, off64_t offset) {
    return pwrite(fd, buf, count, (off_t)offset);
}
#endif

ssize_t write(int fd, const void *buf, size_t count) {
    ensure_init();
    if (!t_in_hook && g_enabled) {
        t_in_hook = 1;
        RemoteFile *rf = lookup_fd(fd);
        if (rf) {
            off_t cur = lseek(fd, 0, SEEK_CUR);
            if (cur >= 0 && ensure_range(rf, cur, count) != 0) {
                t_in_hook = 0;
                errno = EIO;
                return -1;
            }
        }
        t_in_hook = 0;
    }
    return real_write(fd, buf, count);
}
