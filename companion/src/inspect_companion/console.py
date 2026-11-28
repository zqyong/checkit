"""Local web console for recorded inspections (read-only).

Served only to requests made on this machine: the companion is also exposed to
boards through a public tunnel, so anything else gets 404."""
from __future__ import annotations

import asyncio
import ipaddress
import logging
from datetime import datetime
from pathlib import Path
from urllib.parse import urlsplit

from fastapi import APIRouter, Depends, HTTPException, Request
from fastapi.responses import FileResponse, HTMLResponse, RedirectResponse
from jinja2 import Environment, FileSystemLoader, select_autoescape

from .config import Settings
from .report.generate import ReportError, generate_report, read_status, write_status
from .store import list_sessions, load_session

log = logging.getLogger(__name__)
LOCAL_HOSTS = {"localhost", "127.0.0.1", "::1"}


def _local_only(request: Request) -> None:
    client = request.client.host if request.client else ""
    hostname = (urlsplit("//" + request.headers.get("host", "")).hostname or "").lower()
    try:
        loopback = ipaddress.ip_address(client).is_loopback
    except ValueError:
        loopback = False
    # Tunnel traffic also arrives from cloudflared on loopback, but with the public Host name.
    if not loopback or hostname not in LOCAL_HOSTS:
        raise HTTPException(404)


def _same_origin(request: Request) -> None:
    """Reject cross-site form posts (another web page making the browser call localhost)."""
    origin = request.headers.get("origin") or request.headers.get("referer") or ""
    if (urlsplit(origin).hostname or "").lower() not in LOCAL_HOSTS:
        raise HTTPException(403, "cross-site request")


def _clock(ms: int | None) -> str:
    return datetime.fromtimestamp(ms / 1000).strftime("%H:%M:%S") if ms else "–"


def _offset(ms: int | None, start: int | None) -> str:
    if not ms or not start:
        return "–"
    s = max(0, (ms - start) // 1000)
    return f"{s // 60:02d}:{s % 60:02d}"


def _duration(seconds: int | None) -> str:
    if seconds is None:
        return "–"
    return f"{seconds // 60}m {seconds % 60:02d}s"


def _date(iso: str | None) -> str:
    if not iso:
        return "–"
    return datetime.fromisoformat(iso).astimezone().strftime("%d %b %Y, %H:%M")


def create_router(settings: Settings, report_client=None) -> APIRouter:
    env = Environment(loader=FileSystemLoader(Path(__file__).parent / "templates"),
                      autoescape=select_autoescape(["html"]))
    from .store import format_clock
    env.filters.update(clock=lambda ms: format_clock(ms, settings.report_timezone), offset=_offset,
                       duration=_duration, date=_date)
    _tasks: set[asyncio.Task] = set()
    router = APIRouter(prefix="/console", dependencies=[Depends(_local_only)], include_in_schema=False)

    @router.get("", response_class=HTMLResponse)
    async def index():
        return env.get_template("console_list.html").render(sessions=list_sessions(settings.data_dir))

    @router.get("/sessions/{sid}", response_class=HTMLResponse)
    async def session(sid: str):
        view = load_session(settings.data_dir, sid)
        if not view:
            raise HTTPException(404)
        return env.get_template("console_session.html").render(
            v=view, s=view.session, report_status=read_status(view.folder),
            report_ready=(view.folder / "report" / "report.html").exists(),
            report_configured=bool(settings.anthropic_api_key.get_secret_value() or report_client))

    @router.post("/sessions/{sid}/report", dependencies=[Depends(_same_origin)])
    async def make_report(sid: str):
        view = load_session(settings.data_dir, sid)
        if not view:
            raise HTTPException(404)
        if read_status(view.folder).get("state") != "running":
            write_status(view.folder, "running")
            task = asyncio.create_task(_run_report(sid))
            _tasks.add(task)
            task.add_done_callback(_tasks.discard)
        return RedirectResponse(f"/console/sessions/{sid}#report", status_code=303)

    async def _run_report(sid: str) -> None:
        try:
            await generate_report(settings, sid, client=report_client)
        except ReportError as exc:
            log.warning("report %s failed: %s", sid, exc)

    @router.get("/sessions/{sid}/files/{path:path}")
    async def file(sid: str, path: str):
        view = load_session(settings.data_dir, sid)
        if not view:
            raise HTTPException(404)
        target = (view.folder / path).resolve()
        if not target.is_file() or not target.is_relative_to(view.folder.resolve()):
            raise HTTPException(404)
        return FileResponse(target)

    return router
