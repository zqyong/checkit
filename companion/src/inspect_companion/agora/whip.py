"""WHIP URL + JWT for the board, equivalent to esp-webrtc-solution agora_demo's
agora_auth.c (which signs on-device). Here the App Certificate stays on the companion."""
from __future__ import annotations

import base64
import hashlib
import hmac
import json
import time
from urllib.parse import quote

JWT_HEADER = '{"alg":"HS256","typ":"JWT"}'


def _b64url(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def whip_url(base_url: str, channel: str, string_uid: str) -> str:
    base = base_url.rstrip("/")
    # Same unreserved set as agora_auth.c url_encode_path_segment().
    return f"{base}/pub/{quote(channel, safe='-._~')}?stringuid={quote(string_uid, safe='-._~')}&duplex=true"


def whip_token(app_id: str, app_cert: str, channel: str, ttl_s: int, now: int | None = None) -> tuple[str, int]:
    """Return (jwt, exp). Payload field order matches agora_auth.c exactly."""
    exp = int(now if now is not None else time.time()) + ttl_s
    payload = (
        '{"version":"1.0","appID":' + json.dumps(app_id) + ',"streamID":' + json.dumps(channel)
        + f',"exp":{exp},"action":"pub","enableSubAuth":true' + "}"
    )
    signing_input = _b64url(JWT_HEADER.encode()) + "." + _b64url(payload.encode())
    signature = hmac.new(app_cert.encode(), signing_input.encode(), hashlib.sha256).digest()
    return signing_input + "." + _b64url(signature), exp
