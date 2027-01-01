#include <stddef.h>
#include "umeshu_guest.h"

#ifdef __cplusplus
#define CHECK(condition) static_assert(condition, #condition)
#else
#define CHECK(condition) _Static_assert(condition, #condition)
#endif

#define FIELD(field, offset) CHECK(offsetof(umeshu_guest_layout_v1, field) == offset)
CHECK(sizeof(umeshu_guest_layout_v1) == 72);
FIELD(abi_version, 0);
FIELD(struct_size, 4);
FIELD(instance_id, 8);
FIELD(generation, 16);
FIELD(base, 24);
FIELD(guest_end, 32);
FIELD(shared_data, 40);
FIELD(guest_bits, 48);
FIELD(guest32_mode, 52);
FIELD(shared_data_mode, 56);
FIELD(host_page_size, 60);
FIELD(guest_page_size, 64);
FIELD(allocation_granularity, 68);
CHECK(UMESHU_GUEST_ABI_VERSION == 1);
CHECK(UMESHU_GUEST_ORDINARY == 0 && UMESHU_GUEST_SHARED_READ == 1);
CHECK(UMESHU_GUEST_CROSSING == 2 && UMESHU_GUEST_WRITE_FAULT == 3);
