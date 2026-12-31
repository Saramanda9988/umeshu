"""Batch scenario matrix execution with repeat statistics, coverage tracking, and HTML reporting."""

from __future__ import annotations

import hashlib
import html
import json
import re
import tempfile
import time
from pathlib import Path
from typing import Any, Callable

from . import (
    SCHEMA_VERSION,
    VERDICT_BLOCKED,
    VERDICT_ERROR,
    VERDICT_FAILED,
    VERDICT_PASSED,
    ScenarioSchemaError,
)
from .drivers import AutomationDriver
from .report import build_environment_fingerprint
from .runner import HARNESS_DIR, ScenarioRunner
from .schema import REPO_ROOT


def load_matrix(path: Path) -> dict[str, Any]:
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScenarioSchemaError(f"Failed to read matrix file {path}: {exc}") from exc
    if not isinstance(raw, dict):
        raise ScenarioSchemaError(f"Matrix file {path} must be a JSON object")
    if raw.get("schema_version", 1) != SCHEMA_VERSION:
        raise ScenarioSchemaError(f"Unsupported matrix schema_version {raw.get('schema_version')!r}")
    entries = raw.get("scenarios")
    if not isinstance(entries, list) or not entries:
        raise ScenarioSchemaError(f"Matrix file {path} must define a non-empty 'scenarios' list")
    raw = dict(raw)
    raw["_matrix_path"] = str(path.resolve())
    return raw


def _resolve_scenario_path(entry_path: str, matrix_base: Path) -> Path:
    p = Path(entry_path)
    if p.is_absolute():
        return p
    cand = (matrix_base / p).resolve()
    if cand.is_file():
        return cand
    return (REPO_ROOT / p).resolve()


def render_matrix_html(out_dir: Path, matrix_result: dict[str, Any]) -> Path:
    rows = []
    for sid, sc in matrix_result.get("scenarios", {}).items():
        status = html.escape(str(sc.get("status", "")))
        flaky = "YES" if sc.get("flaky") else "no"
        crit = "CRITICAL" if sc.get("critical") else "-"
        counts = html.escape(json.dumps(sc.get("counts", {}), ensure_ascii=False))
        reason = html.escape(str(sc.get("last_reason") or ""))
        rows.append(
            f"<tr><td><code>{html.escape(sid)}</code></td><td>{crit}</td><td><b>{status}</b></td>"
            f"<td>{flaky}</td><td>{sc.get('passed_repeats')}/{sc.get('repeats')}</td>"
            f"<td><code>{counts}</code></td><td>{reason}</td></tr>"
        )
    cov = matrix_result.get("coverage", {})
    doc = f"""<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <title>Umeshu Scenario Matrix Report - {html.escape(str(matrix_result.get("matrix_id", "matrix")))}</title>
  <style>
    body {{ font-family: system-ui, sans-serif; background: #0d1016; color: #e5e7eb; margin: 24px; }}
    .card {{ background: #161b24; border: 1px solid #262e3d; border-radius: 12px; padding: 16px; margin-bottom: 18px; }}
    table {{ width: 100%; border-collapse: collapse; font-size: 13px; }}
    th, td {{ border-bottom: 1px solid #262e3d; padding: 8px; text-align: left; }}
  </style>
</head>
<body>
  <h1>场景矩阵报告：{html.escape(str(matrix_result.get("matrix_id", "matrix")))}</h1>
  <section class="card">
    <p>整体状态：<b>{html.escape(str(matrix_result.get("status")))}</b> ·
       仅 passed 计入通过：<b>{cov.get("passed_scenarios", 0)}/{cov.get("total_scenarios", 0)}</b> ·
       阻塞/缺席：<b>{len(cov.get("absent_or_blocked", []))}</b></p>
  </section>
  <section class="card">
    <table>
      <thead><tr><th>Scenario</th><th>Critical</th><th>Status</th><th>Flaky</th><th>Passed</th><th>Counts</th><th>Last Reason</th></tr></thead>
      <tbody>{"".join(rows)}</tbody>
    </table>
  </section>
</body>
</html>
"""
    p = out_dir / "matrix-report.html"
    p.write_text(doc, encoding="utf-8")
    return p


def run_matrix(
    matrix_or_path: dict[str, Any] | Path,
    driver_factory: Callable[[dict[str, Any]], AutomationDriver],
    *,
    manifest: dict[str, Any] | None = None,
    repeats: int | None = None,
    output_dir: Path | None = None,
    runtime_dir: Path | None = None,
    perf_mode: bool = False,
    allow_virtual: bool | None = None,
) -> dict[str, Any]:
    """Run all entries in a matrix across configured repeats and emit aggregate coverage & flakiness report."""
    matrix = load_matrix(matrix_or_path) if isinstance(matrix_or_path, Path) else dict(matrix_or_path)
    matrix_id = str(matrix.get("id", "matrix"))
    matrix_base = Path(matrix["_matrix_path"]).parent if "_matrix_path" in matrix else REPO_ROOT
    default_repeats = int(repeats if repeats is not None else matrix.get("repeats", 1))
    if default_repeats < 1:
        raise ScenarioSchemaError("Matrix repeats must be >= 1")

    HARNESS_DIR.mkdir(parents=True, exist_ok=True)
    safe_id = re.sub(r"[^A-Za-z0-9._-]+", "_", matrix_id).strip("_") or "matrix"
    out_root = output_dir.resolve() if output_dir else Path(tempfile.mkdtemp(prefix=f"matrix-{safe_id}-", dir=HARNESS_DIR))
    out_root.mkdir(parents=True, exist_ok=True)

    scenario_results: dict[str, dict[str, Any]] = {}
    absent_or_blocked: list[dict[str, Any]] = []
    driver_name = "unknown"
    sampling_mode = "perf_no_frame_capture" if perf_mode else "standard"

    for entry in matrix["scenarios"]:
        if isinstance(entry, str):
            entry_cfg: dict[str, Any] = {"path": entry}
        elif isinstance(entry, dict):
            entry_cfg = dict(entry)
        else:
            raise ScenarioSchemaError(f"Invalid matrix scenario entry: {entry!r}")

        sc_repeats = int(entry_cfg.get("repeats", default_repeats))
        is_critical = bool(entry_cfg.get("critical", False))
        sc_source: dict[str, Any] | Path
        if "inline" in entry_cfg and isinstance(entry_cfg["inline"], dict):
            sc_source = entry_cfg["inline"]
            fallback_id = str(sc_source.get("id", "inline"))
        else:
            sc_path = _resolve_scenario_path(str(entry_cfg["path"]), matrix_base)
            sc_source = sc_path
            fallback_id = entry_cfg.get("id") or sc_path.stem

        runs: list[dict[str, Any]] = []
        counts = {VERDICT_PASSED: 0, VERDICT_FAILED: 0, VERDICT_BLOCKED: 0, VERDICT_ERROR: 0}
        sid = fallback_id
        for rep in range(sc_repeats):
            drv = driver_factory(entry_cfg)
            driver_name = drv.platform_name
            rep_dir = out_root / f"{re.sub(r'[^A-Za-z0-9._-]+', '_', sid)}-r{rep + 1}"
            runner = ScenarioRunner(
                drv,
                manifest=manifest,
                output_dir=rep_dir,
                runtime_dir=runtime_dir,
                perf_mode=perf_mode,
                allow_virtual=allow_virtual,
            )
            res = runner.run(sc_source)
            sid = res.get("scenario_id") or sid
            if res.get("target", {}).get("critical"):
                is_critical = True
            st = res["status"]
            counts[st] = counts.get(st, 0) + 1
            runs.append(
                {
                    "repeat": rep + 1,
                    "status": st,
                    "counted_as_passed": st == VERDICT_PASSED,
                    "duration_ms": res.get("duration_ms"),
                    "reason": res.get("verdict", {}).get("reason"),
                    "host_abnormal": res.get("host_outcome", {}).get("abnormal"),
                    "primary_diagnostic": (res.get("host_outcome", {}).get("primary_event") or {}).get("code"),
                    "result_json": res.get("result_json_path"),
                    "target": res.get("target"),
                }
            )

        distinct = {r["status"] for r in runs}
        flaky = len(distinct) > 1
        if counts[VERDICT_PASSED] == sc_repeats:
            agg_status = VERDICT_PASSED
        elif counts[VERDICT_ERROR] > 0:
            agg_status = VERDICT_ERROR
        elif counts[VERDICT_FAILED] > 0:
            agg_status = VERDICT_FAILED
        else:
            agg_status = VERDICT_BLOCKED

        last_reason = next((r["reason"] for r in reversed(runs) if r["reason"]), None)
        if agg_status == VERDICT_BLOCKED:
            absent_or_blocked.append({"scenario_id": sid, "reason": last_reason})

        scenario_results[sid] = {
            "scenario_id": sid,
            "critical": is_critical,
            "repeats": sc_repeats,
            "passed_repeats": counts[VERDICT_PASSED],
            "pass_rate": round(counts[VERDICT_PASSED] / sc_repeats, 4),
            "flaky": flaky,
            "status": agg_status,
            "counted_as_passed": agg_status == VERDICT_PASSED,
            "counts": counts,
            "last_reason": last_reason,
            "runs": runs,
        }

    total = len(scenario_results)
    passed_sc = sum(1 for s in scenario_results.values() if s["status"] == VERDICT_PASSED)
    failed_sc = sum(1 for s in scenario_results.values() if s["status"] == VERDICT_FAILED)
    blocked_sc = sum(1 for s in scenario_results.values() if s["status"] == VERDICT_BLOCKED)
    error_sc = sum(1 for s in scenario_results.values() if s["status"] == VERDICT_ERROR)

    if error_sc > 0:
        overall = VERDICT_ERROR
    elif failed_sc > 0:
        overall = VERDICT_FAILED
    elif blocked_sc > 0:
        overall = VERDICT_BLOCKED
    else:
        overall = VERDICT_PASSED

    manifest_digest = hashlib.sha256(
        json.dumps(manifest or {}, sort_keys=True, ensure_ascii=False).encode("utf-8")
    ).hexdigest()

    result = {
        "schema_version": SCHEMA_VERSION,
        "matrix_id": matrix_id,
        "status": overall,
        "counted_as_passed": overall == VERDICT_PASSED,
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "output_dir": str(out_root),
        "fingerprint": {
            "driver": driver_name,
            "sampling_mode": sampling_mode,
            "manifest_digest": manifest_digest,
            "repeats": default_repeats,
            "device": matrix.get("device", "local"),
        },
        "coverage": {
            "total_scenarios": total,
            "passed_scenarios": passed_sc,
            "failed_scenarios": failed_sc,
            "blocked_scenarios": blocked_sc,
            "error_scenarios": error_sc,
            "pass_rate": round(passed_sc / max(1, total), 4),
            "absent_or_blocked": absent_or_blocked,
        },
        "scenarios": scenario_results,
        "environment": build_environment_fingerprint(driver_name=driver_name, sampling_mode=sampling_mode),
    }
    res_path = out_root / "matrix-result.json"
    res_path.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    html_path = render_matrix_html(out_root, result)
    result["matrix_result_json"] = str(res_path)
    result["matrix_report_html"] = str(html_path)
    return result
