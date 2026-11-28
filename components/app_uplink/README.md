# app_uplink

Client for the inspector companion (Python, `companion/`).

- `app_uplink_open_session()` → `POST /api/v1/sessions` with `Authorization:
  Bearer <insp_token>` and `{device_id, fw}`. The companion starts the Agora
  agent and returns `{session_id, whip:{url, token, exp}, ws_url}`.
- `app_uplink_finish_session()` → `POST /api/v1/sessions/{id}/finish {reason}`;
  the companion collects the Agora transcript and stops the agent.
- Stateless and blocking (≤20 s per call); call from the session task only.
  Buffers are heap-allocated; the grant struct (~2.4 KB) must be caller-allocated.
- Errors: `ESP_ERR_NOT_ALLOWED` (401/403, bad token), `ESP_ERR_INVALID_RESPONSE`
  (other non-2xx or malformed JSON), transport errors from `esp_http_client`.
  Tokens are never logged.

M2 adds the WebSocket media/marker stream (`ws_url`) to this component.
