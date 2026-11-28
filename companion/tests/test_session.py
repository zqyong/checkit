import json
from pathlib import Path

from fastapi.testclient import TestClient

from inspect_companion.api import create_app
from inspect_companion.auth import DeviceRegistry
from inspect_companion.session import merge_history


def e(role, text):
    return {"role": role, "content": text}


def test_merge_below_window_uses_latest_snapshot():
    partial = [e("assistant", "Hi, I'm your"), e("user", "")]
    done = [e("assistant", "Hi, I'm your guide."), e("user", "hello"), e("assistant", "Noted.")]
    merged = merge_history(merge_history([], partial), done)
    assert merged == done                      # no duplicated greeting, no empty turn


def test_merge_never_shrinks():
    full = [e("assistant", "a"), e("user", "b")]
    assert merge_history(full, [e("assistant", "a")]) == full


def test_merge_beyond_window_overlaps_with_partial_entries():
    known = [e("user", "1"), e("assistant", "2"), e("user", "3 partial")]
    latest = [e("assistant", "2"), e("user", "3 partial and finished"), e("assistant", "4")]
    merged = merge_history(known, latest, window=3)
    assert [x["content"] for x in merged] == ["1", "2", "3 partial and finished", "4"]


def _client(settings, convo):
    token = DeviceRegistry(settings.data_dir / "devices.json").add("board-1")
    return TestClient(create_app(settings, convo)), {"Authorization": f"Bearer {token}"}


def test_rejects_unknown_device(settings, convo):
    with TestClient(create_app(settings, convo)) as client:
        r = client.post("/api/v1/sessions", json={"device_id": "x"}, headers={"Authorization": "Bearer nope"})
        assert r.status_code == 401


def test_session_lifecycle(settings, convo, fake_agora):
    client, auth = _client(settings, convo)
    with client:
        r = client.post("/api/v1/sessions", json={"device_id": "dev123", "fw": "0.1.0"}, headers=auth)
        assert r.status_code == 201, r.text
        grant = r.json()
        sid = grant["session_id"]
        assert grant["whip"]["url"].endswith(f"/pub/insp-{sid}?stringuid=dev-{sid}&duplex=true")
        assert grant["whip"]["token"].count(".") == 2

        join = fake_agora.calls[0][2]["properties"]
        assert join["channel"] == f"insp-{sid}" and join["agent_rtc_uid"] == f"agent-{sid}"
        assert join["remote_rtc_uids"] == [f"dev-{sid}"] and join["enable_string_uid"] is True
        assert join["llm"]["credential_mode"] == "managed"
        assert "Business licence" in join["llm"]["system_messages"][0]["content"]
        assert join["token"].startswith("007")

        r = client.post(f"/api/v1/sessions/{sid}/finish", json={"reason": "user_requested"}, headers=auth)
        assert r.json()["state"] == "finished"
        client.portal.call(client.app.state.sessions.wait_background)
        ops = [path.rsplit("/", 1)[-1] for _, path, _ in fake_agora.calls]
        assert ops[-3:] == ["history", "leave", "turns"]   # history before leave, turns after

    folder = next((settings.data_dir / "sessions").iterdir())
    session = json.loads((folder / "session.json").read_text())
    assert session["state"] == "finished" and session["agent_id"] == "A1"
    assert json.loads((folder / "agora/history_merged.json").read_text())[0]["role"] == "assistant"
    assert (folder / "agora/turns.json").exists() and (folder / "checklist.json").exists()
    from conftest import CERT
    assert CERT not in "".join(p.read_text() for p in folder.rglob("*.json"))


def test_agent_start_failure_returns_502(settings, convo, fake_agora):
    fake_agora.join_status = 403
    client, auth = _client(settings, convo)
    with client:
        r = client.post("/api/v1/sessions", json={"device_id": "d"}, headers=auth)
        assert r.status_code == 502


def test_finish_requires_owner(settings, convo):
    client, auth = _client(settings, convo)
    other = DeviceRegistry(settings.data_dir / "devices.json").add("board-2")
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        r = client.post(f"/api/v1/sessions/{sid}/finish", json={}, headers={"Authorization": f"Bearer {other}"})
        assert r.status_code == 404


def test_done_event_announces_next_check_and_photo_is_saved(settings, convo, fake_agora):
    client, auth = _client(settings, convo)
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        r = client.post(f"/api/v1/sessions/{sid}/events", headers=auth,
                        json={"type": "done", "item_id": "lic-01", "index": 0, "marker_id": 1, "t_dev_ms": 1000})
        assert r.status_code == 202
        speak = next(b for m, p, b in fake_agora.calls if p.endswith("/speak"))
        assert speak["priority"] == "INTERRUPT" and "food or trade permit" in speak["text"].lower()
        update = next(b for m, p, b in fake_agora.calls if p.endswith("/update"))
        assert "lic-02" in update["properties"]["llm"]["system_messages"][0]["content"]

        jpeg = b"\xff\xd8\xff\xe0" + b"0" * 100
        r = client.post(f"/api/v1/sessions/{sid}/photos/1?item_id=lic-01&t_dev_ms=1000", headers=auth,
                        content=jpeg)
        assert r.status_code == 201 and r.json()["file"] == "M01_lic-01.jpg"
        assert client.post(f"/api/v1/sessions/{sid}/photos/2?item_id=x", headers=auth,
                           content=b"not a jpeg").status_code == 415

        # Last check: guide tells the inspector to finish.
        client.post(f"/api/v1/sessions/{sid}/events", headers=auth,
                    json={"type": "done", "item_id": "sign-03", "index": 13, "marker_id": 2})
        last = [b for m, p, b in fake_agora.calls if p.endswith("/speak")][-1]
        assert "last check" in last["text"]

    folder = next((settings.data_dir / "sessions").iterdir())
    assert (folder / "photos" / "M01_lic-01.jpg").read_bytes() == jpeg
    kinds = [json.loads(line)["kind"] for line in (folder / "events.jsonl").read_text().splitlines()]
    assert kinds == ["event", "photo", "event"]


def test_events_require_session_owner(settings, convo):
    client, auth = _client(settings, convo)
    other = DeviceRegistry(settings.data_dir / "devices.json").add("board-2")
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        r = client.post(f"/api/v1/sessions/{sid}/events", json={"type": "done"},
                        headers={"Authorization": f"Bearer {other}"})
        assert r.status_code == 404


def test_start_stop_redo_events_drive_guide(settings, convo, fake_agora):
    client, auth = _client(settings, convo)
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        post = lambda **e: client.post(f"/api/v1/sessions/{sid}/events", headers=auth, json=e)
        post(type="start", item_id="lic-01", index=0, segment_id=1)
        post(type="redo", item_id="lic-01", index=0, segment_id=1)
        post(type="start", item_id="lic-01", index=0, segment_id=2)
        post(type="stop", item_id="lic-01", index=0, segment_id=2, duration_ms=5000)
        speaks = [b["text"] for m, p, b in fake_agora.calls if p.endswith("/speak")]
        assert speaks[0] == "Recording, go ahead."
        assert speaks[1].startswith("Okay, let's redo the business licence")
        assert speaks[2] == "Recording, go ahead."
        assert speaks[3].startswith("Done. Next, food or trade permit")
        status = client.get(f"/api/v1/sessions/{sid}/status", headers=auth).json()
    folder = next((settings.data_dir / "sessions").iterdir())
    assert json.loads((folder / "session.json").read_text())["checks_done"] == 1
