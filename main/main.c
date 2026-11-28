// SPDX-License-Identifier: Apache-2.0
/* Composition root: start services in dependency order and wire callbacks to the
 * session. No application state lives here beyond owned handles. */
#include "app_camera.h"
#include "app_config.h"
#include "app_display.h"
#include "app_keys.h"
#include "app_net.h"
#include "app_session.h"
#include "app_ui.h"
#include "app_uplink.h"
#include "app_voice.h"
#include "bsp/button.h"
#include "esp_app_desc.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui_bundle.h"

static const char *TAG = "inspector";

/* Bring up voice/camera only after the app has been accepted (iris_ota_support
 * marks it healthy ~3 s after start) so a media-stack fault never causes a
 * rollback, and its logs stay readable over ESP-Iris. */
enum { MEDIA_INIT_DELAY_MS = 6000, AI_REDO_HOLD_MS = 2000 };

static struct {
    esp_gsp_handle_t gsp;
    app_ui_handle_t ui;
    button_handle_t buttons[BSP_BUTTON_NUM];
} application;

static void on_net_state(bool connected, void *ctx)
{
    (void)ctx;
    (void)app_session_post(connected ? APP_SESSION_EVT_NET_UP : APP_SESSION_EVT_NET_DOWN);
}

static void on_voice_state(app_voice_state_t state, void *ctx)
{
    (void)ctx;
    if (state == APP_VOICE_CONNECTED) {
        (void)app_session_post(APP_SESSION_EVT_VOICE_CONNECTED);
    } else if (state == APP_VOICE_FAILED) {
        (void)app_session_post(APP_SESSION_EVT_VOICE_FAILED);
    }
}

/* GSP render task: forward touch events to the session queue. */
static void on_ui_event(app_ui_event_t event, void *ctx)
{
    (void)ctx;
    static const app_session_event_t map[] = {
        [APP_UI_EVT_START] = APP_SESSION_EVT_UI_START,
        [APP_UI_EVT_FINISH_ASK] = APP_SESSION_EVT_UI_FINISH_ASK,
        [APP_UI_EVT_FINISH_CANCEL] = APP_SESSION_EVT_UI_FINISH_CANCEL,
        [APP_UI_EVT_FINISH_CONFIRM] = APP_SESSION_EVT_UI_FINISH_CONFIRM,
        [APP_UI_EVT_NEW_INSPECTION] = APP_SESSION_EVT_UI_NEW_INSPECTION,
    };
    (void)app_session_post(map[event]);
}

/* Camera task: hand a preview frame to the GSP canvas without blocking. */
static bool on_preview(const uint16_t *pixels, void (*on_release)(void *), void *release_ctx, void *ctx)
{
    (void)ctx;
    return application.ui && app_ui_push_preview(application.ui, pixels, on_release, release_ctx) == ESP_GSP_OK;
}

static void on_ai_button(void *button, void *ctx)
{
    (void)button;
    (void)ctx;
    (void)app_session_post(APP_SESSION_EVT_AI_PRESS);
}

static void on_ai_long_press(void *button, void *ctx)
{
    (void)button;
    (void)ctx;
    (void)app_session_post(APP_SESSION_EVT_AI_LONG_PRESS);
}

/* Interaction module keys: right = proceed (like an AI click), left held = redo. */
static void on_module_key(app_keys_event_t event, void *ctx)
{
    (void)ctx;
    (void)app_session_post(event == APP_KEYS_EVT_PROCEED ? APP_SESSION_EVT_AI_PRESS : APP_SESSION_EVT_AI_LONG_PRESS);
}

static void start_network(void)
{
    /* Vibe Mode provisions shared credentials; app_net applies them in RAM only. */
    app_config_wifi_t wifi;
    const esp_err_t wifi_err = app_config_load_wifi(&wifi);
    if (wifi_err == ESP_OK) {
        const esp_err_t err = app_net_start(&wifi, on_net_state, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi start failed (%s)", esp_err_to_name(err));
        }
    } else if (wifi_err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "Wi-Fi unconfigured; set it up in Vibe Mode");
    } else {
        ESP_LOGW(TAG, "Shared Wi-Fi configuration unavailable (%s); check Vibe Mode settings",
                 esp_err_to_name(wifi_err));
    }
    mbedtls_platform_zeroize(&wifi, sizeof(wifi));
}

static void start_ui(void)
{
    esp_gsp_config_t config;
    const esp_err_t err = ui_bundle_open(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI unavailable (0x%x); Recovery RPC remains active", err);
        return;
    }
    esp_gsp_esp_lcd_config_t display;
    const esp_err_t display_err = app_display_init(&display);
    if (display_err != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable (0x%x); Recovery RPC remains active", display_err);
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.gsp));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.gsp));
    const esp_gsp_err_t ui_err = app_ui_create(application.gsp, on_ui_event, NULL, &application.ui);
    if (ui_err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "Inspection UI unavailable (%d)", ui_err);
    }
}

static void start_inspection(void)
{
    vTaskDelay(pdMS_TO_TICKS(MEDIA_INIT_DELAY_MS));
    /* Degrade instead of aborting: Recovery and the UI must stay reachable. */
    esp_err_t err = app_uplink_start_worker();
    if (err == ESP_OK) {
        err = app_voice_init(on_voice_state, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Voice/uplink unavailable (%s)", esp_err_to_name(err));
        if (application.ui) {
            app_ui_set_home_status(application.ui, "Audio unavailable; restart the device");
        }
        return;
    }
    err = app_camera_start(on_preview, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Camera unavailable (%s); inspecting without photos", esp_err_to_name(err));
    }
    char device_id[33] = {0};
    if (esp_iris_format_device_id(device_id) != ESP_OK) {
        ESP_LOGW(TAG, "Device ID unavailable");
    }
    const app_session_config_t session = {
        .device_id = device_id,
        .firmware = esp_app_get_description()->version,
        .ui = application.ui,
    };
    err = app_session_start(&session);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Session service unavailable (%s)", esp_err_to_name(err));
        return;
    }
    int count = 0;
    err = bsp_iot_button_create(application.buttons, &count, BSP_BUTTON_NUM);
    if (err == ESP_OK && count > BSP_BUTTON_AI) {
        err = iot_button_register_cb(application.buttons[BSP_BUTTON_AI], BUTTON_SINGLE_CLICK, NULL,
                                     on_ai_button, NULL);
    }
    if (err == ESP_OK) {
        /* Hold ~2 s to redo a check. */
        button_event_args_t long_press = {.long_press = {.press_time = AI_REDO_HOLD_MS}};
        err = iot_button_register_cb(application.buttons[BSP_BUTTON_AI], BUTTON_LONG_PRESS_START, &long_press,
                                     on_ai_long_press, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AI button unavailable (%s)", esp_err_to_name(err));
    }
    err = app_keys_start(on_module_key, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Interaction-module keys unavailable (%s)", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "Inspector ready");
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();
    start_network();
    start_ui();
    start_inspection();
}
