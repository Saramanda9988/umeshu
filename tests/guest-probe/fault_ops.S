/* Low-level x86 (i686) and x64 (x86_64) leaf helpers for Umeshu guest probes.
 *
 * Every fault-probing function is a pure leaf function: it does not adjust
 * ESP/RSP and does not clobber any callee-saved register. When VEH redirects
 * EIP/RIP from *_fault_pc to *_recover_pc and returns EXCEPTION_CONTINUE_EXECUTION,
 * control resumes cleanly with return value 1 and intact C caller state.
 */

.text

#if defined(__x86_64__) || defined(_M_X64)

.globl probe_read8_exec
.globl probe_read8_fault_pc
.globl probe_read8_recover_pc
probe_read8_exec:
probe_read8_fault_pc:
    movb (%rcx), %al
    movb %al, (%rdx)
    xorl %eax, %eax
    ret
probe_read8_recover_pc:
    movl $1, %eax
    ret

.globl probe_read32_exec
.globl probe_read32_fault_pc
.globl probe_read32_recover_pc
probe_read32_exec:
probe_read32_fault_pc:
    movl (%rcx), %eax
    movl %eax, (%rdx)
    xorl %eax, %eax
    ret
probe_read32_recover_pc:
    movl $1, %eax
    ret

.globl probe_read64_exec
.globl probe_read64_fault_pc
.globl probe_read64_recover_pc
probe_read64_exec:
probe_read64_fault_pc:
    movq (%rcx), %rax
    movq %rax, (%rdx)
    xorl %eax, %eax
    ret
probe_read64_recover_pc:
    movl $1, %eax
    ret

.globl probe_read128_exec
.globl probe_read128_fault_pc
.globl probe_read128_recover_pc
probe_read128_exec:
probe_read128_fault_pc:
    movdqu (%rcx), %xmm0
    movdqu %xmm0, (%rdx)
    xorl %eax, %eax
    ret
probe_read128_recover_pc:
    movl $1, %eax
    ret

.globl probe_write8_exec
.globl probe_write8_fault_pc
.globl probe_write8_recover_pc
probe_write8_exec:
probe_write8_fault_pc:
    movb %dl, (%rcx)
    xorl %eax, %eax
    ret
probe_write8_recover_pc:
    movl $1, %eax
    ret

.globl probe_write32_exec
.globl probe_write32_fault_pc
.globl probe_write32_recover_pc
probe_write32_exec:
probe_write32_fault_pc:
    movl %edx, (%rcx)
    xorl %eax, %eax
    ret
probe_write32_recover_pc:
    movl $1, %eax
    ret

.globl probe_lock_cmpxchg32_exec
.globl probe_lock_cmpxchg32_fault_pc
.globl probe_lock_cmpxchg32_recover_pc
probe_lock_cmpxchg32_exec:
    movl %edx, %eax
probe_lock_cmpxchg32_fault_pc:
    lock cmpxchgl %r8d, (%rcx)
    movl %eax, (%r9)
    xorl %eax, %eax
    ret
probe_lock_cmpxchg32_recover_pc:
    movl $1, %eax
    ret

/* True compile-time constant absolute address (disp32 via SIB) KUSER reads/writes. */
.globl probe_kuser_const_read32_mult
probe_kuser_const_read32_mult:
    movl 0x7ffe0004, %eax
    ret

.globl probe_kuser_const_read32_major
probe_kuser_const_read32_major:
    movl 0x7ffe026c, %eax
    ret

.globl probe_kuser_const_read32_minor
probe_kuser_const_read32_minor:
    movl 0x7ffe0270, %eax
    ret

.globl probe_kuser_const_read_it_low
probe_kuser_const_read_it_low:
    movl 0x7ffe0008, %eax
    ret

.globl probe_kuser_const_read_it_high1
probe_kuser_const_read_it_high1:
    movl 0x7ffe000c, %eax
    ret

.globl probe_kuser_const_read_it_high2
probe_kuser_const_read_it_high2:
    movl 0x7ffe0010, %eax
    ret

.globl probe_kuser_const_read_st_low
probe_kuser_const_read_st_low:
    movl 0x7ffe0014, %eax
    ret

.globl probe_kuser_const_read_st_high1
probe_kuser_const_read_st_high1:
    movl 0x7ffe0018, %eax
    ret

.globl probe_kuser_const_read_st_high2
probe_kuser_const_read_st_high2:
    movl 0x7ffe001c, %eax
    ret

.globl probe_kuser_const_write_exec
.globl probe_kuser_const_write_fault_pc
.globl probe_kuser_const_write_recover_pc
probe_kuser_const_write_exec:
probe_kuser_const_write_fault_pc:
    movl $0x55aa1234, 0x7ffe0000
    xorl %eax, %eax
    ret
probe_kuser_const_write_recover_pc:
    movl $1, %eax
    ret

/* Dynamic register-indirect load that cannot be constant-folded by the compiler. */
.globl probe_dyn_read32_indexed
probe_dyn_read32_indexed:
    movl (%rcx,%rdx,1), %eax
    ret

/* Trampoline to call a generated SMC stub and capture post-call RDI and RSP delta.
 * Win64 ABI: rcx=stub, rdx=rax_val, r8=out_di, r9=out_sp_delta. */
.globl probe_call_smc_stub
probe_call_smc_stub:
    pushq %rbp
    movq %rsp, %rbp
    pushq %rsi
    pushq %rdi
    pushq %r12
    pushq %r13
    movq %r8, %r12
    movq %r9, %r13
    movq %rdx, %rax
    xorq %rdi, %rdi
    movq %rsp, %rsi
    callq *%rcx
    movq %rsp, %rdx
    subq %rsi, %rdx
    movq %rsi, %rsp
    movq %rdi, (%r12)
    movq %rdx, (%r13)
    popq %r13
    popq %r12
    popq %rdi
    popq %rsi
    popq %rbp
    ret

/* Direct GS-segment TEB reads on x64 Windows. */
.globl probe_teb_read_stack_base
probe_teb_read_stack_base:
    movq %gs:0x08, %rax
    ret

.globl probe_teb_read_stack_limit
probe_teb_read_stack_limit:
    movq %gs:0x10, %rax
    ret

.globl probe_teb_read_self
probe_teb_read_self:
    movq %gs:0x30, %rax
    ret

.globl probe_teb_read_pid
probe_teb_read_pid:
    movq %gs:0x40, %rax
    ret

.globl probe_teb_read_tid
probe_teb_read_tid:
    movq %gs:0x48, %rax
    ret

.globl probe_teb_read_peb
probe_teb_read_peb:
    movq %gs:0x60, %rax
    ret

.globl probe_teb_read_wow32
probe_teb_read_wow32:
    movq %gs:0x100, %rax
    ret

#elif defined(__i386__) || defined(_M_IX86)

.globl _probe_read8_exec
.globl _probe_read8_fault_pc
.globl _probe_read8_recover_pc
_probe_read8_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %edx
_probe_read8_fault_pc:
    movb (%ecx), %al
    movb %al, (%edx)
    xorl %eax, %eax
    ret
_probe_read8_recover_pc:
    movl $1, %eax
    ret

.globl _probe_read32_exec
.globl _probe_read32_fault_pc
.globl _probe_read32_recover_pc
_probe_read32_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %edx
_probe_read32_fault_pc:
    movl (%ecx), %eax
    movl %eax, (%edx)
    xorl %eax, %eax
    ret
_probe_read32_recover_pc:
    movl $1, %eax
    ret

.globl _probe_read64_exec
.globl _probe_read64_fault_pc
.globl _probe_read64_recover_pc
_probe_read64_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %edx
_probe_read64_fault_pc:
    movq (%ecx), %xmm0
    movq %xmm0, (%edx)
    xorl %eax, %eax
    ret
_probe_read64_recover_pc:
    movl $1, %eax
    ret

.globl _probe_read128_exec
.globl _probe_read128_fault_pc
.globl _probe_read128_recover_pc
_probe_read128_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %edx
_probe_read128_fault_pc:
    movdqu (%ecx), %xmm0
    movdqu %xmm0, (%edx)
    xorl %eax, %eax
    ret
_probe_read128_recover_pc:
    movl $1, %eax
    ret

.globl _probe_write8_exec
.globl _probe_write8_fault_pc
.globl _probe_write8_recover_pc
_probe_write8_exec:
    movl 4(%esp), %ecx
    movb 8(%esp), %al
_probe_write8_fault_pc:
    movb %al, (%ecx)
    xorl %eax, %eax
    ret
_probe_write8_recover_pc:
    movl $1, %eax
    ret

.globl _probe_write32_exec
.globl _probe_write32_fault_pc
.globl _probe_write32_recover_pc
_probe_write32_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %eax
_probe_write32_fault_pc:
    movl %eax, (%ecx)
    xorl %eax, %eax
    ret
_probe_write32_recover_pc:
    movl $1, %eax
    ret

.globl _probe_lock_cmpxchg32_exec
.globl _probe_lock_cmpxchg32_fault_pc
.globl _probe_lock_cmpxchg32_recover_pc
_probe_lock_cmpxchg32_exec:
    movl 4(%esp), %ecx
    movl 8(%esp), %eax
    movl 12(%esp), %edx
_probe_lock_cmpxchg32_fault_pc:
    lock cmpxchgl %edx, (%ecx)
    movl 16(%esp), %edx
    movl %eax, (%edx)
    xorl %eax, %eax
    ret
_probe_lock_cmpxchg32_recover_pc:
    movl $1, %eax
    ret

/* True compile-time constant absolute address KUSER reads/writes on x86. */
.globl _probe_kuser_const_read32_mult
_probe_kuser_const_read32_mult:
    movl 0x7ffe0004, %eax
    ret

.globl _probe_kuser_const_read32_major
_probe_kuser_const_read32_major:
    movl 0x7ffe026c, %eax
    ret

.globl _probe_kuser_const_read32_minor
_probe_kuser_const_read32_minor:
    movl 0x7ffe0270, %eax
    ret

.globl _probe_kuser_const_read_it_low
_probe_kuser_const_read_it_low:
    movl 0x7ffe0008, %eax
    ret

.globl _probe_kuser_const_read_it_high1
_probe_kuser_const_read_it_high1:
    movl 0x7ffe000c, %eax
    ret

.globl _probe_kuser_const_read_it_high2
_probe_kuser_const_read_it_high2:
    movl 0x7ffe0010, %eax
    ret

.globl _probe_kuser_const_read_st_low
_probe_kuser_const_read_st_low:
    movl 0x7ffe0014, %eax
    ret

.globl _probe_kuser_const_read_st_high1
_probe_kuser_const_read_st_high1:
    movl 0x7ffe0018, %eax
    ret

.globl _probe_kuser_const_read_st_high2
_probe_kuser_const_read_st_high2:
    movl 0x7ffe001c, %eax
    ret

.globl _probe_kuser_const_write_exec
.globl _probe_kuser_const_write_fault_pc
.globl _probe_kuser_const_write_recover_pc
_probe_kuser_const_write_exec:
_probe_kuser_const_write_fault_pc:
    movl $0x55aa1234, 0x7ffe0000
    xorl %eax, %eax
    ret
_probe_kuser_const_write_recover_pc:
    movl $1, %eax
    ret

/* Dynamic register-indirect load on x86. */
.globl _probe_dyn_read32_indexed
_probe_dyn_read32_indexed:
    movl 4(%esp), %ecx
    movl 8(%esp), %edx
    movl (%ecx,%edx,1), %eax
    ret

/* Trampoline to call a generated SMC stub and capture post-call EDI and ESP delta.
 * cdecl ABI: 4(%esp)=stub, 8(%esp)=eax_val, 12(%esp)=out_di, 16(%esp)=out_sp_delta. */
.globl _probe_call_smc_stub
_probe_call_smc_stub:
    pushl %ebp
    movl %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl 8(%ebp), %ecx
    movl 12(%ebp), %eax
    xorl %edi, %edi
    movl %esp, %esi
    call *%ecx
    movl %esp, %edx
    subl %esi, %edx
    movl %esi, %esp
    movl 16(%ebp), %ecx
    movl %edi, (%ecx)
    movl 20(%ebp), %ecx
    movl %edx, (%ecx)
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret

/* Direct FS-segment TEB reads on x86 Windows / WoW64. */
.globl _probe_teb_read_stack_base
_probe_teb_read_stack_base:
    movl %fs:0x04, %eax
    ret

.globl _probe_teb_read_stack_limit
_probe_teb_read_stack_limit:
    movl %fs:0x08, %eax
    ret

.globl _probe_teb_read_self
_probe_teb_read_self:
    movl %fs:0x18, %eax
    ret

.globl _probe_teb_read_pid
_probe_teb_read_pid:
    movl %fs:0x20, %eax
    ret

.globl _probe_teb_read_tid
_probe_teb_read_tid:
    movl %fs:0x24, %eax
    ret

.globl _probe_teb_read_peb
_probe_teb_read_peb:
    movl %fs:0x30, %eax
    ret

.globl _probe_teb_read_wow32
_probe_teb_read_wow32:
    movl %fs:0xc0, %eax
    ret

#else
#error "Unsupported architecture for fault_ops.S"
#endif
