"""Performance benchmarking mode (screenshots & verbose tracing off) and variance-aware comparisons."""

from __future__ import annotations

import json
import math
import statistics
import tempfile
from pathlib import Path
from typing import Any, Callable

from . import SCHEMA_VERSION, VERDICT_PASSED
from .drivers import AutomationDriver
from .runner import HARNESS_DIR, ScenarioRunner


def compute_percentiles(values: list[float]) -> dict[str, float | int | None]:
    if not values:
        return {
            "count": 0,
            "min": None,
            "p50": None,
            "p90": None,
            "p95": None,
            "p99": None,
            "max": None,
            "mean": None,
            "stddev": None,
            "iqr": None,
        }
    s = sorted(float(v) for v in values)

    def pct(p: float) -> float:
        if len(s) == 1:
            return s[0]
        k = (len(s) - 1) * (p / 100.0)
        lo = int(math.floor(k))
        hi = int(math.ceil(k))
        if lo == hi:
            return s[lo]
        return s[lo] + (s[hi] - s[lo]) * (k - lo)

    p25 = pct(25.0)
    p75 = pct(75.0)
    return {
        "count": len(s),
        "min": round(s[0], 3),
        "p50": round(pct(50.0), 3),
        "p90": round(pct(90.0), 3),
        "p95": round(pct(95.0), 3),
        "p99": round(pct(99.0), 3),
        "max": round(s[-1], 3),
        "mean": round(statistics.fmean(s), 3),
        "stddev": round(statistics.pstdev(s), 3) if len(s) > 1 else 0.0,
        "iqr": round(p75 - p25, 3),
    }


def extract_run_perf_metrics(run_result: dict[str, Any]) -> dict[str, Any]:
    """Extract normalized performance metrics from one perf_mode scenario run."""
    perf = run_result.get("perf") or {}
    latencies = [float(x) for x in perf.get("input_latencies_ms", [])]
    ff_actions = int(perf.get("fast_forward_actions", 0))
    ff_ms = float(perf.get("fast_forward_elapsed_ms", 0.0))
    ff_rate = round((ff_actions / (ff_ms / 1000.0)), 2) if ff_actions > 0 and ff_ms > 0 else None

    u_start = perf.get("audio_underruns_start")
    u_end = perf.get("audio_underruns_end")
    if isinstance(u_start, int) and isinstance(u_end, int):
        underruns_delta = max(0, u_end - u_start)
    elif isinstance(u_end, int):
        underruns_delta = u_end
    elif isinstance(u_start, int):
        underruns_delta = u_start
    else:
        underruns_delta = None

    samples = perf.get("stats_samples") or []
    last_stats = samples[-1]["stats"] if samples and isinstance(samples[-1], dict) else {}
    return {
        "status": run_result.get("status"),
        "perf_mode": bool(perf.get("perf_mode", False)),
        "captured_images": len(run_result.get("evidence_images", [])),
        "duration_ms": run_result.get("duration_ms"),
        "first_frame_ms": perf.get("first_frame_ms"),
        "title_ready_ms": perf.get("title_ready_ms"),
        "input_latency_ms": compute_percentiles(latencies),
        "fast_forward_actions": ff_actions,
        "fast_forward_rate_per_s": ff_rate,
        "audio_samples": perf.get("audio_samples", last_stats.get("audio_samples")),
        "audio_underruns": underruns_delta,
        "mechanism_counters": {
            "presents": last_stats.get("presents"),
            "skipped_frames": last_stats.get("skipped_frames"),
            "wakeups": last_stats.get("wakeups"),
        },
    }


def run_perf_benchmark(
    scenario_or_path: dict[str, Any] | Path,
    driver_factory: Callable[[], AutomationDriver],
    *,
    repeats: int = 3,
    warmup: int = 0,
    manifest: dict[str, Any] | None = None,
    output_dir: Path | None = None,
    runtime_dir: Path | None = None,
    seed_dir: Path | None = None,
    allow_virtual: bool | None = None,
) -> dict[str, Any]:
    """Run the same story segment N times in perf_mode (screenshots & verbose tracing off)."""
    if repeats < 1:
        raise ValueError("repeats must be >= 1")
    if warmup < 0:
        raise ValueError("warmup must be >= 0")

    HARNESS_DIR.mkdir(parents=True, exist_ok=True)
    out_root = output_dir.resolve() if output_dir else Path(tempfile.mkdtemp(prefix="perf-", dir=HARNESS_DIR))
    out_root.mkdir(parents=True, exist_ok=True)

    warmup_runs: list[dict[str, Any]] = []
    for w in range(warmup):
        drv = driver_factory()
        runner = ScenarioRunner(
            drv,
            manifest=manifest,
            output_dir=out_root / f"warmup-{w + 1}",
            runtime_dir=runtime_dir,
            seed_dir=seed_dir,
            perf_mode=True,
            allow_virtual=allow_virtual,
        )
        warmup_runs.append(extract_run_perf_metrics(runner.run(scenario_or_path)))

    measured_runs: list[dict[str, Any]] = []
    all_latencies: list[float] = []
    first_frames: list[float] = []
    title_readys: list[float] = []
    ff_rates: list[float] = []
    underruns: list[int] = []
    durations: list[float] = []
    scenario_id = ""
    environment: dict[str, Any] = {}
    passed_count = 0

    for idx in range(repeats):
        drv = driver_factory()
        runner = ScenarioRunner(
            drv,
            manifest=manifest,
            output_dir=out_root / f"iter-{idx + 1}",
            runtime_dir=runtime_dir,
            seed_dir=seed_dir,
            perf_mode=True,
            allow_virtual=allow_virtual,
        )
        res = runner.run(scenario_or_path)
        scenario_id = res.get("scenario_id", scenario_id)
        environment = res.get("environment", environment)
        m = extract_run_perf_metrics(res)
        measured_runs.append(m)
        if res.get("status") == VERDICT_PASSED:
            passed_count += 1
        if isinstance(m.get("duration_ms"), (int, float)):
            durations.append(float(m["duration_ms"]))
        if isinstance(m.get("first_frame_ms"), (int, float)):
            first_frames.append(float(m["first_frame_ms"]))
        if isinstance(m.get("title_ready_ms"), (int, float)):
            title_readys.append(float(m["title_ready_ms"]))
        if isinstance(m.get("fast_forward_rate_per_s"), (int, float)):
            ff_rates.append(float(m["fast_forward_rate_per_s"]))
        if isinstance(m.get("audio_underruns"), int):
            underruns.append(m["audio_underruns"])
        all_latencies.extend(float(x) for x in (res.get("perf") or {}).get("input_latencies_ms", []))

    summary = {
        "schema_version": SCHEMA_VERSION,
        "scenario_id": scenario_id,
        "sampling_mode": "perf_no_frame_capture",
        "repeats": repeats,
        "warmup": warmup,
        "passed_repeats": passed_count,
        "all_passed": passed_count == repeats,
        "screenshots_disabled_verified": all(r["captured_images"] == 0 for r in measured_runs),
        "metrics": {
            "duration_ms": compute_percentiles(durations),
            "first_frame_ms": compute_percentiles(first_frames),
            "title_ready_ms": compute_percentiles(title_readys),
            "input_latency_ms": compute_percentiles(all_latencies),
            "fast_forward_rate_per_s": compute_percentiles(ff_rates),
            "audio_underruns_total": sum(underruns) if underruns else None,
            "audio_underruns_max": max(underruns) if underruns else None,
        },
        "environment": environment,
        "warmup_runs": warmup_runs,
        "iterations": measured_runs,
        "output_dir": str(out_root),
    }
    (out_root / "perf-result.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return summary


def compare_perf_reports(
    baseline: dict[str, Any],
    candidate: dict[str, Any],
    *,
    regression_pct_threshold: float = 10.0,
) -> dict[str, Any]:
    """Compare baseline vs candidate perf summaries, checking delta against measurement variance."""
    b_metrics = baseline.get("metrics", {})
    c_metrics = candidate.get("metrics", {})

    # (metric_name, subkey, lower_is_better)
    tracked = [
        ("first_frame_ms", "p50", True),
        ("title_ready_ms", "p50", True),
        ("input_latency_ms", "p50", True),
        ("input_latency_ms", "p95", True),
        ("input_latency_ms", "p99", True),
        ("fast_forward_rate_per_s", "p50", False),
    ]

    comparisons: dict[str, Any] = {}
    regressions: list[str] = []
    improvements: list[str] = []

    for m_name, stat, lower_is_better in tracked:
        bm = b_metrics.get(m_name) or {}
        cm = c_metrics.get(m_name) or {}
        bv = bm.get(stat)
        cv = cm.get(stat)
        key = f"{m_name}.{stat}"
        if bv is None or cv is None:
            comparisons[key] = {"status": "missing", "baseline": bv, "candidate": cv}
            continue
        delta = cv - bv
        pct = (delta / bv * 100.0) if abs(bv) > 1e-9 else (0.0 if abs(delta) < 1e-9 else 100.0)
        spread = max(float(bm.get("iqr") or 0.0), float(cm.get("iqr") or 0.0), float(bm.get("stddev") or 0.0))
        exceeds_noise = abs(delta) > spread

        worse = (delta > 0) if lower_is_better else (delta < 0)
        better = (delta < 0) if lower_is_better else (delta > 0)

        if worse and abs(pct) >= regression_pct_threshold and exceeds_noise:
            verdict = "regressed"
            regressions.append(key)
        elif better and abs(pct) >= regression_pct_threshold and exceeds_noise:
            verdict = "improved"
            improvements.append(key)
        else:
            verdict = "within_noise"

        comparisons[key] = {
            "status": verdict,
            "baseline": bv,
            "candidate": cv,
            "delta": round(delta, 3),
            "delta_pct": round(pct, 2),
            "noise_band": round(spread, 3),
            "exceeds_noise": exceeds_noise,
            "lower_is_better": lower_is_better,
        }

    # Audio underruns: any increase in max underruns is a regression.
    b_ur = b_metrics.get("audio_underruns_max")
    c_ur = c_metrics.get("audio_underruns_max")
    if b_ur is not None and c_ur is not None:
        ur_verdict = "regressed" if c_ur > b_ur else ("improved" if c_ur < b_ur else "unchanged")
        if ur_verdict == "regressed":
            regressions.append("audio_underruns_max")
        elif ur_verdict == "improved":
            improvements.append("audio_underruns_max")
        comparisons["audio_underruns_max"] = {"status": ur_verdict, "baseline": b_ur, "candidate": c_ur}

    return {
        "schema_version": SCHEMA_VERSION,
        "scenario_id": candidate.get("scenario_id") or baseline.get("scenario_id"),
        "passed": len(regressions) == 0,
        "regressions": regressions,
        "improvements": improvements,
        "metrics": comparisons,
    }
