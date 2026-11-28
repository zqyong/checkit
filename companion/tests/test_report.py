import json
from types import SimpleNamespace

from fastapi.testclient import TestClient

from inspect_companion.api import create_app
from inspect_companion.auth import DeviceRegistry
from inspect_companion.report.generate import generate_report
from inspect_companion.report.schema import validate

LOCAL = {"host": "localhost:8787", "origin": "http://localhost:8787"}


class _Stream:
    def __init__(self, message):
        self._message = message

    async def __aenter__(self):
        return self

    async def __aexit__(self, *exc):
        return False

    async def get_final_message(self):
        return self._message


class FakeAnthropic:
    """Mimics AsyncAnthropic().beta.messages.stream(...) with canned structured output."""

    def __init__(self, replies, stop_reason="end_turn"):
        self.replies = list(replies)
        self.requests = []
        self.stop_reason = stop_reason
        self.beta = SimpleNamespace(messages=SimpleNamespace(stream=self._stream))

    def _stream(self, **kwargs):
        self.requests.append(kwargs)
        text = SimpleNamespace(type="text", text=json.dumps(self.replies.pop(0)))
        msg = SimpleNamespace(content=[text], stop_reason=self.stop_reason, stop_details=None,
                              model=kwargs["model"],
                              usage=SimpleNamespace(input_tokens=1, output_tokens=1))
        return _Stream(msg)


def _report_for(item_ids, refs=("M01",)):
    return {"overall_status": "needs_follow_up", "summary": "Mostly fine.",
            "items": [{"item_id": i, "status": "pass" if n == 0 else "not_inspected", "confidence": "high",
                       "finding": f"Finding {i}", "evidence": [{"ref": r, "note": "shows it"} for r in refs] if n == 0 else [],
                       "follow_up": ""} for n, i in enumerate(item_ids)],
            "data_quality_notes": ["Speech partly misheard."]}


def _session(settings, convo):
    token = DeviceRegistry(settings.data_dir / "devices.json").add("board-1")
    auth = {"Authorization": f"Bearer {token}"}
    client = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    from PIL import Image
    import io
    buf = io.BytesIO()
    Image.new("RGB", (720, 1280), "gray").save(buf, "JPEG")
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        client.post(f"/api/v1/sessions/{sid}/events", headers=auth,
                    json={"type": "done", "item_id": "lic-01", "index": 0, "marker_id": 1})
        client.post(f"/api/v1/sessions/{sid}/photos/1?item_id=lic-01", headers=auth, content=buf.getvalue())
        client.post(f"/api/v1/sessions/{sid}/finish", json={}, headers=auth)
    return sid


def test_validate_catches_missing_duplicate_and_unknown_refs():
    rep = _report_for(["a", "a"], refs=("M09",))
    problems = validate(rep, ["a", "b"], {"M01"})
    assert any("a appears 2" in p for p in problems) and any("b appears 0" in p for p in problems)
    assert any("unknown evidence ref M09" in p for p in problems)


async def test_generate_report_retries_once_then_renders(settings, convo, fake_agora):
    sid = _session(settings, convo)
    checklist = json.loads(settings.checklist_file.read_text())
    ids = [i["id"] for i in checklist["items"]]
    bad = _report_for(ids[:-1])                 # missing last item -> retry
    fake = FakeAnthropic([bad, _report_for(ids)])
    path = await generate_report(settings, sid, client=fake)
    assert len(fake.requests) == 2
    first = fake.requests[0]
    assert first["model"] == "claude-opus-5-5"
    assert first["output_config"]["format"]["type"] == "json_schema"
    assert first["output_config"]["effort"] == "high"
    assert first["betas"] == ["server-side-fallback-2026-07-01"] and first["fallbacks"] == "default"
    assert "thinking" not in first                      # always on for Opus 5.5; never send disabled
    parts = first["messages"][0]["content"]
    image = next(p for p in parts if p["type"] == "image")
    assert image["source"]["media_type"] == "image/jpeg" and not image["source"]["data"].startswith("data:")
    assert parts[0]["text"] == "Photo M01 (check lic-01):"
    assert "lic-01" in parts[-1]["text"] if len(parts) == 3 else True
    assert "appears 0 times" in fake.requests[1]["messages"][0]["content"][-1]["text"]
    html = path.read_text()
    assert "Business licence" in html and "../photos/M01_lic-01.jpg" in html and "Needs follow-up" in html
    assert "Photo taken " in html and "into the inspection" in html
    saved = json.loads((path.parent / "report.json").read_text())
    assert saved["meta"]["validation_problems"] == []


def test_console_report_button_requires_same_origin(settings, convo, fake_agora):
    sid = _session(settings, convo)
    client = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    with client:
        r = client.post(f"/console/sessions/{sid}/report",
                        headers={"host": "localhost:8787", "origin": "https://evil.example"})
        assert r.status_code == 403
        page = client.get(f"/console/sessions/{sid}", headers=LOCAL)
        assert "ANTHROPIC_API_KEY" in page.text    # no key configured in tests


async def test_refusal_is_reported_not_parsed(settings, convo, fake_agora):
    import pytest
    from inspect_companion.report.generate import ReportError, read_status
    from inspect_companion.store import find_folder
    sid = _session(settings, convo)
    fake = FakeAnthropic([{"anything": True}], stop_reason="refusal")
    with pytest.raises(ReportError, match="declined"):
        await generate_report(settings, sid, client=fake)
    assert read_status(find_folder(settings.data_dir, sid))["state"] == "failed"


async def test_effort_override_is_sent_and_recorded(settings, convo, fake_agora):
    sid = _session(settings, convo)
    ids = [i["id"] for i in json.loads(settings.checklist_file.read_text())["items"]]
    fake = FakeAnthropic([_report_for(ids)])
    path = await generate_report(settings, sid, client=fake, effort="max")
    assert fake.requests[0]["output_config"]["effort"] == "max"
    assert json.loads((path.parent / "report.json").read_text())["meta"]["effort"] == "max"
    assert "(effort max)" in path.read_text()
