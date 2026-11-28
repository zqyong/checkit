"""HTTP API used by the board."""
from __future__ import annotations

import json
import logging
from contextlib import asynccontextmanager

from fastapi import Depends, FastAPI, Header, HTTPException, Request
from pydantic import BaseModel, Field

from .agora.convo import ConvoAI, ConvoAIError
from .auth import DeviceRegistry
from .config import Settings, get_settings
from .console import create_router
from .session import SessionManager

log = logging.getLogger(__name__)
MAX_PHOTO_BYTES = 4 * 1024 * 1024


class OpenSessionRequest(BaseModel):
    device_id: str = Field("", max_length=64)
    fw: str = Field("", max_length=64)


class FinishRequest(BaseModel):
    reason: str = Field("user_requested", max_length=64)


def create_app(settings: Settings | None = None, convo: ConvoAI | None = None) -> FastAPI:
    settings = settings or get_settings()
    registry = DeviceRegistry(settings.data_dir / "devices.json")

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        missing = settings.missing_agora()
        if missing:
            log.error("Agora settings missing: %s (see .env.example)", ", ".join(missing))
        client = convo or ConvoAI(settings.agora_app_id, settings.agora_customer_id,
                                  settings.agora_customer_secret.get_secret_value(),
                                  settings.agora_rest_base_url)
        app.state.sessions = SessionManager(settings, client)
        yield
        await app.state.sessions.finish_all("companion_shutdown")
        await app.state.sessions.wait_background()
        await client.aclose()

    app = FastAPI(title="Inspector companion", version="0.1.0", lifespan=lifespan)
    app.include_router(create_router(settings))

    def device(authorization: str = Header("")) -> str:
        token = authorization.removeprefix("Bearer ").strip()
        name = registry.authenticate(token) if token else None
        if not name:
            raise HTTPException(401, "invalid device token")
        return name

    def manager() -> SessionManager:
        return app.state.sessions

    @app.get("/healthz")
    async def healthz():
        return {"ok": True, "agora_configured": not settings.missing_agora()}

    @app.post("/api/v1/sessions", status_code=201)
    async def open_session(req: OpenSessionRequest, name: str = Depends(device),
                           sessions: SessionManager = Depends(manager)):
        if settings.missing_agora():
            raise HTTPException(503, "companion is missing Agora configuration")
        try:
            _, grant = await sessions.create(name, req.device_id, req.fw)
        except ConvoAIError as exc:
            log.error("agent start failed: %s", exc)
            raise HTTPException(502, "voice agent could not be started") from exc
        except ValueError as exc:
            log.error("agent token failed: %s", exc)
            raise HTTPException(503, "companion Agora credentials are invalid") from exc
        return grant

    def owned(sid: str, name: str, sessions: SessionManager):
        s = sessions.sessions.get(sid)
        if not s or s.device_name != name:
            raise HTTPException(404, "unknown session")
        return s

    @app.post("/api/v1/sessions/{sid}/finish")
    async def finish(sid: str, req: FinishRequest, name: str = Depends(device),
                     sessions: SessionManager = Depends(manager)):
        owned(sid, name, sessions)
        s = await sessions.finish(sid, req.reason)
        return {"session_id": sid, "state": s.state}

    @app.post("/api/v1/sessions/{sid}/events", status_code=202)
    async def event(sid: str, request: Request, name: str = Depends(device),
                    sessions: SessionManager = Depends(manager)):
        owned(sid, name, sessions)
        body = await request.body()
        if len(body) > 2048:
            raise HTTPException(413, "event too large")
        try:
            data = json.loads(body)
        except ValueError as exc:
            raise HTTPException(400, "invalid JSON") from exc
        if not isinstance(data, dict):
            raise HTTPException(400, "event must be an object")
        await sessions.handle_event(sid, data)
        return {"ok": True}

    @app.post("/api/v1/sessions/{sid}/photos/{marker_id}", status_code=201)
    async def photo(sid: str, marker_id: int, request: Request, item_id: str = "", t_dev_ms: int | None = None,
                    name: str = Depends(device), sessions: SessionManager = Depends(manager)):
        owned(sid, name, sessions)
        data = await request.body()
        if not data or len(data) > MAX_PHOTO_BYTES:
            raise HTTPException(413, "photo missing or too large")
        if not data.startswith(b"\xff\xd8"):
            raise HTTPException(415, "expected a JPEG")
        path = sessions.save_photo(sid, marker_id, item_id, t_dev_ms, data)
        return {"ok": True, "file": path.name}

    @app.get("/api/v1/sessions/{sid}/status")
    async def status(sid: str, name: str = Depends(device), sessions: SessionManager = Depends(manager)):
        s = owned(sid, name, sessions)
        return {"session_id": sid, "state": s.state, "agent_id": s.agent_id,
                "history_polls": s.history_polls}

    return app
