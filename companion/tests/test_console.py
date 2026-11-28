import json

from fastapi.testclient import TestClient

from inspect_companion.api import create_app
from inspect_companion.auth import DeviceRegistry
from inspect_companion.store import load_session

LOCAL = {"host": "localhost:8787"}


def _record(settings, convo, fake_agora):
    token = DeviceRegistry(settings.data_dir / "devices.json").add("board-1")
    auth = {"Authorization": f"Bearer {token}"}
    client = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    with client:
        sid = client.post("/api/v1/sessions", json={}, headers=auth).json()["session_id"]
        client.post(f"/api/v1/sessions/{sid}/events", headers=auth,
                    json={"type": "done", "item_id": "lic-01", "index": 0, "marker_id": 1})
        client.post(f"/api/v1/sessions/{sid}/photos/1?item_id=lic-01", headers=auth,
                    content=b"\xff\xd8\xff\xe0jpeg")
        client.post(f"/api/v1/sessions/{sid}/finish", json={}, headers=auth)
    return sid


def test_console_lists_and_shows_session_locally(settings, convo, fake_agora):
    sid = _record(settings, convo, fake_agora)
    client = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    with client:
        r = client.get("/console", headers=LOCAL)
        assert r.status_code == 200 and f"/console/sessions/{sid}" in r.text
        r = client.get(f"/console/sessions/{sid}", headers=LOCAL)
        assert r.status_code == 200 and "Business licence" in r.text and "M01_lic-01.jpg" in r.text
        r = client.get(f"/console/sessions/{sid}/files/photos/M01_lic-01.jpg", headers=LOCAL)
        assert r.status_code == 200 and r.content.startswith(b"\xff\xd8")


def test_console_hidden_from_tunnel_and_remote_clients(settings, convo, fake_agora):
    sid = _record(settings, convo, fake_agora)
    tunnel = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    remote = TestClient(create_app(settings, convo), client=("192.168.1.50", 50000))
    with tunnel, remote:
        assert tunnel.get("/console", headers={"host": "x.trycloudflare.com"}).status_code == 404
        assert remote.get("/console", headers=LOCAL).status_code == 404


def test_console_blocks_path_traversal(settings, convo, fake_agora):
    sid = _record(settings, convo, fake_agora)
    client = TestClient(create_app(settings, convo), client=("127.0.0.1", 50000))
    with client:
        for path in ("../../devices.json", "..%2F..%2Fdevices.json"):
            assert client.get(f"/console/sessions/{sid}/files/{path}", headers=LOCAL).status_code == 404


def test_transcript_is_placed_in_the_active_check(tmp_path):
    folder = tmp_path / "sessions" / "20260101T000000Z_abc123"
    (folder / "agora").mkdir(parents=True)
    (folder / "session.json").write_text(json.dumps({"session_id": "abc123", "created": "2026-01-01T00:00:00+00:00"}))
    (folder / "checklist.json").write_text(json.dumps({"items": [{"id": "a", "title": "A"}, {"id": "b", "title": "B"}]}))
    t0 = 1767225600000   # 2026-01-01T00:00:00Z in ms
    (folder / "events.jsonl").write_text(json.dumps(
        {"t_server": "2026-01-01T00:00:10+00:00", "kind": "event", "type": "done", "item_id": "a"}) + "\n")
    (folder / "agora" / "history_merged.json").write_text(json.dumps([
        {"role": "assistant", "content": "Hello"}, {"role": "user", "content": "first"},
        {"role": "assistant", "content": "Noted."}, {"role": "user", "content": "second"}]))
    (folder / "agora" / "turns.json").write_text(json.dumps([
        {"start": {"type": "greeting", "start_at": t0 + 1000}},
        {"start": {"type": "voice_input", "start_at": t0 + 5000}},
        {"start": {"type": "voice_input", "start_at": t0 + 15000}}]))
    view = load_session(tmp_path, "abc123")
    assert view.aligned
    assert [u.text for u in view.checks[0].utterances] == ["Hello", "first", "Noted."]
    assert [u.text for u in view.checks[1].utterances] == ["second"]


def test_transcript_segmented_by_guide_announcements(tmp_path):
    folder = tmp_path / "sessions" / "20260101T000000Z_def456"
    (folder / "agora").mkdir(parents=True)
    (folder / "session.json").write_text(json.dumps({"session_id": "def456"}))
    (folder / "checklist.json").write_text(json.dumps({"items": [
        {"id": "lic-01", "title": "Business licence"}, {"id": "lic-02", "title": "Food or trade permit"}]}))
    (folder / "agora" / "history_merged.json").write_text(json.dumps([
        {"role": "assistant", "content": "Hi, I'm your guide."},
        {"role": "user", "content": "Licence number abc123"},
        {"role": "user", "content": ""},
        {"role": "assistant", "content": "Done.Next,food or trade permit.Close up on any permit."},
        {"role": "user", "content": "None applicable"}]))
    (folder / "agora" / "turns.json").write_text("[]")   # counts cannot be paired
    view = load_session(tmp_path, "def456")
    assert view.aligned
    assert [u.text for u in view.checks[0].utterances] == ["Hi, I'm your guide.", "Licence number abc123"]
    assert [u.text for u in view.checks[1].utterances][-1] == "None applicable"


def test_recording_markers_split_observation_and_redo(tmp_path):
    folder = tmp_path / "sessions" / "20260101T000000Z_rec123"
    (folder / "agora").mkdir(parents=True)
    (folder / "session.json").write_text(json.dumps({"session_id": "rec123"}))
    (folder / "checklist.json").write_text(json.dumps({"items": [
        {"id": "lic-01", "title": "Business licence"}, {"id": "lic-02", "title": "Food or trade permit"}]}))
    events = [
        {"t_server": "2026-01-01T00:00:05+00:00", "kind": "event", "type": "start", "item_id": "lic-01", "segment_id": 1},
        {"t_server": "2026-01-01T00:00:06+00:00", "kind": "photo", "marker_id": 1, "item_id": "lic-01", "file": "photos/M01_lic-01.jpg"},
        {"t_server": "2026-01-01T00:00:09+00:00", "kind": "event", "type": "redo", "item_id": "lic-01", "segment_id": 1},
        {"t_server": "2026-01-01T00:00:12+00:00", "kind": "event", "type": "start", "item_id": "lic-01", "segment_id": 2},
        {"t_server": "2026-01-01T00:00:13+00:00", "kind": "photo", "marker_id": 2, "item_id": "lic-01", "file": "photos/M02_lic-01.jpg"},
        {"t_server": "2026-01-01T00:00:20+00:00", "kind": "event", "type": "stop", "item_id": "lic-01", "segment_id": 2, "duration_ms": 8000},
    ]
    (folder / "events.jsonl").write_text("\n".join(json.dumps(e) for e in events) + "\n")
    (folder / "agora" / "history_merged.json").write_text(json.dumps([
        {"role": "assistant", "content": "Hi, point at the licence."},
        {"role": "assistant", "content": "Recording,go ahead."},
        {"role": "user", "content": "Oops wrong one"},
        {"role": "assistant", "content": "Okay,let's redo the business licence.Point at it"},
        {"role": "assistant", "content": "Recording,go ahead."},
        {"role": "user", "content": "Licence number abc123, expires 2027"},
        {"role": "assistant", "content": "Done.Next,food or trade permit.Close up on any permit."},
        {"role": "user", "content": "Not applicable"}]))
    (folder / "agora" / "turns.json").write_text("[]")
    view = load_session(tmp_path, "rec123")
    lic = view.checks[0]
    assert view.aligned and lic.photo == "M02_lic-01.jpg" and lic.redos == 1 and lic.recording_ms == 8000
    from inspect_companion.store import format_clock
    assert format_clock(lic.photo_ms, "UTC") == "00:00:12"            # start of the kept recording
    assert format_clock(lic.photo_ms, "Asia/Kuala_Lumpur") == "08:00:12"
    phases = {u.text: u.phase for u in lic.utterances}
    assert phases["Oops wrong one"] == "redone"
    assert phases["Licence number abc123, expires 2027"] == "observation"
    assert {u.text: u.phase for u in view.checks[1].utterances}["Not applicable"] == "conversation"
