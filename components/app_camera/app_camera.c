// SPDX-License-Identifier: Apache-2.0
/* Camera service: one task owns the DVP camera, the PPA client, the JPEG engine
 * and all pixel buffers. Other tasks only flip atomics (preview flag) or post a
 * still request guarded by `still_lock`. Pipeline adapted from the BSP examples
 * camera_lcd_preview (PPA crop/scale/rotate) and wifi_http_cam (HW JPEG). */
#include "app_camera.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "mosaico_module_camera.h"

static const char *TAG = "app_camera";

enum {
    MIN_FRAME_SIDE = 480,           /* Smallest usable sensor dimension. */
    PREVIEW_EVERY_N_FRAMES = 2,     /* 25 fps sensor -> ~12 fps preview. */
    PREVIEW_BUFFERS = 2,
    PREVIEW_MIRROR = 1,             /* Mirror the on-screen preview left-right (user preference). */
    BUFFER_ALIGN = 128,
    STILL_MAX_PIXELS = 1280 * 720,  /* Largest sensor mode (SC101IOT 1280x720; OV3640 1024x768). */
    FRAME_TIMEOUT_MS = 3000,        /* SC101IOT can need >1 s for the first frame after power-up. */
    CAMERA_BUFFERS = 3,
    FAILURES_BEFORE_RESTART = 3,
    RESTARTS_BEFORE_REOPEN = 3,
    JPEG_QUALITY = 85,
    JPEG_OUT_BYTES = 512 * 1024,
    JPEG_TIMEOUT_MS = 1000,
    RETRY_DELAY_MS = 2000,
    TASK_STACK = 6144,
    TASK_PRIORITY = 9,
    TASK_CORE = 1,
};

typedef struct {
    uint16_t *pixels;
    size_t size;
    _Atomic bool busy;              /* Owned by the UI until released. */
} preview_buffer_t;

static struct {
    mosaico_camera_handle_t camera;
    ppa_client_handle_t ppa;
    jpeg_encoder_handle_t jpeg;
    preview_buffer_t preview[PREVIEW_BUFFERS];
    uint16_t *still_rgb;
    size_t still_rgb_size;
    uint8_t *jpeg_out;
    size_t jpeg_capacity;
    app_camera_preview_sink_t sink;
    void *sink_ctx;
    _Atomic bool preview_enabled;
    _Atomic bool ready;
    SemaphoreHandle_t still_lock;
    _Atomic bool still_pending;
    uint32_t still_id;
    app_camera_still_cb_t still_cb;
    void *still_ctx;
} s_cam;

static uint32_t even(uint32_t v)
{
    return v & ~1U;
}

static void preview_released(void *ctx)
{
    atomic_store(&((preview_buffer_t *)ctx)->busy, false);
}

static esp_err_t alloc_buffers(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    for (int i = 0; i < PREVIEW_BUFFERS; ++i) {
        s_cam.preview[i].size = APP_CAMERA_PREVIEW_SIZE * APP_CAMERA_PREVIEW_SIZE * sizeof(uint16_t);
        s_cam.preview[i].pixels = heap_caps_aligned_calloc(BUFFER_ALIGN, 1, s_cam.preview[i].size, caps);
        ESP_RETURN_ON_FALSE(s_cam.preview[i].pixels, ESP_ERR_NO_MEM, TAG, "preview buffer");
    }
    const jpeg_encode_memory_alloc_cfg_t in_cfg = {.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER};
    s_cam.still_rgb = jpeg_alloc_encoder_mem(STILL_MAX_PIXELS * sizeof(uint16_t), &in_cfg, &s_cam.still_rgb_size);
    const jpeg_encode_memory_alloc_cfg_t out_cfg = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    s_cam.jpeg_out = jpeg_alloc_encoder_mem(JPEG_OUT_BYTES, &out_cfg, &s_cam.jpeg_capacity);
    ESP_RETURN_ON_FALSE(s_cam.still_rgb && s_cam.jpeg_out, ESP_ERR_NO_MEM, TAG, "still buffers");
    return ESP_OK;
}

static esp_err_t init_engines(void)
{
    const ppa_client_config_t ppa = {.oper_type = PPA_OPERATION_SRM};
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa, &s_cam.ppa), TAG, "ppa");
    const jpeg_encode_engine_cfg_t jpeg = {.timeout_ms = JPEG_TIMEOUT_MS};
    ESP_RETURN_ON_ERROR(jpeg_new_encoder_engine(&jpeg, &s_cam.jpeg), TAG, "jpeg");
    return ESP_OK;
}

/* PPA: crop/scale/rotate a UYVY camera frame into an RGB565 buffer (blocking). */
static esp_err_t ppa_convert(const mosaico_camera_frame_t *frame, uint32_t crop_w, uint32_t crop_h,
                             void *out, size_t out_size, uint32_t out_w, uint32_t out_h, bool mirror_x)
{
    const uint32_t stride = frame->bytes_per_line ? frame->bytes_per_line : frame->width * 2U;
    ESP_RETURN_ON_ERROR(esp_cache_msync(out, out_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M), TAG, "out clean");
    /* Rotated 270 degrees: output width/height correspond to input height/width. */
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = frame->data,
            .pic_w = stride / 2U,
            .pic_h = frame->height,
            .block_w = crop_w,
            .block_h = crop_h,
            .block_offset_x = even((frame->width - crop_w) / 2U),
            .block_offset_y = even((frame->height - crop_h) / 2U),
            .srm_cm = PPA_SRM_COLOR_MODE_YUV422_UYVY,
            .yuv_range = PPA_COLOR_RANGE_LIMIT,
            .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601,
        },
        .out = {
            .buffer = out,
            .buffer_size = out_size,
            .pic_w = out_w,
            .pic_h = out_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_270,
        .scale_x = (float)out_h / (float)crop_w,
        .scale_y = (float)out_w / (float)crop_h,
        .mirror_x = mirror_x,       /* Applied to the output block (after rotation). */
        .mirror_y = true,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(s_cam.ppa, &op), TAG, "ppa convert");
    return esp_cache_msync(out, out_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
}

static void produce_preview(const mosaico_camera_frame_t *frame)
{
    preview_buffer_t *buf = NULL;
    for (int i = 0; i < PREVIEW_BUFFERS && !buf; ++i) {
        if (!atomic_load(&s_cam.preview[i].busy)) {
            buf = &s_cam.preview[i];
        }
    }
    if (!buf || !s_cam.sink) {
        return;   /* Renderer still holds both buffers: drop this frame. */
    }
    const uint32_t crop = even(frame->width < frame->height ? frame->width : frame->height);
    if (ppa_convert(frame, crop, crop, buf->pixels, buf->size, APP_CAMERA_PREVIEW_SIZE,
                    APP_CAMERA_PREVIEW_SIZE, PREVIEW_MIRROR) != ESP_OK) {
        return;
    }
    atomic_store(&buf->busy, true);
    if (!s_cam.sink(buf->pixels, preview_released, buf, s_cam.sink_ctx)) {
        atomic_store(&buf->busy, false);
    }
}

static void produce_still(const mosaico_camera_frame_t *frame, int64_t t_us)
{
    xSemaphoreTake(s_cam.still_lock, portMAX_DELAY);
    const uint32_t id = s_cam.still_id;
    app_camera_still_cb_t cb = s_cam.still_cb;
    void *ctx = s_cam.still_ctx;
    s_cam.still_pending = false;
    xSemaphoreGive(s_cam.still_lock);

    uint32_t len = 0;
    /* Rotated 270 degrees: portrait output is height x width of the sensor frame. */
    const uint32_t out_w = frame->height;
    const uint32_t out_h = frame->width;
    esp_err_t err = (size_t)out_w * out_h <= STILL_MAX_PIXELS ? ESP_OK : ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) {
        /* Stills are never mirrored: text on licences and tags must stay readable. */
        err = ppa_convert(frame, frame->width, frame->height, s_cam.still_rgb, s_cam.still_rgb_size, out_w, out_h,
                          false);
    }
    if (err == ESP_OK) {
        const jpeg_encode_cfg_t cfg = {
            .width = out_w,
            .height = out_h,
            .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
            .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
            .image_quality = JPEG_QUALITY,
        };
        err = jpeg_encoder_process(s_cam.jpeg, &cfg, (const uint8_t *)s_cam.still_rgb,
                                   out_w * out_h * sizeof(uint16_t), s_cam.jpeg_out, s_cam.jpeg_capacity, &len);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "still %" PRIu32 " failed: %s", id, esp_err_to_name(err));
        len = 0;
    } else {
        ESP_LOGI(TAG, "still %" PRIu32 ": %" PRIu32 " bytes JPEG", id, len);
    }
    if (cb) {
        cb(id, t_us, len ? s_cam.jpeg_out : NULL, len, ctx);
    }
}

static void log_pipeline(const char *when)
{
    mosaico_camera_pipeline_stats_t stats = {0};
    if (s_cam.camera && mosaico_camera_get_pipeline_stats(s_cam.camera, &stats) == ESP_OK) {
        ESP_LOGW(TAG, "%s: streaming=%d buffers=%u outstanding=%u power_down=%d", when, stats.streaming,
                 stats.buffer_count, stats.outstanding_count, stats.power_down);
    }
}

/* Open the camera; on a start failure keep the handle and retry the stream with
 * mosaico_camera_restart() (as the BSP camera_photo_app does) before reopening. */
static void ensure_streaming(void)
{
    while (!atomic_load(&s_cam.ready)) {
        if (!s_cam.camera) {
            mosaico_camera_config_t config = MOSAICO_CAMERA_DEFAULT_CONFIG();
            config.frame_timeout_ms = FRAME_TIMEOUT_MS;
            config.buffer_count = CAMERA_BUFFERS;
            esp_err_t err = mosaico_camera_new(&config, &s_cam.camera);
            if (err == ESP_OK) {
                err = mosaico_camera_open(s_cam.camera);
            }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "camera module not available (%s); retrying", esp_err_to_name(err));
                if (s_cam.camera) {
                    (void)mosaico_camera_del(s_cam.camera);
                    s_cam.camera = NULL;
                }
                vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
                continue;
            }
            mosaico_camera_info_t info = {0};
            if (mosaico_camera_get_info(s_cam.camera, &info) == ESP_OK) {
                ESP_LOGI(TAG, "camera %" PRIu32 "x%" PRIu32 " @%" PRIu32 " fps, %u buffers", info.width,
                         info.height, info.frame_rate, info.buffer_count);
            }
        }
        for (int attempt = 0; attempt < RESTARTS_BEFORE_REOPEN; ++attempt) {
            const esp_err_t err = attempt == 0 ? mosaico_camera_start_stream(s_cam.camera)
                                  : mosaico_camera_restart(s_cam.camera);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "camera streaming");
                atomic_store(&s_cam.ready, true);
                return;
            }
            ESP_LOGW(TAG, "stream start %d failed: %s", attempt + 1, esp_err_to_name(err));
            log_pipeline("after failed start");
            vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
        }
        ESP_LOGW(TAG, "no frames from the camera; reopening it");
        (void)mosaico_camera_close(s_cam.camera);
        (void)mosaico_camera_del(s_cam.camera);
        s_cam.camera = NULL;
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }
}

static void camera_task(void *arg)
{
    (void)arg;
    uint32_t frames = 0;
    uint32_t failures = 0;
    for (;;) {
        ensure_streaming();
        mosaico_camera_frame_t frame = {0};
        esp_err_t err = mosaico_camera_get_frame(s_cam.camera, &frame);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "get frame: %s", esp_err_to_name(err));
            if (++failures >= FAILURES_BEFORE_RESTART) {
                log_pipeline("before restart");
                failures = 0;
                if (mosaico_camera_restart(s_cam.camera) != ESP_OK) {
                    atomic_store(&s_cam.ready, false);   /* ensure_streaming() recovers */
                }
            }
            continue;
        }
        failures = 0;
        const int64_t t_us = esp_timer_get_time();
        const bool usable = frame.pixel_format == V4L2_PIX_FMT_UYVY && frame.data &&
                            frame.width >= MIN_FRAME_SIDE && frame.height >= MIN_FRAME_SIDE;
        if (usable && esp_cache_msync((void *)frame.data, frame.size,
                                      ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE) == ESP_OK) {
            if (s_cam.still_pending) {
                produce_still(&frame, t_us);
            } else if (atomic_load(&s_cam.preview_enabled) && (++frames % PREVIEW_EVERY_N_FRAMES) == 0) {
                produce_preview(&frame);
            }
        } else if (!usable && frames++ == 0) {
            ESP_LOGW(TAG, "unexpected frame %" PRIu32 "x%" PRIu32 " fmt 0x%08" PRIx32, frame.width, frame.height,
                     frame.pixel_format);
        }
        (void)mosaico_camera_return_frame(s_cam.camera, &frame);
    }
}

esp_err_t app_camera_start(app_camera_preview_sink_t sink, void *sink_ctx)
{
    ESP_RETURN_ON_FALSE(!s_cam.still_lock, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_cam.sink = sink;
    s_cam.sink_ctx = sink_ctx;
    s_cam.still_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_cam.still_lock, ESP_ERR_NO_MEM, TAG, "lock");
    ESP_RETURN_ON_ERROR(alloc_buffers(), TAG, "buffers");
    ESP_RETURN_ON_ERROR(init_engines(), TAG, "engines");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(camera_task, "camera", TASK_STACK, NULL, TASK_PRIORITY, NULL,
                        TASK_CORE) == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

void app_camera_set_preview(bool enabled)
{
    atomic_store(&s_cam.preview_enabled, enabled);
}

esp_err_t app_camera_request_still(uint32_t request_id, app_camera_still_cb_t cb, void *ctx)
{
    if (!s_cam.still_lock || !atomic_load(&s_cam.ready)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_cam.still_lock, portMAX_DELAY);
    if (s_cam.still_pending) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        s_cam.still_id = request_id;
        s_cam.still_cb = cb;
        s_cam.still_ctx = ctx;
        s_cam.still_pending = true;
    }
    xSemaphoreGive(s_cam.still_lock);
    return err;
}

bool app_camera_ready(void)
{
    return atomic_load(&s_cam.ready);
}
