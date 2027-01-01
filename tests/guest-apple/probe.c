/*
 * Standalone macOS arm64 native capability probe for Umeshu B1.
 *
 * Strictly installs NO signal handlers and NO Mach exception ports.
 * All potentially faulting or ABI-sensitive sub-checks are exposed as isolated
 * subcommands invoked in separate child processes by run.py.
 */

#if !defined(__APPLE__) || !defined(__aarch64__)
#error "tests/guest-apple/probe.c requires macOS arm64 (Apple Silicon)."
#endif

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/mach_vm.h>
#include <mach/vm_page_size.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static const uint64_t KUSER_SHARED_DATA_GUEST_ADDR = 0x000000007FFE0000ULL;
static const uint64_t WINDOW_4GIB_SIZE = 0x0000000100000000ULL;
static const uint64_t WINDOW_4GIB_MASK = 0x00000000FFFFFFFFULL;
static const uint64_t GUEST_IMAGE_PROBE_OFFSET = 0x0000000000400000ULL;
static const uint64_t WINDOWS_PAGE_SIZE = 4096ULL;
static const uint64_t WINDOWS_ALLOC_GRANULARITY = 65536ULL;

/* Assembly trampolines in x18_trampoline.S */
typedef void (*x18_set_fn)(bool);
typedef bool (*x18_get_fn)(void);
typedef bool (*cross_arch_supported_fn)(uint32_t);
typedef int (*spawn_4k_fn)(posix_spawnattr_t *);

struct x18_preempt_ctx {
    x18_set_fn set_custom_x18;
    x18_get_fn get_custom_x18;
    uint64_t sentinel;
    uint64_t max_ticks;
    uint64_t initial_enabled;
    uint64_t immediately_enabled;
    uint64_t immediately_x18;
    uint64_t iterations;
    uint64_t elapsed_ticks;
    uint64_t x18_changed;
    uint64_t x18_after;
    uint64_t flag_after;
    uint64_t post_cleanup_enabled;
};

struct x18_session_ctx;
typedef int (*x18_unix_bridge_fn)(struct x18_session_ctx *ctx, uint64_t round);

struct mock_teb {
    uint64_t self_ptr;
    uint64_t magic;
    uint64_t thread_index;
    uint64_t spin_iters;
    uint64_t nested_callbacks;
    uint64_t syscall_roundtrips;
    uint64_t x18_mismatches;
    uint64_t abi_flag_mismatches;
    uint64_t last_bad_x18;
    uint64_t reserved;
};

struct x18_session_ctx {
    struct mock_teb *teb;
    x18_set_fn set_custom_x18;
    x18_get_fn get_custom_x18;
    x18_unix_bridge_fn unix_bridge;
    uint64_t spin_ticks;
    uint64_t rounds;
    uint64_t initial_abi_enabled;
    uint64_t active_abi_enabled;
    uint64_t restored_abi_enabled;
    uint64_t unix_failures;
    uint64_t nested_spin_ticks;
};

_Static_assert(offsetof(struct x18_preempt_ctx, set_custom_x18) == 0x00, "x18_preempt_ctx.set_custom_x18");
_Static_assert(offsetof(struct x18_preempt_ctx, get_custom_x18) == 0x08, "x18_preempt_ctx.get_custom_x18");
_Static_assert(offsetof(struct x18_preempt_ctx, sentinel) == 0x10, "x18_preempt_ctx.sentinel");
_Static_assert(offsetof(struct x18_preempt_ctx, max_ticks) == 0x18, "x18_preempt_ctx.max_ticks");
_Static_assert(offsetof(struct x18_preempt_ctx, initial_enabled) == 0x20, "x18_preempt_ctx.initial_enabled");
_Static_assert(offsetof(struct x18_preempt_ctx, immediately_enabled) == 0x28, "x18_preempt_ctx.immediately_enabled");
_Static_assert(offsetof(struct x18_preempt_ctx, immediately_x18) == 0x30, "x18_preempt_ctx.immediately_x18");
_Static_assert(offsetof(struct x18_preempt_ctx, iterations) == 0x38, "x18_preempt_ctx.iterations");
_Static_assert(offsetof(struct x18_preempt_ctx, elapsed_ticks) == 0x40, "x18_preempt_ctx.elapsed_ticks");
_Static_assert(offsetof(struct x18_preempt_ctx, x18_changed) == 0x48, "x18_preempt_ctx.x18_changed");
_Static_assert(offsetof(struct x18_preempt_ctx, x18_after) == 0x50, "x18_preempt_ctx.x18_after");
_Static_assert(offsetof(struct x18_preempt_ctx, flag_after) == 0x58, "x18_preempt_ctx.flag_after");
_Static_assert(offsetof(struct x18_preempt_ctx, post_cleanup_enabled) == 0x60, "x18_preempt_ctx.post_cleanup_enabled");

_Static_assert(offsetof(struct mock_teb, self_ptr) == 0x00, "mock_teb.self_ptr offset");
_Static_assert(offsetof(struct mock_teb, magic) == 0x08, "mock_teb.magic offset");
_Static_assert(offsetof(struct mock_teb, thread_index) == 0x10, "mock_teb.thread_index offset");
_Static_assert(offsetof(struct mock_teb, spin_iters) == 0x18, "mock_teb.spin_iters offset");
_Static_assert(offsetof(struct mock_teb, nested_callbacks) == 0x20, "mock_teb.nested_callbacks offset");
_Static_assert(offsetof(struct mock_teb, syscall_roundtrips) == 0x28, "mock_teb.syscall_roundtrips offset");
_Static_assert(offsetof(struct mock_teb, x18_mismatches) == 0x30, "mock_teb.x18_mismatches offset");
_Static_assert(offsetof(struct mock_teb, abi_flag_mismatches) == 0x38, "mock_teb.abi_flag_mismatches offset");
_Static_assert(offsetof(struct mock_teb, last_bad_x18) == 0x40, "mock_teb.last_bad_x18 offset");

_Static_assert(offsetof(struct x18_session_ctx, teb) == 0x00, "x18_session_ctx.teb offset");
_Static_assert(offsetof(struct x18_session_ctx, set_custom_x18) == 0x08, "x18_session_ctx.set_custom_x18 offset");
_Static_assert(offsetof(struct x18_session_ctx, get_custom_x18) == 0x10, "x18_session_ctx.get_custom_x18 offset");
_Static_assert(offsetof(struct x18_session_ctx, unix_bridge) == 0x18, "x18_session_ctx.unix_bridge offset");
_Static_assert(offsetof(struct x18_session_ctx, spin_ticks) == 0x20, "x18_session_ctx.spin_ticks offset");
_Static_assert(offsetof(struct x18_session_ctx, rounds) == 0x28, "x18_session_ctx.rounds offset");
_Static_assert(offsetof(struct x18_session_ctx, initial_abi_enabled) == 0x30, "x18_session_ctx.initial_abi_enabled offset");
_Static_assert(offsetof(struct x18_session_ctx, active_abi_enabled) == 0x38, "x18_session_ctx.active_abi_enabled offset");
_Static_assert(offsetof(struct x18_session_ctx, restored_abi_enabled) == 0x40, "x18_session_ctx.restored_abi_enabled offset");
_Static_assert(offsetof(struct x18_session_ctx, unix_failures) == 0x48, "x18_session_ctx.unix_failures offset");
_Static_assert(offsetof(struct x18_session_ctx, nested_spin_ticks) == 0x50, "x18_session_ctx.nested_spin_ticks offset");

extern uint64_t guest_apple_read_x18_raw(void);
extern uint64_t guest_apple_cntvct(void);
extern uint64_t guest_apple_cntfrq(void);
extern int guest_apple_x18_preempt_probe(struct x18_preempt_ctx *ctx);
extern int guest_apple_run_x18_nested_callback(struct x18_session_ctx *ctx);
extern int guest_apple_run_x18_session(struct x18_session_ctx *ctx);

/* -------------------------------------------------------------------------- */
/* JSON & helper utilities                                                    */
/* -------------------------------------------------------------------------- */

static void print_json_string(const char *s) {
    putchar('"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
            switch (*p) {
            case '"':  fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\b': fputs("\\b", stdout); break;
            case '\f': fputs("\\f", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (*p < 0x20) {
                    printf("\\u%04x", *p);
                } else {
                    putchar(*p);
                }
                break;
            }
        }
    }
    putchar('"');
}

static const char *kern_return_name(kern_return_t kr) {
    switch (kr) {
    case KERN_SUCCESS:            return "KERN_SUCCESS";
    case KERN_INVALID_ADDRESS:    return "KERN_INVALID_ADDRESS";
    case KERN_PROTECTION_FAILURE: return "KERN_PROTECTION_FAILURE";
    case KERN_NO_SPACE:           return "KERN_NO_SPACE";
    case KERN_INVALID_ARGUMENT:   return "KERN_INVALID_ARGUMENT";
    case KERN_FAILURE:            return "KERN_FAILURE";
    case KERN_RESOURCE_SHORTAGE:  return "KERN_RESOURCE_SHORTAGE";
    case KERN_NOT_RECEIVER:       return "KERN_NOT_RECEIVER";
    case KERN_NO_ACCESS:          return "KERN_NO_ACCESS";
    default:                      return mach_error_string(kr);
    }
}

static void format_prot(vm_prot_t prot, char out[4]) {
    out[0] = (prot & VM_PROT_READ) ? 'r' : '-';
    out[1] = (prot & VM_PROT_WRITE) ? 'w' : '-';
    out[2] = (prot & VM_PROT_EXECUTE) ? 'x' : '-';
    out[3] = '\0';
}

struct pagezero_info {
    bool found;
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t end;
};

static struct pagezero_info inspect_pagezero(void) {
    struct pagezero_info info = {0};
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)_dyld_get_image_header(0);
    if (!hdr || hdr->magic != MH_MAGIC_64) {
        return info;
    }
    const uint8_t *cursor = (const uint8_t *)(hdr + 1);
    for (uint32_t i = 0; i < hdr->ncmds; ++i) {
        const struct load_command *lc = (const struct load_command *)cursor;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)cursor;
            if (strncmp(seg->segname, "__PAGEZERO", sizeof(seg->segname)) == 0) {
                info.found = true;
                info.vmaddr = seg->vmaddr;
                info.vmsize = seg->vmsize;
                info.end = seg->vmaddr + seg->vmsize;
                break;
            }
        }
        cursor += lc->cmdsize;
    }
    return info;
}

struct vm_region_probe {
    kern_return_t kr;
    uint64_t query_addr;
    uint64_t region_addr;
    uint64_t region_size;
    bool covers_query;
    vm_prot_t protection;
    vm_prot_t max_protection;
    uint32_t share_mode;
    uint32_t user_tag;
    bool is_submap;
};

static struct vm_region_probe query_vm_region(uint64_t addr) {
    struct vm_region_probe res;
    memset(&res, 0, sizeof(res));
    res.query_addr = addr;

    mach_vm_address_t r_addr = (mach_vm_address_t)addr;
    mach_vm_size_t r_size = 0;
    vm_region_submap_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
    natural_t depth = 1;

    res.kr = mach_vm_region_recurse(
        mach_task_self(),
        &r_addr,
        &r_size,
        &depth,
        (vm_region_recurse_info_t)&info,
        &count
    );
    if (res.kr == KERN_SUCCESS) {
        res.region_addr = (uint64_t)r_addr;
        res.region_size = (uint64_t)r_size;
        res.covers_query = (addr >= res.region_addr) && (addr < res.region_addr + res.region_size);
        res.protection = info.protection;
        res.max_protection = info.max_protection;
        res.share_mode = info.share_mode;
        res.user_tag = info.user_tag;
        res.is_submap = info.is_submap != 0;
    }
    return res;
}

static void print_vm_region_json(const struct vm_region_probe *r) {
    char prot_str[4];
    char max_prot_str[4];
    format_prot(r->protection, prot_str);
    format_prot(r->max_protection, max_prot_str);

    printf("{");
    printf("\"kern_return\":%d,", r->kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(r->kr)); printf(",");
    printf("\"query_addr\":\"0x%016" PRIx64 "\",", r->query_addr);
    printf("\"region_addr\":\"0x%016" PRIx64 "\",", r->region_addr);
    printf("\"region_size\":%" PRIu64 ",", r->region_size);
    printf("\"region_size_hex\":\"0x%" PRIx64 "\",", r->region_size);
    printf("\"covers_query\":%s,", r->covers_query ? "true" : "false");
    printf("\"protection\":%d,", (int)r->protection);
    printf("\"protection_str\":\"%s\",", prot_str);
    printf("\"max_protection\":%d,", (int)r->max_protection);
    printf("\"max_protection_str\":\"%s\",", max_prot_str);
    printf("\"share_mode\":%u,", r->share_mode);
    printf("\"user_tag\":%u,", r->user_tag);
    printf("\"is_submap\":%s", r->is_submap ? "true" : "false");
    printf("}");
}

static uint64_t get_task_resident_bytes(void) {
    struct mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    kern_return_t kr = task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count);
    if (kr != KERN_SUCCESS) {
        return 0;
    }
    return (uint64_t)info.resident_size;
}

static size_t get_host_page_size(void) {
    long sc = sysconf(_SC_PAGESIZE);
    return (sc > 0) ? (size_t)sc : (size_t)vm_page_size;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 1 & 1b: page & spawn-4k                                         */
/* -------------------------------------------------------------------------- */

static int cmd_page(void) {
    long sc_pagesize = sysconf(_SC_PAGESIZE);
    int bsd_pagesize = getpagesize();
    uint64_t mach_vm_page_size = (uint64_t)vm_page_size;
    uint64_t mach_kernel_page_size = (uint64_t)vm_kernel_page_size;

    uint64_t hw_pagesize = 0;
    size_t len = sizeof(hw_pagesize);
    bool hw_pagesize_ok = (sysctlbyname("hw.pagesize", &hw_pagesize, &len, NULL, 0) == 0);

    uint64_t hw_pagesize32 = 0;
    len = sizeof(hw_pagesize32);
    bool hw_pagesize32_ok = (sysctlbyname("hw.pagesize32", &hw_pagesize32, &len, NULL, 0) == 0);

    struct pagezero_info pz = inspect_pagezero();

    /* Empirically map 4 KiB and inspect actual allocated region size & subpage mprotect behavior. */
    void *p = mmap(NULL, (size_t)WINDOWS_PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int mmap_err = (p == MAP_FAILED) ? errno : 0;
    struct vm_region_probe region = {0};
    int subpage_mprotect_rc = -1;
    int subpage_mprotect_errno = 0;
    if (p != MAP_FAILED) {
        ((volatile uint8_t *)p)[0] = 0x5A;
        region = query_vm_region((uint64_t)(uintptr_t)p);
        if (region.region_size >= 2 * WINDOWS_PAGE_SIZE) {
            errno = 0;
            subpage_mprotect_rc = mprotect((char *)p + WINDOWS_PAGE_SIZE, (size_t)WINDOWS_PAGE_SIZE, PROT_READ);
            subpage_mprotect_errno = (subpage_mprotect_rc != 0) ? errno : 0;
        }
        munmap(p, (size_t)WINDOWS_PAGE_SIZE);
    }

    bool consistent = (sc_pagesize > 0) &&
                      ((uint64_t)sc_pagesize == (uint64_t)bsd_pagesize) &&
                      ((uint64_t)sc_pagesize == mach_vm_page_size) &&
                      ((uint64_t)sc_pagesize == mach_kernel_page_size) &&
                      (!hw_pagesize_ok || (uint64_t)sc_pagesize == hw_pagesize) &&
                      (((uint64_t)sc_pagesize & ((uint64_t)sc_pagesize - 1)) == 0) &&
                      ((uint64_t)sc_pagesize >= WINDOWS_PAGE_SIZE) &&
                      (p != MAP_FAILED) &&
                      (region.kr == KERN_SUCCESS) &&
                      (region.region_size >= (uint64_t)sc_pagesize);

    uint64_t host_ps = consistent ? (uint64_t)sc_pagesize : (uint64_t)vm_page_size;
    uint64_t subpages = host_ps / WINDOWS_PAGE_SIZE;
    bool mismatch_with_windows = (host_ps != WINDOWS_PAGE_SIZE);
    bool subpage_hw_prot_unsupported = mismatch_with_windows && (subpage_mprotect_rc != 0);

    printf("{");
    printf("\"check\":\"page\",");
    printf("\"status\":\"%s\",", consistent ? "passed" : "failed");
    printf("\"classification\":\"%s\",", consistent ? "supported" : "assertion_failed");
    printf("\"sysconf_pagesize\":%ld,", sc_pagesize);
    printf("\"getpagesize\":%d,", bsd_pagesize);
    printf("\"vm_page_size\":%" PRIu64 ",", mach_vm_page_size);
    printf("\"vm_kernel_page_size\":%" PRIu64 ",", mach_kernel_page_size);
    printf("\"hw_pagesize_ok\":%s,", hw_pagesize_ok ? "true" : "false");
    printf("\"hw_pagesize\":%" PRIu64 ",", hw_pagesize);
    printf("\"hw_pagesize32_ok\":%s,", hw_pagesize32_ok ? "true" : "false");
    printf("\"hw_pagesize32\":%" PRIu64 ",", hw_pagesize32);
    printf("\"windows_page_size\":%" PRIu64 ",", WINDOWS_PAGE_SIZE);
    printf("\"windows_allocation_granularity\":%" PRIu64 ",", WINDOWS_ALLOC_GRANULARITY);
    printf("\"subpages_per_host_page\":%" PRIu64 ",", subpages);
    printf("\"host_page_differs_from_windows_4k\":%s,", mismatch_with_windows ? "true" : "false");
    printf("\"mmap_4k_errno\":%d,", mmap_err);
    printf("\"mmap_4k_actual_region\":"); print_vm_region_json(&region); printf(",");
    printf("\"subpage_4k_mprotect_rc\":%d,", subpage_mprotect_rc);
    printf("\"subpage_4k_mprotect_errno\":%d,", subpage_mprotect_errno);
    printf("\"subpage_4k_mprotect_errno_name\":"); print_json_string(strerror(subpage_mprotect_errno)); printf(",");
    printf("\"subpage_hw_prot_unsupported\":%s,", subpage_hw_prot_unsupported ? "true" : "false");
    printf("\"pagezero\":{");
    printf("\"found\":%s,", pz.found ? "true" : "false");
    printf("\"vmaddr\":\"0x%016" PRIx64 "\",", pz.vmaddr);
    printf("\"vmsize\":\"0x%016" PRIx64 "\",", pz.vmsize);
    printf("\"end\":\"0x%016" PRIx64 "\"", pz.end);
    printf("}");
    printf("}\n");

    return consistent ? 0 : 1;
}

static int cmd_print_pagesize_only(void) {
    printf("%ld\n", sysconf(_SC_PAGESIZE));
    return 0;
}

static int cmd_spawn_4k(const char *self_path) {
    spawn_4k_fn set_4k = (spawn_4k_fn)dlsym(RTLD_DEFAULT, "posix_spawnattr_set_4k_page_size_np");
    if (!set_4k) {
        printf("{\"check\":\"page_4k_spawn\",\"status\":\"blocked\",\"classification\":\"missing_capability\","
               "\"symbol_present\":false,\"reason\":\"posix_spawnattr_set_4k_page_size_np_absent\"}\n");
        return 2;
    }

    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) {
        printf("{\"check\":\"page_4k_spawn\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"reason\":\"pipe_failed\",\"errno\":%d}\n", errno);
        return 1;
    }

    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);

    int set_rc = set_4k(&attr);
    int spawn_rc = -1;
    pid_t pid = -1;
    int wait_status = 0;
    bool waited = false;
    char child_out[128] = {0};

    if (set_rc == 0) {
        char *child_argv[3] = {(char *)self_path, (char *)"print-pagesize", NULL};
        spawn_rc = posix_spawn(&pid, self_path, &fa, &attr, child_argv, environ);
        close(pipefd[1]);
        pipefd[1] = -1;
        if (spawn_rc == 0 && pid > 0) {
            ssize_t n = read(pipefd[0], child_out, sizeof(child_out) - 1);
            if (n > 0) {
                child_out[n] = '\0';
                while (n > 0 && (child_out[n - 1] == '\n' || child_out[n - 1] == '\r')) {
                    child_out[--n] = '\0';
                }
            }
            if (waitpid(pid, &wait_status, 0) == pid) {
                waited = true;
            }
        }
    } else {
        close(pipefd[1]);
    }
    close(pipefd[0]);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);

    long child_ps = (child_out[0] != '\0') ? strtol(child_out, NULL, 10) : 0;
    bool child_exited = waited && WIFEXITED(wait_status);
    int child_exit_code = child_exited ? WEXITSTATUS(wait_status) : -1;
    bool child_signaled = waited && WIFSIGNALED(wait_status);
    int child_term_sig = child_signaled ? WTERMSIG(wait_status) : 0;

    const char *status = "blocked";
    const char *classification = "missing_capability";
    const char *diagnosis = "4k_page_mode_unavailable_under_adhoc";

    if (set_rc == 0 && spawn_rc == 0 && child_exited && child_exit_code == 0 && child_ps == 4096) {
        status = "passed";
        classification = "supported";
        diagnosis = "4k_page_mode_active";
    } else if (set_rc != 0) {
        diagnosis = "set_4k_page_size_attr_rejected";
    } else if (spawn_rc != 0) {
        diagnosis = "posix_spawn_4k_rejected_by_kernel";
    } else if (child_signaled) {
        diagnosis = "posix_spawn_4k_child_killed_by_kernel";
    } else if (child_exited && child_exit_code == 0 && child_ps != 4096) {
        diagnosis = "posix_spawn_4k_ignored_remained_host_pagesize";
    } else {
        status = "failed";
        classification = "assertion_failed";
        diagnosis = "unexpected_4k_spawn_state";
    }

    printf("{");
    printf("\"check\":\"page_4k_spawn\",");
    printf("\"status\":\"%s\",", status);
    printf("\"classification\":\"%s\",", classification);
    printf("\"diagnosis\":\"%s\",", diagnosis);
    printf("\"symbol_present\":true,");
    printf("\"set_attr_rc\":%d,", set_rc);
    printf("\"posix_spawn_rc\":%d,", spawn_rc);
    printf("\"posix_spawn_err_name\":"); print_json_string(spawn_rc > 0 ? strerror(spawn_rc) : ""); printf(",");
    printf("\"child_exited\":%s,", child_exited ? "true" : "false");
    printf("\"child_exit_code\":%d,", child_exit_code);
    printf("\"child_signaled\":%s,", child_signaled ? "true" : "false");
    printf("\"child_term_signal\":%d,", child_term_sig);
    printf("\"child_reported_pagesize\":%ld", child_ps);
    printf("}\n");

    if (strcmp(status, "passed") == 0) return 0;
    if (strcmp(status, "blocked") == 0) return 2;
    return 1;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 2: low-k                                                        */
/* -------------------------------------------------------------------------- */

static int cmd_low_k(void) {
    size_t ps = get_host_page_size();
    struct pagezero_info pz = inspect_pagezero();
    bool k_in_pagezero = pz.found && (KUSER_SHARED_DATA_GUEST_ADDR >= pz.vmaddr) &&
                         (KUSER_SHARED_DATA_GUEST_ADDR + ps <= pz.end);

    struct vm_region_probe region_zero = query_vm_region(0);
    struct vm_region_probe region_k = query_vm_region(KUSER_SHARED_DATA_GUEST_ADDR);

    /* Primitive 1: mach_vm_map with VM_FLAGS_FIXED (strictly non-overwriting). */
    mach_vm_address_t map_addr = KUSER_SHARED_DATA_GUEST_ADDR;
    kern_return_t map_kr = mach_vm_map(
        mach_task_self(),
        &map_addr,
        (mach_vm_size_t)ps,
        0,
        VM_FLAGS_FIXED,
        MEMORY_OBJECT_NULL,
        0,
        FALSE,
        VM_PROT_NONE,
        VM_PROT_ALL,
        VM_INHERIT_COPY
    );
    bool map_exact = (map_kr == KERN_SUCCESS && map_addr == KUSER_SHARED_DATA_GUEST_ADDR);
    bool map_commit_ok = false;
    if (map_kr == KERN_SUCCESS) {
        if (map_exact) {
            kern_return_t pkr = mach_vm_protect(
                mach_task_self(), map_addr, (mach_vm_size_t)ps, FALSE, VM_PROT_READ | VM_PROT_WRITE
            );
            if (pkr == KERN_SUCCESS) {
                volatile uint64_t *slot = (volatile uint64_t *)(uintptr_t)map_addr;
                *slot = 0x554D455348554B31ULL;
                map_commit_ok = (*slot == 0x554D455348554B31ULL);
            }
        }
        mach_vm_deallocate(mach_task_self(), map_addr, (mach_vm_size_t)ps);
    }

    /* Primitive 2: mach_vm_allocate with VM_FLAGS_FIXED (strictly non-overwriting). */
    mach_vm_address_t alloc_addr = KUSER_SHARED_DATA_GUEST_ADDR;
    kern_return_t alloc_kr = mach_vm_allocate(
        mach_task_self(), &alloc_addr, (mach_vm_size_t)ps, VM_FLAGS_FIXED
    );
    bool alloc_exact = (alloc_kr == KERN_SUCCESS && alloc_addr == KUSER_SHARED_DATA_GUEST_ADDR);
    if (alloc_kr == KERN_SUCCESS) {
        mach_vm_deallocate(mach_task_self(), alloc_addr, (mach_vm_size_t)ps);
    }

    /* Primitive 3: mmap hint WITHOUT MAP_FIXED (strictly non-overwriting). */
    errno = 0;
    void *hint_ptr = mmap((void *)(uintptr_t)KUSER_SHARED_DATA_GUEST_ADDR, ps,
                          PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int hint_errno = (hint_ptr == MAP_FAILED) ? errno : 0;
    uint64_t hint_result = (hint_ptr == MAP_FAILED) ? 0 : (uint64_t)(uintptr_t)hint_ptr;
    bool hint_exact = (hint_ptr != MAP_FAILED && hint_result == KUSER_SHARED_DATA_GUEST_ADDR);
    bool hint_relocated = (hint_ptr != MAP_FAILED && hint_result != KUSER_SHARED_DATA_GUEST_ADDR);
    if (hint_ptr != MAP_FAILED) {
        munmap(hint_ptr, ps);
    }

    bool reserved_ok = map_exact && alloc_exact;
    const char *status = "blocked";
    const char *classification = "missing_capability";
    const char *diagnosis = "unknown_low_va_rejection";

    if (reserved_ok) {
        status = "passed";
        classification = "supported";
        diagnosis = "low_k_reservable";
    } else if (k_in_pagezero ||
               (region_k.kr == KERN_SUCCESS && region_k.covers_query &&
                region_k.protection == VM_PROT_NONE && region_k.max_protection == VM_PROT_NONE) ||
               map_kr == KERN_INVALID_ADDRESS || alloc_kr == KERN_INVALID_ADDRESS) {
        status = "blocked";
        classification = "missing_capability";
        diagnosis = k_in_pagezero ? "platform_reserved_pagezero_low_va" : "platform_reserved_low_va";
    } else if (region_k.kr == KERN_SUCCESS && region_k.covers_query && region_k.max_protection != VM_PROT_NONE) {
        status = "blocked";
        classification = "missing_capability";
        diagnosis = "occupied_by_existing_mapping";
    } else {
        status = "failed";
        classification = "assertion_failed";
        diagnosis = "inconsistent_low_k_result";
    }

    printf("{");
    printf("\"check\":\"low_k_reserve\",");
    printf("\"status\":\"%s\",", status);
    printf("\"classification\":\"%s\",", classification);
    printf("\"diagnosis\":\"%s\",", diagnosis);
    printf("\"target_k\":\"0x%016" PRIx64 "\",", KUSER_SHARED_DATA_GUEST_ADDR);
    printf("\"request_size\":%zu,", ps);
    printf("\"k_inside_pagezero\":%s,", k_in_pagezero ? "true" : "false");
    printf("\"pagezero\":{");
    printf("\"found\":%s,", pz.found ? "true" : "false");
    printf("\"vmaddr\":\"0x%016" PRIx64 "\",", pz.vmaddr);
    printf("\"vmsize\":\"0x%016" PRIx64 "\",", pz.vmsize);
    printf("\"end\":\"0x%016" PRIx64 "\"", pz.end);
    printf("},");
    printf("\"region_at_zero\":"); print_vm_region_json(&region_zero); printf(",");
    printf("\"region_at_k\":"); print_vm_region_json(&region_k); printf(",");
    printf("\"mach_vm_map_fixed\":{");
    printf("\"kern_return\":%d,", map_kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(map_kr)); printf(",");
    printf("\"exact_addr\":%s,", map_exact ? "true" : "false");
    printf("\"commit_rw_ok\":%s", map_commit_ok ? "true" : "false");
    printf("},");
    printf("\"mach_vm_allocate_fixed\":{");
    printf("\"kern_return\":%d,", alloc_kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(alloc_kr)); printf(",");
    printf("\"exact_addr\":%s", alloc_exact ? "true" : "false");
    printf("},");
    printf("\"mmap_hint_no_fixed\":{");
    printf("\"succeeded\":%s,", (hint_ptr != MAP_FAILED) ? "true" : "false");
    printf("\"exact_addr\":%s,", hint_exact ? "true" : "false");
    printf("\"relocated\":%s,", hint_relocated ? "true" : "false");
    printf("\"returned_addr\":\"0x%016" PRIx64 "\",", hint_result);
    printf("\"errno\":%d,", hint_errno);
    printf("\"errno_name\":"); print_json_string(strerror(hint_errno));
    printf("}");
    printf("}\n");

    if (strcmp(status, "passed") == 0) return 0;
    if (strcmp(status, "blocked") == 0) return 2;
    return 1;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 3: conflict                                                     */
/* -------------------------------------------------------------------------- */

static int cmd_conflict(void) {
    size_t ps = get_host_page_size();
    struct pagezero_info pz = inspect_pagezero();

    void *existing = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (existing == MAP_FAILED) {
        printf("{\"check\":\"conflict_control\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"error\":\"mmap setup failed\",\"errno\":%d}\n", errno);
        return 1;
    }

    uint64_t addr_c = (uint64_t)(uintptr_t)existing;
    size_t words = ps / sizeof(uint64_t);
    uint64_t *buf = (uint64_t *)existing;
    for (size_t i = 0; i < words; ++i) {
        buf[i] = 0xDEADBEEFCAFEBABEULL ^ ((uint64_t)i * 0x9E3779B97F4A7C15ULL);
    }

    struct vm_region_probe region_c = query_vm_region(addr_c);

    /* Run the exact same 3 non-overwriting reservation primitives against C. */
    mach_vm_address_t map_addr = addr_c;
    kern_return_t map_kr = mach_vm_map(
        mach_task_self(),
        &map_addr,
        (mach_vm_size_t)ps,
        0,
        VM_FLAGS_FIXED,
        MEMORY_OBJECT_NULL,
        0,
        FALSE,
        VM_PROT_NONE,
        VM_PROT_ALL,
        VM_INHERIT_COPY
    );
    if (map_kr == KERN_SUCCESS && map_addr != addr_c) {
        mach_vm_deallocate(mach_task_self(), map_addr, (mach_vm_size_t)ps);
    }

    mach_vm_address_t alloc_addr = addr_c;
    kern_return_t alloc_kr = mach_vm_allocate(
        mach_task_self(), &alloc_addr, (mach_vm_size_t)ps, VM_FLAGS_FIXED
    );
    if (alloc_kr == KERN_SUCCESS && alloc_addr != addr_c) {
        mach_vm_deallocate(mach_task_self(), alloc_addr, (mach_vm_size_t)ps);
    }

    errno = 0;
    void *hint_ptr = mmap((void *)(uintptr_t)addr_c, ps, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int hint_errno = (hint_ptr == MAP_FAILED) ? errno : 0;
    uint64_t hint_result = (hint_ptr == MAP_FAILED) ? 0 : (uint64_t)(uintptr_t)hint_ptr;
    bool hint_relocated = (hint_ptr != MAP_FAILED && hint_result != addr_c);
    if (hint_ptr != MAP_FAILED) {
        munmap(hint_ptr, ps);
    }

    /* Verify sentinel data in C was NOT overwritten. */
    bool sentinel_intact = true;
    for (size_t i = 0; i < words; ++i) {
        uint64_t expected = 0xDEADBEEFCAFEBABEULL ^ ((uint64_t)i * 0x9E3779B97F4A7C15ULL);
        if (buf[i] != expected) {
            sentinel_intact = false;
            break;
        }
    }

    /* Unmap C and prove the exact same non-overwriting primitive now succeeds at C. */
    int unmap_rc = munmap(existing, ps);
    mach_vm_address_t retry_addr = addr_c;
    kern_return_t retry_kr = mach_vm_map(
        mach_task_self(),
        &retry_addr,
        (mach_vm_size_t)ps,
        0,
        VM_FLAGS_FIXED,
        MEMORY_OBJECT_NULL,
        0,
        FALSE,
        VM_PROT_NONE,
        VM_PROT_ALL,
        VM_INHERIT_COPY
    );
    bool retry_exact = (retry_kr == KERN_SUCCESS && retry_addr == addr_c);
    if (retry_kr == KERN_SUCCESS) {
        mach_vm_deallocate(mach_task_self(), retry_addr, (mach_vm_size_t)ps);
    }

    bool above_pagezero = (!pz.found) || (addr_c >= pz.end);
    bool region_is_user_rw = (region_c.kr == KERN_SUCCESS) && region_c.covers_query &&
                             ((region_c.protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE)) &&
                             ((region_c.max_protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE));
    bool conflict_detected = (map_kr == KERN_NO_SPACE) && (alloc_kr == KERN_NO_SPACE) &&
                             (hint_ptr == MAP_FAILED || hint_relocated);
    bool passed = above_pagezero && region_is_user_rw && conflict_detected &&
                  sentinel_intact && (unmap_rc == 0) && retry_exact;

    printf("{");
    printf("\"check\":\"conflict_control\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"control_addr\":\"0x%016" PRIx64 "\",", addr_c);
    printf("\"above_pagezero\":%s,", above_pagezero ? "true" : "false");
    printf("\"region_is_user_rw\":%s,", region_is_user_rw ? "true" : "false");
    printf("\"region_at_control\":"); print_vm_region_json(&region_c); printf(",");
    printf("\"mach_vm_map_fixed_on_occupied\":{");
    printf("\"kern_return\":%d,", map_kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(map_kr));
    printf("},");
    printf("\"mach_vm_allocate_fixed_on_occupied\":{");
    printf("\"kern_return\":%d,", alloc_kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(alloc_kr));
    printf("},");
    printf("\"mmap_hint_on_occupied\":{");
    printf("\"succeeded\":%s,", (hint_ptr != MAP_FAILED) ? "true" : "false");
    printf("\"relocated\":%s,", hint_relocated ? "true" : "false");
    printf("\"returned_addr\":\"0x%016" PRIx64 "\",", hint_result);
    printf("\"errno\":%d", hint_errno);
    printf("},");
    printf("\"sentinel_intact_after_conflict\":%s,", sentinel_intact ? "true" : "false");
    printf("\"munmap_rc\":%d,", unmap_rc);
    printf("\"mach_vm_map_fixed_after_unmap\":{");
    printf("\"kern_return\":%d,", retry_kr);
    printf("\"kern_return_name\":"); print_json_string(kern_return_name(retry_kr)); printf(",");
    printf("\"exact_addr\":%s", retry_exact ? "true" : "false");
    printf("}");
    printf("}\n");

    return passed ? 0 : 1;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 4 & 4b: high-window-shared & shared-ro-write                    */
/* -------------------------------------------------------------------------- */

struct shared_time_page {
    uint64_t magic;
    _Atomic uint64_t seq;
    _Atomic uint64_t tick_count;
    _Atomic uint64_t monotonic_ns;
    _Atomic uint64_t generation;
};

static const uint64_t SHARED_PAGE_MAGIC = 0x554D455348555344ULL; /* "UMESHUSD" */

struct window_reserve_result {
    bool ok;
    uint64_t base;
    const char *method;
    kern_return_t anywhere_kr;
    kern_return_t fallback_kr;
};

static struct window_reserve_result reserve_4gib_high_window(void) {
    struct window_reserve_result res;
    memset(&res, 0, sizeof(res));
    res.method = "none";

    /* Method 1: mach_vm_map with VM_FLAGS_ANYWHERE and 4 GiB alignment mask. */
    mach_vm_address_t addr = 0;
    res.anywhere_kr = mach_vm_map(
        mach_task_self(),
        &addr,
        (mach_vm_size_t)WINDOW_4GIB_SIZE,
        (mach_vm_offset_t)WINDOW_4GIB_MASK,
        VM_FLAGS_ANYWHERE,
        MEMORY_OBJECT_NULL,
        0,
        FALSE,
        VM_PROT_NONE,
        VM_PROT_ALL,
        VM_INHERIT_NONE
    );
    if (res.anywhere_kr == KERN_SUCCESS &&
        addr >= WINDOW_4GIB_SIZE &&
        ((addr & WINDOW_4GIB_MASK) == 0)) {
        res.ok = true;
        res.base = (uint64_t)addr;
        res.method = "mach_vm_map_anywhere_aligned_4gib";
        return res;
    }
    if (res.anywhere_kr == KERN_SUCCESS) {
        mach_vm_deallocate(mach_task_self(), addr, (mach_vm_size_t)WINDOW_4GIB_SIZE);
    }

    /* Method 2: scan 4 GiB-aligned high candidate bases with non-overwriting VM_FLAGS_FIXED. */
    for (uint64_t cand = 0x0000001000000000ULL; cand <= 0x0000006000000000ULL; cand += 0x0000000400000000ULL) {
        mach_vm_address_t try_addr = (mach_vm_address_t)cand;
        kern_return_t kr = mach_vm_map(
            mach_task_self(),
            &try_addr,
            (mach_vm_size_t)WINDOW_4GIB_SIZE,
            0,
            VM_FLAGS_FIXED,
            MEMORY_OBJECT_NULL,
            0,
            FALSE,
            VM_PROT_NONE,
            VM_PROT_ALL,
            VM_INHERIT_NONE
        );
        res.fallback_kr = kr;
        if (kr == KERN_SUCCESS && try_addr == cand) {
            res.ok = true;
            res.base = cand;
            res.method = "mach_vm_map_fixed_high_scan";
            return res;
        }
        if (kr == KERN_SUCCESS) {
            mach_vm_deallocate(mach_task_self(), try_addr, (mach_vm_size_t)WINDOW_4GIB_SIZE);
        }
    }

    return res;
}

struct shared_section_setup {
    bool ok;
    int err;
    const char *stage;
    struct window_reserve_result win;
    int rw_fd;
    int ro_fd;
    void *view_w;
    void *view_s;
    void *view_bk;
    size_t ps;
    uint64_t rss_before;
    uint64_t rss_after_window;
};

static void teardown_shared_section(struct shared_section_setup *s) {
    if (s->view_w && s->view_w != MAP_FAILED) munmap(s->view_w, s->ps);
    if (s->view_s && s->view_s != MAP_FAILED) munmap(s->view_s, s->ps);
    if (s->win.ok) {
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)s->win.base, (mach_vm_size_t)WINDOW_4GIB_SIZE);
    }
    if (s->ro_fd >= 0) close(s->ro_fd);
    if (s->rw_fd >= 0) close(s->rw_fd);
}

static struct shared_section_setup setup_shared_section(const char *work_dir) {
    struct shared_section_setup s;
    memset(&s, 0, sizeof(s));
    s.rw_fd = -1;
    s.ro_fd = -1;
    s.ps = get_host_page_size();

    s.rss_before = get_task_resident_bytes();
    s.win = reserve_4gib_high_window();
    s.rss_after_window = get_task_resident_bytes();
    if (!s.win.ok) {
        s.stage = "reserve_4gib_window";
        return s;
    }

    /* Create single backing file for the shared section (same mechanism as wineserver USD). */
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/guest-apple-shared-XXXXXX", work_dir);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        s.stage = "format_tmp_path";
        s.err = ENAMETOOLONG;
        return s;
    }

    s.rw_fd = mkstemp(path);
    if (s.rw_fd < 0) {
        s.stage = "mkstemp";
        s.err = errno;
        return s;
    }
    if (ftruncate(s.rw_fd, (off_t)s.ps) != 0) {
        s.stage = "ftruncate";
        s.err = errno;
        unlink(path);
        return s;
    }
    /* Open a separate O_RDONLY descriptor to the same inode before unlinking. */
    s.ro_fd = open(path, O_RDONLY);
    int open_err = errno;
    unlink(path);
    if (s.ro_fd < 0) {
        s.stage = "open_ro_fd";
        s.err = open_err;
        return s;
    }

    /* Writable updater view W (outside the 4 GiB window). */
    s.view_w = mmap(NULL, s.ps, PROT_READ | PROT_WRITE, MAP_SHARED, s.rw_fd, 0);
    if (s.view_w == MAP_FAILED) {
        s.stage = "mmap_writer_view";
        s.err = errno;
        return s;
    }

    /* Independent native read-only view S (outside the 4 GiB window). */
    mach_vm_address_t s_slot = 0;
    kern_return_t s_kr = mach_vm_map(
        mach_task_self(), &s_slot, (mach_vm_size_t)s.ps, 0, VM_FLAGS_ANYWHERE,
        MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE, VM_PROT_ALL, VM_INHERIT_NONE
    );
    if (s_kr != KERN_SUCCESS) {
        s.stage = "reserve_native_s_slot";
        s.err = (int)s_kr;
        return s;
    }
    s.view_s = mmap((void *)(uintptr_t)s_slot, s.ps, PROT_READ, MAP_SHARED | MAP_FIXED, s.ro_fd, 0);
    if (s.view_s == MAP_FAILED || (uint64_t)(uintptr_t)s.view_s != (uint64_t)s_slot) {
        s.stage = "mmap_native_ro_view_s";
        s.err = errno;
        mach_vm_deallocate(mach_task_self(), s_slot, (mach_vm_size_t)s.ps);
        return s;
    }

    /* Window read-only view B + K (inside our reserved 4 GiB window [B, B + 4 GiB)). */
    uint64_t bk_addr = s.win.base + KUSER_SHARED_DATA_GUEST_ADDR;
    s.view_bk = mmap((void *)(uintptr_t)bk_addr, s.ps, PROT_READ, MAP_SHARED | MAP_FIXED, s.ro_fd, 0);
    if (s.view_bk == MAP_FAILED || (uint64_t)(uintptr_t)s.view_bk != bk_addr) {
        s.stage = "mmap_window_ro_view_bk";
        s.err = errno;
        return s;
    }

    s.ok = true;
    s.stage = "ok";
    return s;
}

struct updater_args {
    struct shared_time_page *writer;
    _Atomic bool stop;
    uint64_t updates_written;
};

static void *shared_time_updater_thread(void *arg) {
    struct updater_args *ua = (struct updater_args *)arg;
    uint64_t tick = atomic_load_explicit(&ua->writer->tick_count, memory_order_relaxed);
    while (!atomic_load_explicit(&ua->stop, memory_order_acquire)) {
        tick += 1;
        uint64_t now_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        atomic_store_explicit(&ua->writer->monotonic_ns, now_ns, memory_order_relaxed);
        atomic_store_explicit(&ua->writer->tick_count, tick, memory_order_release);
        ua->updates_written += 1;
        usleep(1000);
    }
    return NULL;
}

static int cmd_high_window_shared(const char *work_dir) {
    struct shared_section_setup s = setup_shared_section(work_dir);
    if (!s.ok) {
        printf("{");
        printf("\"check\":\"high_window_shared\",");
        printf("\"status\":\"failed\",");
        printf("\"classification\":\"assertion_failed\",");
        printf("\"failed_stage\":"); print_json_string(s.stage); printf(",");
        printf("\"error_code\":%d,", s.err);
        printf("\"window_anywhere_kr\":%d,", s.win.anywhere_kr);
        printf("\"window_fallback_kr\":%d", s.win.fallback_kr);
        printf("}\n");
        teardown_shared_section(&s);
        return 1;
    }

    uint64_t b = s.win.base;
    uint64_t w_addr = (uint64_t)(uintptr_t)s.view_w;
    uint64_t s_addr = (uint64_t)(uintptr_t)s.view_s;
    uint64_t bk_addr = (uint64_t)(uintptr_t)s.view_bk;

    bool b_aligned_4gib = ((b & WINDOW_4GIB_MASK) == 0) && (b >= WINDOW_4GIB_SIZE);
    bool s_outside_window = (s_addr < b) || (s_addr >= b + WINDOW_4GIB_SIZE);
    bool w_outside_window = (w_addr < b) || (w_addr >= b + WINDOW_4GIB_SIZE);
    bool bk_inside_window = (bk_addr == b + KUSER_SHARED_DATA_GUEST_ADDR) &&
                            (bk_addr >= b) && (bk_addr + s.ps <= b + WINDOW_4GIB_SIZE);
    bool views_distinct = (s_addr != bk_addr) && (s_addr != w_addr) && (bk_addr != w_addr);

    int64_t rss_delta = (s.rss_after_window >= s.rss_before)
                            ? (int64_t)(s.rss_after_window - s.rss_before)
                            : -(int64_t)(s.rss_before - s.rss_after_window);
    bool virtual_reserve_lightweight = (rss_delta < (int64_t)(64ULL * 1024ULL * 1024ULL));

    /* On-demand commit test inside the 4 GiB window at B + 0x00400000 (classic x86 image base). */
    uint64_t img_addr = b + GUEST_IMAGE_PROBE_OFFSET;
    kern_return_t img_prot_kr = mach_vm_protect(
        mach_task_self(), (mach_vm_address_t)img_addr, (mach_vm_size_t)s.ps, FALSE, VM_PROT_READ | VM_PROT_WRITE
    );
    bool img_commit_ok = false;
    if (img_prot_kr == KERN_SUCCESS) {
        volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)img_addr;
        *p = 0x00400000DEADBEEFULL;
        img_commit_ok = (*p == 0x00400000DEADBEEFULL);
    }
    struct vm_region_probe img_prev = query_vm_region(img_addr - s.ps);
    struct vm_region_probe img_next = query_vm_region(img_addr + s.ps);
    bool img_neighbors_none = (img_prev.kr == KERN_SUCCESS && img_prev.covers_query && img_prev.protection == VM_PROT_NONE) &&
                              (img_next.kr == KERN_SUCCESS && img_next.covers_query && img_next.protection == VM_PROT_NONE);

    /* Inspect protections of S, B+K, and guard pages adjacent to B+K. */
    struct vm_region_probe reg_s = query_vm_region(s_addr);
    struct vm_region_probe reg_bk = query_vm_region(bk_addr);
    struct vm_region_probe reg_bk_prev = query_vm_region(bk_addr - s.ps);
    struct vm_region_probe reg_bk_next = query_vm_region(bk_addr + s.ps);

    bool s_ro_prot = (reg_s.kr == KERN_SUCCESS) && reg_s.covers_query &&
                     (reg_s.protection == VM_PROT_READ) &&
                     ((reg_s.max_protection & VM_PROT_WRITE) == 0);
    bool bk_ro_prot = (reg_bk.kr == KERN_SUCCESS) && reg_bk.covers_query &&
                      (reg_bk.protection == VM_PROT_READ) &&
                      ((reg_bk.max_protection & VM_PROT_WRITE) == 0);
    bool bk_neighbors_isolated = (reg_bk_prev.kr == KERN_SUCCESS && reg_bk_prev.covers_query && reg_bk_prev.protection == VM_PROT_NONE) &&
                                 (reg_bk_next.kr == KERN_SUCCESS && reg_bk_next.covers_query && reg_bk_next.protection == VM_PROT_NONE);

    /* Non-faulting check: mprotect(PROT_READ|PROT_WRITE) on O_RDONLY views must be rejected (EACCES). */
    errno = 0;
    int mprot_s_rc = mprotect(s.view_s, s.ps, PROT_READ | PROT_WRITE);
    int mprot_s_errno = (mprot_s_rc != 0) ? errno : 0;
    errno = 0;
    int mprot_bk_rc = mprotect(s.view_bk, s.ps, PROT_READ | PROT_WRITE);
    int mprot_bk_errno = (mprot_bk_rc != 0) ? errno : 0;
    bool upgrade_to_rw_denied = (mprot_s_rc != 0 && mprot_s_errno == EACCES) &&
                                (mprot_bk_rc != 0 && mprot_bk_errno == EACCES);

    /* Lockstep zero-copy coherence test across W -> S and W -> B+K. */
    struct shared_time_page *w_page = (struct shared_time_page *)s.view_w;
    const struct shared_time_page *s_page = (const struct shared_time_page *)s.view_s;
    const struct shared_time_page *bk_page = (const struct shared_time_page *)s.view_bk;

    w_page->magic = SHARED_PAGE_MAGIC;
    atomic_store_explicit(&w_page->generation, 1, memory_order_release);

    uint64_t lockstep_mismatches = 0;
    for (uint64_t i = 1; i <= 32; ++i) {
        uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        atomic_store_explicit(&w_page->monotonic_ns, ns, memory_order_relaxed);
        atomic_store_explicit(&w_page->tick_count, i, memory_order_relaxed);
        atomic_store_explicit(&w_page->seq, i, memory_order_release);

        uint64_t s_seq = atomic_load_explicit(&s_page->seq, memory_order_acquire);
        uint64_t bk_seq = atomic_load_explicit(&bk_page->seq, memory_order_acquire);
        uint64_t s_ns = atomic_load_explicit(&s_page->monotonic_ns, memory_order_relaxed);
        uint64_t bk_ns = atomic_load_explicit(&bk_page->monotonic_ns, memory_order_relaxed);
        if (s_page->magic != SHARED_PAGE_MAGIC || bk_page->magic != SHARED_PAGE_MAGIC ||
            s_seq != i || bk_seq != i || s_ns != ns || bk_ns != ns) {
            lockstep_mismatches += 1;
        }
    }

    /* Live concurrent time-advancement test via background updater thread. */
    struct updater_args ua;
    ua.writer = w_page;
    atomic_init(&ua.stop, false);
    ua.updates_written = 0;

    pthread_t th;
    int th_rc = pthread_create(&th, NULL, shared_time_updater_thread, &ua);
    uint64_t first_s_tick = 0, last_s_tick = 0;
    uint64_t first_bk_tick = 0, last_bk_tick = 0;
    uint64_t first_s_ns = 0, last_s_ns = 0;
    uint64_t first_bk_ns = 0, last_bk_ns = 0;
    bool monotonic_ok = true;
    uint64_t live_samples = 0;

    if (th_rc == 0) {
        for (int sample = 0; sample < 16; ++sample) {
            uint64_t st = atomic_load_explicit(&s_page->tick_count, memory_order_acquire);
            uint64_t sns = atomic_load_explicit(&s_page->monotonic_ns, memory_order_relaxed);
            uint64_t bkt = atomic_load_explicit(&bk_page->tick_count, memory_order_acquire);
            uint64_t bkns = atomic_load_explicit(&bk_page->monotonic_ns, memory_order_relaxed);
            if (sample == 0) {
                first_s_tick = st; first_s_ns = sns;
                first_bk_tick = bkt; first_bk_ns = bkns;
            } else {
                if (st < last_s_tick || bkt < last_bk_tick || sns < last_s_ns || bkns < last_bk_ns) {
                    monotonic_ok = false;
                }
            }
            last_s_tick = st; last_s_ns = sns;
            last_bk_tick = bkt; last_bk_ns = bkns;
            live_samples += 1;
            usleep(2500);
        }
        atomic_store_explicit(&ua.stop, true, memory_order_release);
        pthread_join(th, NULL);
    }

    uint64_t final_w_tick = atomic_load_explicit(&w_page->tick_count, memory_order_acquire);
    uint64_t final_s_tick = atomic_load_explicit(&s_page->tick_count, memory_order_acquire);
    uint64_t final_bk_tick = atomic_load_explicit(&bk_page->tick_count, memory_order_acquire);
    uint64_t final_w_ns = atomic_load_explicit(&w_page->monotonic_ns, memory_order_relaxed);
    uint64_t final_s_ns = atomic_load_explicit(&s_page->monotonic_ns, memory_order_relaxed);
    uint64_t final_bk_ns = atomic_load_explicit(&bk_page->monotonic_ns, memory_order_relaxed);

    bool time_advanced = (th_rc == 0) &&
                         (last_s_tick > first_s_tick) &&
                         (last_bk_tick > first_bk_tick) &&
                         (last_s_ns > first_s_ns) &&
                         (last_bk_ns > first_bk_ns) &&
                         (final_s_tick == final_w_tick) &&
                         (final_bk_tick == final_w_tick) &&
                         (final_s_ns == final_w_ns) &&
                         (final_bk_ns == final_w_ns);

    bool passed = b_aligned_4gib && s_outside_window && w_outside_window &&
                  bk_inside_window && views_distinct && virtual_reserve_lightweight &&
                  img_commit_ok && img_neighbors_none &&
                  s_ro_prot && bk_ro_prot && bk_neighbors_isolated &&
                  upgrade_to_rw_denied && (lockstep_mismatches == 0) &&
                  monotonic_ok && time_advanced;

    printf("{");
    printf("\"check\":\"high_window_shared\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"window\":{");
    printf("\"method\":"); print_json_string(s.win.method); printf(",");
    printf("\"base\":\"0x%016" PRIx64 "\",", b);
    printf("\"size\":%" PRIu64 ",", WINDOW_4GIB_SIZE);
    printf("\"aligned_4gib\":%s,", b_aligned_4gib ? "true" : "false");
    printf("\"rss_before_bytes\":%" PRIu64 ",", s.rss_before);
    printf("\"rss_after_reserve_bytes\":%" PRIu64 ",", s.rss_after_window);
    printf("\"rss_delta_bytes\":%" PRId64 ",", rss_delta);
    printf("\"virtual_reserve_lightweight\":%s,", virtual_reserve_lightweight ? "true" : "false");
    printf("\"on_demand_image_probe_addr\":\"0x%016" PRIx64 "\",", img_addr);
    printf("\"on_demand_commit_ok\":%s,", img_commit_ok ? "true" : "false");
    printf("\"on_demand_neighbors_prot_none\":%s", img_neighbors_none ? "true" : "false");
    printf("},");
    printf("\"shared_views\":{");
    printf("\"writer_addr\":\"0x%016" PRIx64 "\",", w_addr);
    printf("\"native_s_addr\":\"0x%016" PRIx64 "\",", s_addr);
    printf("\"window_bk_addr\":\"0x%016" PRIx64 "\",", bk_addr);
    printf("\"s_outside_window\":%s,", s_outside_window ? "true" : "false");
    printf("\"w_outside_window\":%s,", w_outside_window ? "true" : "false");
    printf("\"bk_inside_window\":%s,", bk_inside_window ? "true" : "false");
    printf("\"views_distinct\":%s,", views_distinct ? "true" : "false");
    printf("\"region_s\":"); print_vm_region_json(&reg_s); printf(",");
    printf("\"region_bk\":"); print_vm_region_json(&reg_bk); printf(",");
    printf("\"s_ro_prot_verified\":%s,", s_ro_prot ? "true" : "false");
    printf("\"bk_ro_prot_verified\":%s,", bk_ro_prot ? "true" : "false");
    printf("\"bk_guard_neighbors_prot_none\":%s,", bk_neighbors_isolated ? "true" : "false");
    printf("\"mprotect_rw_on_s_rc\":%d,", mprot_s_rc);
    printf("\"mprotect_rw_on_s_errno\":%d,", mprot_s_errno);
    printf("\"mprotect_rw_on_bk_rc\":%d,", mprot_bk_rc);
    printf("\"mprotect_rw_on_bk_errno\":%d,", mprot_bk_errno);
    printf("\"upgrade_to_rw_denied\":%s,", upgrade_to_rw_denied ? "true" : "false");
    printf("\"lockstep_iterations\":32,");
    printf("\"lockstep_mismatches\":%" PRIu64 ",", lockstep_mismatches);
    printf("\"live_samples\":%" PRIu64 ",", live_samples);
    printf("\"updater_writes\":%" PRIu64 ",", ua.updates_written);
    printf("\"first_s_tick\":%" PRIu64 ",", first_s_tick);
    printf("\"last_s_tick\":%" PRIu64 ",", last_s_tick);
    printf("\"first_bk_tick\":%" PRIu64 ",", first_bk_tick);
    printf("\"last_bk_tick\":%" PRIu64 ",", last_bk_tick);
    printf("\"first_s_ns\":%" PRIu64 ",", first_s_ns);
    printf("\"last_s_ns\":%" PRIu64 ",", last_s_ns);
    printf("\"first_bk_ns\":%" PRIu64 ",", first_bk_ns);
    printf("\"last_bk_ns\":%" PRIu64 ",", last_bk_ns);
    printf("\"final_ticks_equal\":%s,", (final_s_tick == final_w_tick && final_bk_tick == final_w_tick) ? "true" : "false");
    printf("\"final_ns_equal\":%s,", (final_s_ns == final_w_ns && final_bk_ns == final_w_ns) ? "true" : "false");
    printf("\"monotonic_ok\":%s,", monotonic_ok ? "true" : "false");
    printf("\"time_advanced\":%s", time_advanced ? "true" : "false");
    printf("}");
    printf("}\n");

    teardown_shared_section(&s);
    return passed ? 0 : 1;
}

static int cmd_shared_ro_write(const char *work_dir, const char *which) {
    struct shared_section_setup s = setup_shared_section(work_dir);
    if (!s.ok) {
        fprintf(stderr, "setup_shared_section failed at %s (err=%d)\n", s.stage, s.err);
        teardown_shared_section(&s);
        return 86;
    }

    struct shared_time_page *w_page = (struct shared_time_page *)s.view_w;
    w_page->magic = SHARED_PAGE_MAGIC;
    atomic_store_explicit(&w_page->seq, 7, memory_order_release);

    void *target = NULL;
    if (strcmp(which, "s") == 0) {
        target = s.view_s;
    } else if (strcmp(which, "bk") == 0) {
        target = s.view_bk;
    } else {
        teardown_shared_section(&s);
        return 87;
    }

    const struct shared_time_page *ro = (const struct shared_time_page *)target;
    if (ro->magic != SHARED_PAGE_MAGIC || atomic_load_explicit(&ro->seq, memory_order_acquire) != 7) {
        fprintf(stderr, "readback mismatch before write fault test\n");
        teardown_shared_section(&s);
        return 89;
    }

    /* Flush marker so parent knows setup completed and any subsequent SIGBUS/SIGSEGV is from the store. */
    printf("READY_TO_WRITE_RO target=%s addr=0x%016" PRIx64 "\n", which, (uint64_t)(uintptr_t)target);
    fflush(stdout);

    /* Intentional store to read-only view with NO signal handler installed. */
    volatile uint32_t *fault_ptr = (volatile uint32_t *)target;
    *fault_ptr = 0xBAD00001u;

    /* Reaching here means hardware did NOT fault the write to the read-only view! */
    printf("UNEXPECTED_WRITE_SUCCEEDED\n");
    fflush(stdout);
    teardown_shared_section(&s);
    return 88;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 5: JIT checks                                                   */
/* -------------------------------------------------------------------------- */

typedef uint64_t (*jit_binary_fn)(uint64_t a, uint64_t b);

/*
 * ARM64 machine code:
 *   fn1(x0, x1) = (x0 + x1) + 42
 *     add x0, x0, x1     -> 0x8b010000
 *     add x0, x0, #42    -> 0x9100a800
 *     ret                -> 0xd65f03c0
 *
 *   fn2(x0, x1) = (x0 - x1) + 7
 *     sub x0, x0, x1     -> 0xcb010000
 *     add x0, x0, #7     -> 0x91001c00
 *     ret                -> 0xd65f03c0
 */
static const uint32_t JIT_FN1_INSNS[3] = {
    0x8b010000u,
    0x9100a800u,
    0xd65f03c0u,
};

static const uint32_t JIT_FN2_INSNS[3] = {
    0xcb010000u,
    0x91001c00u,
    0xd65f03c0u,
};

struct jit_thread_args {
    jit_binary_fn fn;
    uint64_t a;
    uint64_t b;
    uint64_t expected;
    uint64_t actual;
    bool ok;
};

static void *jit_worker_thread(void *arg) {
    struct jit_thread_args *a = (struct jit_thread_args *)arg;
    a->actual = a->fn(a->a, a->b);
    a->ok = (a->actual == a->expected);
    return NULL;
}

static int cmd_jit_map_jit(void) {
    size_t ps = get_host_page_size();
    int wp_supported = pthread_jit_write_protect_supported_np();

    errno = 0;
    void *buf = mmap(NULL, ps, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    int mmap_err = (buf == MAP_FAILED) ? errno : 0;
    if (buf == MAP_FAILED) {
        bool denied = (mmap_err == EACCES || mmap_err == EPERM);
        printf("{");
        printf("\"check\":\"jit_map_jit\",");
        printf("\"status\":\"%s\",", denied ? "blocked" : "failed");
        printf("\"classification\":\"%s\",", denied ? "missing_capability" : "assertion_failed");
        printf("\"write_protect_supported\":%s,", wp_supported ? "true" : "false");
        printf("\"mmap_succeeded\":false,");
        printf("\"mmap_errno\":%d,", mmap_err);
        printf("\"mmap_errno_name\":"); print_json_string(strerror(mmap_err));
        printf("}\n");
        return denied ? 2 : 1;
    }

    if (wp_supported) pthread_jit_write_protect_np(0);
    memcpy(buf, JIT_FN1_INSNS, sizeof(JIT_FN1_INSNS));
    sys_icache_invalidate(buf, sizeof(JIT_FN1_INSNS));
    if (wp_supported) pthread_jit_write_protect_np(1);

    jit_binary_fn fn = (jit_binary_fn)buf;
    uint64_t r1 = fn(100, 23);
    bool r1_ok = (r1 == 165ULL);

    /* Rewrite code cache in-place and re-invalidate icache. */
    if (wp_supported) pthread_jit_write_protect_np(0);
    memcpy(buf, JIT_FN2_INSNS, sizeof(JIT_FN2_INSNS));
    sys_icache_invalidate(buf, sizeof(JIT_FN2_INSNS));
    if (wp_supported) pthread_jit_write_protect_np(1);

    uint64_t r2 = fn(100, 23);
    bool r2_ok = (r2 == 84ULL);

    /* Multi-thread execution of MAP_JIT code. */
    struct jit_thread_args targs[4];
    pthread_t threads[4];
    bool mt_ok = true;
    for (int i = 0; i < 4; ++i) {
        targs[i].fn = fn;
        targs[i].a = 200ULL + (uint64_t)i * 10ULL;
        targs[i].b = 50ULL + (uint64_t)i;
        targs[i].expected = (targs[i].a - targs[i].b) + 7ULL;
        targs[i].actual = 0;
        targs[i].ok = false;
        if (pthread_create(&threads[i], NULL, jit_worker_thread, &targs[i]) != 0) {
            mt_ok = false;
        }
    }
    for (int i = 0; i < 4; ++i) {
        pthread_join(threads[i], NULL);
        if (!targs[i].ok) mt_ok = false;
    }

    munmap(buf, ps);

    bool passed = r1_ok && r2_ok && mt_ok;
    printf("{");
    printf("\"check\":\"jit_map_jit\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"write_protect_supported\":%s,", wp_supported ? "true" : "false");
    printf("\"mmap_succeeded\":true,");
    printf("\"fn1_result\":%" PRIu64 ",", r1);
    printf("\"fn1_expected\":165,");
    printf("\"fn1_ok\":%s,", r1_ok ? "true" : "false");
    printf("\"fn2_patch_result\":%" PRIu64 ",", r2);
    printf("\"fn2_patch_expected\":84,");
    printf("\"fn2_patch_ok\":%s,", r2_ok ? "true" : "false");
    printf("\"multithread_exec_ok\":%s", mt_ok ? "true" : "false");
    printf("}\n");

    return passed ? 0 : 1;
}

static int cmd_jit_wx_mprotect(void) {
    size_t ps = get_host_page_size();
    errno = 0;
    void *buf = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (buf == MAP_FAILED) {
        printf("{\"check\":\"jit_wx_mprotect\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"stage\":\"mmap_rw\",\"errno\":%d}\n", errno);
        return 1;
    }

    memcpy(buf, JIT_FN1_INSNS, sizeof(JIT_FN1_INSNS));
    errno = 0;
    int mp1 = mprotect(buf, ps, PROT_READ | PROT_EXEC);
    int mp1_err = (mp1 != 0) ? errno : 0;
    if (mp1 != 0) {
        bool denied = (mp1_err == EACCES || mp1_err == EPERM);
        munmap(buf, ps);
        printf("{");
        printf("\"check\":\"jit_wx_mprotect\",");
        printf("\"status\":\"%s\",", denied ? "blocked" : "failed");
        printf("\"classification\":\"%s\",", denied ? "missing_capability" : "assertion_failed");
        printf("\"stage\":\"mprotect_rx_1\",");
        printf("\"mprotect_errno\":%d,", mp1_err);
        printf("\"mprotect_errno_name\":"); print_json_string(strerror(mp1_err));
        printf("}\n");
        return denied ? 2 : 1;
    }

    sys_icache_invalidate(buf, sizeof(JIT_FN1_INSNS));
    jit_binary_fn fn = (jit_binary_fn)buf;
    uint64_t r1 = fn(100, 23);
    bool r1_ok = (r1 == 165ULL);

    /* Flip back RX -> RW -> RX for dynamic code patching without MAP_JIT. */
    errno = 0;
    int mp_rw = mprotect(buf, ps, PROT_READ | PROT_WRITE);
    int mp_rw_err = (mp_rw != 0) ? errno : 0;
    bool r2_ok = false;
    uint64_t r2 = 0;
    int mp2 = -1;
    int mp2_err = 0;
    if (mp_rw == 0) {
        memcpy(buf, JIT_FN2_INSNS, sizeof(JIT_FN2_INSNS));
        errno = 0;
        mp2 = mprotect(buf, ps, PROT_READ | PROT_EXEC);
        mp2_err = (mp2 != 0) ? errno : 0;
        if (mp2 == 0) {
            sys_icache_invalidate(buf, sizeof(JIT_FN2_INSNS));
            r2 = fn(100, 23);
            r2_ok = (r2 == 84ULL);
        }
    }

    munmap(buf, ps);
    bool passed = r1_ok && (mp_rw == 0) && (mp2 == 0) && r2_ok;
    bool denied_second = r1_ok && ((mp_rw != 0 && (mp_rw_err == EACCES || mp_rw_err == EPERM)) ||
                                   (mp2 != 0 && (mp2_err == EACCES || mp2_err == EPERM)));

    printf("{");
    printf("\"check\":\"jit_wx_mprotect\",");
    printf("\"status\":\"%s\",", passed ? "passed" : (denied_second ? "blocked" : "failed"));
    printf("\"classification\":\"%s\",", passed ? "supported" : (denied_second ? "missing_capability" : "assertion_failed"));
    printf("\"fn1_result\":%" PRIu64 ",", r1);
    printf("\"fn1_ok\":%s,", r1_ok ? "true" : "false");
    printf("\"mprotect_back_rw_rc\":%d,", mp_rw);
    printf("\"mprotect_back_rw_errno\":%d,", mp_rw_err);
    printf("\"mprotect_rx_2_rc\":%d,", mp2);
    printf("\"mprotect_rx_2_errno\":%d,", mp2_err);
    printf("\"fn2_patch_result\":%" PRIu64 ",", r2);
    printf("\"fn2_patch_ok\":%s", r2_ok ? "true" : "false");
    printf("}\n");

    if (passed) return 0;
    return denied_second ? 2 : 1;
}

static int cmd_jit_rwx_anon(void) {
    size_t ps = get_host_page_size();
    errno = 0;
    void *buf = mmap(NULL, ps, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    int mmap_err = (buf == MAP_FAILED) ? errno : 0;
    if (buf == MAP_FAILED) {
        bool denied = (mmap_err == EACCES || mmap_err == EPERM);
        printf("{");
        printf("\"check\":\"jit_rwx_anon\",");
        printf("\"status\":\"%s\",", denied ? "blocked" : "failed");
        printf("\"classification\":\"%s\",", denied ? "missing_capability" : "assertion_failed");
        printf("\"mmap_rwx_allowed\":false,");
        printf("\"mmap_errno\":%d,", mmap_err);
        printf("\"mmap_errno_name\":"); print_json_string(strerror(mmap_err));
        printf("}\n");
        return denied ? 2 : 1;
    }

    memcpy(buf, JIT_FN1_INSNS, sizeof(JIT_FN1_INSNS));
    sys_icache_invalidate(buf, sizeof(JIT_FN1_INSNS));
    jit_binary_fn fn = (jit_binary_fn)buf;
    uint64_t r1 = fn(100, 23);
    bool r1_ok = (r1 == 165ULL);
    munmap(buf, ps);

    printf("{");
    printf("\"check\":\"jit_rwx_anon\",");
    printf("\"status\":\"%s\",", r1_ok ? "passed" : "failed");
    printf("\"classification\":\"%s\",", r1_ok ? "supported" : "assertion_failed");
    printf("\"mmap_rwx_allowed\":true,");
    printf("\"fn1_result\":%" PRIu64 ",", r1);
    printf("\"fn1_ok\":%s", r1_ok ? "true" : "false");
    printf("}\n");

    return r1_ok ? 0 : 1;
}

/* -------------------------------------------------------------------------- */
/* Subcommand 6: x18 thread environment & POSIX TSD control                   */
/* -------------------------------------------------------------------------- */

static int cmd_x18_api(void) {
    x18_set_fn set_fn = (x18_set_fn)dlsym(RTLD_DEFAULT, "os_set_custom_x18_abi_enabled");
    x18_get_fn get_fn = (x18_get_fn)dlsym(RTLD_DEFAULT, "os_custom_x18_abi_enabled");
    cross_arch_supported_fn cross_fn = (cross_arch_supported_fn)dlsym(RTLD_DEFAULT, "os_cross_arch_is_supported");

    uint64_t raw_x18 = guest_apple_read_x18_raw();
    uint64_t cntfrq = guest_apple_cntfrq();
    uint64_t cntvct = guest_apple_cntvct();

    bool initial_enabled = get_fn ? get_fn() : false;
    bool cross_arch_x86_64 = cross_fn ? cross_fn(1u) : false;

    bool symbols_present = (set_fn != NULL) && (get_fn != NULL);
    bool ok = symbols_present && !initial_enabled && (cntfrq > 0);

    const char *status = symbols_present ? (ok ? "passed" : "failed") : "blocked";
    const char *classification = symbols_present ? (ok ? "supported" : "assertion_failed") : "missing_capability";

    printf("{");
    printf("\"check\":\"x18_api\",");
    printf("\"status\":\"%s\",", status);
    printf("\"classification\":\"%s\",", classification);
    printf("\"os_set_custom_x18_abi_enabled_present\":%s,", set_fn ? "true" : "false");
    printf("\"os_custom_x18_abi_enabled_present\":%s,", get_fn ? "true" : "false");
    printf("\"os_cross_arch_is_supported_present\":%s,", cross_fn ? "true" : "false");
    printf("\"os_cross_arch_x86_64_supported\":%s,", cross_arch_x86_64 ? "true" : "false");
    printf("\"initial_custom_x18_abi_enabled\":%s,", initial_enabled ? "true" : "false");
    printf("\"initial_raw_x18\":\"0x%016" PRIx64 "\",", raw_x18);
    printf("\"cntfrq_el0\":%" PRIu64 ",", cntfrq);
    printf("\"cntvct_el0\":%" PRIu64, cntvct);
    printf("}\n");

    if (strcmp(status, "passed") == 0) return 0;
    if (strcmp(status, "blocked") == 0) return 2;
    return 1;
}

static int cmd_x18_toggle(void) {
    x18_set_fn set_fn = (x18_set_fn)dlsym(RTLD_DEFAULT, "os_set_custom_x18_abi_enabled");
    x18_get_fn get_fn = (x18_get_fn)dlsym(RTLD_DEFAULT, "os_custom_x18_abi_enabled");
    if (!set_fn || !get_fn) {
        printf("{\"check\":\"x18_toggle\",\"status\":\"blocked\",\"classification\":\"missing_capability\","
               "\"reason\":\"custom_x18_symbols_missing\"}\n");
        return 2;
    }

    bool before = get_fn();
    if (before) {
        printf("{\"check\":\"x18_toggle\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"reason\":\"custom_x18_already_enabled_on_entry\"}\n");
        return 1;
    }

    fprintf(stderr, "BEFORE_ENABLE_CUSTOM_X18\n");
    fflush(stderr);

    set_fn(true);
    bool during = get_fn();
    if (during) {
        set_fn(false);
    }
    bool after = get_fn();

    fprintf(stderr, "AFTER_DISABLE_CUSTOM_X18\n");
    fflush(stderr);

    pid_t pid = getpid();
    void *mem = malloc(256);
    bool heap_ok = (mem != NULL);
    if (mem) {
        memset(mem, 0xA5, 256);
        free(mem);
    }

    bool passed = !before && during && !after && (pid > 0) && heap_ok;
    printf("{");
    printf("\"check\":\"x18_toggle\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"enabled_before\":%s,", before ? "true" : "false");
    printf("\"enabled_during\":%s,", during ? "true" : "false");
    printf("\"enabled_after\":%s,", after ? "true" : "false");
    printf("\"post_toggle_getpid\":%d,", (int)pid);
    printf("\"post_toggle_heap_ok\":%s", heap_ok ? "true" : "false");
    printf("}\n");

    return passed ? 0 : 1;
}

/* Contender thread for forcing real OS preemption in x18-preempt. */
struct contender_state {
    _Atomic bool stop;
    _Atomic uint64_t sink;
};

static void *cpu_contender_thread(void *arg) {
    struct contender_state *cs = (struct contender_state *)arg;
    uint64_t acc = 0x9E3779B97F4A7C15ULL;
    while (!atomic_load_explicit(&cs->stop, memory_order_relaxed)) {
        for (int i = 0; i < 4096; ++i) {
            acc = acc * 6364136223846793005ULL + 1442695040888963407ULL;
        }
    }
    atomic_fetch_xor_explicit(&cs->sink, acc, memory_order_relaxed);
    return NULL;
}

struct preempt_trial_result {
    const char *thread_kind;
    int probe_rc;
    struct x18_preempt_ctx ctx;
    long delta_nvcsw;
    long delta_nivcsw;
    bool post_tsd_ok;
    bool post_os_ok;
};

static pthread_key_t g_preempt_tsd_key;

static void run_one_preempt_trial(struct preempt_trial_result *out,
                                  const char *kind,
                                  x18_set_fn set_fn,
                                  x18_get_fn get_fn,
                                  uint64_t sentinel,
                                  uint64_t max_ticks) {
    memset(out, 0, sizeof(*out));
    out->thread_kind = kind;

    uint64_t tsd_marker = sentinel ^ 0x55AA55AAULL;
    pthread_setspecific(g_preempt_tsd_key, &tsd_marker);

    out->ctx.set_custom_x18 = set_fn;
    out->ctx.get_custom_x18 = get_fn;
    out->ctx.sentinel = sentinel;
    out->ctx.max_ticks = max_ticks;

    struct rusage ru0, ru1;
    memset(&ru0, 0, sizeof(ru0));
    memset(&ru1, 0, sizeof(ru1));
    getrusage(RUSAGE_SELF, &ru0);

    out->probe_rc = guest_apple_x18_preempt_probe(&out->ctx);

    getrusage(RUSAGE_SELF, &ru1);
    out->delta_nvcsw = ru1.ru_nvcsw - ru0.ru_nvcsw;
    out->delta_nivcsw = ru1.ru_nivcsw - ru0.ru_nivcsw;

    uint64_t *got_tsd = (uint64_t *)pthread_getspecific(g_preempt_tsd_key);
    out->post_tsd_ok = (got_tsd == &tsd_marker && *got_tsd == (sentinel ^ 0x55AA55AAULL));

    void *tmp = malloc(128);
    out->post_os_ok = (getpid() > 0) && (tmp != NULL) && !get_fn();
    free(tmp);
}

struct worker_preempt_arg {
    struct preempt_trial_result *out;
    x18_set_fn set_fn;
    x18_get_fn get_fn;
    uint64_t sentinel;
    uint64_t max_ticks;
};

static void *worker_preempt_thread(void *arg) {
    struct worker_preempt_arg *a = (struct worker_preempt_arg *)arg;
    run_one_preempt_trial(a->out, "worker_pthread", a->set_fn, a->get_fn, a->sentinel, a->max_ticks);
    return NULL;
}

static int cmd_x18_preempt(void) {
    x18_set_fn set_fn = (x18_set_fn)dlsym(RTLD_DEFAULT, "os_set_custom_x18_abi_enabled");
    x18_get_fn get_fn = (x18_get_fn)dlsym(RTLD_DEFAULT, "os_custom_x18_abi_enabled");
    if (!set_fn || !get_fn) {
        printf("{\"check\":\"x18_preemption_persistence\",\"status\":\"blocked\",\"classification\":\"missing_capability\","
               "\"diagnosis\":\"custom_x18_symbols_missing\"}\n");
        return 2;
    }

    if (pthread_key_create(&g_preempt_tsd_key, NULL) != 0) {
        printf("{\"check\":\"x18_preemption_persistence\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"diagnosis\":\"pthread_key_create_failed\"}\n");
        return 1;
    }

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned int num_contenders = (ncpu > 0) ? (unsigned int)(ncpu + 2) : 8u;
    if (num_contenders > 24u) num_contenders = 24u;

    struct contender_state cs;
    atomic_init(&cs.stop, false);
    atomic_init(&cs.sink, 0);

    pthread_t *contenders = calloc(num_contenders, sizeof(*contenders));
    unsigned int spawned_contenders = 0;
    if (contenders) {
        for (unsigned int i = 0; i < num_contenders; ++i) {
            if (pthread_create(&contenders[i], NULL, cpu_contender_thread, &cs) == 0) {
                spawned_contenders += 1;
            }
        }
    }

    uint64_t cntfrq = guest_apple_cntfrq();
    uint64_t max_ticks = (cntfrq > 0) ? (cntfrq / 10ULL) : 2400000ULL; /* 100 ms per trial */

    struct preempt_trial_result trials[4];
    run_one_preempt_trial(&trials[0], "main_thread", set_fn, get_fn, 0x123456789ABCDEF0ULL, max_ticks);
    run_one_preempt_trial(&trials[1], "main_thread", set_fn, get_fn, 0xCAFEBABE11223344ULL, max_ticks);

    for (int i = 2; i < 4; ++i) {
        struct worker_preempt_arg wa = {
            .out = &trials[i],
            .set_fn = set_fn,
            .get_fn = get_fn,
            .sentinel = (i == 2) ? 0x54454200000000A1ULL : 0x54454200000000B2ULL,
            .max_ticks = max_ticks,
        };
        pthread_t th;
        if (pthread_create(&th, NULL, worker_preempt_thread, &wa) == 0) {
            pthread_join(th, NULL);
        }
    }

    atomic_store_explicit(&cs.stop, true, memory_order_release);
    for (unsigned int i = 0; i < spawned_contenders; ++i) {
        pthread_join(contenders[i], NULL);
    }
    free(contenders);
    pthread_key_delete(g_preempt_tsd_key);

    bool all_initial_ok = true;
    bool all_post_ok = true;
    bool all_survived = true;
    bool all_cleanly_cleared_to_zero = true;
    bool any_corrupted_nonzero = false;
    long total_nivcsw = 0;
    int dropped_count = 0;

    for (int i = 0; i < 4; ++i) {
        const struct preempt_trial_result *t = &trials[i];
        total_nivcsw += t->delta_nivcsw;
        if (t->probe_rc != 0 || t->ctx.initial_enabled != 0 ||
            t->ctx.immediately_enabled != 1 || t->ctx.immediately_x18 != t->ctx.sentinel) {
            all_initial_ok = false;
        }
        if (t->ctx.post_cleanup_enabled != 0 || !t->post_tsd_ok || !t->post_os_ok) {
            all_post_ok = false;
        }
        if (t->ctx.x18_changed != 0 || t->ctx.x18_after != t->ctx.sentinel || t->ctx.flag_after != 1) {
            all_survived = false;
            dropped_count += 1;
            if (t->ctx.x18_after != 0 || t->ctx.flag_after != 0) {
                all_cleanly_cleared_to_zero = false;
                if (t->ctx.x18_after != 0 && t->ctx.x18_after != t->ctx.sentinel) {
                    any_corrupted_nonzero = true;
                }
            }
        }
    }

    const char *status = "failed";
    const char *classification = "assertion_failed";
    const char *diagnosis = "unexpected_x18_preemption_behavior";

    if (all_initial_ok && all_post_ok && all_survived && total_nivcsw > 0) {
        status = "passed";
        classification = "supported";
        diagnosis = "custom_x18_preserved_across_context_switches";
    } else if (all_initial_ok && all_post_ok && dropped_count > 0 && all_cleanly_cleared_to_zero && !any_corrupted_nonzero) {
        status = "blocked";
        classification = "missing_capability";
        diagnosis = "custom_x18_cleared_on_context_switch_under_adhoc";
    } else if (all_initial_ok && all_post_ok && all_survived && total_nivcsw == 0) {
        status = "blocked";
        classification = "missing_capability";
        diagnosis = "no_involuntary_context_switch_observed";
    }

    printf("{");
    printf("\"check\":\"x18_preemption_persistence\",");
    printf("\"status\":\"%s\",", status);
    printf("\"classification\":\"%s\",", classification);
    printf("\"diagnosis\":\"%s\",", diagnosis);
    printf("\"cntfrq_el0\":%" PRIu64 ",", cntfrq);
    printf("\"contender_threads\":%u,", spawned_contenders);
    printf("\"trials_run\":4,");
    printf("\"trials_dropped\":%d,", dropped_count);
    printf("\"total_delta_involuntary_csw\":%ld,", total_nivcsw);
    printf("\"all_initial_toggle_ok\":%s,", all_initial_ok ? "true" : "false");
    printf("\"all_post_state_intact\":%s,", all_post_ok ? "true" : "false");
    printf("\"trials\":[");
    for (int i = 0; i < 4; ++i) {
        const struct preempt_trial_result *t = &trials[i];
        uint64_t elapsed_us = (cntfrq > 0) ? ((t->ctx.elapsed_ticks * 1000000ULL) / cntfrq) : 0;
        if (i > 0) putchar(',');
        printf("{");
        printf("\"index\":%d,", i);
        printf("\"thread_kind\":"); print_json_string(t->thread_kind); printf(",");
        printf("\"sentinel\":\"0x%016" PRIx64 "\",", t->ctx.sentinel);
        printf("\"initial_enabled\":%s,", t->ctx.initial_enabled ? "true" : "false");
        printf("\"immediately_enabled\":%s,", t->ctx.immediately_enabled ? "true" : "false");
        printf("\"immediately_x18\":\"0x%016" PRIx64 "\",", t->ctx.immediately_x18);
        printf("\"iterations\":%" PRIu64 ",", t->ctx.iterations);
        printf("\"elapsed_us\":%" PRIu64 ",", elapsed_us);
        printf("\"x18_changed\":%s,", t->ctx.x18_changed ? "true" : "false");
        printf("\"x18_after\":\"0x%016" PRIx64 "\",", t->ctx.x18_after);
        printf("\"flag_after\":%s,", t->ctx.flag_after ? "true" : "false");
        printf("\"post_cleanup_enabled\":%s,", t->ctx.post_cleanup_enabled ? "true" : "false");
        printf("\"delta_voluntary_csw\":%ld,", t->delta_nvcsw);
        printf("\"delta_involuntary_csw\":%ld,", t->delta_nivcsw);
        printf("\"post_tsd_ok\":%s,", t->post_tsd_ok ? "true" : "false");
        printf("\"post_os_ok\":%s", t->post_os_ok ? "true" : "false");
        printf("}");
    }
    printf("]");
    printf("}\n");

    if (strcmp(status, "passed") == 0) return 0;
    if (strcmp(status, "blocked") == 0) return 2;
    return 1;
}

static pthread_key_t g_x18_teb_tsd_key;
static pthread_mutex_t g_barrier_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_barrier_cv = PTHREAD_COND_INITIALIZER;
static unsigned int g_barrier_arrived = 0;
static unsigned int g_barrier_target = 0;

static void x18_start_barrier_wait(void) {
    pthread_mutex_lock(&g_barrier_mu);
    g_barrier_arrived += 1;
    if (g_barrier_arrived >= g_barrier_target) {
        pthread_cond_broadcast(&g_barrier_cv);
    } else {
        while (g_barrier_arrived < g_barrier_target) {
            pthread_cond_wait(&g_barrier_cv, &g_barrier_mu);
        }
    }
    pthread_mutex_unlock(&g_barrier_mu);
}

static int run_unix_syscalls_check(struct mock_teb *expected_teb, uint64_t round) {
    struct mock_teb *tsd_teb = (struct mock_teb *)pthread_getspecific(g_x18_teb_tsd_key);
    if (tsd_teb != expected_teb || tsd_teb->self_ptr != (uint64_t)(uintptr_t)expected_teb) {
        return -11;
    }
    if (getpid() <= 0) return -12;

    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -13;

    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) return -14;
    uint64_t token = expected_teb->magic ^ round;
    uint64_t echo = 0;
    ssize_t wr = write(fds[1], &token, sizeof(token));
    ssize_t rd = read(fds[0], &echo, sizeof(echo));
    close(fds[0]);
    close(fds[1]);
    if (wr != (ssize_t)sizeof(token) || rd != (ssize_t)sizeof(echo) || echo != token) {
        return -15;
    }

    void *tmp = malloc(128);
    if (!tmp) return -16;
    memset(tmp, (int)(round & 0xFF), 128);
    free(tmp);

    sched_yield();
    usleep(1000);
    return 0;
}

static int x18_unix_bridge_impl(struct x18_session_ctx *ctx, uint64_t round) {
    if (ctx->get_custom_x18()) return -10;
    int rc = run_unix_syscalls_check(ctx->teb, round);
    if (rc != 0) return rc;

    int nested_rc = guest_apple_run_x18_nested_callback(ctx);
    if (nested_rc != 0) return -20 + nested_rc;

    if (ctx->get_custom_x18()) return -30;
    if (pthread_getspecific(g_x18_teb_tsd_key) != ctx->teb) return -31;
    sched_yield();
    if (getpid() <= 0) return -32;
    return 0;
}

struct x18_worker_arg {
    struct mock_teb teb;
    struct x18_session_ctx ctx;
    int session_rc;
    bool post_tsd_ok;
    bool post_abi_false;
};

static void *x18_worker_thread(void *arg) {
    struct x18_worker_arg *w = (struct x18_worker_arg *)arg;
    pthread_setspecific(g_x18_teb_tsd_key, &w->teb);
    x18_start_barrier_wait();

    w->session_rc = guest_apple_run_x18_session(&w->ctx);
    w->post_abi_false = !w->ctx.get_custom_x18();
    w->post_tsd_ok = (pthread_getspecific(g_x18_teb_tsd_key) == &w->teb);
    return NULL;
}

static int cmd_x18_abi(void) {
    x18_set_fn set_fn = (x18_set_fn)dlsym(RTLD_DEFAULT, "os_set_custom_x18_abi_enabled");
    x18_get_fn get_fn = (x18_get_fn)dlsym(RTLD_DEFAULT, "os_custom_x18_abi_enabled");
    if (!set_fn || !get_fn) {
        printf("{\"check\":\"x18_abi\",\"status\":\"blocked\",\"classification\":\"missing_capability\","
               "\"reason\":\"custom_x18_symbols_missing\"}\n");
        return 2;
    }

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned int num_threads = (ncpu > 0) ? (unsigned int)(ncpu * 2) : 8u;
    if (num_threads < 8u) num_threads = 8u;
    if (num_threads > 32u) num_threads = 32u;

    const uint64_t rounds = 4ULL;
    uint64_t cntfrq = guest_apple_cntfrq();
    uint64_t spin_ticks = (cntfrq > 0) ? (cntfrq / 66ULL) : 360000ULL;
    uint64_t nested_spin_ticks = (cntfrq > 0) ? (cntfrq / 333ULL) : 72000ULL;

    if (pthread_key_create(&g_x18_teb_tsd_key, NULL) != 0) {
        printf("{\"check\":\"x18_abi\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"reason\":\"pthread_key_create_failed\"}\n");
        return 1;
    }

    struct x18_worker_arg *workers = calloc(num_threads, sizeof(*workers));
    pthread_t *threads = calloc(num_threads, sizeof(*threads));
    if (!workers || !threads) {
        free(workers);
        free(threads);
        printf("{\"check\":\"x18_abi\",\"status\":\"failed\",\"classification\":\"assertion_failed\","
               "\"reason\":\"oom\"}\n");
        return 1;
    }

    g_barrier_arrived = 0;
    g_barrier_target = num_threads;

    struct rusage ru_before, ru_after;
    memset(&ru_before, 0, sizeof(ru_before));
    memset(&ru_after, 0, sizeof(ru_after));
    getrusage(RUSAGE_SELF, &ru_before);

    bool spawn_ok = true;
    unsigned int spawned = 0;
    for (unsigned int i = 0; i < num_threads; ++i) {
        workers[i].teb.self_ptr = (uint64_t)(uintptr_t)&workers[i].teb;
        workers[i].teb.magic = 0x5445420000000000ULL | ((uint64_t)(i + 1) * 0x101010101ULL);
        workers[i].teb.thread_index = i;
        workers[i].ctx.teb = &workers[i].teb;
        workers[i].ctx.set_custom_x18 = set_fn;
        workers[i].ctx.get_custom_x18 = get_fn;
        workers[i].ctx.unix_bridge = x18_unix_bridge_impl;
        workers[i].ctx.spin_ticks = spin_ticks;
        workers[i].ctx.rounds = rounds;
        workers[i].ctx.nested_spin_ticks = nested_spin_ticks;
        workers[i].session_rc = -999;

        if (pthread_create(&threads[i], NULL, x18_worker_thread, &workers[i]) != 0) {
            spawn_ok = false;
            pthread_mutex_lock(&g_barrier_mu);
            g_barrier_target = spawned;
            pthread_cond_broadcast(&g_barrier_cv);
            pthread_mutex_unlock(&g_barrier_mu);
            break;
        }
        spawned += 1;
    }

    for (unsigned int i = 0; i < spawned; ++i) {
        pthread_join(threads[i], NULL);
    }

    getrusage(RUSAGE_SELF, &ru_after);

    uint64_t total_spin_iters = 0;
    uint64_t min_spin_iters = UINT64_MAX;
    uint64_t total_nested_callbacks = 0;
    uint64_t total_syscall_roundtrips = 0;
    uint64_t total_x18_mismatches = 0;
    uint64_t total_abi_flag_mismatches = 0;
    uint64_t total_unix_failures = 0;
    uint64_t sample_bad_x18 = 0;
    bool all_threads_clean = spawn_ok && (spawned == num_threads);

    for (unsigned int i = 0; i < spawned; ++i) {
        const struct mock_teb *t = &workers[i].teb;
        const struct x18_session_ctx *c = &workers[i].ctx;
        total_spin_iters += t->spin_iters;
        if (t->spin_iters < min_spin_iters) min_spin_iters = t->spin_iters;
        total_nested_callbacks += t->nested_callbacks;
        total_syscall_roundtrips += t->syscall_roundtrips;
        total_x18_mismatches += t->x18_mismatches;
        total_abi_flag_mismatches += t->abi_flag_mismatches;
        total_unix_failures += c->unix_failures;
        if (t->last_bad_x18 != 0 && sample_bad_x18 == 0) {
            sample_bad_x18 = t->last_bad_x18;
        }
        if (workers[i].session_rc != 0 ||
            !workers[i].post_tsd_ok ||
            !workers[i].post_abi_false ||
            c->initial_abi_enabled != 0 ||
            c->active_abi_enabled != 1 ||
            c->restored_abi_enabled != 0 ||
            t->nested_callbacks != rounds ||
            t->syscall_roundtrips != rounds ||
            t->spin_iters == 0) {
            all_threads_clean = false;
        }
    }
    if (spawned == 0) min_spin_iters = 0;

    long delta_nvcsw = ru_after.ru_nvcsw - ru_before.ru_nvcsw;
    long delta_nivcsw = ru_after.ru_nivcsw - ru_before.ru_nivcsw;
    bool main_abi_false = !get_fn();
    bool context_switches_observed = (delta_nivcsw > 0) && ((delta_nvcsw + delta_nivcsw) > 0);

    bool passed = all_threads_clean &&
                  (total_x18_mismatches == 0) &&
                  (total_abi_flag_mismatches == 0) &&
                  (total_unix_failures == 0) &&
                  (total_nested_callbacks == (uint64_t)num_threads * rounds) &&
                  (total_syscall_roundtrips == (uint64_t)num_threads * rounds) &&
                  main_abi_false &&
                  context_switches_observed;

    pthread_key_delete(g_x18_teb_tsd_key);
    free(workers);
    free(threads);

    printf("{");
    printf("\"check\":\"x18_abi\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"online_cpus\":%ld,", ncpu);
    printf("\"worker_threads\":%u,", num_threads);
    printf("\"rounds_per_thread\":%" PRIu64 ",", rounds);
    printf("\"total_spin_iters\":%" PRIu64 ",", total_spin_iters);
    printf("\"min_thread_spin_iters\":%" PRIu64 ",", min_spin_iters);
    printf("\"total_syscall_roundtrips\":%" PRIu64 ",", total_syscall_roundtrips);
    printf("\"expected_syscall_roundtrips\":%" PRIu64 ",", (uint64_t)num_threads * rounds);
    printf("\"total_nested_callbacks\":%" PRIu64 ",", total_nested_callbacks);
    printf("\"expected_nested_callbacks\":%" PRIu64 ",", (uint64_t)num_threads * rounds);
    printf("\"total_x18_mismatches\":%" PRIu64 ",", total_x18_mismatches);
    printf("\"total_abi_flag_mismatches\":%" PRIu64 ",", total_abi_flag_mismatches);
    printf("\"total_unix_failures\":%" PRIu64 ",", total_unix_failures);
    printf("\"sample_bad_x18\":\"0x%016" PRIx64 "\",", sample_bad_x18);
    printf("\"delta_voluntary_csw\":%ld,", delta_nvcsw);
    printf("\"delta_involuntary_csw\":%ld,", delta_nivcsw);
    printf("\"context_switches_observed\":%s,", context_switches_observed ? "true" : "false");
    printf("\"main_thread_abi_restored_false\":%s,", main_abi_false ? "true" : "false");
    printf("\"all_threads_clean\":%s", all_threads_clean ? "true" : "false");
    printf("}\n");

    return passed ? 0 : 1;
}

/* Control: POSIX pthread_getspecific TEB lookup across 16 threads, syscalls, callbacks, and preemptions. */
struct tsd_worker_arg {
    struct mock_teb teb;
    uint64_t spin_ticks;
    uint64_t rounds;
    uint64_t tsd_mismatches;
    uint64_t unix_failures;
};

static int tsd_nested_callback(struct tsd_worker_arg *w) {
    struct mock_teb *cur = (struct mock_teb *)pthread_getspecific(g_x18_teb_tsd_key);
    if (cur != &w->teb || cur->self_ptr != (uint64_t)(uintptr_t)&w->teb || cur->magic != w->teb.magic) {
        w->tsd_mismatches += 1;
        return -1;
    }
    uint64_t deadline = guest_apple_cntvct() + (w->spin_ticks / 4ULL);
    while (guest_apple_cntvct() < deadline) {
        cur = (struct mock_teb *)pthread_getspecific(g_x18_teb_tsd_key);
        if (cur != &w->teb || cur->magic != w->teb.magic) {
            w->tsd_mismatches += 1;
            return -2;
        }
        cur->spin_iters += 1;
    }
    cur->nested_callbacks += 1;
    return 0;
}

static void *tsd_worker_thread(void *arg) {
    struct tsd_worker_arg *w = (struct tsd_worker_arg *)arg;
    pthread_setspecific(g_x18_teb_tsd_key, &w->teb);
    x18_start_barrier_wait();

    for (uint64_t r = 0; r < w->rounds; ++r) {
        uint64_t deadline = guest_apple_cntvct() + w->spin_ticks;
        while (guest_apple_cntvct() < deadline) {
            struct mock_teb *cur = (struct mock_teb *)pthread_getspecific(g_x18_teb_tsd_key);
            if (cur != &w->teb || cur->self_ptr != (uint64_t)(uintptr_t)&w->teb || cur->magic != w->teb.magic) {
                w->tsd_mismatches += 1;
                break;
            }
            cur->spin_iters += 1;
        }
        if (run_unix_syscalls_check(&w->teb, r) != 0) {
            w->unix_failures += 1;
        }
        if (tsd_nested_callback(w) != 0) {
            w->unix_failures += 1;
        }
        struct mock_teb *after = (struct mock_teb *)pthread_getspecific(g_x18_teb_tsd_key);
        if (after != &w->teb || after->magic != w->teb.magic) {
            w->tsd_mismatches += 1;
        } else {
            after->syscall_roundtrips += 1;
        }
    }
    return NULL;
}

static int cmd_thread_tsd(void) {
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned int num_threads = (ncpu > 0) ? (unsigned int)(ncpu * 2) : 8u;
    if (num_threads < 8u) num_threads = 8u;
    if (num_threads > 32u) num_threads = 32u;

    const uint64_t rounds = 4ULL;
    uint64_t cntfrq = guest_apple_cntfrq();
    uint64_t spin_ticks = (cntfrq > 0) ? (cntfrq / 66ULL) : 360000ULL;

    if (pthread_key_create(&g_x18_teb_tsd_key, NULL) != 0) {
        printf("{\"check\":\"thread_tsd_teb_control\",\"status\":\"failed\",\"classification\":\"assertion_failed\"}\n");
        return 1;
    }

    struct tsd_worker_arg *workers = calloc(num_threads, sizeof(*workers));
    pthread_t *threads = calloc(num_threads, sizeof(*threads));
    if (!workers || !threads) {
        free(workers);
        free(threads);
        return 1;
    }

    g_barrier_arrived = 0;
    g_barrier_target = num_threads;

    struct rusage ru_before, ru_after;
    memset(&ru_before, 0, sizeof(ru_before));
    memset(&ru_after, 0, sizeof(ru_after));
    getrusage(RUSAGE_SELF, &ru_before);

    unsigned int spawned = 0;
    for (unsigned int i = 0; i < num_threads; ++i) {
        workers[i].teb.self_ptr = (uint64_t)(uintptr_t)&workers[i].teb;
        workers[i].teb.magic = 0x5453440000000000ULL | ((uint64_t)(i + 1) * 0x101010101ULL);
        workers[i].teb.thread_index = i;
        workers[i].spin_ticks = spin_ticks;
        workers[i].rounds = rounds;
        if (pthread_create(&threads[i], NULL, tsd_worker_thread, &workers[i]) != 0) {
            pthread_mutex_lock(&g_barrier_mu);
            g_barrier_target = spawned;
            pthread_cond_broadcast(&g_barrier_cv);
            pthread_mutex_unlock(&g_barrier_mu);
            break;
        }
        spawned += 1;
    }

    for (unsigned int i = 0; i < spawned; ++i) {
        pthread_join(threads[i], NULL);
    }

    getrusage(RUSAGE_SELF, &ru_after);

    uint64_t total_mismatches = 0, total_unix_failures = 0;
    uint64_t total_roundtrips = 0, total_nested = 0, total_spins = 0;
    for (unsigned int i = 0; i < spawned; ++i) {
        total_mismatches += workers[i].tsd_mismatches;
        total_unix_failures += workers[i].unix_failures;
        total_roundtrips += workers[i].teb.syscall_roundtrips;
        total_nested += workers[i].teb.nested_callbacks;
        total_spins += workers[i].teb.spin_iters;
    }

    long delta_nvcsw = ru_after.ru_nvcsw - ru_before.ru_nvcsw;
    long delta_nivcsw = ru_after.ru_nivcsw - ru_before.ru_nivcsw;
    bool passed = (spawned == num_threads) &&
                  (total_mismatches == 0) &&
                  (total_unix_failures == 0) &&
                  (total_roundtrips == (uint64_t)num_threads * rounds) &&
                  (total_nested == (uint64_t)num_threads * rounds) &&
                  (delta_nivcsw > 0);

    pthread_key_delete(g_x18_teb_tsd_key);
    free(workers);
    free(threads);

    printf("{");
    printf("\"check\":\"thread_tsd_teb_control\",");
    printf("\"status\":\"%s\",", passed ? "passed" : "failed");
    printf("\"classification\":\"%s\",", passed ? "supported" : "assertion_failed");
    printf("\"worker_threads\":%u,", num_threads);
    printf("\"rounds_per_thread\":%" PRIu64 ",", rounds);
    printf("\"total_spin_iters\":%" PRIu64 ",", total_spins);
    printf("\"total_syscall_roundtrips\":%" PRIu64 ",", total_roundtrips);
    printf("\"total_nested_callbacks\":%" PRIu64 ",", total_nested);
    printf("\"total_tsd_mismatches\":%" PRIu64 ",", total_mismatches);
    printf("\"total_unix_failures\":%" PRIu64 ",", total_unix_failures);
    printf("\"delta_voluntary_csw\":%ld,", delta_nvcsw);
    printf("\"delta_involuntary_csw\":%ld", delta_nivcsw);
    printf("}\n");

    return passed ? 0 : 1;
}

/* -------------------------------------------------------------------------- */
/* Entry point                                                                */
/* -------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <page|print-pagesize|spawn-4k SELF|low-k|conflict|"
                        "high-window-shared DIR|shared-ro-write DIR s|bk|"
                        "jit-map-jit|jit-wx-mprotect|jit-rwx-anon|"
                        "x18-api|x18-toggle|x18-preempt|x18-abi|thread-tsd>\n", argv[0]);
        return 64;
    }

    const char *cmd = argv[1];
    if (strcmp(cmd, "page") == 0) return cmd_page();
    if (strcmp(cmd, "print-pagesize") == 0) return cmd_print_pagesize_only();
    if (strcmp(cmd, "spawn-4k") == 0) {
        if (argc < 3) {
            fprintf(stderr, "spawn-4k requires <self_path>\n");
            return 64;
        }
        return cmd_spawn_4k(argv[2]);
    }
    if (strcmp(cmd, "low-k") == 0) return cmd_low_k();
    if (strcmp(cmd, "conflict") == 0) return cmd_conflict();
    if (strcmp(cmd, "high-window-shared") == 0) {
        if (argc < 3) {
            fprintf(stderr, "high-window-shared requires <work_dir>\n");
            return 64;
        }
        return cmd_high_window_shared(argv[2]);
    }
    if (strcmp(cmd, "shared-ro-write") == 0) {
        if (argc < 4) {
            fprintf(stderr, "shared-ro-write requires <work_dir> <s|bk>\n");
            return 64;
        }
        return cmd_shared_ro_write(argv[2], argv[3]);
    }
    if (strcmp(cmd, "jit-map-jit") == 0) return cmd_jit_map_jit();
    if (strcmp(cmd, "jit-wx-mprotect") == 0) return cmd_jit_wx_mprotect();
    if (strcmp(cmd, "jit-rwx-anon") == 0) return cmd_jit_rwx_anon();
    if (strcmp(cmd, "x18-api") == 0) return cmd_x18_api();
    if (strcmp(cmd, "x18-toggle") == 0) return cmd_x18_toggle();
    if (strcmp(cmd, "x18-preempt") == 0) return cmd_x18_preempt();
    if (strcmp(cmd, "x18-abi") == 0) return cmd_x18_abi();
    if (strcmp(cmd, "thread-tsd") == 0) return cmd_thread_tsd();

    fprintf(stderr, "Unknown subcommand: %s\n", cmd);
    return 64;
}
