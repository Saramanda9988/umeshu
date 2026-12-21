#include "umeshu_socket.h"
#include <dlfcn.h>
#include <stdio.h>

static int can_load(const char *name) {
    void *library = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    if (!library) return 0;
    dlclose(library);
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 1 && (argc != 3 || strcmp(argv[1], "--socket"))) {
        fputs("usage: exec_probe [--socket path]\n", stderr);
        return 2;
    }
#if defined(__aarch64__)
    const char *arch = "aarch64";
#elif defined(__x86_64__)
    const char *arch = "x86_64";
#elif defined(__i386__)
    const char *arch = "i386";
#elif defined(__arm__)
    const char *arch = "arm";
#else
    const char *arch = "unknown";
#endif
    long page = sysconf(_SC_PAGESIZE);
    int libc = can_load("libc.so");
    printf("UMESHU_EXEC_PROBE_VERSION=1\nPID=%ld\nPPID=%ld\nUID=%lu\nPAGE_SIZE=%ld\nARCH=%s\n"
           "DLOPEN_LIBC=%d\nDLOPEN_VULKAN=%d\n", (long)getpid(), (long)getppid(),
           (unsigned long)getuid(), page, arch, libc, can_load("libvulkan.so"));
    if (argc == 3) {
        int fd = umeshu_sock_connect(argv[2]);
        int rc = fd < 0 ? fd : umeshu_sock_handshake(fd, UMESHU_ROLE_EXEC_PROBE);
        if (fd >= 0) close(fd);
        printf("HANDSHAKE_OK=%d\n", rc == 0);
        if (rc < 0) { fprintf(stderr, "handshake: %s\n", strerror(-rc)); return 1; }
    }
    if (!libc || page <= 0) return 1;
    puts("UMESHU_EXEC_PROBE_PASS");
    return 0;
}
