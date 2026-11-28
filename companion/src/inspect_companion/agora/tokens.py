"""RTC AccessToken2 for the agent's string UID (official Agora builder, vendored)."""
from __future__ import annotations

from .vendor.RtcTokenBuilder2 import Role_Publisher, RtcTokenBuilder


def agent_rtc_token(app_id: str, app_cert: str, channel: str, account: str, ttl_s: int) -> str:
    token = RtcTokenBuilder.build_token_with_user_account(
        app_id, app_cert, channel, account, Role_Publisher, ttl_s, ttl_s
    )
    if not token:
        # The builder returns "" when the App ID / Certificate are not 32-hex strings.
        raise ValueError("cannot build Agora token: check AGORA_APP_ID and AGORA_APP_CERT")
    return token
