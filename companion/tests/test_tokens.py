from inspect_companion.agora.tokens import agent_rtc_token
from inspect_companion.agora.vendor.AccessToken2 import AccessToken, ServiceRtc


def test_agent_token_is_accesstoken2_for_string_account():
    token = agent_rtc_token("970CA35de60c44645bbae8a215061b33", "5CFd2fd1755d40ecb72977518be15d3b",
                            "insp-abc", "agent-abc", 600)
    assert token.startswith("007")
    parsed = AccessToken()
    assert parsed.from_string(token)
    rtc = next(s for s in parsed.services if isinstance(s, ServiceRtc))
    assert rtc._ServiceRtc__channel_name == b"insp-abc"
    assert rtc._ServiceRtc__uid == b"agent-abc"


def test_invalid_credentials_raise():
    import pytest
    with pytest.raises(ValueError):
        agent_rtc_token("not-hex", "x", "c", "a", 60)
