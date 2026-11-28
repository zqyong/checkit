// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "app_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Credentials returned by the companion for one inspection session.
 * ~2.4 KB: allocate it (PSRAM is fine), never on a task stack. */
typedef struct {
    char session_id[65];
    char whip_url[512];
    char whip_token[1536];   /* Short-lived WHIP JWT signed by the companion. */
    char ws_url[256];        /* Media/marker WebSocket (empty until M2). */
} app_uplink_grant_t;

/* POST {url}/api/v1/sessions with the device's bearer token. Blocking (≤20 s),
 * call from the session task only. Returns ESP_ERR_INVALID_RESPONSE for a
 * non-2xx status or malformed body, ESP_ERR_NOT_ALLOWED for 401/403. */
esp_err_t app_uplink_open_session(const app_config_companion_t *companion, const char *device_id,
                                  const char *firmware, app_uplink_grant_t *out);

/* POST {url}/api/v1/sessions/{id}/finish with a reason string
 * ("user_requested", "voice_failed", "network_lost"). Blocking (≤20 s). */
esp_err_t app_uplink_finish_session(const app_config_companion_t *companion, const char *session_id,
                                    const char *reason);

/* ---- Background delivery (events and photos) ---------------------------------
 * A worker task posts queued items in order and retries transient failures, so
 * producers never block on the network. Items are tied to the session set by
 * app_uplink_set_session(); call it before queueing. */

/** Start the worker task (core 0). Call once. */
esp_err_t app_uplink_start_worker(void);

/** Bind (or with NULLs, clear) the target companion and session; copies both. */
esp_err_t app_uplink_set_session(const app_config_companion_t *companion, const char *session_id);

/** Queue a JSON event for POST /api/v1/sessions/{id}/events (copied, ≤512 B). */
esp_err_t app_uplink_queue_event(const char *json);

/** Queue a JPEG for POST /api/v1/sessions/{id}/photos/{marker_id} (copied to PSRAM). */
esp_err_t app_uplink_queue_photo(uint32_t marker_id, const char *item_id, int64_t t_dev_ms,
                                 const uint8_t *jpeg, size_t len);

/** Items not yet delivered (queued + in flight). Thread-safe. */
uint32_t app_uplink_pending(void);

/** Photos delivered since the last app_uplink_set_session(). Thread-safe. */
uint32_t app_uplink_photos_sent(void);

#ifdef __cplusplus
}
#endif
