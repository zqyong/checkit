# app_session

Owns the inspection lifecycle on the device:
`idle → opening (companion /sessions) → connecting (WHIP) → active → finishing → idle`.

- One task (`session`, core 0, priority 7, 8 KB stack) performs every blocking
  call: companion HTTP and `app_voice_start/stop`. Buttons, the network service
  and the voice callback only `app_session_post()` events (non-blocking).
- Failure handling: voice connect failure/timeout (30 s), WebRTC drop or Wi-Fi
  loss finish the session on the companion with a reason and return to idle.
- Secrets: the companion token and WHIP JWT live in a PSRAM buffer owned by
  this component and are zeroized as soon as they are no longer needed.

M1 splits the pure state machine from this runner so the GSP simulator can
drive it with fake ports; M2/M3 add recording, markers and checklist steps.
