// SPDX-License-Identifier: Apache-2.0
/* Single-owner Wi-Fi station service. State lives in s_net and is written only by
 * app_net_start() and the default event loop handler; readers use the event group. */
#include "app_net.h"

#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "app_net";

enum { NET_UP_BIT = BIT0 };
enum { RECONNECT_LOG_EVERY = 10 };

static struct {
    EventGroupHandle_t events;
    app_net_state_cb_t cb;
    void *ctx;
    uint32_t disconnects;
} s_net;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const bool was_up = xEventGroupGetBits(s_net.events) & NET_UP_BIT;
        xEventGroupClearBits(s_net.events, NET_UP_BIT);
        const wifi_event_sta_disconnected_t *info = data;
        if (was_up || (s_net.disconnects++ % RECONNECT_LOG_EVERY) == 0) {
            ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d); reconnecting", info ? info->reason : -1);
        }
        if (was_up && s_net.cb) {
            s_net.cb(false, s_net.ctx);
        }
        (void)esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        ESP_LOGI(TAG, "Wi-Fi up, ip=" IPSTR, IP2STR(&event->ip_info.ip));
        s_net.disconnects = 0;
        xEventGroupSetBits(s_net.events, NET_UP_BIT);
        if (s_net.cb) {
            s_net.cb(true, s_net.ctx);
        }
    }
}

static esp_err_t tolerate_initialized(esp_err_t err)
{
    return err == ESP_ERR_INVALID_STATE ? ESP_OK : err;
}

esp_err_t app_net_start(const app_config_wifi_t *wifi, app_net_state_cb_t cb, void *ctx)
{
    ESP_RETURN_ON_FALSE(wifi && wifi->ssid[0], ESP_ERR_INVALID_ARG, TAG, "missing SSID");
    ESP_RETURN_ON_FALSE(!s_net.events, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_net.events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_net.events, ESP_ERR_NO_MEM, TAG, "event group");
    s_net.cb = cb;
    s_net.ctx = ctx;

    /* ESP-Iris may already have created these when its TCP transport is enabled. */
    ESP_RETURN_ON_ERROR(tolerate_initialized(esp_netif_init()), TAG, "netif init");
    ESP_RETURN_ON_ERROR(tolerate_initialized(esp_event_loop_create_default()), TAG, "event loop");
    ESP_RETURN_ON_FALSE(esp_netif_create_default_wifi_sta(), ESP_ERR_NO_MEM, TAG, "sta netif");

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "wifi handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "ip handler");

    wifi_config_t config = {0};
    /* Station arrays are 32/64 bytes and need no NUL when full; copy validated lengths. */
    memcpy(config.sta.ssid, wifi->ssid, strnlen(wifi->ssid, sizeof(config.sta.ssid)));
    memcpy(config.sta.password, wifi->password, strnlen(wifi->password, sizeof(config.sta.password)));
    config.sta.threshold.authmode = wifi->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;

    esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
    }
    mbedtls_platform_zeroize(&config, sizeof(config));
    ESP_RETURN_ON_ERROR(err, TAG, "wifi config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    /* Real-time voice and video uplink: avoid modem-sleep latency spikes. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "power save");
    ESP_LOGI(TAG, "Wi-Fi station started");
    return ESP_OK;
}

bool app_net_is_up(void)
{
    return s_net.events && (xEventGroupGetBits(s_net.events) & NET_UP_BIT);
}

esp_err_t app_net_wait_up(uint32_t timeout_ms)
{
    if (!s_net.events) {
        return ESP_ERR_INVALID_STATE;
    }
    const EventBits_t bits = xEventGroupWaitBits(s_net.events, NET_UP_BIT, pdFALSE, pdTRUE,
                             pdMS_TO_TICKS(timeout_ms));
    return (bits & NET_UP_BIT) ? ESP_OK : ESP_ERR_TIMEOUT;
}

int app_net_rssi(void)
{
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}
