# `tests/guest-apple` — B1 macOS ARM64 Native Capability Probes

> 最后更新：2027-01-02 17:37 +08:00

Standalone native macOS Apple Silicon (`arm64`) empirical probes for Umeshu B1 under **ad-hoc normal signing** (`codesign --force --sign -`, without `com.apple.developer.cross-architecture-support` and without Hardened Runtime).

All probes execute in isolated child processes and install **zero signal handlers** and **zero Mach exception ports**.

## Files

- [`probe.c`](probe.c): Subcommand-driven native C11 probe binary.
- [`x18_trampoline.S`](x18_trampoline.S): Pure ARM64 assembly trampolines following Apple's `<os/arch/arm64.h>` contract for custom `x18` ABI checks.
- [`run.py`](run.py): Compiles and ad-hoc signs binaries into `target/harness/guest-apple/bin/`, verifies `codesign` & `__PAGEZERO` metadata, runs all isolated checks, and emits `target/harness/guest-apple/report.json`.

## Covered Capabilities

1. **Page geometry (`page`)**: Verifies the native 16 KiB host page size (`sysconf`, `getpagesize`, `vm_page_size`, `vm_kernel_page_size`, `sysctl hw.pagesize`), empirical 4 KiB `mmap` allocation rounding, and 4 KiB subpage `mprotect` granularity. This probe observes host capabilities. The macOS guest matrix checks the actual Wine processes.
2. **Low-address `K = 0x7FFE0000` non-overwriting reservation (`low_k_reserve`)**: Tests `mach_vm_map(..., VM_FLAGS_FIXED)` (no `VM_FLAGS_OVERWRITE`), `mach_vm_allocate(..., VM_FLAGS_FIXED)`, and non-`MAP_FIXED` `mmap` hint, plus `-Wl,-pagezero_size,0x10000` and `-Wl,-x86_64_layout_emulation` ad-hoc contrasts.
3. **Normal mapping conflict control (`conflict_control`, `low_k_vs_conflict_distinction`)**: Runs the exact same non-overwriting primitives against an occupied user RW page above `__PAGEZERO`, verifies sentinel bytes remain intact, reclaims after `munmap`, and contrasts `KERN_NO_SPACE` (occupied user mapping) against `KERN_INVALID_ADDRESS` (platform-reserved `__PAGEZERO` low VA).
4. **High-address 4 GiB window & same-origin shared section read-only views (`high_window_shared`, `shared_ro_write_fault_s`, `shared_ro_write_fault_bk`)**: Reserves a 4 GiB-aligned high-address contiguous window `[B, B + 2^32)` with zero physical RAM inflation, validates on-demand commit at `B + 0x00400000`, maps a single backing section to writable `W` plus two distinct read-only views (`S` outside window and `B + K` inside window with `PROT_NONE` guard neighbors), verifies zero-copy lockstep coherence and concurrent monotonic time advancement, confirms `mprotect(RW)` returns `EACCES`, and verifies hardware `SIGBUS` write faulting in isolated child processes without signal handlers.
5. **Executable JIT (`jit_map_jit_*`, `jit_wx_mprotect_*`, `jit_rwx_anon_*`)**: Tests `MAP_JIT` (`pthread_jit_write_protect_np`, `sys_icache_invalidate`, code execution, in-place rewrite, and 4-thread concurrent execution), non-`MAP_JIT` `RW -> RX -> RW -> RX` W^X transitions, and non-`MAP_JIT` simultaneous `RWX` rejection under both plain ad-hoc and ad-hoc + standard JIT entitlements (`com.apple.security.cs.allow-jit` / `allow-unsigned-executable-memory`).
6. **`x18` thread environment (`x18_api`, `x18_toggle`, `x18_preemption_persistence_*`, `x18_multithread_abi`, `thread_tsd_teb_control`)**: Probes `<os/arch/arm64.h>` availability, isolated single-thread toggle, pure-assembly custom `x18` preservation across real involuntary OS preemptions on main and worker threads (without corrupting process state), full multi-thread Wine-style syscall/nested-callback trampoline when preemption persistence is available, and a 16-thread POSIX TSD (`pthread_getspecific`) TEB control test.

## Usage

```sh
python3 tests/guest-apple/run.py
```

Outputs are written to `target/harness/guest-apple/` (`report.json`, `bin/`, `logs/`, `tmp/`).

### Exit Codes & JSON Status Semantics

| Status | Classification | Exit Code | Meaning |
| --- | --- | --- | --- |
| `passed` | `supported` | `0` | All probed capabilities supported and assertions satisfied |
| `failed` | `assertion_failed` | `1` | One or more invariants or assertions failed |
| `blocked` | `missing_capability` | `2` | Zero failures/errors, but one or more platform capabilities are unavailable under current signing/OS policy |
| `error` | `execution_error` | `3` | Build, toolchain, or harness execution error |

Pass `--strict-mode no-failures` to exit `0` when `failed == 0` and `error == 0` while still recording all missing capabilities under `summary.missing_capabilities`.
