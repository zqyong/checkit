# app_voice

Duplex voice with the Agora Conversational AI agent over WebRTC (Agora duplex WHIP).

Pipeline: app-owned ES8311 on I2S0 at 16 kHz (DAC reference loopback enabled,
REG44 = 0x58) → `esp_capture` AEC source (layout `MR`: ADC left = mic, right =
speaker reference) → `esp_webrtc` Opus 16 kHz mono ⇄ Agora → `av_render` I2S
renderer (16 kHz stereo frames) → ES8311 DAC + PA.

- **Why not `bsp_audio_*`**: the BSP creates the ES8311 with `ref_enable=false`,
  which removes the AEC reference. This component owns I2S0 and the codec; the
  rest of the app must not call `bsp_audio_*`. It still uses the BSP I2C bus,
  power rails and pin definitions.
- **WHIP client**: `agora_signaling.c` is compiled from the pinned submodule
  `third_party/esp-webrtc-solution` (`solutions/agora_demo/main`). The demo's
  `agora_auth.c` (on-device JWT signing with the App Certificate) is deliberately
  not used: the companion issues the WHIP URL and short-lived JWT.
- **Ownership/threading**: single global instance. `app_voice_init/start/stop`
  must be called from one task (the session task). The state callback runs on
  the WebRTC task and must not block or call back into `app_voice_*`.
  `app_voice_state()` is thread-safe and applies the 30 s connect timeout.
- **Errors**: `init` fails with the underlying ESP-IDF/codec error; `start`
  returns `ESP_ERR_INVALID_ARG` for an empty URL/token and `ESP_FAIL` when
  WebRTC cannot open or signaling cannot start (state becomes FAILED).
