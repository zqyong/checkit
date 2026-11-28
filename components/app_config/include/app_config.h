// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char ssid[33];      /* 1..32 bytes plus NUL. */
    char password[65];  /* Empty, 8..63 printable ASCII bytes, or 64 hex digits, plus NUL. */
} app_config_wifi_t;

/* Read saved Vibe Mode Wi-Fi credentials in task context; out must be non-NULL.
 * Returns ESP_OK only for a complete, valid pair; clears out on any failure.
 * The caller owns the snapshot and must clear it after use. */
esp_err_t app_config_load_wifi(app_config_wifi_t *out);

typedef struct {
    char url[257];      /* Companion base URL, e.g. "http://192.168.1.20:8787", plus NUL. */
    char token[257];    /* Per-device bearer token issued by the companion, plus NUL. */
    bool developer;     /* true when read from the developer-only Kconfig fallback. */
} app_config_companion_t;

/* Read the companion URL and device token from Vibe Mode shared keys `insp_url`
 * and `insp_token`. When both are missing and the developer-only Kconfig values
 * are non-empty, use those instead (release builds leave them empty).
 * Returns ESP_OK for a complete pair with an http(s) URL; clears out on failure.
 * The caller owns the snapshot and must clear it after use. */
esp_err_t app_config_load_companion(app_config_companion_t *out);

#ifdef __cplusplus
}
#endif
