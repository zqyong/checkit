"""Inspection sessions: one Agora agent per session, transcript collection, on-disk record."""
from __future__ import annotations

import asyncio
import json
import logging
import secrets
from dataclasses import asdict, dataclass, field
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

from .agora.convo import DEFAULT_AGENT_BLOCKS, ConvoAI, ConvoAIError
from .agora.tokens import agent_rtc_token
from .agora.whip import whip_token, whip_url
from .config import Settings
from .prompts import (RECORDING_MARKER, current_item_prompt, greeting, load_checklist, redo_announcement,
                      step_announcement, system_prompt)

log = logging.getLogger(__name__)


@dataclass
class Session:
    session_id: str
    device_name: str
    device_id: str
    firmware: str
    channel: str
    device_uid: str
    agent_uid: str
    folder: str
    created: str
    agent_id: str | None = None
    state: str = "starting"          # starting | active | finishing | finished | failed
    finish_reason: str | None = None
    finished: str | None = None
    error: str | None = None
    history_polls: int = 0
    checks_done: int = 0
    photos: int = 0
    extra: dict[str, Any] = field(default_factory=dict)


def _now() -> str:
    return datetime.now(UTC).isoformat(timespec="milliseconds")


def _norm(text: str | None) -> str:
    return " ".join((text or "").split())


def _same_entry(a: dict, b: dict) -> bool:
    """Same role and one text is a prefix of the other (a streamed, partial entry
    and its completed version count as the same entry)."""
    if a.get("role") != b.get("role"):
        return False
    x, y = _norm(a.get("content")), _norm(b.get("content"))
    return x.startswith(y) or y.startswith(x)


def _better(a: dict, b: dict) -> dict:
    return a if len(_norm(a.get("content"))) >= len(_norm(b.get("content"))) else b


def merge_history(known: list[dict], latest: list[dict], window: int = 64) -> list[dict]:
    """Merge a new /history snapshot into what we already have.

    /history returns the whole conversation until it exceeds llm.max_history
    (`window`); below that the latest snapshot is authoritative. Beyond it, find
    the longest suffix of `known` matching a prefix of `latest` and append the rest."""
    latest = [e for e in latest if _norm(e.get("content"))]   # drop empty ASR turns
    if not known or len(latest) < window:
        return list(latest) if len(latest) >= len(known) or not known else known
    for overlap in range(min(len(known), len(latest)), 0, -1):
        if all(_same_entry(k, n) for k, n in zip(known[-overlap:], latest[:overlap])):
            merged = known[:-overlap] + [_better(k, n) for k, n in zip(known[-overlap:], latest[:overlap])]
            return merged + latest[overlap:]
    return known + latest


class SessionManager:
    def __init__(self, settings: Settings, convo: ConvoAI):
        self.settings = settings
        self.convo = convo
        self.sessions: dict[str, Session] = {}
        self._pollers: dict[str, asyncio.Task] = {}
        self._history: dict[str, list[dict]] = {}
        self._locks: dict[str, asyncio.Lock] = {}
        self.checklist = load_checklist(settings.checklist_file)
        self.agent_blocks = (json.loads(settings.agent_config_file.read_text())
                             if settings.agent_config_file else None)
        blocks = self.agent_blocks or DEFAULT_AGENT_BLOCKS
        self.max_history = int(blocks.get("llm", {}).get("max_history", 32))
        self._background: set[asyncio.Task] = set()

    # ---- persistence -------------------------------------------------------------
    def _dir(self, s: Session) -> Path:
        return Path(s.folder)

    def _save(self, s: Session) -> None:
        d = self._dir(s)
        d.mkdir(parents=True, exist_ok=True)
        (d / "session.json").write_text(json.dumps(asdict(s), indent=2))

    def _write_json(self, s: Session, rel: str, data: Any) -> None:
        p = self._dir(s) / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(data, indent=2, ensure_ascii=False))

    # ---- lifecycle --------------------------------------------------------------
    async def create(self, device_name: str, device_id: str, firmware: str) -> tuple[Session, dict]:
        st = self.settings
        sid = secrets.token_hex(6)
        stamp = datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
        s = Session(
            session_id=sid, device_name=device_name, device_id=device_id[:64], firmware=firmware[:64],
            channel=f"insp-{sid}", device_uid=f"dev-{sid}", agent_uid=f"agent-{sid}",
            folder=str((st.data_dir / "sessions" / f"{stamp}_{sid}").resolve()), created=_now(),
        )
        self.sessions[sid] = s
        self._locks[sid] = asyncio.Lock()
        self._write_json(s, "checklist.json", self.checklist)
        app_cert = st.agora_app_cert.get_secret_value()
        token = agent_rtc_token(st.agora_app_id, app_cert, s.channel, s.agent_uid, st.agent_token_ttl_s)
        try:
            resp = await self.convo.join(
                name=f"insp-{sid}", channel=s.channel, token=token, agent_uid=s.agent_uid,
                remote_uid=s.device_uid, system_prompt=system_prompt(self.checklist),
                greeting=greeting(self.checklist), idle_timeout=st.agent_idle_timeout_s,
                blocks=self.agent_blocks)
        except (ConvoAIError, OSError) as exc:
            s.state, s.error = "failed", str(exc)
            self._save(s)
            raise
        s.agent_id = resp.get("agent_id")
        s.state = "active"
        self._write_json(s, "agora/join_response.json", resp)
        self._save(s)
        jwt, exp = whip_token(st.agora_app_id, app_cert, s.channel, st.whip_token_ttl_s)
        grant = {
            "session_id": sid,
            "whip": {"url": whip_url(st.agora_whip_base_url, s.channel, s.device_uid), "token": jwt, "exp": exp},
            "ws_url": "",
        }
        self._history[sid] = []
        self._pollers[sid] = asyncio.create_task(self._poll_history(s))
        log.info("session %s started: device=%s agent=%s", sid, device_name, s.agent_id)
        return s, grant

    async def _poll_history(self, s: Session) -> None:
        while s.state == "active":
            await asyncio.sleep(self.settings.history_poll_s)
            await self._fetch_history(s)

    async def _fetch_history(self, s: Session) -> None:
        if not s.agent_id:
            return
        try:
            data = await self.convo.history(s.agent_id)
        except (ConvoAIError, OSError) as exc:
            log.warning("session %s history poll failed: %s", s.session_id, exc)
            return
        s.history_polls += 1
        contents = [{"role": c.get("role"), "content": c.get("content")} for c in data.get("contents", [])]
        self._history[s.session_id] = merge_history(self._history.get(s.session_id, []), contents,
                                                    window=self.max_history)
        self._write_json(s, "agora/history_merged.json", self._history[s.session_id])

    async def finish(self, sid: str, reason: str) -> Session:
        s = self.sessions[sid]
        async with self._locks[sid]:
            if s.state in ("finished", "failed"):
                return s
            s.state, s.finish_reason = "finishing", reason[:64]
            self._save(s)
            poller = self._pollers.pop(sid, None)
            if poller:
                poller.cancel()
            if s.agent_id:
                # History disappears after /leave, while /turns is only served once the
                # agent has stopped: final history -> leave -> turns (retried, async).
                await self._fetch_history(s)
                try:
                    await self.convo.leave(s.agent_id)
                except ConvoAIError as exc:
                    if exc.status != 404:   # agent may already have left on idle timeout
                        log.warning("session %s leave failed: %s", sid, exc)
                except OSError as exc:
                    log.warning("session %s leave failed: %s", sid, exc)
            s.state, s.finished = "finished", _now()
            self._save(s)
            if s.agent_id:
                self._spawn(self._fetch_turns(s))
            if self.settings.anthropic_api_key.get_secret_value():
                self._spawn(self._auto_report(s))
            log.info("session %s finished (%s), %d transcript entries", sid, reason,
                     len(self._history.get(sid, [])))
            return s

    def _spawn(self, coro) -> None:
        task = asyncio.create_task(coro)
        self._background.add(task)
        task.add_done_callback(self._background.discard)

    async def _auto_report(self, s: Session) -> None:
        from .report.generate import ReportError, generate_report
        await asyncio.sleep(5 * self.settings.retry_scale)   # let late photo uploads land
        try:
            await generate_report(self.settings, s.session_id)
        except ReportError as exc:
            log.warning("session %s: automatic report failed: %s", s.session_id, exc)

    TURNS_RETRY_DELAYS_S = (3.0, 10.0, 30.0, 60.0)

    async def _fetch_turns(self, s: Session) -> None:
        for delay in self.TURNS_RETRY_DELAYS_S:
            await asyncio.sleep(delay * self.settings.retry_scale)
            try:
                turns = await self.convo.turns(s.agent_id)
            except ConvoAIError as exc:
                if exc.status == 404:
                    continue   # not published yet
                log.warning("session %s turns failed: %s", s.session_id, exc)
                return
            except OSError as exc:
                log.warning("session %s turns failed: %s", s.session_id, exc)
                continue
            self._write_json(s, "agora/turns.json", turns)
            log.info("session %s: %d turns saved", s.session_id, len(turns))
            return
        log.warning("session %s: turns unavailable after retries", s.session_id)

    async def wait_background(self) -> None:
        if self._background:
            await asyncio.gather(*self._background, return_exceptions=True)

    # ---- board events and photos -------------------------------------------------
    def _append_event(self, s: Session, record: dict) -> None:
        d = self._dir(s)
        d.mkdir(parents=True, exist_ok=True)
        with (d / "events.jsonl").open("a", encoding="utf-8") as f:
            f.write(json.dumps({"t_server": _now(), **record}, ensure_ascii=False) + "\n")

    async def handle_event(self, sid: str, event: dict) -> None:
        """Board events: start / stop (legacy: done) / redo of a check's recording segment."""
        s = self.sessions[sid]
        self._append_event(s, {"kind": "event", **event})
        kind = event.get("type")
        if kind not in ("start", "stop", "done", "redo") or s.state != "active" or not s.agent_id:
            return
        index = int(event.get("index", -1))
        items = self.checklist["items"]
        if not 0 <= index < len(items) or items[index]["id"] != event.get("item_id"):
            log.warning("session %s: %s event for unknown item %r", sid, kind, event.get("item_id"))
            return
        done = s.extra.setdefault("done_items", [])
        if kind in ("stop", "done"):
            if items[index]["id"] not in done:
                done.append(items[index]["id"])
            speech, prompt_index = step_announcement(self.checklist, index), index + 1
        elif kind == "redo":
            if items[index]["id"] in done:
                done.remove(items[index]["id"])
            speech, prompt_index = redo_announcement(self.checklist, index), index
        else:   # start
            speech, prompt_index = RECORDING_MARKER, None
        s.checks_done = len(done)
        self._save(s)
        try:
            # INTERRUPT: the inspector just pressed the button; these lines also mark
            # segment boundaries in the transcript (see store._segment_by_markers).
            await self.convo.speak(s.agent_id, speech, priority="INTERRUPT")
            if prompt_index is not None:
                await self.convo.update_system_prompt(s.agent_id, current_item_prompt(self.checklist, prompt_index))
        except (ConvoAIError, OSError) as exc:
            log.warning("session %s: guidance for %s failed: %s", sid, kind, exc)

    def save_photo(self, sid: str, marker_id: int, item_id: str, t_dev_ms: int | None, data: bytes) -> Path:
        s = self.sessions[sid]
        safe_item = "".join(c for c in item_id if c.isalnum() or c in "-_")[:16] or "item"
        path = self._dir(s) / "photos" / f"M{marker_id:02d}_{safe_item}.jpg"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        s.photos += 1
        self._save(s)
        self._append_event(s, {"kind": "photo", "marker_id": marker_id, "item_id": safe_item,
                               "t_dev_ms": t_dev_ms, "file": str(path.relative_to(self._dir(s))),
                               "bytes": len(data)})
        return path

    async def finish_all(self, reason: str) -> None:
        for sid, s in list(self.sessions.items()):
            if s.state in ("starting", "active"):
                await self.finish(sid, reason)
