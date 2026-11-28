// SPDX-License-Identifier: Apache-2.0
/* Session runner: one task owns the inspection lifecycle and is the only caller
 * of app_ui setters, app_voice_start/stop and companion session calls. Buttons,
 * touch, network, voice and camera callbacks only post events. */
#include "app_session.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_camera.h"
#include "app_checklist.h"
#include "app_config.h"
#include "app_net.h"
#include "app_uplink.h"
#include "app_voice.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "app_session";

enum {
    QUEUE_DEPTH = 16,
    TASK_STACK = 8192,
    TASK_PRIORITY = 7,
    TICK_MS = 250,
    TICKS_PER_SECOND = 1000 / TICK_MS,
    FLASH_TICKS = 8,            /* "✓ done" banner: 2 s. */
    SPEAK_TICKS = 24,           /* "Guide speaking" after a step change: ~6 s (estimate). */
    REDO_WINDOW_TICKS = 15 * (1000 / 250),   /* Long-press may redo the previous check for 15 s. */
    MAX_CHECKS = 40,
    STATS_EVERY_SECONDS = 15,
    ID_MAX = 48,
    EVENT_JSON_MAX = 256,
};

static const char *const STATE_NAMES[] = {"idle", "opening", "connecting", "active", "finishing", "done"};

typedef struct {
    QueueHandle_t queue;
    _Atomic int state;
    char device_id[ID_MAX];
    char firmware[ID_MAX];
    app_ui_handle_t ui;
    app_uplink_grant_t *grant;          /* PSRAM; valid while a session exists. */
    app_config_companion_t *companion;  /* PSRAM; loaded per session, cleared after. */
    /* Inspection progress (session task only). */
    uint16_t step;
    uint16_t checks_done;
    bool done[MAX_CHECKS];      /* Per-check: a finished (not redone) recording exists. */
    bool recording;             /* Current check is between start and finish presses. */
    uint32_t segment;           /* Id of the current/last recording segment (= its photo marker id). */
    uint32_t record_ticks;
    uint32_t redo_window;       /* Ticks left in which a long-press redoes the previous check. */
    uint32_t markers;
    _Atomic uint32_t photos_taken;
    bool finish_dialog;
    bool all_done;
    uint32_t ticks;
    uint32_t active_ticks;
    uint32_t flash_left;
    uint32_t speak_left;
    uint32_t done_seconds;
} session_t;

static session_t s_session;

static void set_state(app_session_state_t state)
{
    if (atomic_load(&s_session.state) != (int)state) {
        ESP_LOGI(TAG, "state -> %s", STATE_NAMES[state]);
        atomic_store(&s_session.state, state);
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void home_status(void)
{
    if (!s_session.ui) {
        return;
    }
    const char *text = "Connecting to Wi-Fi…";
    if (app_net_is_up()) {
        text = app_camera_ready() ? "Wi-Fi connected · Camera ready" : "Wi-Fi connected · Camera not found";
    }
    app_ui_set_home_status(s_session.ui, text);
}

static void clear_secrets(void)
{
    mbedtls_platform_zeroize(s_session.grant, sizeof(*s_session.grant));
    mbedtls_platform_zeroize(s_session.companion, sizeof(*s_session.companion));
}

static void go_home(const char *status)
{
    app_camera_set_preview(false);
    if (s_session.ui) {
        app_ui_show_home(s_session.ui, status);
        if (!status) {
            home_status();
        }
    }
    set_state(APP_SESSION_IDLE);
}

/* Close voice, finish on the companion, then show `next` (DONE page or home). */
static void finish(const char *reason, bool show_done)
{
    set_state(APP_SESSION_FINISHING);
    app_voice_stop();
    app_camera_set_preview(false);
    if (s_session.ui) {
        app_ui_show_busy(s_session.ui, "Saving inspection…");
    }
    if (s_session.grant->session_id[0]) {
        (void)app_uplink_finish_session(s_session.companion, s_session.grant->session_id, reason);
    }
    /* Keep the uplink session bound so queued photos still upload. */
    if (show_done) {
        s_session.done_seconds = s_session.active_ticks / TICKS_PER_SECOND;
        if (s_session.ui) {
            app_ui_show_done(s_session.ui, s_session.done_seconds, s_session.checks_done, app_checklist_count(),
                             (uint16_t)atomic_load(&s_session.photos_taken));
        }
        set_state(APP_SESSION_DONE);
    } else {
        app_uplink_set_session(NULL, NULL);
        clear_secrets();
        go_home("Couldn't reach your guide. Check Wi-Fi and try again.");
    }
}

static void open_session(void)
{
    if (!app_net_is_up()) {
        ESP_LOGW(TAG, "Cannot start: Wi-Fi is not connected");
        home_status();
        return;
    }
    set_state(APP_SESSION_OPENING);
    if (s_session.ui) {
        app_ui_show_busy(s_session.ui, "Starting your guide…");
    }
    esp_err_t err = app_config_load_companion(s_session.companion);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Companion not configured (%s); set insp_url/insp_token in Vibe Mode", esp_err_to_name(err));
        go_home("Companion not set up (Vibe Mode › Shared information)");
        return;
    }
    if (s_session.companion->developer) {
        ESP_LOGW(TAG, "Using developer companion settings from sdkconfig.local.defaults");
    }
    err = app_uplink_open_session(s_session.companion, s_session.device_id, s_session.firmware, s_session.grant);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Companion refused/unreachable: %s", esp_err_to_name(err));
        clear_secrets();
        go_home("Couldn't reach the companion. Try again.");
        return;
    }
    app_uplink_set_session(s_session.companion, s_session.grant->session_id);
    s_session.step = s_session.checks_done = 0;
    s_session.markers = 0;
    atomic_store(&s_session.photos_taken, 0);
    s_session.finish_dialog = s_session.all_done = s_session.recording = false;
    memset(s_session.done, 0, sizeof(s_session.done));
    s_session.segment = s_session.record_ticks = s_session.redo_window = 0;
    s_session.active_ticks = s_session.flash_left = s_session.speak_left = 0;
    set_state(APP_SESSION_CONNECTING);
    if (s_session.ui) {
        app_ui_show_busy(s_session.ui, "Connecting to your guide…");
    }
    err = app_voice_start(s_session.grant->whip_url, s_session.grant->whip_token);
    /* The WHIP JWT is no longer needed once signaling holds its own copy. */
    mbedtls_platform_zeroize(s_session.grant->whip_token, sizeof(s_session.grant->whip_token));
    if (err != ESP_OK) {
        finish("voice_failed", false);
    }
}

static void begin_inspecting(void)
{
    set_state(APP_SESSION_ACTIVE);
    app_camera_set_preview(true);
    if (s_session.ui) {
        app_ui_show_step(s_session.ui, 0);
        app_ui_set_elapsed(s_session.ui, 0);
        app_ui_set_guide_speaking(s_session.ui, true);   /* Greeting + first check. */
    }
    s_session.speak_left = SPEAK_TICKS;
}

/* Camera task: copy the JPEG into the uplink queue. */
static void on_still(uint32_t marker_id, int64_t t_us, const uint8_t *jpeg, size_t len, void *ctx)
{
    const char *item_id = ctx;
    if (!jpeg) {
        return;
    }
    if (app_uplink_queue_photo(marker_id, item_id, t_us / 1000, jpeg, len) == ESP_OK) {
        atomic_fetch_add(&s_session.photos_taken, 1);
    }
}

static void post_event(const char *type, uint16_t index, uint32_t segment, const char *extra)
{
    const app_checklist_item_t *item = app_checklist_item(index);
    char json[EVENT_JSON_MAX];
    snprintf(json, sizeof(json),
             "{\"type\":\"%s\",\"item_id\":\"%s\",\"index\":%u,\"segment_id\":%" PRIu32
             ",\"t_dev_ms\":%" PRId64 "%s}", type, item ? item->id : "", (unsigned)index, segment, now_ms(),
             extra ? extra : "");
    (void)app_uplink_queue_event(json);
}

static uint16_t count_done(void)
{
    uint16_t n = 0;
    for (uint16_t i = 0; i < app_checklist_count() && i < MAX_CHECKS; ++i) {
        n += s_session.done[i] ? 1 : 0;
    }
    return n;
}

/* First press: photo of what the inspector points at, then record their description. */
static void start_recording(void)
{
    const app_checklist_item_t *item = app_checklist_item(s_session.step);
    if (!item) {
        return;
    }
    const uint32_t segment = ++s_session.markers;
    /* item->id is static checklist data, safe to hand to the camera task. */
    const esp_err_t photo = app_camera_request_still(segment, on_still, (void *)item->id);
    if (photo != ESP_OK) {
        ESP_LOGW(TAG, "no photo for %s: %s", item->id, esp_err_to_name(photo));
    }
    s_session.segment = segment;
    s_session.recording = true;
    s_session.record_ticks = 0;
    s_session.redo_window = 0;
    post_event("start", s_session.step, segment, photo == ESP_OK ? ",\"photo\":true" : ",\"photo\":false");
    ESP_LOGI(TAG, "check %s: recording segment %" PRIu32, item->id, segment);
    if (s_session.ui) {
        app_ui_set_guide_speaking(s_session.ui, false);
        app_ui_set_recording(s_session.ui, true, 0);
    }
}

/* Second press: close the segment and move on. */
static void finish_recording(void)
{
    const app_checklist_item_t *item = app_checklist_item(s_session.step);
    char extra[48];
    snprintf(extra, sizeof(extra), ",\"duration_ms\":%" PRIu32, s_session.record_ticks * TICK_MS);
    post_event("stop", s_session.step, s_session.segment, extra);
    s_session.recording = false;
    if (s_session.step < MAX_CHECKS) {
        s_session.done[s_session.step] = true;
    }
    s_session.checks_done = count_done();
    ESP_LOGI(TAG, "check %s done (segment %" PRIu32 ", %lus)", item->id, s_session.segment,
             (unsigned long)(s_session.record_ticks / TICKS_PER_SECOND));
    s_session.flash_left = FLASH_TICKS;
    if (s_session.step + 1U < app_checklist_count()) {
        ++s_session.step;
        s_session.redo_window = REDO_WINDOW_TICKS;
        if (s_session.ui) {
            app_ui_show_step(s_session.ui, s_session.step);
            app_ui_flash_done(s_session.ui, item->title);
            app_ui_set_guide_speaking(s_session.ui, true);
        }
        s_session.speak_left = SPEAK_TICKS;
    } else {
        s_session.all_done = true;
        s_session.finish_dialog = true;
        if (s_session.ui) {
            app_ui_set_recording(s_session.ui, false, 0);
            app_ui_flash_done(s_session.ui, item->title);
            app_ui_show_finish_dialog(s_session.ui, true, s_session.checks_done, app_checklist_count());
        }
    }
}

/* Long press: discard the current recording, or the check finished moments ago. */
static void redo(void)
{
    uint16_t index;
    if (s_session.recording) {
        index = s_session.step;
    } else if (s_session.redo_window && s_session.step > 0 && !s_session.finish_dialog) {
        index = s_session.step - 1U;
    } else {
        ESP_LOGI(TAG, "long press ignored (nothing to redo)");
        return;
    }
    const app_checklist_item_t *item = app_checklist_item(index);
    post_event("redo", index, s_session.segment, NULL);
    if (index < MAX_CHECKS) {
        s_session.done[index] = false;
    }
    s_session.checks_done = count_done();
    s_session.step = index;
    s_session.recording = false;
    s_session.redo_window = 0;
    ESP_LOGI(TAG, "redo check %s (segment %" PRIu32 " discarded)", item->id, s_session.segment);
    if (s_session.ui) {
        char text[64];
        snprintf(text, sizeof(text), "↺ Redo %s", item->title);
        app_ui_show_step(s_session.ui, index);
        app_ui_flash_text(s_session.ui, text);
        app_ui_set_guide_speaking(s_session.ui, true);
    }
    s_session.flash_left = FLASH_TICKS;
    s_session.speak_left = SPEAK_TICKS;
}

static void handle(app_session_event_t event)
{
    const app_session_state_t state = atomic_load(&s_session.state);
    const bool live = state == APP_SESSION_CONNECTING || state == APP_SESSION_ACTIVE;
    switch (event) {
    case APP_SESSION_EVT_UI_START:
        if (state == APP_SESSION_IDLE) {
            open_session();
        }
        break;
    case APP_SESSION_EVT_AI_PRESS:
        if (state == APP_SESSION_ACTIVE && !s_session.finish_dialog) {
            if (s_session.recording) {
                finish_recording();
            } else {
                start_recording();
            }
        }
        break;
    case APP_SESSION_EVT_AI_LONG_PRESS:
        if (state == APP_SESSION_ACTIVE) {
            redo();
        }
        break;
    case APP_SESSION_EVT_UI_FINISH_ASK:
        if (state == APP_SESSION_ACTIVE && !s_session.finish_dialog) {
            s_session.finish_dialog = true;
            app_ui_show_finish_dialog(s_session.ui, true, s_session.checks_done, app_checklist_count());
        }
        break;
    case APP_SESSION_EVT_UI_FINISH_CANCEL:
        if (state == APP_SESSION_ACTIVE && s_session.finish_dialog) {
            s_session.finish_dialog = false;
            s_session.all_done = false;   /* Keep going: the last check can still be redone. */
            s_session.redo_window = REDO_WINDOW_TICKS;
            app_ui_show_finish_dialog(s_session.ui, false, 0, 0);
        }
        break;
    case APP_SESSION_EVT_UI_FINISH_CONFIRM:
        if (state == APP_SESSION_ACTIVE) {
            if (s_session.recording) {
                char extra[48];
                snprintf(extra, sizeof(extra), ",\"duration_ms\":%" PRIu32, s_session.record_ticks * TICK_MS);
                post_event("stop", s_session.step, s_session.segment, extra);
                s_session.recording = false;
            }
            finish("user_requested", true);
        }
        break;
    case APP_SESSION_EVT_UI_NEW_INSPECTION:
        if (state == APP_SESSION_DONE) {
            app_uplink_set_session(NULL, NULL);
            clear_secrets();
            go_home(NULL);
        }
        break;
    case APP_SESSION_EVT_VOICE_CONNECTED:
        if (state == APP_SESSION_CONNECTING) {
            begin_inspecting();
        }
        break;
    case APP_SESSION_EVT_VOICE_FAILED:
        if (live) {
            finish("voice_failed", state == APP_SESSION_ACTIVE);
        }
        break;
    case APP_SESSION_EVT_NET_DOWN:
        if (live) {
            finish("network_lost", state == APP_SESSION_ACTIVE);
        } else if (state == APP_SESSION_IDLE) {
            home_status();
        }
        break;
    case APP_SESSION_EVT_NET_UP:
        if (state == APP_SESSION_IDLE) {
            home_status();
        }
        break;
    }
}

static void on_tick(void)
{
    const app_session_state_t state = atomic_load(&s_session.state);
    ++s_session.ticks;
    if (state == APP_SESSION_CONNECTING && app_voice_state() == APP_VOICE_FAILED) {
        finish("voice_failed", false);   /* Connect timeout detected by app_voice_state(). */
        return;
    }
    if (state == APP_SESSION_IDLE && s_session.ticks % (TICKS_PER_SECOND * 2) == 0) {
        home_status();   /* Camera discovery finishes asynchronously. */
    }
    if (state == APP_SESSION_ACTIVE) {
        if (++s_session.active_ticks % TICKS_PER_SECOND == 0) {
            const uint32_t seconds = s_session.active_ticks / TICKS_PER_SECOND;
            if (s_session.ui) {
                app_ui_set_elapsed(s_session.ui, seconds);
            }
            if (seconds % STATS_EVERY_SECONDS == 0) {
                ESP_LOGI(TAG, "active %lus, step %u, rssi %d dBm, uplink pending %lu, free int %u psram %u",
                         (unsigned long)seconds, (unsigned)s_session.step, app_net_rssi(),
                         (unsigned long)app_uplink_pending(),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            }
        }
        if (s_session.recording && ++s_session.record_ticks % TICKS_PER_SECOND == 0 && s_session.ui) {
            app_ui_set_recording_time(s_session.ui, s_session.record_ticks / TICKS_PER_SECOND);
        }
        if (s_session.redo_window) {
            --s_session.redo_window;
        }
        if (s_session.flash_left && --s_session.flash_left == 0 && s_session.ui) {
            app_ui_flash_done(s_session.ui, NULL);
        }
        if (s_session.speak_left && --s_session.speak_left == 0 && s_session.ui) {
            app_ui_set_guide_speaking(s_session.ui, false);
        }
    }
    if (state == APP_SESSION_DONE && s_session.ui && s_session.ticks % TICKS_PER_SECOND == 0) {
        const uint32_t pending = app_uplink_pending();
        char text[64];
        if (pending) {
            snprintf(text, sizeof(text), "Uploading… %lu left", (unsigned long)pending);
        } else {
            snprintf(text, sizeof(text), "All %lu photos uploaded", (unsigned long)app_uplink_photos_sent());
        }
        app_ui_set_upload_status(s_session.ui, text);
    }
}

static void session_task(void *arg)
{
    (void)arg;
    home_status();
    for (;;) {
        app_session_event_t event;
        if (xQueueReceive(s_session.queue, &event, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) {
            handle(event);
        } else {
            on_tick();
        }
    }
}

static void copy_bounded(char *out, const char *in)
{
    strncpy(out, in ? in : "", ID_MAX - 1);
    out[ID_MAX - 1] = '\0';
}

esp_err_t app_session_start(const app_session_config_t *config)
{
    ESP_RETURN_ON_FALSE(config && config->device_id && config->firmware, ESP_ERR_INVALID_ARG, TAG, "config");
    ESP_RETURN_ON_FALSE(!s_session.queue, ESP_ERR_INVALID_STATE, TAG, "already started");
    copy_bounded(s_session.device_id, config->device_id);
    copy_bounded(s_session.firmware, config->firmware);
    s_session.ui = config->ui;
    s_session.grant = heap_caps_calloc(1, sizeof(*s_session.grant), MALLOC_CAP_SPIRAM);
    s_session.companion = heap_caps_calloc(1, sizeof(*s_session.companion), MALLOC_CAP_SPIRAM);
    s_session.queue = xQueueCreate(QUEUE_DEPTH, sizeof(app_session_event_t));
    if (!s_session.grant || !s_session.companion || !s_session.queue) {
        goto fail;
    }
    atomic_store(&s_session.state, APP_SESSION_IDLE);
    if (xTaskCreatePinnedToCore(session_task, "session", TASK_STACK, NULL, TASK_PRIORITY, NULL, 0) != pdPASS) {
        goto fail;
    }
    return ESP_OK;
fail:
    if (s_session.queue) {
        vQueueDelete(s_session.queue);
    }
    free(s_session.grant);
    free(s_session.companion);
    memset(&s_session, 0, sizeof(s_session));
    return ESP_ERR_NO_MEM;
}

esp_err_t app_session_post(app_session_event_t event)
{
    if (!s_session.queue) {
        return ESP_ERR_INVALID_STATE;
    }
    return xQueueSend(s_session.queue, &event, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

app_session_state_t app_session_state(void)
{
    return (app_session_state_t)atomic_load(&s_session.state);
}
