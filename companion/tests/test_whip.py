import base64
import hashlib
import hmac
import json

from inspect_companion.agora.whip import whip_token, whip_url


def _b64d(s: str) -> bytes:
    return base64.urlsafe_b64decode(s + "=" * (-len(s) % 4))


def test_payload_matches_agora_auth_c_format():
    # Exact bytes produced by agora_auth.c's snprintf for the same inputs.
    token, exp = whip_token("appid123", "cert", "insp-abc", ttl_s=600, now=1_800_000_000)
    header, payload, sig = token.split(".")
    assert _b64d(header) == b'{"alg":"HS256","typ":"JWT"}'
    assert _b64d(payload) == (b'{"version":"1.0","appID":"appid123","streamID":"insp-abc",'
                              b'"exp":1800000600,"action":"pub","enableSubAuth":true}')
    assert exp == 1_800_000_600
    expected = hmac.new(b"cert", f"{header}.{payload}".encode(), hashlib.sha256).digest()
    assert _b64d(sig) == expected
    assert "=" not in token and "+" not in token and "/" not in token


def test_payload_escapes_json():
    token, _ = whip_token('a"b', "c", 'ch\\1', ttl_s=1, now=0)
    assert json.loads(_b64d(token.split(".")[1]))["streamID"] == "ch\\1"


def test_whip_url_encoding():
    assert whip_url("https://x.example/", "insp-1", "dev-1") == \
        "https://x.example/pub/insp-1?stringuid=dev-1&duplex=true"
    assert whip_url("https://x", "a b", "u/1") == "https://x/pub/a%20b?stringuid=u%2F1&duplex=true"
