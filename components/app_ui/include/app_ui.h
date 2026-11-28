// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque inspection UI controller; ownership/threading contract: ../README.md. */
typedef struct app_ui *app_ui_handle_t;

/** Touch events forwarded to the application. */
typedef enum {
    APP_UI_EVT_START = 0,        /**< Home: "Start inspection". */
    APP_UI_EVT_FINISH_ASK,       /**< Inspecting: "Finish". */
    APP_UI_EVT_FINISH_CANCEL,    /**< Finish dialog: "Keep going". */
    APP_UI_EVT_FINISH_CONFIRM,   /**< Finish dialog: "Finish". */
    APP_UI_EVT_NEW_INSPECTION,   /**< Done: "New inspection". */
} app_ui_event_t;

/** Runs on the GSP render task: must not block; post to your own queue. */
typedef void (*app_ui_event_cb_t)(app_ui_event_t event, void *ctx);

/** Preview frame geometry: full-screen RGB565, native byte order. */
#define APP_UI_PREVIEW_WIDTH  480
#define APP_UI_PREVIEW_HEIGHT 480

esp_gsp_err_t app_ui_create(esp_gsp_handle_t ui, app_ui_event_cb_t cb, void *ctx, app_ui_handle_t *out_handle);
/** Detach events and free; quiesce callers first. */
esp_gsp_err_t app_ui_destroy(app_ui_handle_t *handle);

/* Page and state setters. Call from ONE application task (or the simulator loop). */
esp_gsp_err_t app_ui_show_home(app_ui_handle_t h, const char *status);
esp_gsp_err_t app_ui_set_home_status(app_ui_handle_t h, const char *status);
/** Busy/error overlay text; NULL hides the overlay. */
esp_gsp_err_t app_ui_show_busy(app_ui_handle_t h, const char *text);
/** Switch to the inspecting page showing checklist item `index` in its ready
 * state ("point, then press"); clears any recording state. */
esp_gsp_err_t app_ui_show_step(app_ui_handle_t h, uint16_t index);
/** Enter/leave the recording state of the current step: red frame, recording
 * pill with `seconds`, instruction switches to what to say. */
esp_gsp_err_t app_ui_set_recording(app_ui_handle_t h, bool recording, uint32_t seconds);
/** Update the recording pill timer (recording state only). */
esp_gsp_err_t app_ui_set_recording_time(app_ui_handle_t h, uint32_t seconds);
esp_gsp_err_t app_ui_set_elapsed(app_ui_handle_t h, uint32_t seconds);
esp_gsp_err_t app_ui_set_guide_speaking(app_ui_handle_t h, bool speaking);
/** Show "✓ <title> done"; NULL hides the flash. */
esp_gsp_err_t app_ui_flash_done(app_ui_handle_t h, const char *title);
/** Show an arbitrary flash text (e.g. "↺ Redo Business licence"); NULL hides it. */
esp_gsp_err_t app_ui_flash_text(app_ui_handle_t h, const char *text);
esp_gsp_err_t app_ui_show_finish_dialog(app_ui_handle_t h, bool visible, uint16_t done, uint16_t total);
esp_gsp_err_t app_ui_show_done(app_ui_handle_t h, uint32_t seconds, uint16_t done, uint16_t total, uint16_t photos);
esp_gsp_err_t app_ui_set_upload_status(app_ui_handle_t h, const char *text);

/** Publish a borrowed 480x480 RGB565 preview frame without blocking.
 * Returns ESP_GSP_ERR_TIMEOUT if the renderer is busy (caller keeps ownership);
 * otherwise on_release is called when the buffer may be reused. */
esp_gsp_err_t app_ui_push_preview(app_ui_handle_t h, const uint16_t *pixels,
                                  void (*on_release)(void *ctx), void *release_ctx);

/** Stop the preview canvas; call before freeing preview buffers, then esp_gsp_flush(). */
esp_gsp_err_t app_ui_stop_preview(app_ui_handle_t h);

#ifdef __cplusplus
}
#endif
