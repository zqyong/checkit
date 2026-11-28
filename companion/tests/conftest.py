import json
from pathlib import Path

import httpx
import pytest

from inspect_companion.agora.convo import ConvoAI
from inspect_companion.config import Settings

APP_ID = "970ca35de60c44645bbae8a215061b33"
CERT = "5cfd2fd1755d40ecb72977518be15d3b"
CHECKLIST = Path(__file__).resolve().parents[2] / "checklists" / "generic-shop-en.json"


class FakeAgora:
    """In-memory ConvoAI REST server for tests."""

    def __init__(self):
        self.calls: list[tuple[str, str, dict | None]] = []
        self.history = [{"role": "assistant", "content": "Hi, I'm your inspection guide."}]
        self.join_status = 200
        self.agent_running = True

    def handler(self, request: httpx.Request) -> httpx.Response:
        body = json.loads(request.content) if request.content else None
        path = request.url.path.split(f"/projects/{APP_ID}")[1]
        self.calls.append((request.method, path, body))
        assert request.headers["authorization"].startswith("Basic ")
        if path == "/join":
            if self.join_status != 200:
                return httpx.Response(self.join_status, json={"reason": "bad"})
            return httpx.Response(200, json={"agent_id": "A1", "create_ts": 1, "status": "RUNNING"})
        if path.endswith("/history"):
            return httpx.Response(200, json={"agent_id": "A1", "contents": self.history})
        if path.endswith("/turns") and self.agent_running:
            return httpx.Response(404, json={"reason": "TaskNotFound"})   # real Agora behaviour
        if path.endswith("/turns"):
            return httpx.Response(200, json={"turns": [{"turn_id": 1, "start": {"start_at": 1000},
                                                        "end": {"end_at": 2000}}],
                                             "pagination": {"is_last_page": True}})
        if path.endswith("/speak") or path.endswith("/update"):
            return httpx.Response(200, json={"agent_id": "A1"})
        if path.endswith("/leave"):
            self.agent_running = False
            return httpx.Response(200)
        return httpx.Response(404)


@pytest.fixture
def fake_agora():
    return FakeAgora()


@pytest.fixture
def settings(tmp_path):
    return Settings(_env_file=None, agora_app_id=APP_ID, agora_app_cert=CERT,
                    agora_customer_id="cid", agora_customer_secret="secret", data_dir=tmp_path,
                    checklist_file=CHECKLIST, history_poll_s=3600, retry_scale=0.0)


@pytest.fixture
def convo(fake_agora, settings):
    client = httpx.AsyncClient(transport=httpx.MockTransport(fake_agora.handler))
    return ConvoAI(settings.agora_app_id, "cid", "secret", settings.agora_rest_base_url, client=client)
