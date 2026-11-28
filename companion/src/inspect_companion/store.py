"""Read-only access to recorded sessions on disk, for the web console and reports."""
from __future__ import annotations

import json
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Any


@dataclass
class Utterance:
    role: str                 # "user" (inspector) or "assistant" (guide)
    text: str
    t_ms: int | None = None   # Unix ms of the conversation turn, when aligned
    phase: str = "conversation"   # "observation" (said while recording), "conversation", or "redone"


@dataclass
class CheckRecord:
    index: int
    item: dict[str, Any]
    done_ms: int | None = None
    photo: str | None = None          # file name under photos/ (latest recording not redone)
    photo_ms: int | None = None       # Unix ms the photo was taken (start press, as received)
    recording_ms: int | None = None   # length of that recording, from the board
    redos: int = 0
    utterances: list[Utterance] = field(default_factory=list)


@dataclass
class SessionView:
    session: dict[str, Any]
    folder: Path
    started_ms: int | None
    finished_ms: int | None
    checks: list[CheckRecord]
    transcript: list[Utterance]
    aligned: bool
    turns: list[dict[str, Any]]
    files: list[str]
    checklist_title: str = ""

    @property
    def duration_s(self) -> int | None:
        if self.started_ms and self.finished_ms:
            return max(0, (self.finished_ms - self.started_ms) // 1000)
        return None


def _iso_ms(value: str | None) -> int | None:
    if not value:
        return None
    try:
        return int(datetime.fromisoformat(value).timestamp() * 1000)
    except ValueError:
        return None


def _read_json(path: Path, default: Any) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return default


def list_sessions(data_dir: Path) -> list[dict[str, Any]]:
    """Newest first: summary dicts from each session.json."""
    root = data_dir / "sessions"
    out = []
    for folder in sorted(root.iterdir(), reverse=True) if root.exists() else []:
        s = _read_json(folder / "session.json", None)
        if not s:
            continue
        start, end = _iso_ms(s.get("created")), _iso_ms(s.get("finished"))
        s["duration_s"] = (end - start) // 1000 if start and end else None
        s["photo_count"] = len(list((folder / "photos").glob("*.jpg"))) if (folder / "photos").exists() else 0
        out.append(s)
    return out


def find_folder(data_dir: Path, session_id: str) -> Path | None:
    if not session_id.isalnum():
        return None
    matches = list((data_dir / "sessions").glob(f"*_{session_id}"))
    return matches[0] if len(matches) == 1 else None


def _align(history: list[dict], turns: list[dict]) -> tuple[list[Utterance], bool]:
    """Give each inspector utterance the start time of its voice_input turn.

    Agora history has no timestamps; /turns has times but no text. They pair up
    in order when the counts of user entries and voice_input turns match."""
    utterances = [Utterance(e.get("role", ""), (e.get("content") or "").strip()) for e in history
                  if (e.get("content") or "").strip()]
    voice = [t for t in turns if t.get("start", {}).get("type") == "voice_input"]
    users = [u for u in utterances if u.role == "user"]
    if not users or len(users) != len(voice):
        return utterances, False
    for u, t in zip(users, voice):
        u.t_ms = t["start"].get("start_at")
    # Guide lines inherit the time of the inspector line they answer (or the greeting).
    greeting = next((t["start"].get("start_at") for t in turns if t.get("start", {}).get("type") == "greeting"),
                    None)
    current = greeting
    for u in utterances:
        if u.role == "user":
            current = u.t_ms
        else:
            u.t_ms = current
    return utterances, True


def _norm(text: str) -> str:
    return "".join(ch for ch in text.lower() if ch.isalnum())


def _segment_by_announcements(transcript: list[Utterance], checks: list[CheckRecord]) -> bool:
    """Split the transcript at the guide's spoken markers.

    The companion makes the guide say, at each AI-button press:
      start  -> "Recording, go ahead."          (inspector's observation begins)
      finish -> "Done. Next, <title>. ..."       (next check begins)
      redo   -> "Okay, let's redo the <title>..." (that check's last recording is discarded)
    Lines between a start marker and the next finish/redo marker are the inspector's
    observation. Returns False (assigning nothing) when no marker is found."""
    if not checks:
        return False
    nexts = [(_norm("donenext" + c.item.get("title", "")), c) for c in checks]
    redos = [(_norm("okayletsredothe" + c.item.get("title", "")), c) for c in checks]
    current, recording, found = checks[0], False, False
    run: list[Utterance] = []           # lines of the current recording
    placed: list[tuple[CheckRecord, Utterance]] = []
    for u in transcript:
        key = _norm(u.text) if u.role == "assistant" else ""
        nxt = next((c for k, c in nexts if key.startswith(k)), None) if key else None
        red = next((c for k, c in redos if key.startswith(k)), None) if key else None
        if key.startswith("recordinggoahead"):
            found, recording, run = True, True, []
            placed.append((current, u))
            continue
        if nxt or red:
            found = True
            if red:
                for line in run:
                    line.phase = "redone"
            recording, run = False, []
            current = nxt or red
            placed.append((current, u))
            continue
        if recording:
            u.phase = "observation"
            run.append(u)
        placed.append((current, u))
    if not found:
        for u in transcript:
            u.phase = "conversation"
        return False
    for check, u in placed:   # legacy single-press sessions have only "Done. Next" markers
        check.utterances.append(u)
    return True


def load_session(data_dir: Path, session_id: str) -> SessionView | None:
    folder = find_folder(data_dir, session_id)
    if not folder:
        return None
    session = _read_json(folder / "session.json", {})
    checklist = _read_json(folder / "checklist.json", {"items": []})
    history = _read_json(folder / "agora" / "history_merged.json", [])
    turns = _read_json(folder / "agora" / "turns.json", [])
    events = []
    events_path = folder / "events.jsonl"
    if events_path.exists():
        for line in events_path.read_text(encoding="utf-8").splitlines():
            try:
                events.append(json.loads(line))
            except ValueError:
                continue

    checks = [CheckRecord(i, item) for i, item in enumerate(checklist.get("items", []))]
    by_id = {c.item["id"]: c for c in checks}
    photos = {e.get("marker_id"): Path(e["file"]).name for e in events if e.get("kind") == "photo" and e.get("file")}
    photo_received = {e.get("marker_id"): _iso_ms(e.get("t_server")) for e in events if e.get("kind") == "photo"}
    started_at: dict[int, int | None] = {}  # segment id -> start press time (= photo time)
    active: dict[str, int | None] = {}      # item_id -> segment id of its latest live recording
    for e in events:
        c = by_id.get(e.get("item_id"))
        if not c or e.get("kind") != "event":
            continue
        kind, seg = e.get("type"), e.get("segment_id", e.get("marker_id"))
        if kind == "start":
            active[c.item["id"]] = seg
            started_at[seg] = _iso_ms(e.get("t_server"))
            c.done_ms = None
        elif kind in ("stop", "done"):
            c.done_ms = _iso_ms(e.get("t_server"))
            c.recording_ms = e.get("duration_ms")
            if kind == "done":                   # legacy single-press flow: photo taken at "done"
                active[c.item["id"]] = seg
                started_at[seg] = _iso_ms(e.get("t_server"))
        elif kind == "redo":
            active[c.item["id"]] = None
            c.done_ms, c.recording_ms = None, None
            c.redos += 1
    for c in checks:
        seg = active.get(c.item["id"])
        c.photo = photos.get(seg)
        if c.photo:
            c.photo_ms = started_at.get(seg) or photo_received.get(seg)

    transcript, aligned = _align(history, turns)
    started = _iso_ms(session.get("created"))
    segmented = _segment_by_announcements(transcript, checks)
    if segmented:
        aligned = True
    elif aligned:
        # A line belongs to the first check whose "done" press came after it.
        bounds = [(c, c.done_ms) for c in checks]
        for u in transcript:
            if u.t_ms is None:
                continue
            target = next((c for c, done in bounds if done and u.t_ms <= done), None)
            if target is None:
                target = next((c for c, done in bounds if not done), checks[-1] if checks else None)
            if target:
                target.utterances.append(u)
    files = sorted(str(p.relative_to(folder)) for p in folder.rglob("*") if p.is_file())
    return SessionView(session, folder, started, _iso_ms(session.get("finished")), checks, transcript, aligned,
                       turns, files, checklist.get("title", ""))


def format_clock(ms: int | None, zone: str = "UTC") -> str:
    """Local wall-clock time HH:MM:SS for a Unix-ms timestamp."""
    if not ms:
        return "–"
    from zoneinfo import ZoneInfo
    return datetime.fromtimestamp(ms / 1000, ZoneInfo(zone)).strftime("%H:%M:%S")


def format_offset(ms: int | None, start_ms: int | None) -> str:
    """MM:SS since the inspection started."""
    if not ms or not start_ms:
        return "–"
    s = max(0, (ms - start_ms) // 1000)
    return f"{s // 60:02d}:{s % 60:02d}"
