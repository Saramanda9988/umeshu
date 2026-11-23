#include "umeshu_protocol.h"
#include <stdio.h>

/* A Wine-side client would send the header and payload in this order. */
int main(void)
{
    const struct umeshu_handshake_payload hello = {
        .pid = 0x12345678,
        .client_role = UMESHU_ROLE_WINEANDROID_DRV,
    };
    const struct umeshu_packet_header header = {
        .magic = UMESHU_PROTOCOL_MAGIC,
        .version = UMESHU_PROTOCOL_VERSION,
        .kind = UMESHU_MSG_HANDSHAKE,
        .attached_fds = 0,
        .payload_len = sizeof hello,
    };
    return fwrite(&header, sizeof header, 1, stdout) != 1 ||
           fwrite(&hello, sizeof hello, 1, stdout) != 1;
}
