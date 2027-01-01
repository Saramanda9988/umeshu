/* Host test tool in the isolated debug APK. Never loaded into Wine. */
#include "umeshu_diagnostic.h"

#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct umeshu_diagnostic ev;
    struct pollfd p = { .fd = socket(AF_UNIX, SOCK_DGRAM, 0), .events = POLLIN };
    if (argc != 2 || p.fd < 0 || strlen(argv[1]) >= sizeof(addr.sun_path)) return 2;
    strcpy(addr.sun_path, argv[1]);
    if (bind(p.fd, (struct sockaddr *)&addr, sizeof(addr))) return 3;
    while (poll(&p, 1, 90000) > 0)
    {
        if (recv(p.fd, &ev, sizeof(ev), 0) != sizeof(ev) ||
            ev.magic != UMESHU_DIAGNOSTIC_MAGIC || ev.version != UMESHU_DIAGNOSTIC_VERSION)
            return 4;
        if (ev.kind == UMESHU_DIAG_GUEST_LAYOUT && !strncmp(ev.detail, "active", sizeof(ev.detail)))
        {
            const char *bits = ev.flags & UMESHU_DIAG_GUEST_32 ? "x86" :
                               ev.flags & UMESHU_DIAG_GUEST_64 ? "x64" : "unknown";
            printf("layout %u %s %s %s %u\n", ev.pid, bits,
                   ev.flags & UMESHU_DIAG_GUEST_WINDOW ? "window" : "identity",
                   ev.flags & UMESHU_DIAG_GUEST_RELOCATED ? "relocated" : "fixed", ev.status);
        }
        else if (ev.kind == UMESHU_DIAG_AUDIO_METRICS && (ev.flags & UMESHU_DIAGNOSTIC_AUDIO_UNDERRUNS))
            printf("audio %u %llu %u\n", ev.pid, (unsigned long long)ev.address, ev.status);
        else if (ev.kind == UMESHU_DIAG_PROCESS_EXITED)
            printf("exit %u %u %.96s\n", ev.pid, ev.status, ev.module);
        else if (ev.kind == UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE)
            printf("unavailable %u %08x %.120s\n", ev.pid, ev.status, ev.detail);
        else if (ev.kind == UMESHU_DIAG_UNHANDLED_EXCEPTION || ev.kind == UMESHU_DIAG_FAIL_FAST ||
                 ev.kind == UMESHU_DIAG_FEX_ASSERT || ev.kind == UMESHU_DIAG_FEX_UNIMPLEMENTED)
            printf("fatal %u %u %08x\n", ev.pid, ev.kind, ev.status);
        fflush(stdout);
    }
    return 0;
}
