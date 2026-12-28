#include "umeshu_sync.h"

_Static_assert(UMESHU_NTSYNC_ABI_VERSION == 2 && UMESHU_SYNC_EAGAIN == -11, "timer ABI");
_Static_assert(UMESHU_NTSYNC_TIMER_MANUAL_RESET == 1 && UMESHU_NTSYNC_TIMER_HIGH_RESOLUTION == 2, "flags");
_Static_assert(sizeof(struct umeshu_ntsync_timer_args) == 4, "timer args");
_Static_assert(sizeof(struct umeshu_ntsync_timer_info) == 32, "timer info");
#define CHECK_OFFSET(field, pos) _Static_assert(offsetof(struct umeshu_ntsync_timer_info, field) == pos, #field)
CHECK_OFFSET(remaining_ns, 0);
CHECK_OFFSET(signaled, 8);
CHECK_OFFSET(armed, 12);
CHECK_OFFSET(local_armed, 16);
CHECK_OFFSET(server_owned, 20);
CHECK_OFFSET(manual, 24);
CHECK_OFFSET(high_resolution, 28);
