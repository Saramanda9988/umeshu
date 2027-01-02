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

CHECK(UMESHU_GUEST_SUBPAGE_ABI == 0x10001);
CHECK(UMESHU_GUEST_SUBPAGE64_ABI == 0x10002);
CHECK(UMESHU_GUEST_SUBPAGE64_FLAT_ABI == 0x10003);
CHECK(UMESHU_GUEST_SUBPAGE64_WRITE == 256 && UMESHU_GUEST_SUBPAGE64_TAIL == 512);
CHECK(sizeof(umeshu_guest_subpages_v1) == 40);
CHECK(offsetof(umeshu_guest_subpages_v1, abi_version) == 0);
CHECK(offsetof(umeshu_guest_subpages_v1, struct_size) == 4);
CHECK(offsetof(umeshu_guest_subpages_v1, instance_id) == 8);
CHECK(offsetof(umeshu_guest_subpages_v1, generation) == 16);
CHECK(offsetof(umeshu_guest_subpages_v1, protections) == 24);
CHECK(offsetof(umeshu_guest_subpages_v1, fault_base) == 32);
