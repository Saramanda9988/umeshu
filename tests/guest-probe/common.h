/* Shared definitions for Umeshu A2/B2/C1 guest address-space probes. */
#ifndef UMESHU_GUEST_PROBE_COMMON_H
#define UMESHU_GUEST_PROBE_COMMON_H

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(_M_X64) || defined(__x86_64__)
#define GUEST_ARCH_NAME "x64"
#define GUEST_ARCH_BITS 64u
#define GUEST_EXPECTED_MACHINE IMAGE_FILE_MACHINE_AMD64
#elif defined(_M_IX86) || defined(__i386__)
#define GUEST_ARCH_NAME "x86"
#define GUEST_ARCH_BITS 32u
#define GUEST_EXPECTED_MACHINE IMAGE_FILE_MACHINE_I386
#else
#error "Build guest probes only for Windows x86 (i686) or x64 (x86_64)"
#endif

#define GUEST_EXIT_PASS 42
#define GUEST_PROBE_VERSION 1u

#define GUEST_KUSER_ADDR ((uintptr_t)0x7FFE0000u)
#define GUEST_KUSER_PAGE_SIZE ((size_t)0x1000u)
#define GUEST_KUSER_END (GUEST_KUSER_ADDR + GUEST_KUSER_PAGE_SIZE)

/* Standard Windows / Wine KUSER_SHARED_DATA offsets (ddk/wdm.h). */
#define KUSER_OFF_TICK_MULTIPLIER 0x0004u
#define KUSER_OFF_INTERRUPT_TIME  0x0008u /* LowPart(0x08), High1Time(0x0C), High2Time(0x10) */
#define KUSER_OFF_SYSTEM_TIME     0x0014u /* LowPart(0x14), High1Time(0x18), High2Time(0x1C) */
#define KUSER_OFF_NT_SYSTEM_ROOT  0x0030u /* WCHAR[260] */
#define KUSER_OFF_NT_MAJOR        0x026Cu
#define KUSER_OFF_NT_MINOR        0x0270u
#define KUSER_OFF_TICK_COUNT      0x0320u /* LowPart(0x320), High1Time(0x324), High2Time(0x328) */

/* Standard Windows / Wine PEB offsets (winternl.h). */
#if GUEST_ARCH_BITS == 64u
#define PEB_OFF_IMAGE_BASE        0x0010u
#define PEB_OFF_LDR               0x0018u
#define PEB_OFF_PROCESS_PARAMS    0x0020u
#define PEB_OFF_PROCESS_HEAP      0x0030u
#else
#define PEB_OFF_IMAGE_BASE        0x0008u
#define PEB_OFF_LDR               0x000Cu
#define PEB_OFF_PROCESS_PARAMS    0x0010u
#define PEB_OFF_PROCESS_HEAP      0x0018u
#endif

/* Fixed-width shared-section ABI shared identically between x86 and x64 processes. */
#define GUEST_IPC_MAGIC UINT32_C(0x554D4750) /* "UMGP" */
#define GUEST_IPC_VERSION UINT32_C(1)
#define GUEST_IPC_SHM_SIZE ((size_t)65536u)
#define GUEST_IPC_REMOTE_SIZE ((size_t)8192u)

#define GUEST_IPC_PARENT_COOKIE   UINT64_C(0x504152454E543031)
#define GUEST_IPC_CHILD_COOKIE    UINT64_C(0x43484C4453484D31)
#define GUEST_IPC_CHILD_REMOTE_M  UINT64_C(0x4348494C44423031)
#define GUEST_IPC_CHILD_PRIV_M    UINT64_C(0x9988776655443322)
#define GUEST_IPC_PARENT_WRITE_M  UINT64_C(0x50524E5457525431)
#define GUEST_IPC_SHM_PAGE2_M     UINT64_C(0x53484D5041474532)
#define GUEST_IPC_ALLOC_EX_M      UINT64_C(0x56414C4C4F434558)
#define GUEST_IPC_REUSE_CHILD_M   UINT64_C(0x43434343DEADBEEF)

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t parent_pid;
    uint32_t parent_arch_bits;
    uint32_t child_pid;
    uint32_t child_arch_bits;
    uint32_t child_wow64;
    uint32_t child_ready;
    uint64_t child_remote_buf;
    uint64_t child_private_buf;
    uint64_t child_remote_magic;
    uint64_t parent_write_magic;
    uint64_t parent_shared_cookie;
    uint64_t child_shared_cookie;
    uint32_t child_kuser_mult;
    uint32_t child_kuser_major;
    uint64_t child_kuser_systime;
    uint32_t child_verify_ok;
    uint32_t child_verify_err;
    uint64_t reuse_child_buf;
    uint32_t reuse_child_pid;
    uint32_t reuse_child_ready;
} GuestIpcShared;

_Static_assert(sizeof(GuestIpcShared) == 120u, "GuestIpcShared ABI size must be 120 bytes");
_Static_assert(offsetof(GuestIpcShared, child_remote_buf) == 32u, "child_remote_buf offset");
_Static_assert(offsetof(GuestIpcShared, child_kuser_systime) == 88u, "child_kuser_systime offset");
_Static_assert(offsetof(GuestIpcShared, reuse_child_buf) == 104u, "reuse_child_buf offset");

typedef struct {
    uintptr_t stack_base;
    uintptr_t stack_limit;
    uintptr_t teb_self;
    uintptr_t unique_process;
    uintptr_t unique_thread;
    uintptr_t peb;
    uintptr_t wow32_reserved;
} GuestTebSnapshot;

typedef struct {
    uintptr_t loaded_base;
    uint64_t preferred_base;
    int64_t reloc_delta;
    int has_reloc;
    int relocs_stripped;
    int dynamic_base;
    int large_address_aware;
    int is_wow64;
    uintptr_t min_app_addr;
    uintptr_t max_app_addr;
} GuestImageInfo;

/* Assembly leaf functions in fault_ops.S (Windows x86 cdecl & Win64 ABI compliant). */
int probe_read8_exec(uintptr_t addr, uint8_t *out);
extern const uint8_t probe_read8_fault_pc[];
extern const uint8_t probe_read8_recover_pc[];

int probe_read32_exec(uintptr_t addr, uint32_t *out);
extern const uint8_t probe_read32_fault_pc[];
extern const uint8_t probe_read32_recover_pc[];

int probe_read64_exec(uintptr_t addr, uint64_t *out);
extern const uint8_t probe_read64_fault_pc[];
extern const uint8_t probe_read64_recover_pc[];

int probe_read128_exec(uintptr_t addr, void *out16);
extern const uint8_t probe_read128_fault_pc[];
extern const uint8_t probe_read128_recover_pc[];

int probe_write8_exec(uintptr_t addr, uint8_t val);
extern const uint8_t probe_write8_fault_pc[];
extern const uint8_t probe_write8_recover_pc[];

int probe_write32_exec(uintptr_t addr, uint32_t val);
extern const uint8_t probe_write32_fault_pc[];
extern const uint8_t probe_write32_recover_pc[];

int probe_lock_cmpxchg32_exec(uintptr_t addr, uint32_t expected, uint32_t desired, uint32_t *old_out);
extern const uint8_t probe_lock_cmpxchg32_fault_pc[];
extern const uint8_t probe_lock_cmpxchg32_recover_pc[];

uint32_t probe_kuser_const_read32_mult(void);
uint32_t probe_kuser_const_read32_major(void);
uint32_t probe_kuser_const_read32_minor(void);
uint32_t probe_kuser_const_read_it_low(void);
uint32_t probe_kuser_const_read_it_high1(void);
uint32_t probe_kuser_const_read_it_high2(void);
uint32_t probe_kuser_const_read_st_low(void);
uint32_t probe_kuser_const_read_st_high1(void);
uint32_t probe_kuser_const_read_st_high2(void);

int probe_kuser_const_write_exec(void);
extern const uint8_t probe_kuser_const_write_fault_pc[];
extern const uint8_t probe_kuser_const_write_recover_pc[];

uint32_t probe_dyn_read32_indexed(uintptr_t base, uintptr_t offset);

void probe_call_smc_stub(void *stub, uintptr_t eax_val, uintptr_t *out_di, intptr_t *out_sp_delta);

uintptr_t probe_teb_read_stack_base(void);
uintptr_t probe_teb_read_stack_limit(void);
uintptr_t probe_teb_read_self(void);
uintptr_t probe_teb_read_pid(void);
uintptr_t probe_teb_read_tid(void);
uintptr_t probe_teb_read_peb(void);
uintptr_t probe_teb_read_wow32(void);

static inline void probe_capture_teb(GuestTebSnapshot *out)
{
    out->stack_base = probe_teb_read_stack_base();
    out->stack_limit = probe_teb_read_stack_limit();
    out->teb_self = probe_teb_read_self();
    out->unique_process = probe_teb_read_pid();
    out->unique_thread = probe_teb_read_tid();
    out->peb = probe_teb_read_peb();
    out->wow32_reserved = probe_teb_read_wow32();
}

static inline uint64_t probe_kuser_interrupt_time_const(void)
{
    for (;;) {
        uint32_t h1 = probe_kuser_const_read_it_high1();
        uint32_t lo = probe_kuser_const_read_it_low();
        uint32_t h2 = probe_kuser_const_read_it_high2();
        if (h1 == h2) {
            return ((uint64_t)h1 << 32) | (uint64_t)lo;
        }
    }
}

static inline uint64_t probe_kuser_system_time_const(void)
{
    for (;;) {
        uint32_t h1 = probe_kuser_const_read_st_high1();
        uint32_t lo = probe_kuser_const_read_st_low();
        uint32_t h2 = probe_kuser_const_read_st_high2();
        if (h1 == h2) {
            return ((uint64_t)h1 << 32) | (uint64_t)lo;
        }
    }
}

static inline uint64_t probe_kuser_ksystem_time_dyn(uintptr_t split_base, uintptr_t split_delta, uint32_t field_off)
{
    for (;;) {
        uint32_t h1 = probe_dyn_read32_indexed(split_base, split_delta + field_off + 4u);
        uint32_t lo = probe_dyn_read32_indexed(split_base, split_delta + field_off);
        uint32_t h2 = probe_dyn_read32_indexed(split_base, split_delta + field_off + 8u);
        if (h1 == h2) {
            return ((uint64_t)h1 << 32) | (uint64_t)lo;
        }
    }
}

/* Basic suite modules (basic.c). */
int probe_inspect_image(GuestImageInfo *info);
int probe_run_basic_memory(const GuestImageInfo *info);
int probe_run_basic_kuser(void);
int probe_run_basic_thread(const GuestImageInfo *info);

/* Advanced suite modules (advanced.c). */
int probe_run_adv_exceptions(void);
int probe_run_adv_subpage_smc(void);
int probe_run_adv_threads17(const GuestImageInfo *info);

/* Shared-section & remote-process IPC modules (ipc.c). */
int probe_run_ipc_parent(const char *child_exe_path, uint32_t expected_child_bits);
int probe_run_ipc_worker(const char *map_name, const char *ready_ev, const char *go_ev, const char *done_ev);
int probe_run_ipc_reuse_worker(const char *map_name, const char *ready_ev, const char *go_ev);

#endif /* UMESHU_GUEST_PROBE_COMMON_H */
