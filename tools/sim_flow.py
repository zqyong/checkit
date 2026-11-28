#!/usr/bin/env python3
"""Scripted UI flow check in the GSP simulator with the real C backend.

Starts the pinned sim host (JSON-RPC API on loopback), attaches the native
backend built by `python mosaico.py project sim --project projects/inspector`,
taps the real on-screen controls and saves screenshots of each step to
build-sim/flow/ plus a contact sheet. Exits non-zero if the backend or host fails.

    python3 tools/sim_flow.py
"""
from __future__ import annotations

import json
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "build-sim" / "inspector_backend-Release.json"
SIM = Path.home() / ".cache/esp-mosaico/sim/1.5.1/sim"
OUT = ROOT / "build-sim" / "flow"
API_PORT = 8277

# Control centres from components/app_ui/ui/main.json
START = (240, 408)
FINISH = (355, 44)
KEEP_GOING = (159, 298)
FINISH_CONFIRM = (321, 298)
NEW_INSPECTION = (240, 407)


class Api:
    """JSON-RPC 2.0 over TCP with Content-Length framing (sim host API channel)."""

    def __init__(self, port: int):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=20)
        self.file = self.sock.makefile("rwb")
        self.next_id = 0

    def _read(self) -> dict:
        length = 0
        while True:
            line = self.file.readline().strip()
            if not line:
                break
            name, _, value = line.partition(b":")
            if name.lower() == b"content-length":
                length = int(value)
        return json.loads(self.file.read(length))

    def call(self, method: str, **params):
        self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        if params:
            msg["params"] = params
        body = json.dumps(msg).encode()
        self.file.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.file.flush()
        while True:
            reply = self._read()
            if reply.get("id") == self.next_id:
                if "error" in reply:
                    raise RuntimeError(f"{method}: {reply['error']}")
                return reply.get("result")


def wait_ready(path: Path, proc: subprocess.Popen, timeout: float = 60) -> dict:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"sim host exited ({proc.returncode})")
        if path.exists() and path.stat().st_size:
            try:
                return json.loads(path.read_text())
            except json.JSONDecodeError:
                pass
        time.sleep(0.1)
    raise RuntimeError("sim host not ready")


def main() -> int:
    manifest = json.loads(MANIFEST.read_text())
    OUT.mkdir(parents=True, exist_ok=True)
    shots: list[tuple[str, Path]] = []
    with tempfile.TemporaryDirectory() as tmp:
        ready = Path(tmp) / "ready.json"
        host = subprocess.Popen([str(SIM), "--bundle", manifest["bundle"], "--frames", "0", "--headless",
                                 "--backend-enable", "--backend-required", "--backend-idle-timeout", "30",
                                 "--ready-file", str(ready), "--api-listen", f"tcp://127.0.0.1:{API_PORT}"],
                                start_new_session=True)
        backend = None
        try:
            info = wait_ready(ready, host)
            backend = subprocess.Popen([manifest["executable"], "--endpoint", info["backend"]],
                                       start_new_session=True)
            time.sleep(1.5)
            api = Api(API_PORT)

            def shot(name: str):
                path = OUT / f"{len(shots) + 1:02d}_{name}.png"
                time.sleep(0.2)
                api.call("screenshot", path=str(path), format="png")
                shots.append((name, path))

            def tap(xy):
                api.call("tap", x=xy[0], y=xy[1])

            # Fake session timing (host/platform_pc.c): connect 1.5 s, ready 4 s, record 6 s,
            # with a simulated long-press redo 3 s into check 2's recording.
            shot("home")
            tap(START); time.sleep(0.4); shot("starting")
            time.sleep(2.0); shot("check1_ready")           # t~2.6
            time.sleep(5.0); shot("check1_recording")       # t~7.8
            time.sleep(4.6); shot("check2_ready_done_flash")  # t~12.6
            time.sleep(5.6); shot("check2_recording")       # t~18.4
            time.sleep(1.6); shot("check2_redo")            # t~20.2
            tap(FINISH); time.sleep(0.5); shot("finish_dialog")
            tap(KEEP_GOING); time.sleep(0.5); shot("kept_going")
            tap(FINISH); time.sleep(0.5); tap(FINISH_CONFIRM); time.sleep(0.5); shot("done")
            tap(NEW_INSPECTION); time.sleep(0.5); shot("home_again")
            api.call("quit")
        finally:
            for proc in (backend, host):
                if proc and proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(5)
                    except subprocess.TimeoutExpired:
                        proc.kill()

    from PIL import Image, ImageDraw
    w = 480
    sheet = Image.new("RGB", (len(shots) * (w + 20) + 20, w + 60), "white")
    d = ImageDraw.Draw(sheet)
    for i, (name, path) in enumerate(shots):
        x = 20 + i * (w + 20)
        sheet.paste(Image.open(path).convert("RGB").resize((w, w)), (x, 45))
        d.text((x, 15), f"{i + 1}. {name}", fill="black")
    sheet.save(OUT / "flow.png")
    print(f"{len(shots)} screenshots -> {OUT / 'flow.png'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
