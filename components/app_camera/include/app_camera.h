// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Preview frames: 480x480 RGB565 (native byte order), centre crop, upright. */
#define APP_CAMERA_PREVIEW_SIZE 480

/** Offer a preview frame. Return true if accepted: the camera then keeps the
 * buffer untouched until on_release(release_ctx) is called. Return false to drop
 * it. Runs on the camera task; must not block. */
typedef bool (*app_camera_preview_sink_t)(const uint16_t *pixels, void (*on_release)(void *ctx),
                                          void *release_ctx, void *ctx);

/** Still result: JPEG (768x1024 portrait) valid only during the call; copy it.
 * jpeg is NULL and len 0 when capture failed. t_us is esp_timer time of the frame. */
typedef void (*app_camera_still_cb_t)(uint32_t request_id, int64_t t_us, const uint8_t *jpeg, size_t len,
                                      void *ctx);

/** Start the camera task (core 1). Camera discovery is retried in the background,
 * so this succeeds even when the module is missing; see app_camera_ready(). */
esp_err_t app_camera_start(app_camera_preview_sink_t sink, void *sink_ctx);

/** Enable/disable preview frame production (thread-safe). */
void app_camera_set_preview(bool enabled);

/** Request a full-resolution still from the next frame. One request may be pending;
 * returns ESP_ERR_INVALID_STATE when busy or the camera is not ready. Thread-safe. */
esp_err_t app_camera_request_still(uint32_t request_id, app_camera_still_cb_t cb, void *ctx);

/** True once the camera streams frames. Thread-safe. */
bool app_camera_ready(void);

#ifdef __cplusplus
}
#endif
