// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_KEYS_EVT_PROCEED = 0,   /* Right key pressed: start / finish the current check. */
    APP_KEYS_EVT_REDO,          /* Left key held ~2 s: redo the current or just-finished check. */
} app_keys_event_t;

/* Runs on the keys task; must not block. */
typedef void (*app_keys_cb_t)(app_keys_event_t event, void *ctx);

/* Start polling the Interaction module's two key-switch sockets. Succeeds even
 * when no module is attached; the module is (re)discovered in the background. */
esp_err_t app_keys_start(app_keys_cb_t cb, void *ctx);

/* True while an Interaction module is open. Thread-safe. */
bool app_keys_available(void);

#ifdef __cplusplus
}
#endif
