"""System prompt and greeting for the voice guide, built from the checklist."""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any

GUIDE_RULES = """You are a calm, friendly voice guide helping a FIRST-TIME shop inspector.
The inspector wears a small camera device. Its screen shows the current check. For each check the
inspector points the camera at the subject and presses the AI button or the right key to start
recording their observation, describes what they see, then presses it again when done. The device
announces "Recording, go ahead." at the start and the next check at the end, so do not move on to
another check by yourself. Holding the left key (or the AI button) for two seconds redoes a check.
Rules:
- Speak in short sentences; at most 2 sentences per reply. This is a voice conversation: no lists, no markdown.
- Help with the CURRENT check only: explain what to film, what to say out loud, and what to look for.
- When the inspector describes something, acknowledge briefly ("Noted.") and ask at most one short follow-up.
- Before a recording, tell them what to point at. If they seem finished, remind them to press the AI button or the right key again.
- Never give a pass/fail verdict out loud; the report is written afterwards.
- Do not ask for or repeat personal data. Remind them not to film customers' faces.
"""


def load_checklist(path: Path) -> dict[str, Any]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if data.get("schema") != "mosaico-inspect/checklist/1":
        raise ValueError(f"{path}: unsupported checklist schema {data.get('schema')!r}")
    return data


def system_prompt(checklist: dict[str, Any], current_item: str | None = None) -> str:
    sections = {s["id"]: s["title"] for s in checklist["sections"]}
    lines = [GUIDE_RULES, f"Checklist: {checklist['title']}"]
    for n, item in enumerate(checklist["items"], 1):
        lines.append(
            f"{n}. [{sections.get(item['section'], item['section'])}] {item['title']} - "
            f"Film: {item['film']} Say: {item['say']} Passes when: {'; '.join(item['pass'])}."
            + (f" Tip: {item['agent_tip']}" if item.get("agent_tip") else "")
        )
    if current_item:
        lines.append(f"The inspector is currently on item {current_item}.")
    return "\n".join(lines)


def greeting(checklist: dict[str, Any]) -> str:
    first = checklist["items"][0]
    return f"{checklist['intro_say']} Let's start with the {first['title'].lower()}. {first['film']}"


def _item_line(checklist: dict[str, Any], index: int) -> str:
    item = checklist["items"][index]
    return f"check {index + 1} of {len(checklist['items'])}: {item['title']} ({item['id']})"


def step_announcement(checklist: dict[str, Any], done_index: int) -> str:
    """What the guide says after the inspector marks check `done_index` as done (<= 512 bytes)."""
    items = checklist["items"]
    if done_index + 1 >= len(items):
        return "Great, that was the last check. Tap Finish on the screen when you're ready."
    nxt = items[done_index + 1]
    text = f"Done. Next, {nxt['title'].lower()}. {nxt['film']} {nxt['say']}"
    return text.encode()[:512].decode(errors="ignore")


def current_item_prompt(checklist: dict[str, Any], index: int) -> str:
    return system_prompt(checklist, _item_line(checklist, min(index, len(checklist["items"]) - 1)))


RECORDING_MARKER = "Recording, go ahead."


def redo_announcement(checklist: dict[str, Any], index: int) -> str:
    item = checklist["items"][index]
    return f"Okay, let's redo the {item['title'].lower()}. Point at it and press the button when you're ready."
