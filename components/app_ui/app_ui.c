// SPDX-License-Identifier: Apache-2.0
/* Inspection UI controller over the generated `insp` scene. Stateless apart from
 * the event sink: the application task owns all state and calls the setters;
 * GSP queues them to its render task. Touch events arrive on the render task and
 * are forwarded unchanged. */
#include "app_ui.h"

#include <stdio.h>
#include <stdlib.h>

#include "app_checklist.h"
/* Canvas calls take a numeric bind id; opt in to the scene-prefixed GSP_INSP_BIND_* ids. */
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "bundle_gsp.h"

struct app_ui {
    esp_gsp_handle_t ui;
    app_ui_event_cb_t cb;   /* Immutable after create; read on the render task. */
    void *ctx;
    /* Inspecting-page state, owned by the single application caller. */
    uint16_t step;
    bool recording;
    bool speaking;
};

enum { TEXT_MAX = 96 };

static esp_gsp_err_t first_error(esp_gsp_err_t a, esp_gsp_err_t b)
{
    return a != ESP_GSP_OK ? a : b;
}

/* Exactly one bottom pill: recording > guide speaking > ready hint. */
static esp_gsp_err_t apply_pills(struct app_ui *h)
{
    esp_gsp_err_t err = gsp_insp_rec_pill_set_visible(h->ui, h->recording);
    err = first_error(err, gsp_insp_guide_pill_set_visible(h->ui, !h->recording && h->speaking));
    return first_error(err, gsp_insp_hint_set_visible(h->ui, !h->recording && !h->speaking));
}

static void on_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx)
{
    (void)ui;
    struct app_ui *h = ctx;
    app_ui_event_t out;
    if (gsp_insp_event_is_start(event)) {
        out = APP_UI_EVT_START;
    } else if (gsp_insp_event_is_finish_ask(event)) {
        out = APP_UI_EVT_FINISH_ASK;
    } else if (gsp_insp_event_is_finish_cancel(event)) {
        out = APP_UI_EVT_FINISH_CANCEL;
    } else if (gsp_insp_event_is_finish_confirm(event)) {
        out = APP_UI_EVT_FINISH_CONFIRM;
    } else if (gsp_insp_event_is_new_inspection(event)) {
        out = APP_UI_EVT_NEW_INSPECTION;
    } else {
        return;
    }
    if (h->cb) {
        h->cb(out, h->ctx);
    }
}

/* Exactly one page layer is visible; overlays are hidden on page change. */
static esp_gsp_err_t show_page(struct app_ui *h, bool home, bool inspecting, bool done)
{
    esp_gsp_err_t err = gsp_insp_home_layer_set_visible(h->ui, home);
    err = first_error(err, gsp_insp_inspect_layer_set_visible(h->ui, inspecting));
    err = first_error(err, gsp_insp_done_layer_set_visible(h->ui, done));
    err = first_error(err, gsp_insp_finish_layer_set_visible(h->ui, false));
    err = first_error(err, gsp_insp_busy_layer_set_visible(h->ui, false));
    return err;
}

esp_gsp_err_t app_ui_create(esp_gsp_handle_t ui, app_ui_event_cb_t cb, void *ctx, app_ui_handle_t *out_handle)
{
    if (!out_handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    if (!ui) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_ui *h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_GSP_ERR_NO_MEM;
    }
    h->ui = ui;
    h->cb = cb;
    h->ctx = ctx;
    esp_gsp_err_t err = app_ui_show_home(h, "Connecting to Wi-Fi…");
    if (err == ESP_GSP_OK) {
        /* Publish only a fully initialized context; dispatch may start now. */
        err = esp_gsp_on_event(ui, on_event, h);
    }
    if (err != ESP_GSP_OK) {
        free(h);
        return err;
    }
    *out_handle = h;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_ui_destroy(app_ui_handle_t *handle)
{
    if (!handle || !*handle) {
        return handle ? ESP_GSP_OK : ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_ui *h = *handle;
    esp_gsp_err_t err = esp_gsp_on_event(h->ui, NULL, NULL);
    if (err != ESP_GSP_OK) {
        return err;
    }
    free(h);
    *handle = NULL;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_ui_show_home(app_ui_handle_t h, const char *status)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    esp_gsp_err_t err = show_page(h, true, false, false);
    return first_error(err, app_ui_set_home_status(h, status));
}

esp_gsp_err_t app_ui_set_home_status(app_ui_handle_t h, const char *status)
{
    return h ? gsp_insp_home_status_set_text(h->ui, status ? status : "") : ESP_GSP_ERR_INVALID_ARG;
}

esp_gsp_err_t app_ui_show_busy(app_ui_handle_t h, const char *text)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    esp_gsp_err_t err = ESP_GSP_OK;
    if (text) {
        err = gsp_insp_busy_text_set_text(h->ui, text);
    }
    return first_error(err, gsp_insp_busy_layer_set_visible(h->ui, text != NULL));
}

esp_gsp_err_t app_ui_show_step(app_ui_handle_t h, uint16_t index)
{
    const app_checklist_item_t *item = app_checklist_item(index);
    if (!h || !item) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    char meta[TEXT_MAX];
    char section[32];
    size_t i = 0;
    for (; item->section[i] && i < sizeof(section) - 1; ++i) {
        const char c = item->section[i];
        section[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    section[i] = '\0';
    snprintf(meta, sizeof(meta), "%s · CHECK %u OF %u", section, (unsigned)index + 1,
             (unsigned)app_checklist_count());
    h->step = index;
    h->recording = false;
    esp_gsp_err_t err = show_page(h, false, true, false);
    err = first_error(err, gsp_insp_step_meta_set_text(h->ui, meta));
    err = first_error(err, gsp_insp_step_title_set_text(h->ui, item->title));
    err = first_error(err, gsp_insp_step_text_set_text(h->ui, item->screen));
    err = first_error(err, gsp_insp_hint_text_set_text(h->ui, "Press AI or right key to start"));
    err = first_error(err, gsp_insp_rec_frame_set_visible(h->ui, false));
    return first_error(err, apply_pills(h));
}

esp_gsp_err_t app_ui_set_recording(app_ui_handle_t h, bool recording, uint32_t seconds)
{
    const app_checklist_item_t *item = h ? app_checklist_item(h->step) : NULL;
    if (!item) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    h->recording = recording;
    esp_gsp_err_t err = gsp_insp_step_text_set_text(h->ui, recording ? item->screen_say : item->screen);
    err = first_error(err, gsp_insp_rec_frame_set_visible(h->ui, recording));
    if (recording) {
        err = first_error(err, app_ui_set_recording_time(h, seconds));
    }
    return first_error(err, apply_pills(h));
}

esp_gsp_err_t app_ui_set_recording_time(app_ui_handle_t h, uint32_t seconds)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    char text[48];
    snprintf(text, sizeof(text), "Recording %02u:%02u · press when done", (unsigned)(seconds / 60U % 100U),
             (unsigned)(seconds % 60U));
    return gsp_insp_rec_seg_set_text(h->ui, text);
}

esp_gsp_err_t app_ui_set_elapsed(app_ui_handle_t h, uint32_t seconds)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    char text[24];
    snprintf(text, sizeof(text), "REC %02u:%02u", (unsigned)(seconds / 60U % 100U), (unsigned)(seconds % 60U));
    return gsp_insp_rec_time_set_text(h->ui, text);
}

esp_gsp_err_t app_ui_set_guide_speaking(app_ui_handle_t h, bool speaking)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    h->speaking = speaking;
    return apply_pills(h);
}

esp_gsp_err_t app_ui_flash_done(app_ui_handle_t h, const char *title)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    esp_gsp_err_t err = ESP_GSP_OK;
    if (title) {
        char text[TEXT_MAX];
        snprintf(text, sizeof(text), "✓ %s done", title);
        err = gsp_insp_done_text_set_text(h->ui, text);
    }
    return first_error(err, gsp_insp_done_flash_set_visible(h->ui, title != NULL));
}

esp_gsp_err_t app_ui_flash_text(app_ui_handle_t h, const char *text)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    esp_gsp_err_t err = text ? gsp_insp_done_text_set_text(h->ui, text) : ESP_GSP_OK;
    return first_error(err, gsp_insp_done_flash_set_visible(h->ui, text != NULL));
}

esp_gsp_err_t app_ui_show_finish_dialog(app_ui_handle_t h, bool visible, uint16_t done, uint16_t total)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    esp_gsp_err_t err = ESP_GSP_OK;
    if (visible) {
        char text[TEXT_MAX];
        snprintf(text, sizeof(text), "%u of %u checks done", (unsigned)done, (unsigned)total);
        err = gsp_insp_finish_summary_set_text(h->ui, text);
    }
    return first_error(err, gsp_insp_finish_layer_set_visible(h->ui, visible));
}

esp_gsp_err_t app_ui_show_done(app_ui_handle_t h, uint32_t seconds, uint16_t done, uint16_t total, uint16_t photos)
{
    if (!h) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    char text[24];
    esp_gsp_err_t err = show_page(h, false, false, true);
    snprintf(text, sizeof(text), "%02u:%02u", (unsigned)(seconds / 60U % 100U), (unsigned)(seconds % 60U));
    err = first_error(err, gsp_insp_done_duration_set_text(h->ui, text));
    snprintf(text, sizeof(text), "%u/%u", (unsigned)done, (unsigned)total);
    err = first_error(err, gsp_insp_done_checks_set_text(h->ui, text));
    snprintf(text, sizeof(text), "%u", (unsigned)photos);
    err = first_error(err, gsp_insp_done_photos_set_text(h->ui, text));
    return err;
}

esp_gsp_err_t app_ui_set_upload_status(app_ui_handle_t h, const char *text)
{
    return h ? gsp_insp_done_upload_set_text(h->ui, text ? text : "") : ESP_GSP_ERR_INVALID_ARG;
}

esp_gsp_err_t app_ui_push_preview(app_ui_handle_t h, const uint16_t *pixels,
                                  void (*on_release)(void *ctx), void *release_ctx)
{
    if (!h || !pixels) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    return esp_gsp_canvas_try_push(h->ui, GSP_INSP_BIND_PREVIEW, pixels,
                                   APP_UI_PREVIEW_WIDTH * sizeof(uint16_t), on_release, release_ctx);
}

esp_gsp_err_t app_ui_stop_preview(app_ui_handle_t h)
{
    return h ? esp_gsp_canvas_stop(h->ui, GSP_INSP_BIND_PREVIEW) : ESP_GSP_ERR_INVALID_ARG;
}
