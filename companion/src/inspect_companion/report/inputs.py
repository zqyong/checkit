"""Build the model input (text + photos) from a recorded session."""
from __future__ import annotations

import base64
import io
from dataclasses import dataclass, field
from typing import Any

from PIL import Image

from ..store import SessionView, format_offset


@dataclass
class ReportInputs:
    text: str
    photos: list[tuple[str, str, str]] = field(default_factory=list)   # (ref, item_id, base64 JPEG)
    refs: dict[str, dict[str, Any]] = field(default_factory=dict)      # ref -> {kind, item_id, text|file}
    item_ids: list[str] = field(default_factory=list)


def _photo_base64(path, max_px: int) -> str:
    with Image.open(path) as im:
        im = im.convert("RGB")
        im.thumbnail((max_px, max_px))
        buf = io.BytesIO()
        im.save(buf, "JPEG", quality=80)
    return base64.standard_b64encode(buf.getvalue()).decode()


def build_inputs(view: SessionView, max_photo_px: int = 1024) -> ReportInputs:
    out = ReportInputs(text="")
    lines = [f"Inspection {view.session.get('session_id')} on {view.session.get('created', '')[:10]}, "
             f"device {view.session.get('device_name')}."]
    if not view.aligned:
        lines.append("Note: speech could not be matched to individual checks; it is listed once at the end.")
    t_count = 0
    for c in view.checks:
        item = c.item
        out.item_ids.append(item["id"])
        lines.append("")
        lines.append(f"## Check {c.index + 1}: {item['title']} (item_id {item['id']})")
        lines.append(f"Inspector was asked to film: {item.get('film', '')} and say: {item.get('say', '')}")
        if item.get("pass"):
            lines.append("Pass criteria: " + "; ".join(item["pass"]))
        if item.get("fail_examples"):
            lines.append("Examples of failure: " + "; ".join(item["fail_examples"]))
        if c.done_ms:
            secs = f" ({c.recording_ms // 1000} s)" if c.recording_ms else ""
            lines.append(f"The inspector recorded an observation for this check{secs}.")
        else:
            lines.append("No finished recording for this check (it may have been skipped).")
        if c.redos:
            lines.append(f"The inspector redid this check {c.redos} time(s); only the last attempt counts.")
        if c.photo:
            ref = f"M{len(out.photos) + 1:02d}"
            out.refs[ref] = {"kind": "photo", "item_id": item["id"], "file": c.photo}
            out.photos.append((ref, item["id"], _photo_base64(view.folder / "photos" / c.photo, max_photo_px)))
            when = format_offset(c.photo_ms, view.started_ms)
            lines.append(f"Photo {ref} was taken {when} into the inspection, as the inspector started recording "
                         "with the camera pointed at the subject (attached above).")
        spoken = [u for u in c.utterances if u.phase != "redone"] if view.aligned else []
        for phase, heading in (("observation", "Inspector's recorded observation (most important evidence):"),
                               ("conversation", "Other conversation with the guide during this check:")):
            group = [u for u in spoken if u.phase == phase]
            if not group:
                continue
            lines.append(heading)
            for u in group:
                t_count += 1
                ref = f"T{t_count:02d}"
                out.refs[ref] = {"kind": "transcript", "item_id": item["id"], "role": u.role, "text": u.text}
                who = "Inspector" if u.role == "user" else "Guide"
                lines.append(f"  [{ref}] {who}: {u.text}")
    if not view.aligned and view.transcript:
        lines.append("")
        lines.append("## Full transcript")
        for u in view.transcript:
            t_count += 1
            ref = f"T{t_count:02d}"
            out.refs[ref] = {"kind": "transcript", "item_id": None, "role": u.role, "text": u.text}
            lines.append(f"  [{ref}] {'Inspector' if u.role == 'user' else 'Guide'}: {u.text}")
    out.text = "\n".join(lines)
    return out
