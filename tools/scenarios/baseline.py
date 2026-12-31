"""Audited baseline management (Windows reference vs Umeshu historical) and cross-version comparison."""

from __future__ import annotations

import json
import time
from pathlib import Path
from typing import Any

from . import (
    SCHEMA_VERSION,
    VERDICT_BLOCKED,
    VERDICT_ERROR,
    VERDICT_FAILED,
    VERDICT_PASSED,
    ScenarioSchemaError,
)

BASELINE_TYPES = frozenset({"windows_reference", "umeshu_historical"})


def _normalize_run_summary(data: dict[str, Any]) -> dict[str, dict[str, Any]]:
    """Extract per-scenario outcome records from either a matrix-result.json, baseline, or single result.json."""
    if "scenarios" in data and isinstance(data["scenarios"], dict):
        out: dict[str, dict[str, Any]] = {}
        for sid, rec in data["scenarios"].items():
            out[sid] = {
                "scenario_id": sid,
                "status": rec.get("status", VERDICT_ERROR),
                "critical": bool(rec.get("critical", False)),
                "flaky": bool(rec.get("flaky", False)),
                "repeats": int(rec.get("repeats", 1)),
                "passed_repeats": int(rec.get("passed_repeats", 1 if rec.get("status") == VERDICT_PASSED else 0)),
                "last_reason": rec.get("last_reason") or (rec.get("verdict") or {}).get("reason"),
            }
        return out
    if "scenario_id" in data and "status" in data:
        sid = str(data["scenario_id"])
        st = str(data["status"])
        return {
            sid: {
                "scenario_id": sid,
                "status": st,
                "critical": bool((data.get("target") or {}).get("critical", False)),
                "flaky": False,
                "repeats": 1,
                "passed_repeats": 1 if st == VERDICT_PASSED else 0,
                "last_reason": (data.get("verdict") or {}).get("reason"),
            }
        }
    raise ScenarioSchemaError("Unrecognized run/matrix/baseline JSON structure")


def _extract_fingerprint(data: dict[str, Any]) -> dict[str, Any]:
    if isinstance(data.get("fingerprint"), dict):
        return dict(data["fingerprint"])
    env = data.get("environment") if isinstance(data.get("environment"), dict) else {}
    return {
        "driver": env.get("driver"),
        "sampling_mode": env.get("sampling_mode"),
        "device": env.get("host_platform"),
    }


def create_baseline(
    source_run: dict[str, Any],
    out_path: Path,
    *,
    baseline_type: str,
    version: str,
    approved_by: str,
    review_note: str,
    critical_ids: list[str] | None = None,
    fingerprint_extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Create a reviewed baseline JSON file separating `windows_reference` from `umeshu_historical`."""
    if baseline_type not in BASELINE_TYPES:
        raise ScenarioSchemaError(f"baseline_type must be one of {sorted(BASELINE_TYPES)}, got {baseline_type!r}")
    if not approved_by or not approved_by.strip():
        raise ScenarioSchemaError("Baseline creation requires non-empty `approved_by` reviewer")
    if not review_note or not review_note.strip():
        raise ScenarioSchemaError("Baseline creation requires non-empty `review_note`")

    scenarios = _normalize_run_summary(source_run)
    crit_set = set(critical_ids or [])
    for sid in crit_set:
        if sid in scenarios:
            scenarios[sid]["critical"] = True

    fp = _extract_fingerprint(source_run)
    if fingerprint_extra:
        fp.update(fingerprint_extra)

    payload = {
        "schema_version": SCHEMA_VERSION,
        "baseline_type": baseline_type,
        "version": version,
        "fingerprint": fp,
        "audit": {
            "approved_by": approved_by.strip(),
            "review_note": review_note.strip(),
            "approved_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
            "history": [
                {
                    "action": "create",
                    "version": version,
                    "approved_by": approved_by.strip(),
                    "review_note": review_note.strip(),
                    "at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
                }
            ],
        },
        "scenarios": scenarios,
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return payload


def update_baseline(
    baseline_path: Path,
    source_run: dict[str, Any],
    *,
    version: str,
    approved_by: str,
    review_note: str,
    expected_baseline_type: str | None = None,
) -> dict[str, Any]:
    """Update an existing baseline ONLY with explicit reviewer approval, preserving type separation & audit trail."""
    if not baseline_path.is_file():
        raise ScenarioSchemaError(f"Baseline file does not exist: {baseline_path}")
    if not approved_by or not approved_by.strip():
        raise ScenarioSchemaError("Unreviewed baseline update rejected: `approved_by` is required")
    if not review_note or not review_note.strip():
        raise ScenarioSchemaError("Unreviewed baseline update rejected: `review_note` is required")

    existing = json.loads(baseline_path.read_text(encoding="utf-8"))
    btype = existing.get("baseline_type")
    if btype not in BASELINE_TYPES:
        raise ScenarioSchemaError(f"Existing baseline has invalid baseline_type {btype!r}")
    if expected_baseline_type and btype != expected_baseline_type:
        raise ScenarioSchemaError(
            f"Refusing to mix baseline types: file is {btype!r}, update requested {expected_baseline_type!r}"
        )

    new_scenarios = _normalize_run_summary(source_run)
    # Preserve critical flags from existing baseline so critical gates can't be silently dropped.
    for sid, old_rec in (existing.get("scenarios") or {}).items():
        if old_rec.get("critical") and sid in new_scenarios:
            new_scenarios[sid]["critical"] = True

    history = list((existing.get("audit") or {}).get("history", []))
    now = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    history.append(
        {
            "action": "update",
            "from_version": existing.get("version"),
            "to_version": version,
            "approved_by": approved_by.strip(),
            "review_note": review_note.strip(),
            "at": now,
        }
    )
    updated = {
        "schema_version": SCHEMA_VERSION,
        "baseline_type": btype,
        "version": version,
        "fingerprint": _extract_fingerprint(source_run),
        "audit": {
            "approved_by": approved_by.strip(),
            "review_note": review_note.strip(),
            "approved_at": now,
            "history": history,
        },
        "scenarios": new_scenarios,
    }
    baseline_path.write_text(json.dumps(updated, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return updated


def compare_against_baseline(
    baseline: dict[str, Any],
    candidate: dict[str, Any],
    *,
    critical_ids: list[str] | None = None,
    strict_missing: bool = True,
    strict_flaky: bool = True,
) -> dict[str, Any]:
    """Compare candidate run/matrix against a baseline with strict regression, flakiness, and critical gates."""
    base_sc = _normalize_run_summary(baseline)
    cand_sc = _normalize_run_summary(candidate)
    crit_set = set(critical_ids or [])
    for sid, rec in base_sc.items():
        if rec.get("critical"):
            crit_set.add(sid)
    for sid, rec in cand_sc.items():
        if rec.get("critical"):
            crit_set.add(sid)

    b_fp = _extract_fingerprint(baseline)
    c_fp = _extract_fingerprint(candidate)
    fingerprint_mismatches: list[dict[str, Any]] = []
    for k in ("driver", "sampling_mode", "device", "manifest_digest", "seed_digest", "launch_plan_digest"):
        if k in b_fp and k in c_fp and b_fp[k] is not None and c_fp[k] is not None and b_fp[k] != c_fp[k]:
            fingerprint_mismatches.append({"field": k, "baseline": b_fp[k], "candidate": c_fp[k]})

    new_failures: list[dict[str, Any]] = []
    existing_failures: list[dict[str, Any]] = []
    fixed: list[dict[str, Any]] = []
    missing_samples: list[dict[str, Any]] = []
    flaky: list[dict[str, Any]] = []
    critical_failures: list[dict[str, Any]] = []
    passed_stable: list[str] = []

    all_ids = sorted(set(base_sc.keys()) | set(cand_sc.keys()))
    for sid in all_ids:
        b = base_sc.get(sid)
        c = cand_sc.get(sid)
        is_crit = sid in crit_set

        if c is None or c["status"] == VERDICT_BLOCKED:
            item = {
                "scenario_id": sid,
                "baseline_status": b["status"] if b else None,
                "candidate_status": c["status"] if c else "missing",
                "reason": c.get("last_reason") if c else "absent in candidate",
                "critical": is_crit,
            }
            missing_samples.append(item)
            if is_crit:
                critical_failures.append(item)
            continue

        if b is None or b["status"] == VERDICT_BLOCKED:
            missing_samples.append(
                {
                    "scenario_id": sid,
                    "baseline_status": b["status"] if b else "missing",
                    "candidate_status": c["status"],
                    "reason": "absent or blocked in baseline",
                    "critical": is_crit,
                }
            )
            if c["flaky"]:
                flaky.append({"scenario_id": sid, "candidate": c, "baseline": b})
            if is_crit and c["status"] != VERDICT_PASSED:
                critical_failures.append(
                    {
                        "scenario_id": sid,
                        "baseline_status": b["status"] if b else "missing",
                        "candidate_status": c["status"],
                        "reason": c.get("last_reason"),
                        "critical": True,
                    }
                )
            continue

        b_pass = b["status"] == VERDICT_PASSED
        c_pass = c["status"] == VERDICT_PASSED
        c_fail = c["status"] in (VERDICT_FAILED, VERDICT_ERROR)
        b_fail = b["status"] in (VERDICT_FAILED, VERDICT_ERROR)

        if c["flaky"] or b["flaky"]:
            flaky.append(
                {
                    "scenario_id": sid,
                    "baseline_flaky": b["flaky"],
                    "candidate_flaky": c["flaky"],
                    "baseline_passed": f"{b['passed_repeats']}/{b['repeats']}",
                    "candidate_passed": f"{c['passed_repeats']}/{c['repeats']}",
                }
            )

        if b_pass and c_fail:
            new_failures.append(
                {
                    "scenario_id": sid,
                    "baseline_status": b["status"],
                    "candidate_status": c["status"],
                    "reason": c.get("last_reason"),
                    "critical": is_crit,
                }
            )
        elif b_fail and c_fail:
            existing_failures.append(
                {
                    "scenario_id": sid,
                    "baseline_status": b["status"],
                    "candidate_status": c["status"],
                    "reason": c.get("last_reason"),
                    "critical": is_crit,
                }
            )
        elif b_fail and c_pass:
            fixed.append({"scenario_id": sid, "baseline_status": b["status"], "candidate_status": c["status"]})
        elif b_pass and c_pass and not c["flaky"]:
            passed_stable.append(sid)

        # Critical scenarios MUST strictly pass even if baseline also failed!
        if is_crit and (not c_pass or c["flaky"]):
            critical_failures.append(
                {
                    "scenario_id": sid,
                    "baseline_status": b["status"],
                    "candidate_status": c["status"],
                    "candidate_flaky": c["flaky"],
                    "reason": c.get("last_reason"),
                    "critical": True,
                }
            )

    gate_passed = (
        len(new_failures) == 0
        and len(critical_failures) == 0
        and (not strict_missing or len(missing_samples) == 0)
        and (not strict_flaky or len(flaky) == 0)
    )

    return {
        "schema_version": SCHEMA_VERSION,
        "baseline_type": baseline.get("baseline_type"),
        "baseline_version": baseline.get("version"),
        "passed": gate_passed,
        "fingerprint_mismatches": fingerprint_mismatches,
        "counts": {
            "total": len(all_ids),
            "passed_stable": len(passed_stable),
            "new_failures": len(new_failures),
            "existing_failures": len(existing_failures),
            "fixed": len(fixed),
            "missing_samples": len(missing_samples),
            "flaky": len(flaky),
            "critical_failures": len(critical_failures),
        },
        "new_failures": new_failures,
        "existing_failures": existing_failures,
        "fixed": fixed,
        "missing_samples": missing_samples,
        "flaky": flaky,
        "critical_failures": critical_failures,
        "passed_stable": passed_stable,
    }
