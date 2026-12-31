"""Umeshu cross-platform game automation, diagnostics, and regression harness."""

from __future__ import annotations

SCHEMA_VERSION = 1

VERDICT_PASSED = "passed"
VERDICT_FAILED = "failed"
VERDICT_BLOCKED = "blocked"
VERDICT_ERROR = "error"

VALID_VERDICTS = (VERDICT_PASSED, VERDICT_FAILED, VERDICT_BLOCKED, VERDICT_ERROR)

VERDICT_EXIT_CODES = {
    VERDICT_PASSED: 0,
    VERDICT_FAILED: 1,
    VERDICT_BLOCKED: 2,
    VERDICT_ERROR: 3,
}


class ScenarioError(Exception):
    """Base error raised by the scenario automation framework."""


class ScenarioSchemaError(ScenarioError):
    """Invalid scenario, manifest, matrix, or protocol schema (maps to `error`)."""


class ScenarioBlockedError(ScenarioError):
    """Missing device, fixture, permission, capability, or unambiguous target (maps to `blocked`)."""


class DriverProtocolError(ScenarioError):
    """Broken communication channel, malformed response, or target crash during RPC (maps to `error`)."""


__all__ = [
    "SCHEMA_VERSION",
    "VERDICT_PASSED",
    "VERDICT_FAILED",
    "VERDICT_BLOCKED",
    "VERDICT_ERROR",
    "VALID_VERDICTS",
    "VERDICT_EXIT_CODES",
    "ScenarioError",
    "ScenarioSchemaError",
    "ScenarioBlockedError",
    "DriverProtocolError",
]
