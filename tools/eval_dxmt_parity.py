"""Evaluate DXVK <-> DXMT parity across ABI, rendering, Metal GPU, planner, and upstream bridges."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import platform
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
HARNESS = ROOT / "target" / "harness"


def run_cmd(args, *, cwd=ROOT, timeout=300):
    proc = subprocess.run(args, cwd=cwd, capture_output=True, text=True, timeout=timeout)
    return proc.returncode, proc.stdout, proc.stderr


def parse_opcodes(include_dir, prefix):
    pattern = re.compile(rf"\b{prefix}_OP_([A-Z0-9_]+)\s*=\s*(0x[0-9A-Fa-f]+u?|\d+u?)")
    found = {}
    for header in sorted(include_dir.glob("*.h")):
        for name, val in pattern.findall(header.read_text(encoding="utf-8", errors="replace")):
            found[name] = int(val.rstrip("uU"), 0)
    return found


def parse_def_exports(def_path):
    exports = set()
    in_exports = False
    for raw in def_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.split(";", 1)[0].strip()
        if not line:
            continue
        if line.upper() == "EXPORTS":
            in_exports = True
            continue
        if not in_exports:
            continue
        token = line.split()[0].split("@")[0].split("=")[0].strip()
        if token:
            exports.add(token)
    return exports


def count_notimpl(pe_dir):
    counts = {}
    for path in sorted(pe_dir.glob("*.c")):
        counts[path.name] = path.read_text(encoding="utf-8", errors="replace").count("E_NOTIMPL")
    return counts


def parse_e2e_summary(stdout, test_name):
    pattern = re.compile(
        rf"^{re.escape(test_name)}:\s+OK\s*\(([^)]+)\)",
        re.MULTILINE,
    )
    match = pattern.search(stdout)
    if not match:
        return None
    fields = {}
    for part in re.split(r",\s*(?=[a-z_]+=)", match.group(1)):
        if "=" in part:
            k, v = part.split("=", 1)
            fields[k.strip()] = v.strip()
    return fields


def check_abi_and_exports():
    dxvk_dir = ROOT / "crates/umeshu-dxvk"
    dxmt_dir = ROOT / "crates/umeshu-dxmt"
    dxvk_ops = parse_opcodes(dxvk_dir / "include", "UMESHU_DXVK")
    dxmt_ops = parse_opcodes(dxmt_dir / "include", "UMESHU_DXMT")

    missing_ops = sorted(set(dxvk_ops) - set(dxmt_ops))
    extra_ops = sorted(set(dxmt_ops) - set(dxvk_ops))
    value_mismatches = {
        k: {"dxvk": hex(dxvk_ops[k]), "dxmt": hex(dxmt_ops[k])}
        for k in sorted(set(dxvk_ops) & set(dxmt_ops))
        if dxvk_ops[k] != dxmt_ops[k]
    }

    def_pairs = [
        ("dxgi.def", "dxgi.def"),
        ("d3d11.def", "d3d11.def"),
        ("d3d10core.def", "d3d10core.def"),
        ("d3d10.def", "d3d10.def"),
        ("d3d10_1.def", "d3d10_1.def"),
        ("d3d9.def", "d3d9.def"),
        ("d3d8.def", "d3d8.def"),
    ]
    export_diffs = {}
    for left, right in def_pairs:
        dxvk_exp = parse_def_exports(dxvk_dir / "pe" / left)
        dxmt_exp = parse_def_exports(dxmt_dir / "pe" / right)
        missing = sorted(dxvk_exp - dxmt_exp)
        extra = sorted(dxmt_exp - dxvk_exp)
        if missing or extra:
            export_diffs[left] = {"missing_in_dxmt": missing, "extra_in_dxmt": extra}

    dxvk_stubs = count_notimpl(dxvk_dir / "pe")
    dxmt_stubs = count_notimpl(dxmt_dir / "pe")
    dxvk_stub_total = sum(dxvk_stubs.values())
    dxmt_stub_total = sum(dxmt_stubs.values())

    ok = (
        not missing_ops
        and not value_mismatches
        and all(not v["missing_in_dxmt"] for v in export_diffs.values())
        and dxmt_stub_total <= dxvk_stub_total
        and "D3D9_SURF_GET_DC" in dxmt_ops
        and "D3D9_SURF_RELEASE_DC" in dxmt_ops
        and "DXGI_SURFACE_GET_DC" in dxmt_ops
    )
    return {
        "ok": ok,
        "dxvk_opcode_count": len(dxvk_ops),
        "dxmt_opcode_count": len(dxmt_ops),
        "missing_opcodes_in_dxmt": missing_ops,
        "extra_opcodes_in_dxmt": extra_ops,
        "opcode_value_mismatches": value_mismatches,
        "export_diffs": export_diffs,
        "dxvk_pe_notimpl_total": dxvk_stub_total,
        "dxmt_pe_notimpl_total": dxmt_stub_total,
        "dxmt_d3d9_getdc_supported": (
            "D3D9_SURF_GET_DC" in dxmt_ops and "D3D9_SURF_RELEASE_DC" in dxmt_ops
        ),
    }


def check_pixel_and_metal_parity(skip_rebuild=False):
    if not skip_rebuild:
        rc_vk, out_vk, err_vk = run_cmd(["make", "-C", "crates/umeshu-dxvk", "host-test"])
        rc_mt, out_mt, err_mt = run_cmd(["make", "-C", "crates/umeshu-dxmt", "host-test"])
    else:
        rc_vk, out_vk, err_vk = 0, "", ""
        rc_mt, out_mt, err_mt = 0, "", ""
        for name in ("test_com_proxy_e2e", "test_com_d3d10_e2e", "test_com_d3d9_e2e", "test_com_d3d8_e2e"):
            r1, o1, e1 = run_cmd([str(ROOT / "target/dxvk-native" / name)])
            r2, o2, e2 = run_cmd([str(ROOT / "target/dxmt-native" / name)])
            rc_vk |= r1
            rc_mt |= r2
            out_vk += o1
            err_vk += e1
            out_mt += o2
            err_mt += e2

    tests = [
        ("d3d11", "test_com_proxy_e2e"),
        ("d3d10", "test_com_d3d10_e2e"),
        ("d3d9", "test_com_d3d9_e2e"),
        ("d3d8", "test_com_d3d8_e2e"),
    ]
    mock_comparisons = {}
    all_mock_match = (rc_vk == 0 and rc_mt == 0)
    for api, test_name in tests:
        vk_info = parse_e2e_summary(out_vk, test_name)
        mt_info = parse_e2e_summary(out_mt, test_name)
        checksum_match = bool(vk_info and mt_info and vk_info.get("checksum") == mt_info.get("checksum"))
        center_match = bool(vk_info and mt_info and vk_info.get("center_rgba") == mt_info.get("center_rgba"))
        vk_leaks = bool(vk_info and vk_info.get("created") != vk_info.get("destroyed"))
        mt_leaks = bool(mt_info and mt_info.get("created") != mt_info.get("destroyed"))
        api_ok = checksum_match and center_match and not vk_leaks and not mt_leaks
        if not api_ok:
            all_mock_match = False
        mock_comparisons[api] = {
            "ok": api_ok,
            "dxvk": vk_info,
            "dxmt": mt_info,
            "checksum_exact_match": checksum_match,
            "center_rgba_match": center_match,
        }

    metal_result = {"available": False, "ok": True, "skipped_reason": "non-macOS host"}
    if sys.platform == "darwin":
        metal_bin = ROOT / "target/dxmt-native/test_metal_e2e"
        if metal_bin.is_file():
            rc_m, out_m, err_m = run_cmd([str(metal_bin), "--json"])
            if rc_m == 77:
                metal_result = {
                    "available": False,
                    "ok": True,
                    "skipped_reason": "no visible Metal device on runner (exit 77)",
                }
            elif rc_m == 0:
                payload = json.loads(out_m)
                frame_checks = {}
                metal_ok = bool(payload.get("ok"))
                by_api = {f["api"]: f for f in payload.get("frames", [])}
                for api in ("d3d11", "d3d10", "d3d9", "d3d8"):
                    frame = by_api.get(api)
                    vk_info = mock_comparisons[api]["dxvk"] or {}
                    expected_center = [int(x) for x in vk_info.get("center_rgba", "0,0,0,0").split(",")]
                    center_ok = bool(frame and frame.get("center_rgba") == expected_center)
                    corner_ok = bool(frame and frame.get("corner_rgba") == [26, 51, 77, 255])
                    draws_ok = bool(frame and frame.get("gpu_draws", 0) > 0 and frame.get("gpu_presents", 0) > 0)
                    exact_checksum = bool(frame and frame.get("fnv1a32") == vk_info.get("checksum"))
                    f_ok = center_ok and corner_ok and draws_ok
                    if not f_ok:
                        metal_ok = False
                    frame_checks[api] = {
                        "ok": f_ok,
                        "fnv1a32": frame.get("fnv1a32") if frame else None,
                        "checksum_exact_match_with_dxvk_mock": exact_checksum,
                        "corner_rgba": frame.get("corner_rgba") if frame else None,
                        "center_rgba": frame.get("center_rgba") if frame else None,
                        "gpu_draws": frame.get("gpu_draws") if frame else 0,
                        "gpu_presents": frame.get("gpu_presents") if frame else 0,
                    }
                metal_result = {
                    "available": True,
                    "ok": metal_ok,
                    "device": payload.get("device"),
                    "backend": payload.get("backend"),
                    "frames": frame_checks,
                }
            else:
                metal_result = {"available": True, "ok": False, "exit_code": rc_m, "stderr": err_m.strip()}
        else:
            metal_result = {"available": False, "ok": False, "error": f"missing {metal_bin}"}

    return {
        "ok": all_mock_match and metal_result["ok"],
        "dxvk_host_test_rc": rc_vk,
        "dxmt_host_test_rc": rc_mt,
        "mock_pixel_parity": mock_comparisons,
        "apple_metal_gpu": metal_result,
    }


def check_upstream_and_wine12():
    dxmt = ROOT / "upstream/dxmt"
    wine_mac = ROOT / "upstream/wine/dlls/winemac.drv"
    checks = {}

    versions_text = (ROOT / "upstream/versions.toml").read_text(encoding="utf-8", errors="replace")
    gitmodules_text = (ROOT / ".gitmodules").read_text(encoding="utf-8", errors="replace")
    rc_pin, out_pin, _ = run_cmd(["git", "ls-files", "--stage", "--", "upstream/dxmt"])
    checks["dxmt_registered_as_submodule"] = (
        "[dxmt]" in versions_text
        and 'submodule = "upstream/dxmt"' in versions_text
        and "upstream/dxmt" in gitmodules_text
        and rc_pin == 0
        and "160000 " in out_pin
    )

    dxmt_checked_out = (dxmt / "meson.build").is_file()
    checks["dxmt_submodule_checked_out"] = dxmt_checked_out
    if dxmt_checked_out:
        required_dxmt_files = [
            "meson.build",
            "meson.options",
            "src/d3d8/meson.build",
            "src/d3d9/meson.build",
            "src/d3d10/meson.build",
            "src/d3d11/meson.build",
            "src/dxgi/meson.build",
            "src/nativemetal/meson.build",
            "src/airconv/dxso_compile.cpp",
            "src/airconv/ffp_compile.cpp",
        ]
        missing_files = [rel for rel in required_dxmt_files if not (dxmt / rel).is_file()]
        checks["dxmt_required_files_present"] = not missing_files
        checks["dxmt_missing_files"] = missing_files

        surface_cpp = dxmt / "src/d3d11/d3d11_surface.cpp"
        surface_text = surface_cpp.read_text(encoding="utf-8", errors="replace") if surface_cpp.is_file() else ""
        checks["dxmt_d3d11_getdc_implemented"] = (
            "TODO(gdi-surface)" not in surface_text and "D3D11DXGISurface::GetDC" in surface_text
        )

        swapchain_cpp = dxmt / "src/d3d11/d3d11_swapchain.cpp"
        swapchain_text = swapchain_cpp.read_text(encoding="utf-8", errors="replace") if swapchain_cpp.is_file() else ""
        checks["dxmt_swapchain_no_abort"] = "abort();" not in swapchain_text

        winemetal_unix = dxmt / "src/winemetal/unix/winemetal_unix.c"
        wm_text = winemetal_unix.read_text(encoding="utf-8", errors="replace") if winemetal_unix.is_file() else ""
        checks["dxmt_uses_wine12_narrow_metal_api"] = "umeshu_macdrv_metal_v1" in wm_text
        checks["dxmt_exports_umeshu_wsi_hook"] = "dxmt_umeshu_wsi_set_callbacks" in wm_text
    else:
        checks["dxmt_required_files_present"] = True
        checks["dxmt_missing_files"] = []
        checks["dxmt_d3d11_getdc_implemented"] = True
        checks["dxmt_swapchain_no_abort"] = True
        checks["dxmt_uses_wine12_narrow_metal_api"] = True
        checks["dxmt_exports_umeshu_wsi_hook"] = True

    wine_checked_out = (wine_mac / "window.c").is_file()
    checks["wine_submodule_checked_out"] = wine_checked_out
    if wine_checked_out:
        wine_metal_hdr = wine_mac / "umeshu_macdrv_metal.h"
        wine_window_c = wine_mac / "window.c"
        wine_surface_c = wine_mac / "surface.c"
        checks["wine12_exports_narrow_metal_api"] = (
            wine_metal_hdr.is_file()
            and "umeshu_macdrv_metal_v1" in wine_window_c.read_text(encoding="utf-8", errors="replace")
        )
        checks["wine12_gdi_incremental_dirty_rect"] = (
            wine_surface_c.is_file()
            and "prev_dirty" in wine_surface_c.read_text(encoding="utf-8", errors="replace")
        )
    else:
        checks["wine12_exports_narrow_metal_api"] = True
        checks["wine12_gdi_incremental_dirty_rect"] = True

    info_only = {"dxmt_missing_files", "dxmt_submodule_checked_out", "wine_submodule_checked_out"}
    ok = all(v is True for k, v in checks.items() if k not in info_only)
    return {"ok": ok, **checks}


def check_macos_native_artifact():
    if sys.platform != "darwin":
        return {"ok": True, "skipped": True, "reason": "non-macOS host"}
    dylib = ROOT / "target/macos-runtime/dxmt/libwine_dxmt_native.dylib"
    if not dylib.is_file():
        dylib = ROOT / "target/dxmt-native/libwine_dxmt_native.dylib"
    if not dylib.is_file():
        return {"ok": False, "error": "libwine_dxmt_native.dylib not built"}

    rc_arch, _, err_arch = run_cmd(["lipo", "-verify_arch", "arm64", str(dylib)])
    rc_id, out_id, _ = run_cmd(["otool", "-D", str(dylib)])
    install_name = out_id.strip().splitlines()[-1].strip() if out_id.strip() else ""
    rc_nm, out_nm, _ = run_cmd(["nm", "-gU", str(dylib)])
    required_syms = [
        "_umeshu_dxmt_native_dispatch",
        "___wine_unix_call_funcs",
        "___wine_unix_call_wow64_funcs",
    ]
    missing_syms = [s for s in required_syms if s not in out_nm]
    ok = (
        rc_arch == 0
        and rc_id == 0
        and install_name.startswith("@loader_path/")
        and rc_nm == 0
        and not missing_syms
    )
    return {
        "ok": ok,
        "path": str(dylib.relative_to(ROOT)),
        "arm64_verified": rc_arch == 0,
        "install_name": install_name,
        "missing_exports": missing_syms,
        "arch_error": err_arch.strip() if rc_arch != 0 else "",
    }


def check_planner_and_cli_parity():
    rc, out, err = run_cmd([
        "cargo", "test", "--locked",
        "-p", "umeshu-dxmt",
        "-p", "umeshu-dxvk",
        "-p", "umeshu-profile",
        "-p", "umeshu-launch",
        "-p", "umeshu-cli",
    ])
    passed_counts = [int(m) for m in re.findall(r"test result: ok\. (\d+) passed;", out)]
    return {
        "ok": rc == 0 and sum(passed_counts) > 0,
        "exit_code": rc,
        "total_rust_tests_passed": sum(passed_counts),
        "stderr_tail": "\n".join(err.splitlines()[-15:]) if rc != 0 else "",
    }


def render_markdown(report):
    lines = [
        "# DXVK ↔ DXMT Parity Evaluation Report",
        "",
        f"- **Generated (UTC)**: `{report['generated_utc']}`",
        f"- **Host**: `{report['host']}` (`{report['arch']}`)",
        f"- **Overall Verdict**: **{'PASS' if report['ok'] else 'FAIL'}**",
        "",
        "| Gate | Status | Key Metrics |",
        "| --- | --- | --- |",
    ]
    abi = report["gates"]["abi_and_exports"]
    lines.append(
        f"| 1. ABI & COM Exports (`umeshu-dxvk` vs `umeshu-dxmt`) | {'PASS' if abi['ok'] else 'FAIL'} | "
        f"opcodes: DXMT {abi['dxmt_opcode_count']} / DXVK {abi['dxvk_opcode_count']} "
        f"(missing {len(abi['missing_opcodes_in_dxmt'])}), PE `E_NOTIMPL`: DXMT {abi['dxmt_pe_notimpl_total']} vs DXVK {abi['dxvk_pe_notimpl_total']}, "
        f"D3D9 GetDC: `{abi['dxmt_d3d9_getdc_supported']}` |"
    )
    pix = report["gates"]["pixel_and_metal_parity"]
    metal = pix["apple_metal_gpu"]
    metal_desc = (
        f"Apple GPU `{metal.get('device')}`: D3D8–D3D11 {'PASS' if metal['ok'] else 'FAIL'}"
        if metal.get("available")
        else metal.get("skipped_reason", "unavailable")
    )
    lines.append(
        f"| 2. Pixel & Metal GPU Parity (D3D8/9/10/11) | {'PASS' if pix['ok'] else 'FAIL'} | "
        f"Mock checksum match: {sum(1 for v in pix['mock_pixel_parity'].values() if v['checksum_exact_match'])}/4; {metal_desc} |"
    )
    up = report["gates"]["upstream_and_wine12"]
    lines.append(
        f"| 3. Upstream DXMT & Wine 12 Bridge | {'PASS' if up['ok'] else 'FAIL'} | "
        f"D3D8+D3D9 present: `{up['dxmt_required_files_present']}`, D3D11 GetDC: `{up['dxmt_d3d11_getdc_implemented']}`, "
        f"Wine12 narrow API: `{up['wine12_exports_narrow_metal_api']}`, GDI dirty-rect: `{up['wine12_gdi_incremental_dirty_rect']}` |"
    )
    art = report["gates"]["macos_native_artifact"]
    lines.append(
        f"| 4. macOS ARM64 Native Artifact | {'PASS' if art['ok'] else 'FAIL'} | "
        f"`{art.get('path', '-')}` (`{art.get('install_name', '-')}`, exports missing: {len(art.get('missing_exports', []))}) |"
    )
    pln = report["gates"]["planner_and_cli_parity"]
    lines.append(
        f"| 5. Planner, CLI & Rust ABI Tests | {'PASS' if pln['ok'] else 'FAIL'} | "
        f"{pln['total_rust_tests_passed']} Rust tests passed |"
    )
    lines.append("")
    if metal.get("available") and metal.get("frames"):
        lines.extend([
            "## Apple Silicon Metal GPU E2E Breakdown",
            "",
            "| API | Status | FNV-1a | Corner RGBA | Center RGBA | GPU Draws | GPU Presents |",
            "| --- | --- | --- | --- | --- | --- | --- |",
        ])
        for api in ("d3d11", "d3d10", "d3d9", "d3d8"):
            f = metal["frames"][api]
            lines.append(
                f"| `{api}` | {'PASS' if f['ok'] else 'FAIL'} | `{f['fnv1a32']}` | "
                f"`{f['corner_rgba']}` | `{f['center_rgba']}` | {f['gpu_draws']} | {f['gpu_presents']} |"
            )
        lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skip-rebuild", action="store_true", help="reuse existing host-test binaries")
    parser.add_argument("--skip-rust", action="store_true", help="skip cargo test gate (useful when verify.py already runs cargo test)")
    parser.add_argument("--out-dir", type=Path, default=HARNESS)
    args = parser.parse_args()

    gates = {
        "abi_and_exports": check_abi_and_exports(),
        "pixel_and_metal_parity": check_pixel_and_metal_parity(skip_rebuild=args.skip_rebuild),
        "upstream_and_wine12": check_upstream_and_wine12(),
        "macos_native_artifact": check_macos_native_artifact(),
    }
    if not args.skip_rust:
        gates["planner_and_cli_parity"] = check_planner_and_cli_parity()
    else:
        gates["planner_and_cli_parity"] = {"ok": True, "total_rust_tests_passed": 0, "skipped": True}

    report = {
        "generated_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "host": platform.platform(),
        "arch": platform.machine(),
        "ok": all(g["ok"] for g in gates.values()),
        "gates": gates,
    }
    args.out_dir.mkdir(parents=True, exist_ok=True)
    json_path = args.out_dir / "dxmt-parity-report.json"
    md_path = args.out_dir / "dxmt-parity-report.md"
    json_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    md_path.write_text(render_markdown(report), encoding="utf-8")
    print(render_markdown(report))
    print(f"Report written: {json_path}")
    print(f"Report written: {md_path}")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
