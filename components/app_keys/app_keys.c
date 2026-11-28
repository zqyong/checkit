// SPDX-License-Identifier: Apache-2.0
/* Interaction-module keys: one task owns the module handle and polls its two
 * key-switch sockets (read through the module's touch pads, which the BSP shares
 * between fingers and keys). Right key press -> PROCEED; left key held -> REDO. */
#include "app_keys.h"

#include <stdatomic.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mosaico_module_interact.h"

static const char *TAG = "app_keys";

enum {
    POLL_MS = 20,
    DEBOUNCE_SAMPLES = 2,          /* 40 ms stable before a press counts. */
    REDO_HOLD_MS = 2000,
    RETRY_OPEN_MS = 5000,
    READ_FAILURES_BEFORE_REOPEN = 25,
    TASK_STACK = 4096,
    TASK_PRIORITY = 5,
    TASK_CORE = 0,
};

typedef struct {
    bool stable;          /* Debounced level. */
    bool raw_last;
    uint8_t same_count;
    uint32_t held_ms;
    bool fired;           /* Long-press already reported for this hold. */
} key_t;

static struct {
    app_keys_cb_t cb;
    void *ctx;
    _Atomic bool available;
} s_keys;

/* Returns true on a debounced press edge. */
static bool debounce(key_t *key, bool raw)
{
    if (raw == key->raw_last) {
        if (key->same_count < DEBOUNCE_SAMPLES) {
            ++key->same_count;
        }
    } else {
        key->raw_last = raw;
        key->same_count = 1;
    }
    if (key->same_count >= DEBOUNCE_SAMPLES && key->stable != raw) {
        key->stable = raw;
        return raw;
    }
    return false;
}

static void emit(app_keys_event_t event)
{
    if (s_keys.cb) {
        s_keys.cb(event, s_keys.ctx);
    }
}

static void keys_task(void *arg)
{
    (void)arg;
    mosaico_interact_handle_t module = NULL;
    key_t left = {0}, right = {0};
    uint32_t failures = 0;
    for (;;) {
        if (!module) {
            mosaico_interact_config_t config = MOSAICO_INTERACT_DEFAULT_CONFIG();
            config.led_brightness = 0;   /* LEDs unused. */
            if (mosaico_interact_open(&config, &module) != ESP_OK) {
                module = NULL;
                vTaskDelay(pdMS_TO_TICKS(RETRY_OPEN_MS));
                continue;
            }
            mosaico_interact_info_t info = {0};
            (void)mosaico_interact_get_info(module, &info);
            ESP_LOGI(TAG, "Interaction module ready (slot %d, %s keys)", (int)info.slot,
                     info.button_mode == MOSAICO_INTERACT_BUTTON_MODE_TOUCH ? "touch" : "GPIO");
            left = (key_t) {0};
            right = (key_t) {0};
            failures = 0;
            atomic_store(&s_keys.available, true);
        }
        mosaico_interact_inputs_t in = {0};
        if (mosaico_interact_read_inputs(module, &in) != ESP_OK) {
            if (++failures >= READ_FAILURES_BEFORE_REOPEN) {
                ESP_LOGW(TAG, "Interaction module lost; rediscovering");
                (void)mosaico_interact_close(module);
                module = NULL;
                atomic_store(&s_keys.available, false);
            }
            vTaskDelay(pdMS_TO_TICKS(POLL_MS));
            continue;
        }
        failures = 0;
        if (debounce(&right, in.right_pressed)) {
            emit(APP_KEYS_EVT_PROCEED);
        }
        (void)debounce(&left, in.left_pressed);
        if (left.stable) {
            left.held_ms += POLL_MS;
            if (!left.fired && left.held_ms >= REDO_HOLD_MS) {
                left.fired = true;
                emit(APP_KEYS_EVT_REDO);
            }
        } else {
            left.held_ms = 0;
            left.fired = false;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t app_keys_start(app_keys_cb_t cb, void *ctx)
{
    ESP_RETURN_ON_FALSE(!s_keys.cb, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_keys.cb = cb;
    s_keys.ctx = ctx;
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(keys_task, "keys", TASK_STACK, NULL, TASK_PRIORITY, NULL,
                        TASK_CORE) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

bool app_keys_available(void)
{
    return atomic_load(&s_keys.available);
}
