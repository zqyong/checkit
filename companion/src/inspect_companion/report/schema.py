"""Strict JSON schema for the model's structured output, and its validation."""
from __future__ import annotations

from typing import Any

STATUSES = ("pass", "fail", "needs_follow_up", "not_inspected")
OVERALL = ("satisfactory", "needs_follow_up", "unsatisfactory")

REPORT_SCHEMA: dict[str, Any] = {
    "type": "object",
    "additionalProperties": False,
    "required": ["overall_status", "summary", "items", "data_quality_notes"],
    "properties": {
        "overall_status": {"type": "string", "enum": list(OVERALL)},
        "summary": {"type": "string", "description": "3-5 sentences for the shop owner and the inspector's manager."},
        "items": {
            "type": "array",
            "items": {
                "type": "object",
                "additionalProperties": False,
                "required": ["item_id", "status", "confidence", "finding", "evidence", "follow_up"],
                "properties": {
                    "item_id": {"type": "string"},
                    "status": {"type": "string", "enum": list(STATUSES)},
                    "confidence": {"type": "string", "enum": ["high", "medium", "low"]},
                    "finding": {"type": "string", "description": "What was observed, 1-3 sentences."},
                    "evidence": {
                        "type": "array",
                        "items": {
                            "type": "object",
                            "additionalProperties": False,
                            "required": ["ref", "note"],
                            "properties": {
                                "ref": {"type": "string", "description": "A transcript id (T01) or photo id (M01)."},
                                "note": {"type": "string"},
                            },
                        },
                    },
                    "follow_up": {"type": "string", "description": "Action required, or empty string."},
                },
            },
        },
        "data_quality_notes": {"type": "array", "items": {"type": "string"}},
    },
}


def validate(report: dict[str, Any], item_ids: list[str], refs: set[str]) -> list[str]:
    """Return problems: every checklist item exactly once, known refs only."""
    problems = []
    seen = [i.get("item_id") for i in report.get("items", [])]
    for item_id in item_ids:
        count = seen.count(item_id)
        if count != 1:
            problems.append(f"item {item_id} appears {count} times (must be exactly once)")
    for extra in sorted(set(seen) - set(item_ids)):
        problems.append(f"unknown item_id {extra}")
    for item in report.get("items", []):
        for ev in item.get("evidence", []):
            if ev.get("ref") not in refs:
                problems.append(f"item {item.get('item_id')}: unknown evidence ref {ev.get('ref')}")
    return problems
