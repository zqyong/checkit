// SPDX-License-Identifier: Apache-2.0
#include "app_config.h"

#include <stdbool.h>
#include <string.h>

#include "mbedtls/platform_util.h"
#include "mosaico_shared.h"
#include "nvs.h"
#include "sdkconfig.h"

static bool password_valid(const char *password)
{
    const size_t length = strlen(password);
    if (length == 0) {
        return true; /* A saved empty password represents an open network. */
    }
    if (length < 8 || length > 64) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)password[i];
        if (length == 64) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                    (c >= 'A' && c <= 'F'))) {
                return false;
            }
        } else if (c < 0x20 || c > 0x7e) {
            return false;
        }
    }
    return true;
}

esp_err_t app_config_load_wifi(app_config_wifi_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_platform_zeroize(out, sizeof(*out));
    esp_err_t err = mosaico_shared_get("wifi_ssid", out->ssid, sizeof(out->ssid));
    if (err == ESP_OK) {
        err = mosaico_shared_get("wifi_password", out->password, sizeof(out->password));
    }
    if (err == ESP_OK && (!out->ssid[0] || !password_valid(out->password))) {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err != ESP_OK) {
        /* Never expose a partial pair or retain credentials from a prior read. */
        mbedtls_platform_zeroize(out, sizeof(*out));
    }
    return err;
}

static bool url_valid(const char *url)
{
    return strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0;
}

static esp_err_t copy_developer_value(const char *value, char *out, size_t capacity)
{
    const size_t length = strlen(value);
    if (length == 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (length >= capacity) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out, value, length + 1);
    return ESP_OK;
}

esp_err_t app_config_load_companion(app_config_companion_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_platform_zeroize(out, sizeof(*out));
    esp_err_t err = mosaico_shared_get("insp_url", out->url, sizeof(out->url));
    if (err == ESP_OK) {
        err = mosaico_shared_get("insp_token", out->token, sizeof(out->token));
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* Developer fallback is explicit (non-empty Kconfig) and reported via out->developer. */
        err = copy_developer_value(CONFIG_APP_CONFIG_DEV_COMPANION_URL, out->url, sizeof(out->url));
        if (err == ESP_OK) {
            err = copy_developer_value(CONFIG_APP_CONFIG_DEV_COMPANION_TOKEN, out->token, sizeof(out->token));
        }
        out->developer = (err == ESP_OK);
    }
    if (err == ESP_OK && (!url_valid(out->url) || !out->token[0])) {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(out, sizeof(*out));
    }
    return err;
}
