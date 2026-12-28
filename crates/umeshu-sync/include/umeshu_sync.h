/*
 * User-space ntsync shared-memory synchronization interface for Wine 11 on Android.
 *
 * Linked into both `wineserver` and `ntdll.so` (Unix side).
 * Must stay strictly synchronized with `crates/umeshu-sync/src/lib.rs`.
 *
 * Constraints:
 * - Zero heap allocations (safe in Wine Unix / signal-adjacent contexts).
 * - Cross-process futex waiting over a shared `memfd` arena.
 * - Explicit negative status codes (does not mutate thread-local `errno`).
 */

#ifndef UMESHU_SYNC_H
#define UMESHU_SYNC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_NTSYNC_ABI_VERSION     2u
#define UMESHU_NTSYNC_WAIT_REALTIME   0x1u
#define UMESHU_NTSYNC_MAX_WAIT_COUNT  64u
#define UMESHU_NTSYNC_MAX_CLIENTS     32u
#define UMESHU_NTSYNC_MAX_OBJECTS     16384u
#define UMESHU_NTSYNC_MAX_WAITERS     512u

/* Explicit negative status codes matching Linux errno semantics */
#define UMESHU_SYNC_OK           0
#define UMESHU_SYNC_EPERM       (-1)
#define UMESHU_SYNC_EBADF       (-9)
#define UMESHU_SYNC_EAGAIN      (-11)
#define UMESHU_SYNC_ENOMEM      (-12)
#define UMESHU_SYNC_EINVAL      (-22)
#define UMESHU_SYNC_ENOSYS      (-38)
#define UMESHU_SYNC_EOVERFLOW   (-75)
#define UMESHU_SYNC_ETIMEDOUT   (-110)
#define UMESHU_SYNC_EOWNERDEAD  (-130)

struct umeshu_sync_arena;

struct umeshu_ntsync_sem_args {
    uint32_t count;
    uint32_t max;
};

struct umeshu_ntsync_mutex_args {
    uint32_t owner;
    uint32_t count;
};

struct umeshu_ntsync_event_args {
    uint32_t manual;
    uint32_t signaled;
};

#define UMESHU_NTSYNC_TIMER_MANUAL_RESET    0x1u
#define UMESHU_NTSYNC_TIMER_HIGH_RESOLUTION 0x2u

struct umeshu_ntsync_timer_args {
    uint32_t flags;
};

struct umeshu_ntsync_timer_info {
    uint64_t remaining_ns; /* local deadline only */
    uint32_t signaled;
    uint32_t armed;
    uint32_t local_armed;
    uint32_t server_owned;
    uint32_t manual;
    uint32_t high_resolution;
};

struct umeshu_ntsync_wait_args {
    uint64_t timeout;
    uint64_t objs;
    uint32_t count;
    uint32_t index;
    uint32_t flags;
    uint32_t owner;
    uint32_t alert;
    uint32_t pad;
};

/* Return C ABI version. */
uint32_t umeshu_ntsync_abi_version(void);

/* Return exact byte size of `struct umeshu_sync_arena` for memfd / mmap sizing. */
size_t umeshu_ntsync_arena_size(void);

/* Initialize a freshly zeroed shared-memory region as a sync arena (`wineserver` only). */
int32_t umeshu_ntsync_arena_init(void *base, size_t len, struct umeshu_sync_arena **out_arena);

/* Attach a client process (`ntdll.so`) to an existing mapped sync arena. */
int32_t umeshu_ntsync_arena_attach(void *base, size_t len, struct umeshu_sync_arena **out_arena);

/* Create a memfd-backed arena (`wineserver`) and map it into the current process. */
int32_t umeshu_ntsync_memfd_create(int *out_fd, struct umeshu_sync_arena **out_arena);

/* Map an inherited memfd (`ntdll.so`) into the current process. */
int32_t umeshu_ntsync_memfd_map(int fd, struct umeshu_sync_arena **out_arena);

/* Unmap an arena previously mapped by `memfd_create` or `memfd_map`. */
int32_t umeshu_ntsync_memfd_unmap(struct umeshu_sync_arena *arena);

/* Bind a client slot to its host process PID for dead-lock recovery (`wineserver`). */
int32_t umeshu_ntsync_client_bind(struct umeshu_sync_arena *arena, uint32_t client_idx, uint32_t pid);

/* Object creation (`wineserver`): returns positive 31-bit object handle or negative error. */
int32_t umeshu_ntsync_create_sem(struct umeshu_sync_arena *arena, const struct umeshu_ntsync_sem_args *args);
int32_t umeshu_ntsync_create_mutex(struct umeshu_sync_arena *arena, const struct umeshu_ntsync_mutex_args *args);
int32_t umeshu_ntsync_create_event(struct umeshu_sync_arena *arena, const struct umeshu_ntsync_event_args *args);
int32_t umeshu_ntsync_create_timer(struct umeshu_sync_arena *arena, const struct umeshu_ntsync_timer_args *args);

/* Local operations return UMESHU_SYNC_EAGAIN while wineserver owns the schedule.
 * out_prev is optional. Zero delay signals the timer immediately. */
int32_t umeshu_ntsync_timer_set(struct umeshu_sync_arena *arena, int32_t obj, uint64_t rel_ns, uint32_t *out_prev);
int32_t umeshu_ntsync_timer_cancel(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *out_prev);
int32_t umeshu_ntsync_timer_query(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_timer_info *out_info);

/* Only wineserver may replace or release server ownership. Claim applies
 * the timer's immutable reset mode. Cancel always preserves the signal. */
int32_t umeshu_ntsync_timer_server_claim(struct umeshu_sync_arena *arena, int32_t obj, uint32_t armed, uint32_t *out_prev);
int32_t umeshu_ntsync_timer_server_signal(struct umeshu_sync_arena *arena, int32_t obj, uint32_t still_armed);
int32_t umeshu_ntsync_timer_server_cancel(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *out_prev);
int32_t umeshu_ntsync_timer_server_query(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_timer_info *out_info);

/* Reference management and abnormal client crash cleanup. */
int32_t umeshu_ntsync_acquire_client_ref(struct umeshu_sync_arena *arena, int32_t obj, uint32_t client_idx);
int32_t umeshu_ntsync_release_client_ref(struct umeshu_sync_arena *arena, int32_t obj, uint32_t client_idx);
int32_t umeshu_ntsync_server_destroy(struct umeshu_sync_arena *arena, int32_t obj);
int32_t umeshu_ntsync_cleanup_client(struct umeshu_sync_arena *arena, uint32_t client_idx);

/* Object state operations (`wineserver` & `ntdll.so`). */
int32_t umeshu_ntsync_sem_release(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *io_count);
int32_t umeshu_ntsync_sem_read(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_sem_args *out_args);

int32_t umeshu_ntsync_event_set(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *out_prev);
int32_t umeshu_ntsync_event_reset(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *out_prev);
int32_t umeshu_ntsync_event_pulse(struct umeshu_sync_arena *arena, int32_t obj, uint32_t *out_prev);
int32_t umeshu_ntsync_event_read(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_event_args *out_args);

int32_t umeshu_ntsync_mutex_unlock(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_mutex_args *io_args);
int32_t umeshu_ntsync_mutex_kill(struct umeshu_sync_arena *arena, int32_t obj, uint32_t dead_tid);
int32_t umeshu_ntsync_mutex_read(struct umeshu_sync_arena *arena, int32_t obj, struct umeshu_ntsync_mutex_args *out_args);

/* Single & multi-object waiting (`ntdll.so`). */
int32_t umeshu_ntsync_wait_any(
    struct umeshu_sync_arena *arena,
    uint32_t client_idx,
    struct umeshu_ntsync_wait_args *args
);

int32_t umeshu_ntsync_wait_all(
    struct umeshu_sync_arena *arena,
    uint32_t client_idx,
    struct umeshu_ntsync_wait_args *args
);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_SYNC_H */
