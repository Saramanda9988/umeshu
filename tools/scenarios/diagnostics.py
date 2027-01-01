"""Structured diagnostics validation, attribution lookup, and exit/diagnostic assertions."""

from __future__ import annotations

from pathlib import Path
from typing import Any

VALID_SEVERITIES = frozenset({"info", "warning", "error", "fatal"})
VALID_COVERAGES = frozenset({"none", "partial", "full"})
COVERAGE_RANK = {"none": 0, "partial": 1, "full": 2}

GUEST_LAYOUT_STATES = frozenset({"requested", "active", "unknown"})
GUEST_ARCHES = frozenset({"x86", "x64", "unknown"})
GUEST32_MODES = frozenset({"identity", "window"})
SHARED_DATA_MODES = frozenset({"fixed", "relocated"})

# Guest address-space failure stages (matching crates/umeshu-host/src/diagnostic_wire.rs)
# that reflect missing environment, entitlement, page-size, VA-space, thread-ABI, or bridge
# capabilities and therefore classify as `blocked` rather than `failed`.
BLOCKED_GUEST_FAILURE_STAGES = frozenset(
    {
        "shared_reserve",
        "shared_remap",
        "guest_window_reserve",
        "guest_window_unsupported",
        "guest_page_protection",
        "guest_thread_abi",
        "guest_bridge_unsupported",
    }
)

# Stages that indicate ABI/version mismatches, out-of-window reverse translation errors,
# or alias mapping bugs and must classify as `failed`.
FAILED_GUEST_FAILURE_STAGES = frozenset(
    {
        "guest_abi",
        "guest_fex_abi",
        "guest_address_range",
        "guest_window_alias",
    }
)

STATUS_NOT_SUPPORTED_HEX = "0xc00000bb"
_DETAIL_PREDICATE_KEYS = frozenset({"eq", "ne", "gt", "gte", "lt", "lte", "in", "not_in"})
_GENERIC_HOST_EXIT_CODES = frozenset(
    {
        "host.process.exit",
        "host.process.signal",
        "host.session.failed",
        "host.backend.failed",
    }
)


def validate_diagnostics_payload(diag: Any) -> list[str]:
    """Validate structured `diagnostics` JSON against the Umeshu v1 contract."""
    issues: list[str] = []
    if diag is None:
        return issues
    if not isinstance(diag, dict):
        return [f"diagnostics must be an object, got {type(diag).__name__}"]
    if diag.get("schema_version") != 1:
        issues.append(f"diagnostics.schema_version must be 1, got {diag.get('schema_version')!r}")
    coverage = diag.get("coverage")
    if coverage is not None and coverage not in VALID_COVERAGES:
        issues.append(f"diagnostics.coverage invalid: {coverage!r}")
    dropped = diag.get("dropped_count", 0)
    if isinstance(dropped, bool) or not isinstance(dropped, int) or dropped < 0:
        issues.append(f"diagnostics.dropped_count must be non-negative int, got {dropped!r}")
    events = diag.get("events")
    if not isinstance(events, list):
        issues.append("diagnostics.events must be a list")
        return issues
    ids: set[int] = set()
    for idx, ev in enumerate(events):
        if not isinstance(ev, dict):
            issues.append(f"diagnostics.events[{idx}] must be an object")
            continue
        eid = ev.get("id")
        if isinstance(eid, bool) or not isinstance(eid, int):
            issues.append(f"diagnostics.events[{idx}].id must be int")
        elif eid in ids:
            issues.append(f"duplicate diagnostic event id {eid}")
        else:
            ids.add(eid)
        for req in ("phase", "source", "code", "severity"):
            if not isinstance(ev.get(req), str) or not ev.get(req):
                issues.append(f"diagnostics.events[{idx}].{req} must be non-empty string")
        sev = ev.get("severity")
        if isinstance(sev, str) and sev not in VALID_SEVERITIES:
            issues.append(f"diagnostics.events[{idx}].severity invalid: {sev!r}")
        if "elapsed_ms" in ev and (isinstance(ev["elapsed_ms"], bool) or not isinstance(ev["elapsed_ms"], (int, float)) or ev["elapsed_ms"] < 0):
            issues.append(f"diagnostics.events[{idx}].elapsed_ms must be >= 0")
        nc = ev.get("native_code")
        if nc is not None:
            if not isinstance(nc, dict) or not isinstance(nc.get("domain"), str) or "value" not in nc:
                issues.append(f"diagnostics.events[{idx}].native_code must contain 'domain' and 'value'")
    primary_id = diag.get("primary_id")
    if primary_id is not None and (type(primary_id) is not int or primary_id not in ids):
        issues.append(f"diagnostics.primary_id {primary_id!r} not found in events")
    return issues


def extract_primary_event(diag: dict[str, Any] | None) -> dict[str, Any] | None:
    if not isinstance(diag, dict):
        return None
    events = diag.get("events")
    if not isinstance(events, list) or not events:
        return None
    if "primary_id" in diag:
        pid = diag["primary_id"]
        if type(pid) is not int:
            return None
        return next((ev for ev in events if isinstance(ev, dict) and ev.get("id") == pid), None)
    # Only legacy reports without primary_id need a best-effort fallback.
    for sev in ("fatal", "error", "warning", "info"):
        for ev in events:
            if isinstance(ev, dict) and ev.get("severity") == sev:
                return ev
    return events[0] if isinstance(events[0], dict) else None


def summarize_host_outcome(result_obj: dict[str, Any] | None) -> dict[str, Any]:
    """Build the host-side outcome summary separate from the scenario verdict."""
    if not isinstance(result_obj, dict):
        return {
            "available": False,
            "exit_code": None,
            "signal": None,
            "abnormal": None,
            "stopped": None,
            "handed_off": None,
            "error": None,
            "summary": None,
            "primary_event": None,
            "linked_diagnostic_ids": [],
            "diagnostics_valid": True,
            "diagnostics_issues": [],
            "diagnostics": None,
        }
    diag = result_obj.get("diagnostics")
    issues = validate_diagnostics_payload(diag)
    primary = extract_primary_event(diag) if isinstance(diag, dict) else None
    event_ids = [
        ev["id"]
        for ev in (diag.get("events", []) if isinstance(diag, dict) and isinstance(diag.get("events"), list) else [])
        if isinstance(ev, dict) and isinstance(ev.get("id"), int)
    ]
    return {
        "available": True,
        "session_id": result_obj.get("session_id"),
        "exit_code": result_obj.get("exit_code"),
        "signal": result_obj.get("signal"),
        "abnormal": result_obj.get("abnormal"),
        "stopped": result_obj.get("stopped"),
        "handed_off": result_obj.get("handed_off"),
        "error": result_obj.get("error"),
        "summary": result_obj.get("summary"),
        "private_server_stopped": result_obj.get("private_server_stopped"),
        "primary_event": primary,
        "linked_diagnostic_ids": event_ids,
        "diagnostics_valid": len(issues) == 0,
        "diagnostics_issues": issues,
        "diagnostics": diag,
    }


def _exact_equal(actual: Any, expected: Any) -> bool:
    if isinstance(actual, bool) != isinstance(expected, bool):
        return False
    return actual == expected


def _match_detail_entry(actual_details: dict[str, Any], key: str, expected: Any) -> bool:
    if expected is None:
        return key not in actual_details or actual_details[key] is None
    if key not in actual_details:
        return False
    actual = actual_details[key]
    if (
        isinstance(expected, dict)
        and expected
        and not isinstance(actual, dict)
        and set(expected.keys()).issubset(_DETAIL_PREDICATE_KEYS)
    ):
        if "eq" in expected and not _exact_equal(actual, expected["eq"]):
            return False
        if "ne" in expected and _exact_equal(actual, expected["ne"]):
            return False
        for op in ("gt", "gte", "lt", "lte"):
            if op in expected:
                bound = expected[op]
                if (
                    isinstance(actual, bool)
                    or not isinstance(actual, (int, float))
                    or isinstance(bound, bool)
                    or not isinstance(bound, (int, float))
                ):
                    return False
                if op == "gt" and not (actual > bound):
                    return False
                if op == "gte" and not (actual >= bound):
                    return False
                if op == "lt" and not (actual < bound):
                    return False
                if op == "lte" and not (actual <= bound):
                    return False
        if "in" in expected:
            candidates = expected["in"]
            if not isinstance(candidates, list) or not any(_exact_equal(actual, c) for c in candidates):
                return False
        if "not_in" in expected:
            candidates = expected["not_in"]
            if not isinstance(candidates, list) or any(_exact_equal(actual, c) for c in candidates):
                return False
        return True
    return _exact_equal(actual, expected)


def _match_native_code(actual: Any, expected: dict[str, Any]) -> bool:
    if not isinstance(actual, dict):
        return False
    if "domain" in expected and str(actual.get("domain", "")).lower() != str(expected["domain"]).lower():
        return False
    if "value" in expected:
        if str(actual.get("value", "")).lower() != str(expected["value"]).lower():
            return False
    return True


def _match_event(ev: dict[str, Any], matcher: dict[str, Any]) -> bool:
    for field in (
        "code",
        "source",
        "phase",
        "severity",
        "process_role",
        "evidence",
        "module",
        "detail",
        "system_process",
    ):
        if field in matcher and not _exact_equal(ev.get(field), matcher[field]):
            return False
    if "native_code" in matcher:
        if not _match_native_code(ev.get("native_code"), matcher["native_code"]):
            return False
    if "details" in matcher:
        actual_details = ev.get("details")
        if not isinstance(actual_details, dict):
            return False
        for k, v in matcher["details"].items():
            if not _match_detail_entry(actual_details, k, v):
                return False
    if "absent_details" in matcher:
        actual_details = ev.get("details")
        if actual_details is not None:
            if not isinstance(actual_details, dict):
                return False
            for k in matcher["absent_details"]:
                if k in actual_details:
                    return False
    return True


def _safe_guest_layout_summary(events: list[dict[str, Any]]) -> list[dict[str, Any]]:
    summary: list[dict[str, Any]] = []
    for ev in events:
        if ev.get("code") != "guest_layout":
            continue
        details = ev.get("details") if isinstance(ev.get("details"), dict) else {}
        item: dict[str, Any] = {}
        if isinstance(ev.get("process_role"), str):
            item["process_role"] = ev["process_role"]
        if isinstance(ev.get("evidence"), str):
            item["evidence"] = ev["evidence"]
        for key in ("state", "guest_arch", "guest32_mode", "shared_data_mode", "host_page_size"):
            if key in details and not isinstance(details[key], (dict, list)):
                item[key] = details[key]
        summary.append(item)
    return summary


def classify_guest_address_space_event(ev: dict[str, Any] | None) -> str | None:
    """Classify a `guest_address_space_unavailable` diagnostic event as `'blocked'` or `'failed'`.

    Returns `None` for any event whose code is not `guest_address_space_unavailable`.
    Legacy records without a stage default to `'blocked'` (e.g. macOS missing Apple entitlement
    at `0x7FFE0000`). Capability-missing stages classify as `'blocked'`, while ABI mismatches,
    invalid config parameters, out-of-window reverse translations, and unknown stages classify as
    `'failed'`.
    """
    if not isinstance(ev, dict) or ev.get("code") != "guest_address_space_unavailable":
        return None
    details = ev.get("details")
    stage: Any = None
    if isinstance(details, dict) and "stage" in details:
        stage = details.get("stage")
    elif isinstance(ev.get("detail"), str) and ev["detail"]:
        stage = ev["detail"]

    if stage is None:
        return "blocked"
    if isinstance(stage, str) and stage in BLOCKED_GUEST_FAILURE_STAGES:
        return "blocked"
    if stage == "guest_config":
        native = ev.get("native_code")
        native_val = str(native.get("value", "")).lower() if isinstance(native, dict) else ""
        return "blocked" if native_val == STATUS_NOT_SUPPORTED_HEX else "failed"
    return "failed"


def classify_guest_address_space_outcome(
    result_obj: dict[str, Any] | None,
) -> tuple[dict[str, Any] | None, str | None]:
    """Inspect a terminal host result for a `guest_address_space_unavailable` cause.

    Checks `primary_event` first. When `primary_event` is absent or a generic host exit event
    (such as a parent launcher exiting non-zero after an early child `guest_failure` before
    `process_started`), also inspects non-system diagnostic events. A real `'failed'` stage always
    takes precedence over `'blocked'`.
    """
    if not isinstance(result_obj, dict):
        return None, None
    diag = result_obj.get("diagnostics")
    if not isinstance(diag, dict):
        return None, None
    primary = extract_primary_event(diag)
    if isinstance(primary, dict) and primary.get("code") == "guest_address_space_unavailable":
        return primary, classify_guest_address_space_event(primary)

    if primary is None or (
        isinstance(primary, dict)
        and primary.get("evidence") == "host"
        and primary.get("code") in _GENERIC_HOST_EXIT_CODES
    ):
        events = diag.get("events")
        if isinstance(events, list):
            first_blocked: dict[str, Any] | None = None
            for ev in events:
                if not isinstance(ev, dict):
                    continue
                if ev.get("system_process") is True or ev.get("process_role") == "system":
                    continue
                verdict = classify_guest_address_space_event(ev)
                if verdict == "failed":
                    return ev, "failed"
                if verdict == "blocked" and first_blocked is None:
                    first_blocked = ev
            if first_blocked is not None:
                return first_blocked, "blocked"
    return None, None


def has_unavailable_diagnostics(result_obj: dict[str, Any] | None) -> bool:
    """Return True if the host explicitly reported `host.diagnostics.unavailable` with no producer data."""
    if not isinstance(result_obj, dict):
        return False
    diag = result_obj.get("diagnostics")
    if not isinstance(diag, dict) or diag.get("producer_seen") is True:
        return False
    events = diag.get("events")
    if not isinstance(events, list):
        return False
    return any(
        isinstance(ev, dict) and ev.get("code") == "host.diagnostics.unavailable"
        for ev in events
    )


def requests_experimental_guest_mode(env_overrides: dict[str, Any] | None) -> bool:
    """Return True when launch env requests experimental `window` or `relocated` guest layout."""
    if not isinstance(env_overrides, dict):
        return False
    return (
        env_overrides.get("UMESHU_GUEST32_MODE") == "window"
        or env_overrides.get("UMESHU_SHARED_DATA_MODE") == "relocated"
    )


def verify_requested_guest_modes(
    env_overrides: dict[str, Any] | None,
    result_obj: dict[str, Any] | None,
) -> list[str]:
    """Verify that requested `window` or `relocated` guest modes produced matching active `guest_layout`.

    Prevents silent false-passes when an older runtime ignores `UMESHU_GUEST32_MODE` or
    `UMESHU_SHARED_DATA_MODE`. Returns a list of failure descriptions (empty on success).
    """
    if not requests_experimental_guest_mode(env_overrides):
        return []
    assert isinstance(env_overrides, dict)
    guest32_req = env_overrides.get("UMESHU_GUEST32_MODE")
    shared_req = env_overrides.get("UMESHU_SHARED_DATA_MODE")

    if not isinstance(result_obj, dict) or not isinstance(result_obj.get("diagnostics"), dict):
        return ["requested experimental guest mode requires structured diagnostics with active guest_layout"]

    diag = result_obj["diagnostics"]
    issues = validate_diagnostics_payload(diag)
    if issues:
        return [f"invalid diagnostics schema while verifying guest_layout: {iss}" for iss in issues]

    raw_events = [ev for ev in diag.get("events", []) if isinstance(ev, dict)]
    active_layouts = [
        ev
        for ev in raw_events
        if ev.get("code") == "guest_layout"
        and ev.get("evidence") == "producer"
        and ev.get("system_process") is not True
        and ev.get("process_role") != "system"
        and isinstance(ev.get("details"), dict)
        and ev["details"].get("state") == "active"
        and type(ev["details"].get("host_page_size")) is int
        and ev["details"]["host_page_size"] > 0
    ]

    failures: list[str] = []
    if guest32_req == "window":
        expected_shared = "relocated" if shared_req == "relocated" else "fixed"
        matched = [
            ev
            for ev in active_layouts
            if ev["details"].get("guest_arch") == "x86"
            and ev["details"].get("guest32_mode") == "window"
            and ev["details"].get("shared_data_mode") == expected_shared
        ]
        if not matched:
            failures.append(
                "missing active producer guest_layout confirming x86 window mode "
                f"(shared_data_mode={expected_shared}); observed guest_layout={_safe_guest_layout_summary(raw_events)!r}"
            )
        mismatched_game = [
            ev
            for ev in active_layouts
            if ev.get("process_role") == "game"
            and ev["details"].get("guest_arch") == "x86"
            and (
                ev["details"].get("guest32_mode") != "window"
                or ev["details"].get("shared_data_mode") != expected_shared
            )
        ]
        if mismatched_game:
            failures.append(
                "game process reported mismatched active guest_layout for requested window mode: "
                f"{_safe_guest_layout_summary(mismatched_game)!r}"
            )
    elif shared_req == "relocated":
        matched = [
            ev
            for ev in active_layouts
            if ev["details"].get("shared_data_mode") == "relocated"
            and (
                (ev["details"].get("guest_arch") == "x64" and "guest32_mode" not in ev["details"])
                or (
                    ev["details"].get("guest_arch") == "x86"
                    and ev["details"].get("guest32_mode") == "window"
                )
            )
        ]
        if not matched:
            failures.append(
                "missing active producer guest_layout confirming relocated shared_data_mode "
                f"with valid guest_arch; observed guest_layout={_safe_guest_layout_summary(raw_events)!r}"
            )
        mismatched_game = [
            ev
            for ev in active_layouts
            if ev.get("process_role") == "game"
            and ev["details"].get("shared_data_mode") != "relocated"
        ]
        if mismatched_game:
            failures.append(
                "game process reported mismatched active guest_layout for requested relocated mode: "
                f"{_safe_guest_layout_summary(mismatched_game)!r}"
            )

    return failures


def check_private_server_stopped(
    result_obj: dict[str, Any],
    events: list[dict[str, Any]],
    log_dir: Path | None,
) -> tuple[bool, str]:
    """Determine whether the private wineserver stopped cleanly based on result, events, and logs."""
    # An exit code or the presence of a log only proves that a wait was
    # attempted. Require explicit successful completion from this session.
    diag = result_obj.get("diagnostics")
    proof = result_obj.get("private_server_stopped")
    if isinstance(diag, dict):
        if proof is None:
            proof = diag.get("private_server_stopped")
        if diag.get("private_server_stopped") is False:
            return False, "diagnostics.private_server_stopped is false"
        for ev in diag.get("events") or []:
            if (isinstance(ev, dict) and ev.get("code") == "host.wineserver.stop_failed"
                    and ev.get("severity") in ("error", "fatal")):
                return False, "diagnostic reported wineserver cleanup failure"
    if proof is True:
        return True, "host confirmed private_server_stopped"
    return False, "missing positive evidence of private wineserver shutdown"


def assert_exit_and_diagnostics(
    result_obj: dict[str, Any] | None,
    events: list[dict[str, Any]],
    log_dir: Path | None,
    expectation: dict[str, Any],
) -> dict[str, Any]:
    """Evaluate `assert_exit` criteria against host terminal result and structured diagnostics."""
    failures: list[str] = []
    if result_obj is None:
        return {
            "passed": False,
            "failures": ["missing terminal result.json / exited event"],
            "linked_diagnostic_ids": [],
        }

    if "code" in expectation:
        exp_code = expectation["code"]
        act_code = result_obj.get("exit_code")
        if isinstance(exp_code, list):
            if act_code not in exp_code:
                failures.append(f"exit_code {act_code!r} not in expected {exp_code!r}")
        elif act_code != exp_code:
            failures.append(f"exit_code {act_code!r} != expected {exp_code!r}")

    if "abnormal" in expectation:
        if result_obj.get("abnormal") != expectation["abnormal"]:
            failures.append(f"abnormal {result_obj.get('abnormal')!r} != expected {expectation['abnormal']!r}")
    elif "code" in expectation and expectation["code"] == 0:
        if result_obj.get("abnormal") is True:
            failures.append("expected normal exit (code 0), but host reported abnormal=true")

    if "stopped" in expectation and result_obj.get("stopped") != expectation["stopped"]:
        failures.append(f"stopped {result_obj.get('stopped')!r} != expected {expectation['stopped']!r}")

    if "handed_off" in expectation and result_obj.get("handed_off") != expectation["handed_off"]:
        failures.append(f"handed_off {result_obj.get('handed_off')!r} != expected {expectation['handed_off']!r}")

    server_note = None
    if expectation.get("private_server_stopped"):
        stopped_ok, server_note = check_private_server_stopped(result_obj, events, log_dir)
        if not stopped_ok:
            failures.append(f"private_server_stopped check failed: {server_note}")

    diag = result_obj.get("diagnostics")
    diag_issues = validate_diagnostics_payload(diag)
    if diag is not None and diag_issues:
        failures.extend(f"invalid diagnostics schema: {iss}" for iss in diag_issues)

    linked_ids: list[int] = []
    if isinstance(diag, dict) and isinstance(diag.get("events"), list):
        linked_ids = [ev["id"] for ev in diag["events"] if isinstance(ev, dict) and isinstance(ev.get("id"), int)]

    diag_exp = expectation.get("diagnostics")
    if isinstance(diag_exp, dict):
        if not isinstance(diag, dict):
            failures.append("expected structured diagnostics object, got null/missing")
        elif not diag_issues:
            primary = extract_primary_event(diag)
            diag_events = [e for e in diag.get("events", []) if isinstance(e, dict)]

            if "min_coverage" in diag_exp:
                min_cov = diag_exp["min_coverage"]
                act_cov = diag.get("coverage", "none")
                if COVERAGE_RANK.get(act_cov, -1) < COVERAGE_RANK.get(min_cov, 99):
                    failures.append(f"diagnostics.coverage {act_cov!r} < required {min_cov!r}")

            if "max_dropped_count" in diag_exp:
                if diag.get("dropped_count", 0) > diag_exp["max_dropped_count"]:
                    failures.append(
                        f"diagnostics.dropped_count {diag.get('dropped_count')} > {diag_exp['max_dropped_count']}"
                    )

            primary_matcher: dict[str, Any] = {}
            for src_key, ev_key in (
                ("primary_code", "code"),
                ("primary_source", "source"),
                ("primary_phase", "phase"),
                ("primary_severity", "severity"),
                ("primary_evidence", "evidence"),
                ("primary_native_code", "native_code"),
                ("primary_details", "details"),
                ("primary_absent_details", "absent_details"),
            ):
                if src_key in diag_exp:
                    primary_matcher[ev_key] = diag_exp[src_key]

            if primary_matcher:
                if primary is None:
                    failures.append(f"expected primary diagnostic matching {primary_matcher!r}, got none")
                elif not _match_event(primary, primary_matcher):
                    failures.append(f"primary diagnostic {primary!r} does not match {primary_matcher!r}")

            if diag_exp.get("require_producer_evidence"):
                if primary is None or primary.get("evidence") != "producer":
                    failures.append(
                        f"primary diagnostic evidence must be producer, got {primary.get('evidence') if primary else None!r}"
                    )

            for req_ev in diag_exp.get("has_events", []):
                if not any(_match_event(ev, req_ev) for ev in diag_events):
                    msg = f"missing expected diagnostic event matching {req_ev!r}"
                    if isinstance(req_ev, dict) and req_ev.get("code") == "guest_layout":
                        observed = _safe_guest_layout_summary(diag_events)
                        msg += f" (observed guest_layout: {observed or 'none'})"
                    failures.append(msg)

            forbid = set(diag_exp.get("forbid_codes", []))
            if forbid:
                hits = [ev.get("code") for ev in diag_events if ev.get("code") in forbid]
                if hits:
                    failures.append(f"forbidden diagnostic codes present: {hits!r}")

            for forbid_ev in diag_exp.get("forbid_events", []):
                if any(_match_event(ev, forbid_ev) for ev in diag_events):
                    failures.append(f"forbidden diagnostic event matched {forbid_ev!r}")

    return {
        "passed": len(failures) == 0,
        "failures": failures,
        "private_server_evidence": server_note,
        "linked_diagnostic_ids": linked_ids,
    }
