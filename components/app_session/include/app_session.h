// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "app_ui.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_SESSION_IDLE = 0,     /* Home page. */
    APP_SESSION_OPENING,      /* Asking the companion to start the agent. */
    APP_SESSION_CONNECTING,   /* WebRTC/WHIP connecting. */
    APP_SESSION_ACTIVE,       /* Inspecting: voice connected, checks in progress. */
    APP_SESSION_FINISHING,    /* Closing voice and finishing on the companion. */
    APP_SESSION_DONE,         /* Done page; photos may still be uploading. */
} app_session_state_t;

typedef enum {
    APP_SESSION_EVT_UI_START = 0,
    APP_SESSION_EVT_UI_FINISH_ASK,
    APP_SESSION_EVT_UI_FINISH_CANCEL,
    APP_SESSION_EVT_UI_FINISH_CONFIRM,
    APP_SESSION_EVT_UI_NEW_INSPECTION,
    APP_SESSION_EVT_AI_PRESS,          /* AI button click: start / finish the current check's recording. */
    APP_SESSION_EVT_AI_LONG_PRESS,     /* AI button held ~2 s: redo the current or just-finished check. */
    APP_SESSION_EVT_NET_UP,
    APP_SESSION_EVT_NET_DOWN,
    APP_SESSION_EVT_VOICE_CONNECTED,
    APP_SESSION_EVT_VOICE_FAILED,
} app_session_event_t;

typedef struct {
    const char *device_id;   /* Copied. */
    const char *firmware;    /* Copied. */
    app_ui_handle_t ui;      /* Borrowed; must outlive the session; may be NULL (headless). */
} app_session_config_t;

/* Create the session task, which owns the inspection lifecycle and all UI state
 * changes. app_voice_init() and app_uplink_start_worker() must have succeeded. */
esp_err_t app_session_start(const app_session_config_t *config);

/* Post an event from any task or callback; never blocks. Returns ESP_ERR_TIMEOUT
 * when the queue is full (event dropped). */
esp_err_t app_session_post(app_session_event_t event);

app_session_state_t app_session_state(void);

#ifdef __cplusplus
}
#endif
