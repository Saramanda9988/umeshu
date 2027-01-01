"""Scenario run artifact archiving and HTML/JSON report rendering."""

from __future__ import annotations

import html
import json
import platform
import re
import time
from pathlib import Path
from typing import Any

from . import SCHEMA_VERSION, VERDICT_PASSED

_SAFE_STAGE_RE = re.compile(r"^[a-z0-9_]+$")
_HEX_ADDR_RE = re.compile(r"^0x[0-9a-fA-F]{1,16}$")
_SAFE_HIGH_ADDR_STAGES = frozenset({"guest_page_protection", "guest_thread_abi", "guest_bridge_unsupported"})
_GUEST_32_LIMIT = 0x1_0000_0000
_KUSER_SHARED_DATA_ADDR = 0x7FFE_0000


def _is_safe_stage(value: Any) -> bool:
    return (
        isinstance(value, str)
        and bool(_SAFE_STAGE_RE.fullmatch(value))
        and any(ch.islower() for ch in value)
        and "0x" not in value
    )


def _is_safe_guest_address(value: Any, stage: Any, details: dict[str, Any]) -> bool:
    if not isinstance(value, str) or not _HEX_ADDR_RE.fullmatch(value):
        return False
    addr = int(value, 16)
    if stage == "guest_address_range":
        return False
    if addr < _GUEST_32_LIMIT:
        return True
    if details.get("guest_arch") == "x86" or details.get("guest32_mode") == "window":
        return False
    low32 = addr & (_GUEST_32_LIMIT - 1)
    if low32 == 0 or low32 == _KUSER_SHARED_DATA_ADDR:
        return False
    return stage in _SAFE_HIGH_ADDR_STAGES


def _fields(data: Any, names: str) -> dict[str, Any]:
    if not isinstance(data, dict):
        return {}
    return {k: data[k] for k in names.split() if k in data and not isinstance(data[k], (list, dict))}


def export_event(event: Any) -> dict[str, Any]:
    result = _fields(event, "id seq code source phase severity evidence elapsed_ms recovered truncated "
                            "pid guest_pid guest_tid parent_guest_pid process_role process_sequence system_process exit_code")
    if not isinstance(event, dict):
        return result
    if isinstance(event.get("native_code"), dict):
        result["native_code"] = _fields(event["native_code"], "domain value")
    raw_details = event.get("details")
    details = _fields(raw_details, "field version generation presentation")
    if isinstance(raw_details, dict):
        if raw_details.get("state") in ("requested", "active", "unknown"):
            details["state"] = raw_details["state"]
        if raw_details.get("guest_arch") in ("x86", "x64", "unknown"):
            details["guest_arch"] = raw_details["guest_arch"]
        if raw_details.get("guest32_mode") in ("identity", "window"):
            details["guest32_mode"] = raw_details["guest32_mode"]
        if raw_details.get("shared_data_mode") in ("fixed", "relocated"):
            details["shared_data_mode"] = raw_details["shared_data_mode"]
        page_size = raw_details.get("host_page_size")
        if type(page_size) is int and page_size > 0:
            details["host_page_size"] = page_size
        stage = raw_details.get("stage")
        if _is_safe_stage(stage):
            details["stage"] = stage
        if _is_safe_guest_address(raw_details.get("guest_address"), details.get("stage"), details):
            details["guest_address"] = raw_details["guest_address"]
        if type(raw_details.get("address_redacted")) is bool:
            details["address_redacted"] = raw_details["address_redacted"]
    for key in ("module", "importer"):
        value = _fields(raw_details, key).get(key) or event.get(key)
        if isinstance(value, str):
            details[key] = value.replace("\\", "/").rsplit("/", 1)[-1]
    if "module" in details:
        result["module"] = details["module"]
    if details:
        result["details"] = details
    return result


def export_session(data: dict[str, Any]) -> dict[str, Any]:
    """Use the same allowlist for both hosts, including older local reports."""
    result = _fields(data, "event session_id pid exit_code exitCode signal stopped stopRequested abnormal "
                           "handed_off presentation presentation_reason private_server_stopped report_saved "
                           "audio_samples audio_underruns")
    if isinstance(data.get("diagnostic"), dict):
        result["diagnostic"] = export_event(data["diagnostic"])
    diag = data.get("diagnostics")
    if isinstance(diag, dict):
        safe = _fields(diag, "schema_version coverage dropped_count primary_id guest_failure producer_seen "
                             "handed_off handoff_process_sequence private_server_stopped stopped report_saved "
                             "audio_samples audio_underruns")
        if isinstance(diag.get("events"), list):
            safe["events"] = [export_event(e) for e in diag["events"]]
        result["diagnostics"] = safe
    plan = data.get("plan")
    if isinstance(plan, dict):
        result["plan"] = _fields(plan, "schema_version arch graphics surface_backend use_turnip")
        plan_env: dict[str, str] = {}
        raw_env = plan.get("env")
        if isinstance(raw_env, dict):
            if raw_env.get("WINEDEBUG") == "-all":
                plan_env["WINEDEBUG"] = "-all"
            if raw_env.get("UMESHU_GUEST32_MODE") in ("identity", "window"):
                plan_env["UMESHU_GUEST32_MODE"] = raw_env["UMESHU_GUEST32_MODE"]
            if raw_env.get("UMESHU_SHARED_DATA_MODE") in ("fixed", "relocated"):
                plan_env["UMESHU_SHARED_DATA_MODE"] = raw_env["UMESHU_SHARED_DATA_MODE"]
        if plan_env:
            result["plan"]["env"] = plan_env
    return result


def write_host_evidence(dest: Path, raw: bytes) -> None:
    records = raw.splitlines() if dest.suffix == ".ndjson" else [raw]
    exported = []
    for raw_record in records:
        if raw_record.strip():
            record = json.loads(raw_record)
            if not isinstance(record, dict):
                raise ValueError("Host evidence must contain JSON objects")
            exported.append(export_session(record))
    dest.write_text("".join(json.dumps(obj, ensure_ascii=False) + "\n" for obj in exported), encoding="utf-8")


def _measurement(value: Any) -> Any:
    """Retain numeric visual and audio comparisons without free-form game output."""
    if isinstance(value, (int, float)):
        return value
    if isinstance(value, list):
        return [item for v in value if (item := _measurement(v)) is not None] or None
    if isinstance(value, dict):
        keys = ("xy rgb rect matched expected actual pixels checks channel_diffs max_channel_diff "
                "tolerance frame generation frame_gt or_generation_gt barrier_frame barrier_generation "
                "changed_ratio mean_abs_diff stable_ms changed_frames min_samples max_samples "
                "audio_samples audio_underruns code abnormal stopped private_server_stopped").split()
        return {k: item for k in keys if (item := _measurement(value.get(k))) is not None} or None
    return None


def export_scenario(payload: dict[str, Any], *, public_probe: bool) -> dict[str, Any]:
    """Keep local diagnostic extensions in memory, exclude them from shared artifacts."""
    host = payload["host_outcome"]
    outcome = export_session(host)
    outcome.update(_fields(host, "available diagnostics_valid"))
    outcome["linked_diagnostic_ids"] = host.get("linked_diagnostic_ids", [])
    outcome["primary_event"] = export_event(host["primary_event"]) if host.get("primary_event") else None
    outcome["summary"] = (outcome["primary_event"] or {}).get("code")
    result = dict(payload, host_outcome=outcome)
    result["game_dir_integrity"] = _fields(payload.get("game_dir_integrity"),
        "ok before_file_count after_file_count before_digest after_digest copy_mode seed_digest")
    # A failed assertion can contain a complete unfiltered host response, and
    # successful wait_output and wait_event steps can contain arbitrary game text.
    steps = []
    for step in payload["steps"]:
        entry = _fields(step, "index label kind status elapsed_ms")
        actual = step.get("actual")
        if isinstance(actual, dict) and step.get("status") == "passed":
            entry["actual"] = _fields(actual, "seq event stream frame generation width height source "
                                             "passed phase audio_samples audio_underruns presented_frames")
            entry["actual"].update(_measurement(actual) or {})
            if "previous_artifacts" in actual:
                entry["actual"]["previous_artifacts"] = actual["previous_artifacts"]
        steps.append(entry)
    result["steps"] = steps
    verdict = payload["verdict"]
    failure = verdict.get("failed_step")
    result["verdict"] = {
        **verdict, "expected": _measurement(verdict.get("expected")), "actual": _measurement(verdict.get("actual")),
        "failed_step": _fields(failure, "index label kind status") if failure else None,
    }
    if not public_probe:
        result["command_log"] = [_fields(cmd, "id cmd ok latency_ms at_ms") for cmd in payload["command_log"]]
        result["held_inputs_released"] = [_fields(cmd, "cmd ok") for cmd in payload["held_inputs_released"]]
        if verdict.get("reason"):
            primary = outcome["primary_event"] or {}
            code = primary.get("code")
            stage = (
                (primary.get("details") or {}).get("stage")
                if code == "guest_address_space_unavailable"
                else None
            )
            if code and stage:
                code = f"{code}:{stage}"
            known = next((text for text in ("device_locked", "No measured audio_samples", "host presentation is disabled",
                          "Audio measurement unavailable", "host.diagnostics.unavailable",
                          "Stale frame", "Original game_dir was modified")
                          if text in verdict["reason"]), None)
            result["verdict"]["reason"] = code or known or _fields(failure, "kind").get("kind") or payload["status"]
        result["target"] = _fields(payload.get("target"), "critical seed_digest version patch_sha256")
    return result


def write_scenario_report(run_dir: Path, payload: dict[str, Any]) -> tuple[Path, Path]:
    """Write `result.json` and standalone `report.html` into `run_dir`."""
    run_dir.mkdir(parents=True, exist_ok=True)
    result_path = run_dir / "result.json"
    result_path.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    html_path = render_scenario_html(run_dir, payload)
    return result_path, html_path


def build_environment_fingerprint(
    *,
    driver_name: str,
    sampling_mode: str,
    extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    fp: dict[str, Any] = {
        "host_platform": platform.platform(),
        "arch": platform.machine(),
        "python": platform.python_version(),
        "driver": driver_name,
        "sampling_mode": sampling_mode,
        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
    }
    if extra:
        fp.update(extra)
    return fp


def _rel_link(run_dir: Path, raw_path: str | None) -> str | None:
    if not raw_path:
        return None
    p = Path(raw_path)
    try:
        return p.resolve().relative_to(run_dir.resolve()).as_posix()
    except ValueError:
        return p.name


def render_scenario_html(run_dir: Path, report: dict[str, Any]) -> Path:
    verdict = report.get("verdict") or {}
    host = report.get("host_outcome") or {}
    status = str(report.get("status", verdict.get("status", "unknown")))
    badge_color = {
        "passed": "#16a34a",
        "failed": "#dc2626",
        "blocked": "#d97706",
        "error": "#9333ea",
    }.get(status, "#6b7280")

    step_rows: list[str] = []
    for st in report.get("steps", []):
        st_status = html.escape(str(st.get("status", "")))
        st_kind = html.escape(str(st.get("kind", "")))
        st_label = html.escape(str(st.get("label") or f"#{st.get('index')}"))
        st_ms = html.escape(str(st.get("elapsed_ms", "-")))
        st_detail = html.escape(json.dumps(st.get("actual") or st.get("result") or {}, ensure_ascii=False)[:320])
        st_err = html.escape(str(st.get("error") or ""))
        step_rows.append(
            f"<tr><td>{st.get('index')}</td><td>{st_label}</td><td><code>{st_kind}</code></td>"
            f"<td><b>{st_status}</b></td><td>{st_ms} ms</td><td><code>{st_detail}</code></td><td>{st_err}</td></tr>"
        )

    img_cards: list[str] = []
    for cp in report.get("evidence_images", []):
        title = html.escape(str(cp.get("label", "frame")))
        rel = _rel_link(run_dir, cp.get("path"))
        diff_rel = _rel_link(run_dir, cp.get("diff_png"))
        thumb_rel = _rel_link(run_dir, cp.get("thumb_png"))
        meta = html.escape(
            f"frame={cp.get('frame')} gen={cp.get('generation')} "
            f"size={cp.get('width')}x{cp.get('height')} backend={cp.get('backend')}"
        )
        parts = [f"<div><h4>{title}</h4><p class='meta'>{meta}</p>"]
        if rel:
            parts.append(f"<img src='{html.escape(rel)}' alt='{title}'>")
        if diff_rel:
            parts.append(f"<p class='meta'>Diff Heatmap</p><img src='{html.escape(diff_rel)}' alt='diff'>")
        if thumb_rel:
            parts.append(f"<p class='meta'>Thumbnail</p><img src='{html.escape(thumb_rel)}' alt='thumb'>")
        parts.append("</div>")
        img_cards.append("".join(parts))

    diag_html = html.escape(json.dumps(host.get("diagnostics"), indent=2, ensure_ascii=False)) if host.get("diagnostics") else "<em>None</em>"
    integrity = report.get("game_dir_integrity") or {}
    integrity_html = html.escape(json.dumps(integrity, indent=2, ensure_ascii=False))

    doc = f"""<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <title>Umeshu Scenario Report - {html.escape(str(report.get("scenario_id", "")))}</title>
  <style>
    body {{ font-family: system-ui, -apple-system, sans-serif; background: #0d1016; color: #e5e7eb; margin: 24px; }}
    .badge {{ display: inline-block; padding: 4px 12px; border-radius: 999px; color: #fff; font-weight: 700; background: {badge_color}; }}
    .card {{ background: #161b24; border: 1px solid #262e3d; border-radius: 12px; padding: 16px; margin-bottom: 18px; }}
    .grid2 {{ display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 14px; }}
    .gridImg {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(240px, 1fr)); gap: 12px; }}
    table {{ width: 100%; border-collapse: collapse; font-size: 13px; }}
    th, td {{ border-bottom: 1px solid #262e3d; padding: 8px; text-align: left; vertical-align: top; }}
    img {{ max-width: 100%; border-radius: 8px; border: 1px solid #2c3445; background: #000; }}
    pre {{ background: #0a0c10; padding: 12px; border-radius: 8px; overflow-x: auto; font-size: 12px; }}
    .meta {{ color: #93c5fd; font-size: 12px; }}
  </style>
</head>
<body>
  <h1>场景报告：{html.escape(str(report.get("scenario_id", "")))} <span class="badge">{html.escape(status.upper())}</span></h1>
  <div class="grid2">
    <section class="card">
      <h2>测试判定（Scenario Verdict）</h2>
      <p>状态：<b>{html.escape(status)}</b>（仅 passed 计入通过：{str(status == VERDICT_PASSED).lower()}）</p>
      <p>原因：{html.escape(str(verdict.get("reason") or "all criteria satisfied"))}</p>
      <p>最后通过检查点：{html.escape(str(verdict.get("last_passed_checkpoint") or "-"))}</p>
      <p>关联诊断事件编号：{html.escape(str(verdict.get("linked_diagnostic_ids") or []))}</p>
    </section>
    <section class="card">
      <h2>宿主终态（Host Outcome）</h2>
      <p>exit_code: <b>{html.escape(str(host.get("exit_code")))}</b> · abnormal: <b>{html.escape(str(host.get("abnormal")))}</b> · stopped: <b>{html.escape(str(host.get("stopped")))}</b></p>
      <p>摘要：{html.escape(str(host.get("summary") or host.get("error") or "-"))}</p>
      <p>主诊断事件：{html.escape(str((host.get("primary_event") or {}).get("code") or "-"))}</p>
    </section>
  </div>
  <section class="card">
    <h2>步骤时间线</h2>
    <table>
      <thead><tr><th>#</th><th>Label</th><th>Step</th><th>Status</th><th>Time</th><th>Actual / Result</th><th>Error</th></tr></thead>
      <tbody>{"".join(step_rows)}</tbody>
    </table>
  </section>
  <section class="card">
    <h2>画面证据</h2>
    <div class="gridImg">{"".join(img_cards) if img_cards else "<em>No screenshots captured</em>"}</div>
  </section>
  <section class="card">
    <h2>结构化诊断</h2>
    <pre>{diag_html}</pre>
  </section>
  <section class="card">
    <h2>原始游戏目录完整性校验</h2>
    <pre>{integrity_html}</pre>
  </section>
</body>
</html>
"""
    out = run_dir / "report.html"
    out.write_text(doc, encoding="utf-8")
    return out


def make_empty_report(
    *,
    scenario_id: str,
    status: str,
    reason: str,
    driver_name: str,
    sampling_mode: str = "standard",
) -> dict[str, Any]:
    return {
        "schema_version": SCHEMA_VERSION,
        "scenario_id": scenario_id,
        "status": status,
        "counted_as_passed": status == VERDICT_PASSED,
        "verdict": {
            "status": status,
            "reason": reason,
            "last_passed_checkpoint": None,
            "failed_step": None,
            "expected": None,
            "actual": None,
            "linked_diagnostic_ids": [],
        },
        "host_outcome": {
            "available": False,
            "exit_code": None,
            "abnormal": None,
            "stopped": None,
            "summary": None,
            "primary_event": None,
            "linked_diagnostic_ids": [],
            "diagnostics": None,
        },
        "steps": [],
        "checkpoints": [],
        "evidence_images": [],
        "artifacts": {},
        "game_dir_integrity": None,
        "environment": build_environment_fingerprint(driver_name=driver_name, sampling_mode=sampling_mode),
    }
