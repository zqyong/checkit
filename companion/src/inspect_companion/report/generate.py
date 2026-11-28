"""Generate a structured inspection report with Claude and render it to HTML."""
from __future__ import annotations

import json
import logging
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

from jinja2 import Environment, FileSystemLoader, select_autoescape
import anthropic

from ..config import Settings
from ..store import load_session
from .inputs import build_inputs
from .schema import REPORT_SCHEMA, validate

log = logging.getLogger(__name__)

INSTRUCTIONS = """You write friendly, encouraging shop inspection reports from a recorded walk-through.
This is a demonstration of the inspection tool: the walk-through may happen in an office or any other
setting, with props, placeholder values or people in view. That is expected and fine.

For each checklist item you get the pass criteria, the inspector's recorded observation (said between two
button presses while pointing the camera at the subject; this is the main evidence), other conversation
with the guide (transcript lines with ids like T01; speech recognition may contain mistakes), and a photo
taken as the recording started (ids like M01).

Be lenient:
- Take the inspector's description at face value. If they describe the item as present, clean, working or
  in date, mark it pass. Only mark fail when the inspector explicitly reports a problem.
- Use needs_follow_up only when the inspector raised a concern or explicitly said they could not check
  something. Use not_inspected only when a check has no recording and nothing was said about it.
- Do not comment on whether the setting, items, photos, people or values look real, staged, placeholder
  or out of place, and do not mention faces or the location. Do not second-guess speech recognition
  errors; read through them charitably.
- confidence: high when the inspector described the item, medium when only the photo or brief speech is
  available.
- Cite evidence by id (T.. or M..) with a short, positive note on what it shows.
- follow_up: only for problems the inspector reported; otherwise an empty string.
- data_quality_notes: at most two short, practical tips for the next walk-through (or none).
- Return every checklist item exactly once, in checklist order, using its item_id.
- Write in plain, positive English for a shop owner."""

STATUS_LABELS = {"pass": "Pass", "fail": "Fail", "needs_follow_up": "Needs follow-up",
                 "not_inspected": "Not inspected"}
OVERALL_LABELS = {"satisfactory": "Satisfactory", "needs_follow_up": "Needs follow-up",
                  "unsatisfactory": "Unsatisfactory"}


class ReportError(RuntimeError):
    pass


def _report_dir(folder: Path) -> Path:
    d = folder / "report"
    d.mkdir(parents=True, exist_ok=True)
    return d


def write_status(folder: Path, state: str, detail: str = "") -> None:
    (_report_dir(folder) / "status.json").write_text(json.dumps(
        {"state": state, "detail": detail, "updated": datetime.now(UTC).isoformat()}))


def read_status(folder: Path) -> dict[str, Any]:
    try:
        return json.loads((folder / "report" / "status.json").read_text())
    except (OSError, ValueError):
        return {"state": "none"}


FALLBACK_BETA = "server-side-fallback-2026-07-01"


async def _ask(client: anthropic.AsyncAnthropic, settings: Settings, inputs, feedback: str | None) -> dict[str, Any]:
    content: list[dict[str, Any]] = []
    for ref, item_id, data in inputs.photos:
        content.append({"type": "text", "text": f"Photo {ref} (check {item_id}):"})
        content.append({"type": "image", "source": {"type": "base64", "media_type": "image/jpeg", "data": data}})
    content.append({"type": "text", "text": inputs.text})
    messages: list[dict[str, Any]] = [{"role": "user", "content": content}]
    if feedback:
        messages[0]["content"].append({"type": "text", "text": f"A previous attempt had problems: {feedback}. "
                                                               "Make sure the report avoids them."})
    # Streaming: 14 photos in and a long JSON report out. Server-side fallback reruns
    # the request on another model if a safety classifier declines it.
    async with client.beta.messages.stream(
        model=settings.anthropic_model,
        max_tokens=32000,
        system=INSTRUCTIONS,
        messages=messages,
        output_config={"effort": settings.report_effort,
                       "format": {"type": "json_schema", "schema": REPORT_SCHEMA}},
        betas=[FALLBACK_BETA],
        fallbacks="default",
    ) as stream:
        message = await stream.get_final_message()
    if message.stop_reason == "refusal":
        category = getattr(message.stop_details, "category", None) if message.stop_details else None
        raise ReportError(f"Claude declined to write this report (category: {category})")
    if message.stop_reason == "max_tokens":
        raise ReportError("report was cut off (max_tokens)")
    text = next((b.text for b in message.content if b.type == "text"), None)
    if text is None:
        raise ReportError(f"no report text returned (stop_reason {message.stop_reason})")
    log.info("report model %s, request %s, usage in=%s out=%s", message.model,
             getattr(message, "_request_id", None), message.usage.input_tokens, message.usage.output_tokens)
    return json.loads(text)


async def generate_report(settings: Settings, session_id: str,
                          client: anthropic.AsyncAnthropic | None = None, effort: str | None = None) -> Path:
    """Build inputs, call Claude, validate, render HTML. Returns the HTML path.
    `effort` overrides REPORT_EFFORT for this run (low|medium|high|xhigh|max)."""
    if effort:
        settings = settings.model_copy(update={"report_effort": effort})
    view = load_session(settings.data_dir, session_id)
    if not view:
        raise ReportError(f"unknown session {session_id}")
    key = settings.anthropic_api_key.get_secret_value()
    folder = view.folder
    write_status(folder, "running")
    try:
        inputs = build_inputs(view, settings.report_max_photo_px)
        rdir = _report_dir(folder)
        (rdir / "inputs.txt").write_text(inputs.text, encoding="utf-8")
        # Without a key in .env the SDK resolves ANTHROPIC_API_KEY / an `ant auth login` profile.
        client = client or (anthropic.AsyncAnthropic(api_key=key) if key else anthropic.AsyncAnthropic())
        report = await _ask(client, settings, inputs, None)
        problems = validate(report, inputs.item_ids, set(inputs.refs))
        if problems:
            log.warning("report %s: retrying after validation problems: %s", session_id, problems)
            report = await _ask(client, settings, inputs, "; ".join(problems))
            problems = validate(report, inputs.item_ids, set(inputs.refs))
        meta = {"model": settings.anthropic_model, "effort": settings.report_effort, "generated": datetime.now(UTC).isoformat(),
                "validation_problems": problems, "refs": inputs.refs}
        (rdir / "report.json").write_text(json.dumps({"report": report, "meta": meta}, indent=2, ensure_ascii=False))
        html = render_html(view, report, meta, settings.report_timezone)
        path = rdir / "report.html"
        path.write_text(html, encoding="utf-8")
        write_status(folder, "done", "with warnings" if problems else "")
        log.info("report %s written (%s)%s", session_id, settings.anthropic_model,
                 f" with {len(problems)} validation warnings" if problems else "")
        return path
    except anthropic.AuthenticationError as exc:
        write_status(folder, "failed", "Anthropic credentials missing or invalid: set ANTHROPIC_API_KEY in companion/.env")
        raise ReportError("Anthropic authentication failed") from exc
    except anthropic.RateLimitError as exc:
        write_status(folder, "failed", "rate limited by the Anthropic API; try again shortly")
        raise ReportError(str(exc)) from exc
    except anthropic.APIStatusError as exc:
        write_status(folder, "failed", f"Anthropic API error {exc.status_code}: {exc.message}"[:300])
        raise ReportError(str(exc)) from exc
    except anthropic.APIConnectionError as exc:
        write_status(folder, "failed", "could not reach the Anthropic API")
        raise ReportError(str(exc)) from exc
    except (ReportError, ValueError) as exc:
        write_status(folder, "failed", str(exc)[:300])
        raise ReportError(str(exc)) from exc
    except Exception as exc:   # never leave the console stuck on "running"
        log.exception("report %s failed unexpectedly", session_id)
        write_status(folder, "failed", f"unexpected error: {type(exc).__name__}")
        raise ReportError(f"unexpected error: {exc}") from exc


def render_html(view, report: dict[str, Any], meta: dict[str, Any], zone: str = "UTC") -> str:
    from ..store import format_clock, format_offset
    env = Environment(loader=FileSystemLoader(Path(__file__).resolve().parents[1] / "templates"),
                      autoescape=select_autoescape(["html"]))
    env.filters.update(clock=lambda ms: format_clock(ms, zone), offset=format_offset)
    env.globals["zone"] = zone
    by_id = {i["item_id"]: i for i in report.get("items", [])}
    rows = []
    for c in view.checks:
        finding = by_id.get(c.item["id"], {})
        evidence = []
        for ev in finding.get("evidence", []):
            ref = meta["refs"].get(ev.get("ref"), {})
            evidence.append({**ev, **ref})
        rows.append({"check": c, "finding": finding, "evidence": evidence})
    counts = {s: sum(1 for r in rows if r["finding"].get("status") == s) for s in STATUS_LABELS}
    return env.get_template("report.html").render(
        v=view, s=view.session, report=report, meta=meta, rows=rows, counts=counts,
        status_labels=STATUS_LABELS, overall_labels=OVERALL_LABELS)
