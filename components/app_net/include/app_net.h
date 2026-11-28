// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "app_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Connectivity change callback, called from the default event loop task.
 * Must not block; post to your own queue instead. */
typedef void (*app_net_state_cb_t)(bool connected, void *ctx);

/* Start Wi-Fi station mode with RAM-only credentials, power save off and
 * automatic reconnect. Call once from task context after esp_iris_start().
 * The credentials are copied; the caller may clear `wifi` afterwards.
 * Returns ESP_ERR_INVALID_STATE if already started. */
esp_err_t app_net_start(const app_config_wifi_t *wifi, app_net_state_cb_t cb, void *ctx);

/* True while the station holds an IPv4 address. Thread-safe. */
bool app_net_is_up(void);

/* Block up to timeout_ms for an IPv4 address. Returns ESP_ERR_TIMEOUT otherwise. */
esp_err_t app_net_wait_up(uint32_t timeout_ms);

/* Current RSSI in dBm, or 0 when not associated. */
int app_net_rssi(void);

#ifdef __cplusplus
}
#endif
