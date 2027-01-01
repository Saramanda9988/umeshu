/*
 * Pure ARM64 assembly trampolines for macOS B1 x18 thread-environment checks.
 *
 * Follows Apple's <os/arch/arm64.h> contract strictly:
 * - Never calls any macOS library/framework code while custom x18 ABI is enabled
 *   (only os_set_custom_x18_abi_enabled / os_custom_x18_abi_enabled).
 * - Never installs signal handlers.
 * - Never mutates x18 outside custom x18 ABI mode.
 */

#if defined(__APPLE__) && defined(__aarch64__)

.text

/* uint64_t guest_apple_read_x18_raw(void) */
.globl _guest_apple_read_x18_raw
.p2align 2
_guest_apple_read_x18_raw:
    mov x0, x18
    ret

/* uint64_t guest_apple_cntvct(void) */
.globl _guest_apple_cntvct
.p2align 2
_guest_apple_cntvct:
    mrs x0, cntvct_el0
    ret

/* uint64_t guest_apple_cntfrq(void) */
.globl _guest_apple_cntfrq
.p2align 2
_guest_apple_cntfrq:
    mrs x0, cntfrq_el0
    ret

/*
 * struct x18_preempt_ctx offsets (verified by _Static_assert in probe.c):
 *   0x00: set_custom_x18
 *   0x08: get_custom_x18
 *   0x10: sentinel
 *   0x18: max_ticks
 *   0x20: initial_enabled
 *   0x28: immediately_enabled
 *   0x30: immediately_x18
 *   0x38: iterations
 *   0x40: elapsed_ticks
 *   0x48: x18_changed
 *   0x50: x18_after
 *   0x58: flag_after
 *   0x60: post_cleanup_enabled
 *
 * Safely checks whether x18 and os_custom_x18_abi_enabled() survive OS scheduler
 * preemption without dereferencing x18 and without blindly toggling off if the
 * kernel already reset the ABI flag to false.
 */
.globl _guest_apple_x18_preempt_probe
.p2align 2
_guest_apple_x18_preempt_probe:
    stp x29, x30, [sp, #-0x60]!
    mov x29, sp
    stp x19, x20, [sp, #0x10]
    stp x21, x22, [sp, #0x20]
    stp x23, x24, [sp, #0x30]
    stp x25, x26, [sp, #0x40]
    stp x27, x28, [sp, #0x50]

    mov x19, x0                 /* ctx */
    ldr x20, [x19, #0x00]       /* set_custom_x18 */
    ldr x21, [x19, #0x08]       /* get_custom_x18 */
    ldr x22, [x19, #0x10]       /* sentinel */
    ldr x23, [x19, #0x18]       /* max_ticks */

    blr x21
    and w0, w0, #1
    str x0, [x19, #0x20]        /* initial_enabled */
    cbnz w0, .Lpreempt_already_on

    mov w0, #1
    blr x20                     /* os_set_custom_x18_abi_enabled(true) */

    blr x21
    and w0, w0, #1
    str x0, [x19, #0x28]        /* immediately_enabled */

    mov x18, x22
    mov x9, x18
    str x9, [x19, #0x30]        /* immediately_x18 */

    mrs x24, cntvct_el0         /* t0 */
    add x25, x24, x23           /* deadline */
    mov x26, #0                 /* iterations */
    mov x27, #0                 /* x18_changed */

.Lpreempt_spin:
    add x26, x26, #1
    cmp x18, x22
    b.ne .Lpreempt_dropped
    mrs x28, cntvct_el0
    cmp x28, x25
    b.lo .Lpreempt_spin
    b .Lpreempt_done_spin

.Lpreempt_dropped:
    mov x27, #1
    mrs x28, cntvct_el0

.Lpreempt_done_spin:
    mov x9, x18
    sub x10, x28, x24
    str x26, [x19, #0x38]       /* iterations */
    str x10, [x19, #0x40]       /* elapsed_ticks */
    str x27, [x19, #0x48]       /* x18_changed */
    str x9,  [x19, #0x50]       /* x18_after */

    blr x21
    and w0, w0, #1
    str x0, [x19, #0x58]        /* flag_after */
    cbz w0, .Lpreempt_after_cleanup

    /* Only disable when kernel still reports custom ABI active. */
    mov w0, #0
    blr x20                     /* os_set_custom_x18_abi_enabled(false) */

.Lpreempt_after_cleanup:
    blr x21
    and w0, w0, #1
    str x0, [x19, #0x60]        /* post_cleanup_enabled */
    mov w0, #0
    b .Lpreempt_epilogue

.Lpreempt_already_on:
    mov w0, #-1

.Lpreempt_epilogue:
    ldp x27, x28, [sp, #0x50]
    ldp x25, x26, [sp, #0x40]
    ldp x23, x24, [sp, #0x30]
    ldp x21, x22, [sp, #0x20]
    ldp x19, x20, [sp, #0x10]
    ldp x29, x30, [sp], #0x60
    ret

/*
 * struct mock_teb offsets (verified by _Static_assert in probe.c):
 *   0x00: self_ptr
 *   0x08: magic
 *   0x10: thread_index
 *   0x18: spin_iters
 *   0x20: nested_callbacks
 *   0x28: syscall_roundtrips
 *   0x30: x18_mismatches
 *   0x38: abi_flag_mismatches
 *   0x40: last_bad_x18
 *
 * struct x18_session_ctx offsets (verified by _Static_assert in probe.c):
 *   0x00: teb
 *   0x08: set_custom_x18
 *   0x10: get_custom_x18
 *   0x18: unix_bridge
 *   0x20: spin_ticks
 *   0x28: rounds
 *   0x30: initial_abi_enabled
 *   0x38: active_abi_enabled
 *   0x40: restored_abi_enabled
 *   0x48: unix_failures
 *   0x50: nested_spin_ticks
 */

/* int guest_apple_run_x18_nested_callback(struct x18_session_ctx *ctx) */
.globl _guest_apple_run_x18_nested_callback
.p2align 2
_guest_apple_run_x18_nested_callback:
    stp x29, x30, [sp, #-0x50]!
    mov x29, sp
    stp x19, x20, [sp, #0x10]
    stp x21, x22, [sp, #0x20]
    stp x23, x24, [sp, #0x30]
    stp x25, x26, [sp, #0x40]

    mov x19, x0                 /* ctx */
    ldr x20, [x19, #0x00]       /* teb */
    ldr x21, [x19, #0x08]       /* set_custom_x18 */
    ldr x22, [x19, #0x10]       /* get_custom_x18 */
    ldr x23, [x19, #0x50]       /* nested_spin_ticks */
    ldr x24, [x20, #0x08]       /* expected magic */

    /* Confirm we enter from standard macOS ABI (false). */
    blr x22
    and w0, w0, #1
    cbz w0, .Lnested_enter_custom
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]
    mov w0, #-1
    b .Lnested_epilogue

.Lnested_enter_custom:
    mov w0, #1
    blr x21                     /* os_set_custom_x18_abi_enabled(true) */

    blr x22                     /* os_custom_x18_abi_enabled() == true */
    and w0, w0, #1
    cmp w0, #1
    b.eq .Lnested_load_x18
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lnested_load_x18:
    mov x18, x20
    mrs x9, cntvct_el0
    add x25, x9, x23            /* deadline */

.Lnested_spin:
    cmp x18, x20
    b.ne .Lnested_x18_bad
    ldr x10, [x18, #0x00]       /* teb->self_ptr */
    cmp x10, x20
    b.ne .Lnested_x18_bad
    ldr x11, [x18, #0x08]       /* teb->magic */
    cmp x11, x24
    b.ne .Lnested_x18_bad
    ldr x12, [x18, #0x18]       /* teb->spin_iters++ */
    add x12, x12, #1
    str x12, [x18, #0x18]
    b .Lnested_spin_check

.Lnested_x18_bad:
    str x18, [x20, #0x40]       /* teb->last_bad_x18 */
    ldr x12, [x20, #0x30]       /* teb->x18_mismatches++ */
    add x12, x12, #1
    str x12, [x20, #0x30]
    mov x18, x20

.Lnested_spin_check:
    mrs x9, cntvct_el0
    cmp x9, x25
    b.lo .Lnested_spin

    /* Record completed nested callback via x18 if valid. */
    cmp x18, x20
    b.ne .Lnested_exit_mismatch
    ldr x12, [x18, #0x20]       /* teb->nested_callbacks++ */
    add x12, x12, #1
    str x12, [x18, #0x20]
    b .Lnested_leave_custom

.Lnested_exit_mismatch:
    str x18, [x20, #0x40]
    ldr x12, [x20, #0x30]
    add x12, x12, #1
    str x12, [x20, #0x30]

.Lnested_leave_custom:
    blr x22
    and w0, w0, #1
    cbz w0, .Lnested_already_off
    mov w0, #0
    blr x21                     /* os_set_custom_x18_abi_enabled(false) */
    b .Lnested_verify_off

.Lnested_already_off:
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lnested_verify_off:
    blr x22                     /* os_custom_x18_abi_enabled() == false */
    and w0, w0, #1
    cbz w0, .Lnested_ok
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]
    mov w0, #-2
    b .Lnested_epilogue

.Lnested_ok:
    mov w0, #0

.Lnested_epilogue:
    ldp x25, x26, [sp, #0x40]
    ldp x23, x24, [sp, #0x30]
    ldp x21, x22, [sp, #0x20]
    ldp x19, x20, [sp, #0x10]
    ldp x29, x30, [sp], #0x50
    ret

/* int guest_apple_run_x18_session(struct x18_session_ctx *ctx) */
.globl _guest_apple_run_x18_session
.p2align 2
_guest_apple_run_x18_session:
    stp x29, x30, [sp, #-0x70]!
    mov x29, sp
    stp x19, x20, [sp, #0x10]
    stp x21, x22, [sp, #0x20]
    stp x23, x24, [sp, #0x30]
    stp x25, x26, [sp, #0x40]
    stp x27, x28, [sp, #0x50]

    mov x19, x0                 /* ctx */
    ldr x20, [x19, #0x00]       /* teb */
    ldr x21, [x19, #0x08]       /* set_custom_x18 */
    ldr x22, [x19, #0x10]       /* get_custom_x18 */
    ldr x23, [x19, #0x18]       /* unix_bridge */
    ldr x24, [x19, #0x28]       /* rounds */
    mov x25, #0                 /* round index */
    ldr x26, [x20, #0x08]       /* expected magic */
    ldr x27, [x19, #0x20]       /* spin_ticks */

    /* Confirm standard macOS ABI before toggling. */
    blr x22
    and w0, w0, #1
    str x0, [x19, #0x30]        /* ctx->initial_abi_enabled */
    cbz w0, .Lsess_enter_custom
    mov w0, #-1
    b .Lsess_epilogue

.Lsess_enter_custom:
    mov w0, #1
    blr x21                     /* os_set_custom_x18_abi_enabled(true) */

    blr x22
    and w0, w0, #1
    str x0, [x19, #0x38]        /* ctx->active_abi_enabled */
    cmp w0, #1
    b.eq .Lsess_load_x18
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lsess_load_x18:
    mov x18, x20

.Lsess_round_loop:
    cmp x25, x24
    b.hs .Lsess_leave_custom

    /* Phase 1: Spin in custom x18 ABI mode across OS scheduler preemptions. */
    mrs x9, cntvct_el0
    add x28, x9, x27            /* deadline */

.Lsess_spin:
    cmp x18, x20
    b.ne .Lsess_spin_bad
    ldr x10, [x18, #0x00]       /* teb->self_ptr */
    cmp x10, x20
    b.ne .Lsess_spin_bad
    ldr x11, [x18, #0x08]       /* teb->magic */
    cmp x11, x26
    b.ne .Lsess_spin_bad
    ldr x12, [x18, #0x18]       /* teb->spin_iters++ */
    add x12, x12, #1
    str x12, [x18, #0x18]
    b .Lsess_spin_check

.Lsess_spin_bad:
    str x18, [x20, #0x40]       /* teb->last_bad_x18 */
    ldr x12, [x20, #0x30]       /* teb->x18_mismatches++ */
    add x12, x12, #1
    str x12, [x20, #0x30]
    mov x18, x20

.Lsess_spin_check:
    mrs x9, cntvct_el0
    cmp x9, x28
    b.lo .Lsess_spin

    /* Phase 2: Save guest x18 on frame, exit custom ABI, call Unix bridge + nested callback. */
    cmp x18, x20
    b.eq .Lsess_save_x18
    str x18, [x20, #0x40]
    ldr x12, [x20, #0x30]
    add x12, x12, #1
    str x12, [x20, #0x30]
    mov x18, x20

.Lsess_save_x18:
    str x18, [sp, #0x60]        /* Mirror Wine's syscall_frame saved x18 */

    blr x22
    and w0, w0, #1
    cbz w0, .Lsess_unexpected_off_before_unix
    mov w0, #0
    blr x21                     /* os_set_custom_x18_abi_enabled(false) */
    b .Lsess_check_off_before_unix

.Lsess_unexpected_off_before_unix:
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lsess_check_off_before_unix:
    blr x22
    and w0, w0, #1
    cbz w0, .Lsess_call_unix
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lsess_call_unix:
    mov x0, x19                 /* ctx */
    mov x1, x25                 /* round */
    blr x23                     /* unix_bridge(ctx, round) */
    cbz w0, .Lsess_reenter_custom
    ldr x9, [x19, #0x48]        /* ctx->unix_failures++ */
    add x9, x9, #1
    str x9, [x19, #0x48]

.Lsess_reenter_custom:
    mov w0, #1
    blr x21                     /* os_set_custom_x18_abi_enabled(true) */

    blr x22
    and w0, w0, #1
    cmp w0, #1
    b.eq .Lsess_restore_x18
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lsess_restore_x18:
    ldr x18, [sp, #0x60]        /* Restore guest x18 from syscall frame */
    cmp x18, x20
    b.ne .Lsess_restore_bad
    ldr x10, [x18, #0x00]
    cmp x10, x20
    b.ne .Lsess_restore_bad
    ldr x11, [x18, #0x08]
    cmp x11, x26
    b.ne .Lsess_restore_bad
    ldr x12, [x18, #0x28]       /* teb->syscall_roundtrips++ */
    add x12, x12, #1
    str x12, [x18, #0x28]
    b .Lsess_round_next

.Lsess_restore_bad:
    str x18, [x20, #0x40]
    ldr x12, [x20, #0x30]
    add x12, x12, #1
    str x12, [x20, #0x30]
    mov x18, x20

.Lsess_round_next:
    add x25, x25, #1
    b .Lsess_round_loop

.Lsess_leave_custom:
    cmp x18, x20
    b.eq .Lsess_disable
    str x18, [x20, #0x40]
    ldr x12, [x20, #0x30]
    add x12, x12, #1
    str x12, [x20, #0x30]

.Lsess_disable:
    blr x22
    and w0, w0, #1
    cbz w0, .Lsess_already_off_at_end
    mov w0, #0
    blr x21                     /* os_set_custom_x18_abi_enabled(false) */
    b .Lsess_record_restored

.Lsess_already_off_at_end:
    ldr x9, [x20, #0x38]
    add x9, x9, #1
    str x9, [x20, #0x38]

.Lsess_record_restored:
    blr x22
    and w0, w0, #1
    str x0, [x19, #0x40]        /* ctx->restored_abi_enabled */
    mov w0, #0

.Lsess_epilogue:
    ldp x27, x28, [sp, #0x50]
    ldp x25, x26, [sp, #0x40]
    ldp x23, x24, [sp, #0x30]
    ldp x21, x22, [sp, #0x20]
    ldp x19, x20, [sp, #0x10]
    ldp x29, x30, [sp], #0x70
    ret

#endif /* __APPLE__ && __aarch64__ */
