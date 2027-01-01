#!/usr/bin/env python3
"""Run standalone B1 macOS arm64 native capability probes under ad-hoc normal signing.

Builds native arm64 probe binaries into target/harness/guest-apple/, executes every
probe in an isolated child process (zero signal handlers installed anywhere),
verifies ad-hoc signature and __PAGEZERO metadata, and writes a structured JSON
report distinguishing:
  - passed  (supported capability, all assertions satisfied)
  - blocked (missing_capability / platform restriction in current environment)
  - failed  (assertion_failed / unexpected invariant or semantic failure)
  - error   (execution_error / build or harness error)

Exit codes follow Umeshu's 4-state contract:
  0 = passed
  1 = failed
  2 = blocked
  3 = error
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import platform
import plistlib
import re
import signal
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUT_DIR = ROOT / "target" / "harness" / "guest-apple"

EXIT_CODES = {
    "passed": 0,
    "failed": 1,
    "blocked": 2,
    "error": 3,
}


def signal_name(signum: int) -> str:
    try:
        return signal.Signals(signum).name
    except ValueError:
        return f"SIG{signum}"


def run_capture(cmd: list[str], *, cwd: Path | None = None, timeout: int = 60) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        text=True,
        capture_output=True,
        timeout=timeout,
    )


def collect_environment() -> dict:
    def cmd_out(cmd: list[str]) -> str | None:
        try:
            proc = run_capture(cmd, timeout=15)
            if proc.returncode == 0:
                return proc.stdout.strip()
        except OSError:
            pass
        return None

    sw_vers = {}
    sw_raw = cmd_out(["sw_vers"])
    if sw_raw:
        for line in sw_raw.splitlines():
            if ":" in line:
                k, v = line.split(":", 1)
                sw_vers[k.strip()] = v.strip()

    clang_ver = cmd_out(["clang", "--version"])
    sdk_path = cmd_out(["xcrun", "--show-sdk-path"])

    return {
        "timestamp_utc": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "uname": cmd_out(["uname", "-a"]),
        "sw_vers": sw_vers,
        "cpu_brand": cmd_out(["sysctl", "-n", "machdep.cpu.brand_string"]),
        "hw_memsize": cmd_out(["sysctl", "-n", "hw.memsize"]),
        "hw_pagesize": cmd_out(["sysctl", "-n", "hw.pagesize"]),
        "hw_ncpu": cmd_out(["sysctl", "-n", "hw.ncpu"]),
        "hw_optional_arm64": cmd_out(["sysctl", "-n", "hw.optional.arm64"]),
        "clang_version": clang_ver.splitlines()[0] if clang_ver else None,
        "sdk_path": sdk_path,
        "signal_handlers_installed": False,
    }


def inspect_binary_metadata(binary: Path) -> dict:
    verify = run_capture(["codesign", "--verify", "--strict", str(binary)], timeout=15)
    details = run_capture(["codesign", "-dvv", str(binary)], timeout=15)
    entitlements_proc = run_capture(["codesign", "-d", "--entitlements", ":-", str(binary)], timeout=15)
    otool = run_capture(["otool", "-l", str(binary)], timeout=15)

    combined_details = (details.stderr + "\n" + details.stdout).strip()
    signature_mode = None
    team_identifier = None
    code_directory_flags = None
    for line in combined_details.splitlines():
        if line.startswith("Signature="):
            signature_mode = line.split("=", 1)[1].strip()
        elif line.startswith("TeamIdentifier="):
            team_identifier = line.split("=", 1)[1].strip()
        elif line.startswith("CodeDirectory "):
            m = re.search(r"flags=0x[0-9a-fA-F]+\(([^)]*)\)", line)
            code_directory_flags = m.group(1) if m else line

    entitlements: dict = {}
    ent_raw = entitlements_proc.stdout.strip()
    if ent_raw and "<?xml" in ent_raw:
        xml_start = ent_raw.index("<?xml")
        try:
            entitlements = plistlib.loads(ent_raw[xml_start:].encode("utf-8"))
        except Exception:
            entitlements = {"_raw": ent_raw}

    pagezero_vmaddr = None
    pagezero_vmsize = None
    in_pagezero = False
    for line in otool.stdout.splitlines():
        stripped = line.strip()
        if stripped.startswith("segname "):
            in_pagezero = stripped == "segname __PAGEZERO"
        elif in_pagezero and stripped.startswith("vmaddr "):
            pagezero_vmaddr = stripped.split()[1]
        elif in_pagezero and stripped.startswith("vmsize "):
            pagezero_vmsize = stripped.split()[1]
            in_pagezero = False

    is_adhoc = signature_mode == "adhoc"
    has_cross_arch = bool(entitlements.get("com.apple.developer.cross-architecture-support", False))
    has_hardened_runtime = bool(code_directory_flags and "runtime" in code_directory_flags.split(","))

    return {
        "path": str(binary),
        "codesign_verify_ok": verify.returncode == 0,
        "codesign_verify_stderr": verify.stderr.strip(),
        "signature_mode": signature_mode,
        "is_adhoc": is_adhoc,
        "team_identifier": team_identifier,
        "code_directory_flags": code_directory_flags,
        "has_hardened_runtime": has_hardened_runtime,
        "entitlements": entitlements,
        "has_cross_architecture_support": has_cross_arch,
        "otool_pagezero": {
            "vmaddr": pagezero_vmaddr,
            "vmsize": pagezero_vmsize,
        },
    }


def compile_and_sign(
    out_bin: Path,
    *,
    extra_ldflags: list[str] | None = None,
    entitlements_plist: Path | None = None,
) -> dict:
    cmd = [
        "clang",
        "-arch", "arm64",
        "-std=gnu11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        str(HERE / "probe.c"),
        str(HERE / "x18_trampoline.S"),
        "-lpthread",
        "-o", str(out_bin),
    ]
    if extra_ldflags:
        cmd.extend(extra_ldflags)

    comp = run_capture(cmd, cwd=ROOT, timeout=60)
    result = {
        "compile_cmd": cmd,
        "compile_exit_code": comp.returncode,
        "compile_stdout": comp.stdout.strip(),
        "compile_stderr": comp.stderr.strip(),
        "codesign_cmd": None,
        "codesign_exit_code": None,
        "codesign_stderr": "",
        "built": False,
        "metadata": None,
    }
    if comp.returncode != 0:
        return result

    sign_cmd = ["codesign", "--force", "--sign", "-"]
    if entitlements_plist is not None:
        sign_cmd.extend(["--entitlements", str(entitlements_plist)])
    sign_cmd.append(str(out_bin))
    result["codesign_cmd"] = sign_cmd

    sign = run_capture(sign_cmd, cwd=ROOT, timeout=30)
    result["codesign_exit_code"] = sign.returncode
    result["codesign_stderr"] = sign.stderr.strip()
    if sign.returncode != 0:
        return result

    result["built"] = True
    result["metadata"] = inspect_binary_metadata(out_bin)
    return result


def exec_probe_json(
    check_id: str,
    category: str,
    binary: Path,
    args: list[str],
    logs_dir: Path,
    *,
    timeout: int = 60,
    signal_as_blocked_markers: tuple[str, ...] = (),
    signal_blocked_reason: str | None = None,
) -> dict:
    cmd = [str(binary), *args]
    stdout_path = logs_dir / f"{check_id}.stdout"
    stderr_path = logs_dir / f"{check_id}.stderr"

    try:
        proc = subprocess.run(cmd, cwd=str(ROOT), text=True, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        stdout_path.write_text((exc.stdout or "") if isinstance(exc.stdout, str) else "", encoding="utf-8")
        stderr_path.write_text((exc.stderr or "") if isinstance(exc.stderr, str) else "", encoding="utf-8")
        return {
            "id": check_id,
            "category": category,
            "status": "error",
            "classification": "execution_error",
            "summary": f"Probe timed out after {timeout}s",
            "command": cmd,
            "exit_code": None,
            "term_signal": None,
            "term_signal_name": None,
            "stdout_log": str(stdout_path),
            "stderr_log": str(stderr_path),
            "evidence": {},
        }
    except OSError as exc:
        stdout_path.write_text("", encoding="utf-8")
        stderr_path.write_text(str(exc) + "\n", encoding="utf-8")
        return {
            "id": check_id,
            "category": category,
            "status": "blocked" if exc.errno in (1, 13, 86) else "error",
            "classification": "missing_capability" if exc.errno in (1, 13, 86) else "execution_error",
            "summary": f"OS refused to launch probe: {exc}",
            "command": cmd,
            "exit_code": None,
            "term_signal": None,
            "term_signal_name": None,
            "os_errno": exc.errno,
            "stdout_log": str(stdout_path),
            "stderr_log": str(stderr_path),
            "evidence": {},
        }

    stdout_path.write_text(proc.stdout, encoding="utf-8")
    stderr_path.write_text(proc.stderr, encoding="utf-8")

    term_sig = -proc.returncode if proc.returncode < 0 else None
    term_sig_name = signal_name(term_sig) if term_sig is not None else None

    entry = {
        "id": check_id,
        "category": category,
        "command": cmd,
        "exit_code": proc.returncode,
        "term_signal": term_sig,
        "term_signal_name": term_sig_name,
        "stdout_log": str(stdout_path),
        "stderr_log": str(stderr_path),
        "evidence": {},
    }

    if term_sig is not None:
        combined = proc.stdout + "\n" + proc.stderr
        matched_marker = any(marker in combined for marker in signal_as_blocked_markers)
        if matched_marker or term_sig == signal.SIGKILL:
            entry["status"] = "blocked"
            entry["classification"] = "missing_capability"
            entry["summary"] = (
                f"Isolated child terminated by {term_sig_name} ({signal_blocked_reason or 'os_policy_denied'})"
            )
            entry["evidence"] = {
                "terminated_by_signal": term_sig_name,
                "reason": signal_blocked_reason or "os_policy_denied",
                "stderr_tail": proc.stderr.strip()[-400:],
            }
        else:
            entry["status"] = "failed"
            entry["classification"] = "assertion_failed"
            entry["summary"] = f"Isolated child crashed unexpectedly with {term_sig_name}"
            entry["evidence"] = {
                "terminated_by_signal": term_sig_name,
                "stderr_tail": proc.stderr.strip()[-400:],
            }
        return entry

    lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip()]
    parsed = None
    if lines:
        try:
            parsed = json.loads(lines[-1])
        except json.JSONDecodeError:
            parsed = None

    if not isinstance(parsed, dict):
        entry["status"] = "error"
        entry["classification"] = "execution_error"
        entry["summary"] = f"Probe exited {proc.returncode} without valid JSON output"
        entry["evidence"] = {
            "stdout_tail": proc.stdout.strip()[-400:],
            "stderr_tail": proc.stderr.strip()[-400:],
        }
        return entry

    entry["status"] = parsed.get("status", "error")
    entry["classification"] = parsed.get("classification", "execution_error")
    entry["evidence"] = parsed
    entry["summary"] = summarize_probe_evidence(check_id, parsed)
    return entry


def exec_ro_write_fault_probe(
    check_id: str,
    binary: Path,
    work_dir: Path,
    target: str,
    logs_dir: Path,
) -> dict:
    """Verify hardware read-only enforcement in an isolated child with ZERO signal handlers."""
    cmd = [str(binary), "shared-ro-write", str(work_dir), target]
    stdout_path = logs_dir / f"{check_id}.stdout"
    stderr_path = logs_dir / f"{check_id}.stderr"

    proc = subprocess.run(cmd, cwd=str(ROOT), text=True, capture_output=True, timeout=30)
    stdout_path.write_text(proc.stdout, encoding="utf-8")
    stderr_path.write_text(proc.stderr, encoding="utf-8")

    term_sig = -proc.returncode if proc.returncode < 0 else None
    term_sig_name = signal_name(term_sig) if term_sig is not None else None
    saw_ready = "READY_TO_WRITE_RO" in proc.stdout
    expected_fault = saw_ready and term_sig in (signal.SIGBUS, signal.SIGSEGV)

    if expected_fault:
        status = "passed"
        classification = "supported"
        summary = f"Write to read-only view '{target}' faulted in hardware with {term_sig_name} (no signal handler)"
    elif proc.returncode == 88 or "UNEXPECTED_WRITE_SUCCEEDED" in proc.stdout:
        status = "failed"
        classification = "assertion_failed"
        summary = f"Write to read-only view '{target}' unexpectedly succeeded without faulting"
    else:
        status = "failed"
        classification = "assertion_failed"
        summary = (
            f"Read-only write fault check '{target}' ended unexpectedly "
            f"(exit={proc.returncode}, signal={term_sig_name}, ready={saw_ready})"
        )

    return {
        "id": check_id,
        "category": "high_window_shared",
        "status": status,
        "classification": classification,
        "summary": summary,
        "command": cmd,
        "exit_code": proc.returncode,
        "term_signal": term_sig,
        "term_signal_name": term_sig_name,
        "stdout_log": str(stdout_path),
        "stderr_log": str(stderr_path),
        "evidence": {
            "target_view": target,
            "saw_ready_marker": saw_ready,
            "expected_hardware_fault": expected_fault,
            "stdout": proc.stdout.strip(),
            "stderr": proc.stderr.strip(),
        },
    }


def summarize_probe_evidence(check_id: str, ev: dict) -> str:
    chk = ev.get("check", check_id)
    status = ev.get("status", "unknown")
    if chk == "page":
        ps = ev.get("sysconf_pagesize")
        sub = ev.get("subpages_per_host_page")
        sub_unsup = ev.get("subpage_hw_prot_unsupported")
        return f"Host page size {ps} bytes ({sub}x Windows 4 KiB pages; 4 KiB hardware mprotect unsupported={sub_unsup})"
    if chk == "page_4k_spawn":
        diag = ev.get("diagnosis") or ev.get("reason")
        return (
            f"4 KiB spawn mode {status}: {diag} "
            f"(spawn_rc={ev.get('posix_spawn_rc')}, child_sig={ev.get('child_term_signal')}, "
            f"child_ps={ev.get('child_reported_pagesize')})"
        )
    if chk == "low_k_reserve":
        diag = ev.get("diagnosis")
        kr = (ev.get("mach_vm_map_fixed") or {}).get("kern_return_name")
        pz = (ev.get("pagezero") or {}).get("vmsize")
        return f"K=0x7FFE0000 non-overwriting reserve {status}: {diag} (mach_vm_map={kr}, __PAGEZERO={pz})"
    if chk == "conflict_control":
        kr = (ev.get("mach_vm_map_fixed_on_occupied") or {}).get("kern_return_name")
        intact = ev.get("sentinel_intact_after_conflict")
        retry = (ev.get("mach_vm_map_fixed_after_unmap") or {}).get("exact_addr")
        return f"Conflict control {status}: occupied={kr}, sentinel_intact={intact}, reserve_after_unmap={retry}"
    if chk == "high_window_shared":
        win = ev.get("window") or {}
        sv = ev.get("shared_views") or {}
        return (
            f"4 GiB window B={win.get('base')} ({win.get('method')}, rss_delta={win.get('rss_delta_bytes')}B), "
            f"S={sv.get('native_s_addr')}, B+K={sv.get('window_bk_addr')}, "
            f"coherence_mismatches={sv.get('lockstep_mismatches')}, time_advanced={sv.get('time_advanced')}"
        )
    if chk == "jit_map_jit":
        if status == "passed":
            return (
                f"MAP_JIT execute+rewrite+MT passed "
                f"(wp_supported={ev.get('write_protect_supported')}, fn1={ev.get('fn1_result')}, fn2={ev.get('fn2_patch_result')})"
            )
        return f"MAP_JIT {status}: errno={ev.get('mmap_errno')} ({ev.get('mmap_errno_name')})"
    if chk == "jit_wx_mprotect":
        if status == "passed":
            return f"Non-MAP_JIT RW->RX->RW->RX execute+rewrite passed (fn1={ev.get('fn1_result')}, fn2={ev.get('fn2_patch_result')})"
        return f"Non-MAP_JIT W^X {status}: stage={ev.get('stage')}, errno={ev.get('mprotect_errno')}"
    if chk == "jit_rwx_anon":
        if status == "passed":
            return f"Anonymous RWX without MAP_JIT allowed and executed (fn1={ev.get('fn1_result')})"
        return f"Anonymous RWX without MAP_JIT {status}: errno={ev.get('mmap_errno')} ({ev.get('mmap_errno_name')})"
    if chk == "x18_api":
        return (
            f"x18 API symbols present={ev.get('os_set_custom_x18_abi_enabled_present')}, "
            f"initial_enabled={ev.get('initial_custom_x18_abi_enabled')}, "
            f"os_cross_arch_x86_64={ev.get('os_cross_arch_x86_64_supported')}"
        )
    if chk == "x18_toggle":
        return (
            f"Isolated custom x18 toggle {status}: "
            f"before={ev.get('enabled_before')}, during={ev.get('enabled_during')}, after={ev.get('enabled_after')}"
        )
    if chk == "x18_preemption_persistence":
        return (
            f"Isolated x18 preemption persistence {status}: {ev.get('diagnosis')} "
            f"(dropped={ev.get('trials_dropped')}/{ev.get('trials_run')}, "
            f"total_invol_csw={ev.get('total_delta_involuntary_csw')}, "
            f"post_state_intact={ev.get('all_post_state_intact')})"
        )
    if chk == "x18_abi":
        return (
            f"Isolated {ev.get('worker_threads')}-thread x18 ABI {status}: "
            f"mismatches={ev.get('total_x18_mismatches')}, unix_failures={ev.get('total_unix_failures')}, "
            f"roundtrips={ev.get('total_syscall_roundtrips')}/{ev.get('expected_syscall_roundtrips')}, "
            f"nested={ev.get('total_nested_callbacks')}/{ev.get('expected_nested_callbacks')}, "
            f"csw=(vol:{ev.get('delta_voluntary_csw')}, invol:{ev.get('delta_involuntary_csw')})"
        )
    if chk == "thread_tsd_teb_control":
        return (
            f"Isolated {ev.get('worker_threads')}-thread POSIX TSD TEB control {status}: "
            f"mismatches={ev.get('total_tsd_mismatches')}, roundtrips={ev.get('total_syscall_roundtrips')}, "
            f"nested={ev.get('total_nested_callbacks')}, "
            f"csw=(vol:{ev.get('delta_voluntary_csw')}, invol:{ev.get('delta_involuntary_csw')})"
        )
    return f"{chk}: {status}"


def compute_low_k_vs_conflict_distinction(low_k_check: dict, conflict_check: dict) -> dict:
    low_ev = low_k_check.get("evidence") or {}
    conf_ev = conflict_check.get("evidence") or {}
    low_reg = low_ev.get("region_at_k") or {}
    conf_reg = conf_ev.get("region_at_control") or {}
    low_pz = low_ev.get("pagezero") or {}

    low_diag = low_ev.get("diagnosis")
    low_covers = bool(low_reg.get("covers_query"))
    low_kr = (low_ev.get("mach_vm_map_fixed") or {}).get("kern_return_name")
    conf_kr = (conf_ev.get("mach_vm_map_fixed_on_occupied") or {}).get("kern_return_name")

    low_is_platform_reserved = (
        low_k_check.get("status") == "blocked"
        and low_diag in ("platform_reserved_pagezero_low_va", "platform_reserved_low_va")
    )
    low_is_reservable = low_k_check.get("status") == "passed"
    conflict_is_user_rw = bool(conf_ev.get("region_is_user_rw")) and (conflict_check.get("status") == "passed")
    conflict_reclaimed_after_unmap = bool(
        (conf_ev.get("mach_vm_map_fixed_after_unmap") or {}).get("exact_addr")
    )

    kr_differs = low_is_platform_reserved and (low_kr != conf_kr)
    distinguished = conflict_is_user_rw and conflict_reclaimed_after_unmap and (
        low_is_platform_reserved or low_is_reservable
    )

    return {
        "distinguished": distinguished,
        "kern_return_differs": kr_differs,
        "low_k_status": low_k_check.get("status"),
        "low_k_diagnosis": low_diag,
        "low_k_inside_pagezero": low_ev.get("k_inside_pagezero"),
        "low_k_pagezero_range": f"{low_pz.get('vmaddr')}..{low_pz.get('end')}" if low_pz.get("found") else None,
        "low_k_region_covers_k": low_covers,
        "low_k_covering_max_protection": low_reg.get("max_protection_str") if low_covers else None,
        "low_k_next_mapped_region_addr": None if low_covers else low_reg.get("region_addr"),
        "low_k_mach_vm_map_kr": low_kr,
        "conflict_status": conflict_check.get("status"),
        "conflict_above_pagezero": conf_ev.get("above_pagezero"),
        "conflict_region_covers_c": bool(conf_reg.get("covers_query")),
        "conflict_protection": conf_reg.get("protection_str"),
        "conflict_max_protection": conf_reg.get("max_protection_str"),
        "conflict_mach_vm_map_kr": conf_kr,
        "conflict_reclaimed_after_unmap": conflict_reclaimed_after_unmap,
    }


def worst_status(statuses: list[str]) -> str:
    if "error" in statuses:
        return "error"
    if "failed" in statuses:
        return "failed"
    if "blocked" in statuses:
        return "blocked"
    return "passed"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help=f"Directory for build artifacts, logs, and JSON report (default: {DEFAULT_OUT_DIR})",
    )
    parser.add_argument(
        "--strict-mode",
        choices=("all", "no-failures"),
        default="all",
        help=(
            "'all' (default): exit with 4-state status across core capabilities "
            "(0=passed, 1=failed, 2=blocked when any core capability is missing, 3=error); "
            "'no-failures': exit 0 when failed==0 and error==0 even if platform capabilities are blocked"
        ),
    )
    args = parser.parse_args()

    out_dir = args.out_dir.resolve()
    bin_dir = out_dir / "bin"
    logs_dir = out_dir / "logs"
    tmp_dir = out_dir / "tmp"
    for d in (out_dir, bin_dir, logs_dir, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)

    env_info = collect_environment()

    if sys.platform != "darwin" or platform.machine() != "arm64":
        report = {
            "schema_version": 1,
            "suite": "guest-apple-b1",
            "environment": env_info,
            "binaries": {},
            "checks": [],
            "summary": {
                "overall_status": "blocked",
                "verdicts": {
                    "identity_fixed_k_layout": "blocked",
                    "relocated_high_window_with_x18_pe": "blocked",
                    "relocated_high_window_non_x18_host_primitives": "blocked",
                },
                "passed_checks": [],
                "missing_capabilities": [
                    {
                        "id": "host_platform",
                        "reason": f"Requires macOS arm64, found {sys.platform}/{platform.machine()}",
                    }
                ],
                "failed_checks": [],
                "error_checks": [],
            },
        }
        report_path = out_dir / "report.json"
        report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"Report written to {report_path} (overall_status=blocked)")
        return EXIT_CODES["blocked"]

    # Standard non-restricted JIT entitlements plist matching platforms/macos/umeshu/entitlements.plist.
    jit_plist = out_dir / "adhoc-jit-entitlements.plist"
    jit_plist.write_bytes(
        plistlib.dumps(
            {
                "com.apple.security.cs.allow-jit": True,
                "com.apple.security.cs.allow-unsigned-executable-memory": True,
            }
        )
    )

    # Build 4 binaries into target/harness/guest-apple/bin/:
    #   1. adhoc_plain: default __PAGEZERO (4 GiB), ad-hoc signed, NO entitlements
    #   2. adhoc_jit_entitlements: default __PAGEZERO (4 GiB), ad-hoc + standard JIT entitlements
    #   3. adhoc_small_pagezero: -Wl,-pagezero_size,0x10000, ad-hoc signed, NO entitlements
    #   4. adhoc_layout_emulation: -Wl,-x86_64_layout_emulation, ad-hoc signed, NO entitlements
    bin_plain = bin_dir / "guest-apple-probe-adhoc"
    bin_jit = bin_dir / "guest-apple-probe-adhoc-jit"
    bin_small_pz = bin_dir / "guest-apple-probe-small-pagezero"
    bin_layout_emu = bin_dir / "guest-apple-probe-layout-emulation"

    builds = {
        "adhoc_plain": compile_and_sign(bin_plain),
        "adhoc_jit_entitlements": compile_and_sign(bin_jit, entitlements_plist=jit_plist),
        "adhoc_small_pagezero": compile_and_sign(
            bin_small_pz, extra_ldflags=["-Wl,-pagezero_size,0x10000"]
        ),
        "adhoc_layout_emulation": compile_and_sign(
            bin_layout_emu, extra_ldflags=["-Wl,-x86_64_layout_emulation"]
        ),
    }

    checks: list[dict] = []

    if not builds["adhoc_plain"]["built"] or not builds["adhoc_jit_entitlements"]["built"]:
        checks.append(
            {
                "id": "build_probe_binaries",
                "category": "build",
                "status": "error",
                "classification": "execution_error",
                "summary": "Failed to compile or ad-hoc sign primary native probe binaries",
                "evidence": {
                    "adhoc_plain": builds["adhoc_plain"],
                    "adhoc_jit_entitlements": builds["adhoc_jit_entitlements"],
                },
            }
        )
        report = {
            "schema_version": 1,
            "suite": "guest-apple-b1",
            "environment": env_info,
            "binaries": builds,
            "checks": checks,
            "summary": {
                "overall_status": "error",
                "verdicts": {
                    "identity_fixed_k_layout": "error",
                    "relocated_high_window_with_x18_pe": "error",
                    "relocated_high_window_non_x18_host_primitives": "error",
                },
                "passed_checks": [],
                "missing_capabilities": [],
                "failed_checks": [],
                "error_checks": ["build_probe_binaries"],
            },
        }
        report_path = out_dir / "report.json"
        report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"Report written to {report_path} (overall_status=error)")
        return EXIT_CODES["error"]

    # 0. Verify ad-hoc normal signing invariants on primary binaries.
    plain_meta = builds["adhoc_plain"]["metadata"]
    jit_meta = builds["adhoc_jit_entitlements"]["metadata"]
    signing_ok = (
        plain_meta["codesign_verify_ok"]
        and plain_meta["is_adhoc"]
        and not plain_meta["has_cross_architecture_support"]
        and not plain_meta["has_hardened_runtime"]
        and jit_meta["codesign_verify_ok"]
        and jit_meta["is_adhoc"]
        and not jit_meta["has_cross_architecture_support"]
        and not jit_meta["has_hardened_runtime"]
    )
    checks.append(
        {
            "id": "signing_invariant_adhoc",
            "category": "signing",
            "status": "passed" if signing_ok else "failed",
            "classification": "supported" if signing_ok else "assertion_failed",
            "summary": (
                "Verified ad-hoc normal signing without Hardened Runtime or cross-architecture-support entitlement"
                if signing_ok
                else "Ad-hoc normal signing invariant check failed"
            ),
            "evidence": {
                "adhoc_plain": plain_meta,
                "adhoc_jit_entitlements": jit_meta,
            },
        }
    )

    # 1. Host page size & 4 KiB subpage granularity + 4 KiB spawn contrast
    page_chk = exec_probe_json("page", "page", bin_plain, ["page"], logs_dir)
    page_4k_chk = exec_probe_json(
        "page_4k_spawn", "page_contrast", bin_plain, ["spawn-4k", str(bin_plain)], logs_dir
    )
    checks.extend([page_chk, page_4k_chk])

    # 2. Low-address K=0x7FFE0000 non-overwriting reservation + link-option contrasts
    low_k_chk = exec_probe_json("low_k_reserve", "low_k_reserve", bin_plain, ["low-k"], logs_dir)
    checks.append(low_k_chk)

    if builds["adhoc_small_pagezero"]["built"]:
        low_k_small_chk = exec_probe_json(
            "low_k_reserve_small_pagezero",
            "low_k_reserve_contrast",
            bin_small_pz,
            ["low-k"],
            logs_dir,
            signal_blocked_reason="kernel_rejected_small_pagezero_adhoc",
        )
    else:
        low_k_small_chk = {
            "id": "low_k_reserve_small_pagezero",
            "category": "low_k_reserve_contrast",
            "status": "blocked",
            "classification": "missing_capability",
            "summary": "Linker/codesign rejected -Wl,-pagezero_size,0x10000 on arm64 macOS",
            "command": builds["adhoc_small_pagezero"]["compile_cmd"],
            "exit_code": builds["adhoc_small_pagezero"]["compile_exit_code"],
            "term_signal": None,
            "term_signal_name": None,
            "evidence": {
                "compile_stderr": builds["adhoc_small_pagezero"]["compile_stderr"],
                "codesign_stderr": builds["adhoc_small_pagezero"]["codesign_stderr"],
            },
        }
    checks.append(low_k_small_chk)

    if builds["adhoc_layout_emulation"]["built"]:
        low_k_emu_chk = exec_probe_json(
            "low_k_reserve_layout_emulation",
            "low_k_reserve_contrast",
            bin_layout_emu,
            ["low-k"],
            logs_dir,
            signal_blocked_reason="kernel_rejected_layout_emulation_adhoc",
        )
    else:
        low_k_emu_chk = {
            "id": "low_k_reserve_layout_emulation",
            "category": "low_k_reserve_contrast",
            "status": "blocked",
            "classification": "missing_capability",
            "summary": "Linker/codesign rejected -Wl,-x86_64_layout_emulation on arm64 macOS",
            "command": builds["adhoc_layout_emulation"]["compile_cmd"],
            "exit_code": builds["adhoc_layout_emulation"]["compile_exit_code"],
            "term_signal": None,
            "term_signal_name": None,
            "evidence": {
                "compile_stderr": builds["adhoc_layout_emulation"]["compile_stderr"],
                "codesign_stderr": builds["adhoc_layout_emulation"]["codesign_stderr"],
            },
        }
    checks.append(low_k_emu_chk)

    # 3. Normal mapping conflict control + explicit distinction from low-K platform reserve
    conflict_chk = exec_probe_json("conflict_control", "conflict_control", bin_plain, ["conflict"], logs_dir)
    checks.append(conflict_chk)

    distinction = compute_low_k_vs_conflict_distinction(low_k_chk, conflict_chk)
    checks.append(
        {
            "id": "low_k_vs_conflict_distinction",
            "category": "conflict_control",
            "status": "passed" if distinction["distinguished"] else "failed",
            "classification": "supported" if distinction["distinguished"] else "assertion_failed",
            "summary": (
                f"Distinguished low-K ({distinction['low_k_diagnosis']}, kr={distinction['low_k_mach_vm_map_kr']}, "
                f"covers_k={distinction['low_k_region_covers_k']}, pagezero={distinction['low_k_pagezero_range']}) "
                f"from normal conflict (kr={distinction['conflict_mach_vm_map_kr']}, "
                f"prot={distinction['conflict_protection']}/{distinction['conflict_max_protection']}, "
                f"reclaimed_after_unmap={distinction['conflict_reclaimed_after_unmap']})"
            ),
            "evidence": distinction,
        }
    )

    # 4. Real high-address 4 GiB window + same-origin shared section read-only two views (S & B+K)
    hws_chk = exec_probe_json(
        "high_window_shared", "high_window_shared", bin_plain, ["high-window-shared", str(tmp_dir)], logs_dir
    )
    ro_fault_s = exec_ro_write_fault_probe("shared_ro_write_fault_s", bin_plain, tmp_dir, "s", logs_dir)
    ro_fault_bk = exec_ro_write_fault_probe("shared_ro_write_fault_bk", bin_plain, tmp_dir, "bk", logs_dir)
    checks.extend([hws_chk, ro_fault_s, ro_fault_bk])

    # 5. Executable JIT under plain ad-hoc and ad-hoc + standard JIT entitlements
    jit_map_plain = exec_probe_json(
        "jit_map_jit_adhoc_plain",
        "jit",
        bin_plain,
        ["jit-map-jit"],
        logs_dir,
        signal_blocked_reason="jit_execution_denied_by_os",
    )
    jit_wx_plain = exec_probe_json(
        "jit_wx_mprotect_adhoc_plain",
        "jit",
        bin_plain,
        ["jit-wx-mprotect"],
        logs_dir,
        signal_blocked_reason="wx_mprotect_execution_denied_by_os",
    )
    jit_rwx_plain = exec_probe_json(
        "jit_rwx_anon_adhoc_plain",
        "jit_contrast",
        bin_plain,
        ["jit-rwx-anon"],
        logs_dir,
        signal_blocked_reason="anon_rwx_denied_by_os",
    )
    jit_map_ent = exec_probe_json(
        "jit_map_jit_adhoc_jit_entitlements",
        "jit",
        bin_jit,
        ["jit-map-jit"],
        logs_dir,
        signal_blocked_reason="jit_execution_denied_by_os",
    )
    jit_wx_ent = exec_probe_json(
        "jit_wx_mprotect_adhoc_jit_entitlements",
        "jit",
        bin_jit,
        ["jit-wx-mprotect"],
        logs_dir,
        signal_blocked_reason="wx_mprotect_execution_denied_by_os",
    )
    jit_rwx_ent = exec_probe_json(
        "jit_rwx_anon_adhoc_jit_entitlements",
        "jit_contrast",
        bin_jit,
        ["jit-rwx-anon"],
        logs_dir,
        signal_blocked_reason="anon_rwx_denied_by_os",
    )
    checks.extend([jit_map_plain, jit_wx_plain, jit_rwx_plain, jit_map_ent, jit_wx_ent, jit_rwx_ent])

    # 6. x18 thread environment in isolated child processes (zero signal handlers) + POSIX TSD control
    x18_api = exec_probe_json("x18_api", "x18", bin_plain, ["x18-api"], logs_dir)
    checks.append(x18_api)

    if x18_api["status"] == "passed":
        x18_toggle = exec_probe_json(
            "x18_toggle",
            "x18",
            bin_plain,
            ["x18-toggle"],
            logs_dir,
            signal_as_blocked_markers=("BEFORE_ENABLE_CUSTOM_X18",),
            signal_blocked_reason="os_set_custom_x18_abi_enabled_denied_under_adhoc",
        )
        checks.append(x18_toggle)

        if x18_toggle["status"] == "passed":
            x18_preempt_plain = exec_probe_json(
                "x18_preemption_persistence_adhoc_plain",
                "x18",
                bin_plain,
                ["x18-preempt"],
                logs_dir,
                timeout=60,
            )
            x18_preempt_jit = exec_probe_json(
                "x18_preemption_persistence_adhoc_jit",
                "x18_contrast",
                bin_jit,
                ["x18-preempt"],
                logs_dir,
                timeout=60,
            )
            checks.extend([x18_preempt_plain, x18_preempt_jit])

            if x18_preempt_plain["status"] == "passed":
                x18_abi = exec_probe_json(
                    "x18_multithread_abi", "x18", bin_plain, ["x18-abi"], logs_dir, timeout=60
                )
            else:
                x18_abi = {
                    "id": "x18_multithread_abi",
                    "category": "x18",
                    "status": "blocked" if x18_preempt_plain["status"] == "blocked" else "failed",
                    "classification": (
                        "missing_capability"
                        if x18_preempt_plain["status"] == "blocked"
                        else "assertion_failed"
                    ),
                    "summary": (
                        "Blocked: custom x18 ABI is cleared to 0x0 / disabled by kernel on first involuntary "
                        "context switch under ad-hoc signing; dereferencing [x18] across preemption is unsafe"
                        if x18_preempt_plain["status"] == "blocked"
                        else f"Skipped x18_multithread_abi because x18_preemption_persistence was {x18_preempt_plain['status']}"
                    ),
                    "command": None,
                    "exit_code": None,
                    "term_signal": None,
                    "term_signal_name": None,
                    "evidence": {
                        "depends_on": "x18_preemption_persistence_adhoc_plain",
                        "preemption_status": x18_preempt_plain["status"],
                        "preemption_diagnosis": (x18_preempt_plain.get("evidence") or {}).get("diagnosis"),
                    },
                }
            checks.append(x18_abi)
        else:
            x18_preempt_plain = {
                "id": "x18_preemption_persistence_adhoc_plain",
                "category": "x18",
                "status": "blocked" if x18_toggle["status"] == "blocked" else "failed",
                "classification": (
                    "missing_capability" if x18_toggle["status"] == "blocked" else "assertion_failed"
                ),
                "summary": f"Skipped because x18_toggle was {x18_toggle['status']}",
                "command": None,
                "exit_code": None,
                "term_signal": None,
                "term_signal_name": None,
                "evidence": {"depends_on": "x18_toggle", "x18_toggle_status": x18_toggle["status"]},
            }
            x18_abi = {
                "id": "x18_multithread_abi",
                "category": "x18",
                "status": x18_preempt_plain["status"],
                "classification": x18_preempt_plain["classification"],
                "summary": f"Skipped because x18_toggle was {x18_toggle['status']}",
                "command": None,
                "exit_code": None,
                "term_signal": None,
                "term_signal_name": None,
                "evidence": {"depends_on": "x18_toggle", "x18_toggle_status": x18_toggle["status"]},
            }
            checks.extend([x18_preempt_plain, x18_abi])
    else:
        for skip_id in ("x18_toggle", "x18_preemption_persistence_adhoc_plain", "x18_multithread_abi"):
            checks.append(
                {
                    "id": skip_id,
                    "category": "x18",
                    "status": "blocked" if x18_api["status"] == "blocked" else "failed",
                    "classification": (
                        "missing_capability" if x18_api["status"] == "blocked" else "assertion_failed"
                    ),
                    "summary": f"Skipped {skip_id} because x18_api was {x18_api['status']}",
                    "command": None,
                    "exit_code": None,
                    "term_signal": None,
                    "term_signal_name": None,
                    "evidence": {"depends_on": "x18_api", "x18_api_status": x18_api["status"]},
                }
            )
        x18_preempt_plain = checks[-2]
        x18_abi = checks[-1]

    tsd_control = exec_probe_json(
        "thread_tsd_teb_control", "x18_control", bin_plain, ["thread-tsd"], logs_dir, timeout=60
    )
    checks.append(tsd_control)

    # Explicitly partition results into passed / missing_capabilities (blocked) / failed / error.
    passed_checks = [c["id"] for c in checks if c["status"] == "passed"]
    missing_capabilities = [
        {"id": c["id"], "category": c["category"], "summary": c["summary"]}
        for c in checks
        if c["status"] == "blocked"
    ]
    failed_checks = [
        {"id": c["id"], "category": c["category"], "summary": c["summary"]}
        for c in checks
        if c["status"] == "failed"
    ]
    error_checks = [
        {"id": c["id"], "category": c["category"], "summary": c["summary"]}
        for c in checks
        if c["status"] == "error"
    ]

    by_id = {c["id"]: c for c in checks}

    non_x18_relocated_primitives = [
        "signing_invariant_adhoc",
        "page",
        "conflict_control",
        "low_k_vs_conflict_distinction",
        "high_window_shared",
        "shared_ro_write_fault_s",
        "shared_ro_write_fault_bk",
        "jit_map_jit_adhoc_plain",
        "jit_wx_mprotect_adhoc_plain",
        "jit_map_jit_adhoc_jit_entitlements",
        "jit_wx_mprotect_adhoc_jit_entitlements",
        "thread_tsd_teb_control",
    ]
    relocated_non_x18_verdict = worst_status([by_id[k]["status"] for k in non_x18_relocated_primitives])
    relocated_with_x18_verdict = worst_status(
        [
            relocated_non_x18_verdict,
            x18_api["status"],
            by_id["x18_toggle"]["status"],
            x18_preempt_plain["status"],
            x18_abi["status"],
        ]
    )
    identity_fixed_k_verdict = worst_status(
        [low_k_chk["status"], jit_map_plain["status"], x18_preempt_plain["status"], x18_abi["status"]]
    )
    overall_core_status = worst_status(
        [identity_fixed_k_verdict, relocated_with_x18_verdict]
    )
    if error_checks:
        overall_core_status = "error"
    elif failed_checks:
        overall_core_status = "failed"

    report = {
        "schema_version": 1,
        "suite": "guest-apple-b1",
        "environment": env_info,
        "binaries": builds,
        "checks": checks,
        "summary": {
            "overall_status": overall_core_status,
            "strict_mode": args.strict_mode,
            "verdicts": {
                "identity_fixed_k_layout": identity_fixed_k_verdict,
                "relocated_high_window_with_x18_pe": relocated_with_x18_verdict,
                "relocated_high_window_non_x18_host_primitives": relocated_non_x18_verdict,
                "host_page_16k_confirmed": page_chk["status"],
                "page_4k_spawn_adhoc": page_4k_chk["status"],
                "low_k_fixed_reserve_adhoc": low_k_chk["status"],
                "low_k_vs_conflict_distinguished": distinction["distinguished"],
                "high_window_4gib_and_shared_ro_views": worst_status(
                    [hws_chk["status"], ro_fault_s["status"], ro_fault_bk["status"]]
                ),
                "jit_map_jit_adhoc_plain": jit_map_plain["status"],
                "jit_wx_mprotect_adhoc_plain": jit_wx_plain["status"],
                "jit_rwx_anon_adhoc_plain": jit_rwx_plain["status"],
                "x18_custom_abi_context_switch_adhoc": x18_preempt_plain["status"],
                "thread_tsd_teb_control_adhoc": tsd_control["status"],
            },
            "counts": {
                "total": len(checks),
                "passed": len(passed_checks),
                "blocked_missing_capability": len(missing_capabilities),
                "failed": len(failed_checks),
                "error": len(error_checks),
            },
            "passed_checks": passed_checks,
            "missing_capabilities": missing_capabilities,
            "failed_checks": failed_checks,
            "error_checks": error_checks,
        },
    }

    report_path = out_dir / "report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print("=== Umeshu B1 macOS arm64 Native Capability Probe (ad-hoc signing) ===")
    print(f"Host: {env_info.get('cpu_brand')} | {env_info.get('platform')}")
    print(f"Report: {report_path}")
    for c in checks:
        print(f"  [{c['status'].upper():7s}] {c['id']}: {c['summary']}")
    print("---")
    print(
        f"Summary: overall={overall_core_status} | "
        f"relocated_non_x18_primitives={relocated_non_x18_verdict} | "
        f"relocated_with_x18_pe={relocated_with_x18_verdict} | "
        f"identity_fixed_k={identity_fixed_k_verdict} | "
        f"passed={len(passed_checks)} blocked={len(missing_capabilities)} "
        f"failed={len(failed_checks)} error={len(error_checks)}"
    )

    if args.strict_mode == "no-failures":
        if error_checks:
            return EXIT_CODES["error"]
        if failed_checks:
            return EXIT_CODES["failed"]
        return EXIT_CODES["passed"]

    return EXIT_CODES[overall_core_status]


if __name__ == "__main__":
    raise SystemExit(main())
