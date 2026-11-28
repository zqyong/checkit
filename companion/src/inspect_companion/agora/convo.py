"""Agora Conversational AI Engine REST client (v2), Basic auth with Customer ID/Secret."""
from __future__ import annotations

import base64
import logging
from typing import Any

import httpx

log = logging.getLogger(__name__)

# Agora-managed ASR/LLM/TTS (credential_mode "managed"): no vendor keys needed.
# Model names come from Agora's managed-mode list; override with AGENT_CONFIG_FILE.
DEFAULT_AGENT_BLOCKS: dict[str, Any] = {
    "asr": {
        "credential_mode": "managed",
        "vendor": "deepgram",
        "params": {"url": "wss://api.deepgram.com/v1/listen", "model": "nova-3", "language": "en-US"},
    },
    "llm": {
        "credential_mode": "managed",
        "vendor": "openai",
        "style": "openai",
        "url": "https://api.openai.com/v1/chat/completions",
        "params": {"model": "gpt-4.1-mini"},
        "max_history": 64,
    },
    "tts": {
        "credential_mode": "managed",
        "vendor": "minimax",
        "params": {
            "url": "wss://api.minimax.io/ws/v1/t2a_v2",
            "model": "speech-2.6-turbo",
            "voice_setting": {"voice_id": "English_captivating_female1"},
        },
    },
}


class ConvoAIError(RuntimeError):
    def __init__(self, op: str, status: int, body: str):
        super().__init__(f"ConvoAI {op} failed: HTTP {status}: {body[:300]}")
        self.status = status


class ConvoAI:
    def __init__(self, app_id: str, customer_id: str, customer_secret: str, base_url: str,
                 client: httpx.AsyncClient | None = None):
        auth = base64.b64encode(f"{customer_id}:{customer_secret}".encode()).decode()
        self._base = f"{base_url.rstrip('/')}/projects/{app_id}"
        self._client = client or httpx.AsyncClient(timeout=20.0)
        self._headers = {"Authorization": f"Basic {auth}", "Content-Type": "application/json"}

    async def aclose(self) -> None:
        await self._client.aclose()

    async def _call(self, op: str, method: str, path: str, json: dict | None = None,
                    params: dict | None = None) -> dict:
        resp = await self._client.request(method, self._base + path, json=json, params=params,
                                          headers=self._headers)
        if resp.status_code >= 300:
            raise ConvoAIError(op, resp.status_code, resp.text)
        return resp.json() if resp.content else {}

    async def join(self, *, name: str, channel: str, token: str, agent_uid: str, remote_uid: str,
                   system_prompt: str, greeting: str, idle_timeout: int,
                   blocks: dict[str, Any] | None = None) -> dict:
        b = {k: dict(v) for k, v in (blocks or DEFAULT_AGENT_BLOCKS).items()}
        llm = dict(b["llm"])
        llm["system_messages"] = [{"role": "system", "content": system_prompt}]
        llm["greeting_message"] = greeting
        llm.setdefault("failure_message", "Sorry, I didn't catch that. Could you say it again?")
        body = {
            "name": name,
            "properties": {
                "channel": channel,
                "token": token,
                "agent_rtc_uid": agent_uid,
                "remote_rtc_uids": [remote_uid],
                "enable_string_uid": True,
                "idle_timeout": idle_timeout,
                "asr": b["asr"],
                "llm": llm,
                "tts": b["tts"],
            },
        }
        return await self._call("join", "POST", "/join", json=body)

    async def leave(self, agent_id: str) -> None:
        await self._call("leave", "POST", f"/agents/{agent_id}/leave")

    async def speak(self, agent_id: str, text: str, priority: str = "APPEND") -> dict:
        data = text.encode()[:512].decode(errors="ignore")   # API limit: 512 bytes
        return await self._call("speak", "POST", f"/agents/{agent_id}/speak",
                                json={"text": data, "priority": priority, "interruptable": True})

    async def update_system_prompt(self, agent_id: str, system_prompt: str) -> dict:
        return await self._call("update", "POST", f"/agents/{agent_id}/update", json={
            "properties": {"llm": {"system_messages": [{"role": "system", "content": system_prompt}]}}})

    async def think(self, agent_id: str, text: str, metadata: dict | None = None) -> dict:
        body: dict[str, Any] = {"text": text, "on_listening_action": "inject",
                                "on_thinking_action": "append", "on_speaking_action": "ignore"}
        if metadata:
            body["metadata"] = metadata
        return await self._call("think", "POST", f"/agents/{agent_id}/think", json=body)

    async def history(self, agent_id: str) -> dict:
        return await self._call("history", "GET", f"/agents/{agent_id}/history")

    async def turns(self, agent_id: str) -> list[dict]:
        turns: list[dict] = []
        page = 1
        while True:
            data = await self._call("turns", "GET", f"/agents/{agent_id}/turns",
                                    params={"page_index": page, "page_size": 50})
            turns.extend(data.get("turns", []))
            if data.get("pagination", {}).get("is_last_page", True):
                return turns
            page += 1
