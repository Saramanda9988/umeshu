#pragma once

#include <stdint.h>
#include <string.h>

/* D3D8 has sentinel-terminated declarations and Shader Model 1 programs.
 * Measure on the PE side; on Unix repeat the check within the decoded span.
 * Payloads can contain arbitrary words, even END. */
#define UMESHU_D3D8_TOKEN_LIMIT 65536u
static inline uint32_t umeshu_d3d8_token_count(const void *stream, uint32_t limit, int declaration) {
    if (!stream || !limit || limit > UMESHU_D3D8_TOKEN_LIMIT) return 0;
    uint32_t i = declaration ? 0 : 1; /* shader version */
    while (i < limit) {
        uint32_t token;
        memcpy(&token, (const uint8_t *)stream + i * 4u, sizeof(token));
        ++i;
        uint32_t skip = 0;
        if (declaration) {
            if (token == UINT32_MAX) return i;
            switch (token >> 29) {
                case 4: skip = 4u * ((token >> 25) & 15u); break; /* CONSTMEM */
                case 5: skip = (token >> 24) & 31u; break;       /* EXT */
                case 6: case 7: return 0;
            }
        } else {
            if (token == 0x0000ffffu) return i;
            if ((token & 0xffffu) == 0xfffeu) skip = (token >> 16) & 0x7fffu;
            if ((token & 0xffffu) == 81u) skip = 5u; /* DEF register, float4 */
        }
        if (skip > limit - i) return 0;
        i += skip;
    }
    return 0;
}
