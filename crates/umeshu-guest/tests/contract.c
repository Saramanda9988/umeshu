#include "umeshu_guest.h"
#include <assert.h>
#include <stdio.h>

enum operation { decode, encode, optional, limit, instance, read_page, write_page };
struct sample
{
    umeshu_guest_layout_v1 layout;
    enum operation op;
    uint64_t address, length;
    unsigned int status, access;
    uint64_t value;
};
static const struct sample samples[] = {
#include "samples.inc"
};

int main(void)
{
    uint64_t host;
    assert(umeshu_guest_validate(NULL) == UMESHU_GUEST_BAD_ABI);
    assert(umeshu_guest_decode_span32(&samples[0].layout, 1, 1, NULL) == UMESHU_GUEST_BAD_LAYOUT);
    assert(umeshu_guest_decode_span32(NULL, 1, 1, &host) == UMESHU_GUEST_BAD_ABI);
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i)
    {
        const struct sample *s = &samples[i];
        const umeshu_guest_layout_v1 *layout = &s->layout;
        enum umeshu_guest_access access = UMESHU_GUEST_ORDINARY;
        enum umeshu_guest_status status = UMESHU_GUEST_BAD_ABI;
        uint32_t guest = UINT32_MAX;
        host = UINT64_MAX;
        switch (s->op)
        {
        case decode: status = umeshu_guest_decode_span32(layout, s->address, s->length, &host); break;
        case encode:
            status = umeshu_guest_encode_span32(layout, s->address, s->length, &guest);
            if (status == UMESHU_GUEST_OK) host = guest;
            else assert(guest == UINT32_MAX);
            break;
        case optional: status = umeshu_guest_decode_optional32(layout, s->address, s->length, &host); break;
        case limit: status = umeshu_guest_translate_limit32(layout, s->address, &host); break;
        case instance:
            status = umeshu_guest_check_instance(layout, s->address, s->length);
            if (status == UMESHU_GUEST_OK) host = 0;
            break;
        case read_page:
        case write_page:
            status = umeshu_guest_classify_shared_access(layout, s->address, s->length,
                                                         s->op == write_page, &access, &host);
            break;
        }
        if ((unsigned)status != s->status || (unsigned)access != s->access ||
            host != (status == UMESHU_GUEST_OK ? s->value : UINT64_MAX))
        {
            fprintf(stderr, "Vector %zu failed (status=%u access=%u value=%llx)\n",
                    i, (unsigned)status, (unsigned)access, (unsigned long long)host);
            return 1;
        }
    }
    return 0;
}
