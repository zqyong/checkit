// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_VOICE_IDLE = 0,     /* No WebRTC session. */
    APP_VOICE_CONNECTING,   /* WHIP offer sent, waiting for ICE/DTLS. */
    APP_VOICE_CONNECTED,    /* Opus uplink and downlink running. */
    APP_VOICE_FAILED,       /* Connect failed, timed out or dropped; call app_voice_stop(). */
} app_voice_state_t;

/* State callback; runs on the WebRTC task. Must not block or call app_voice_*. */
typedef void (*app_voice_state_cb_t)(app_voice_state_t state, void *ctx);

/* Create the app-owned ES8311 audio path (16 kHz, AEC reference enabled),
 * the AEC capture source and the I2S renderer. Call once from task context
 * after the BSP I2C bus is available. Never call bsp_audio_* alongside this. */
esp_err_t app_voice_init(app_voice_state_cb_t cb, void *ctx);

/* Start a duplex WHIP session (Opus 16 kHz mono both ways). The URL and bearer
 * JWT come from the companion and are copied. Stops any previous session.
 * Returns once signaling has started; progress arrives via the callback. */
esp_err_t app_voice_start(const char *whip_url, const char *bearer);

/* Close the session (WHIP DELETE). Safe when idle. */
esp_err_t app_voice_stop(void);

/* Current state; thread-safe. Reports APP_VOICE_FAILED after a 30 s connect timeout. */
app_voice_state_t app_voice_state(void);

/* Log WebRTC/render statistics (debug aid). */
void app_voice_query(void);

/* Set speaker volume, 0..100. */
esp_err_t app_voice_set_volume(int volume);

#ifdef __cplusplus
}
#endif
