// SPDX-License-Identifier: Apache-2.0
/* Companion HTTP client. Stateless: every call owns its HTTP client and buffers. */
#include "app_uplink.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "app_uplink";

enum {
    HTTP_TIMEOUT_MS = 20000,
    RESPONSE_MAX = 8 * 1024,
    URL_MAX = 512,
    AUTH_MAX = 300,
};

typedef struct {
    char *body;
    int length;
} response_t;

static esp_err_t on_http_event(esp_http_client_event_t *event)
{
    response_t *response = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && response) {
        if (response->length + event->data_len >= RESPONSE_MAX) {
            return ESP_FAIL;
        }
        memcpy(response->body + response->length, event->data, event->data_len);
        response->length += event->data_len;
        response->body[response->length] = '\0';
    }
    return ESP_OK;
}

/* POST a body and collect the response body (caller frees *body_out). */
static esp_err_t post_body(const app_config_companion_t *companion, const char *path, const char *content_type,
                           const char *body, size_t body_len, int *status_out, char **body_out)
{
    char *url = malloc(URL_MAX);
    char *auth = malloc(AUTH_MAX);
    response_t response = {.body = calloc(1, RESPONSE_MAX)};
    esp_err_t err = (url && auth && response.body) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        size_t base = strlen(companion->url);
        while (base && companion->url[base - 1] == '/') {
            --base;
        }
        const int n = snprintf(url, URL_MAX, "%.*s%s", (int)base, companion->url, path);
        const int a = snprintf(auth, AUTH_MAX, "Bearer %s", companion->token);
        err = (n > 0 && n < URL_MAX && a > 0 && a < AUTH_MAX) ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    esp_http_client_handle_t client = NULL;
    if (err == ESP_OK) {
        const esp_http_client_config_t config = {
            .url = url,
            .method = HTTP_METHOD_POST,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .event_handler = on_http_event,
            .user_data = &response,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        client = esp_http_client_init(&config);
        err = client ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        esp_http_client_set_header(client, "Authorization", auth);
        esp_http_client_set_header(client, "Content-Type", content_type);
        esp_http_client_set_post_field(client, body, (int)body_len);
        err = esp_http_client_perform(client);
    }
    if (err == ESP_OK) {
        *status_out = esp_http_client_get_status_code(client);
        *body_out = response.body;
        response.body = NULL;
    } else {
        ESP_LOGW(TAG, "POST %s failed: %s", path, esp_err_to_name(err));
    }
    if (client) {
        esp_http_client_cleanup(client);
    }
    free(response.body);
    if (auth) {
        memset(auth, 0, AUTH_MAX);
    }
    free(auth);
    free(url);
    return err;
}

static esp_err_t copy_string(const cJSON *object, const char *key, char *out, size_t capacity, bool required)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(item)) {
        return required ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
    }
    const size_t length = strlen(item->valuestring);
    if (length >= capacity || (required && length == 0)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    memcpy(out, item->valuestring, length + 1);
    return ESP_OK;
}

static esp_err_t status_to_err(int status)
{
    if (status >= 200 && status < 300) {
        return ESP_OK;
    }
    return (status == 401 || status == 403) ? ESP_ERR_NOT_ALLOWED : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t app_uplink_open_session(const app_config_companion_t *companion, const char *device_id,
                                  const char *firmware, app_uplink_grant_t *out)
{
    ESP_RETURN_ON_FALSE(companion && device_id && firmware && out, ESP_ERR_INVALID_ARG, TAG, "args");
    memset(out, 0, sizeof(*out));
    cJSON *request = cJSON_CreateObject();
    ESP_RETURN_ON_FALSE(request, ESP_ERR_NO_MEM, TAG, "json");
    cJSON_AddStringToObject(request, "device_id", device_id);
    cJSON_AddStringToObject(request, "fw", firmware);
    char *json = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    ESP_RETURN_ON_FALSE(json, ESP_ERR_NO_MEM, TAG, "json print");

    int status = 0;
    char *body = NULL;
    esp_err_t err = post_body(companion, "/api/v1/sessions", "application/json", json, strlen(json), &status, &body);
    cJSON_free(json);
    if (err == ESP_OK) {
        err = status_to_err(status);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "open session: HTTP %d", status);
        }
    }
    cJSON *root = err == ESP_OK ? cJSON_Parse(body) : NULL;
    if (err == ESP_OK && !root) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        const cJSON *whip = cJSON_GetObjectItemCaseSensitive(root, "whip");
        err = copy_string(root, "session_id", out->session_id, sizeof(out->session_id), true);
        if (err == ESP_OK) {
            err = copy_string(whip, "url", out->whip_url, sizeof(out->whip_url), true);
        }
        if (err == ESP_OK) {
            err = copy_string(whip, "token", out->whip_token, sizeof(out->whip_token), true);
        }
        if (err == ESP_OK) {
            err = copy_string(root, "ws_url", out->ws_url, sizeof(out->ws_url), false);
        }
    }
    cJSON_Delete(root);
    free(body);
    if (err != ESP_OK) {
        memset(out, 0, sizeof(*out));
    } else {
        ESP_LOGI(TAG, "Session %s opened", out->session_id);
    }
    return err;
}

esp_err_t app_uplink_finish_session(const app_config_companion_t *companion, const char *session_id,
                                    const char *reason)
{
    ESP_RETURN_ON_FALSE(companion && session_id && session_id[0] && reason, ESP_ERR_INVALID_ARG, TAG, "args");
    char path[128];
    const int n = snprintf(path, sizeof(path), "/api/v1/sessions/%s/finish", session_id);
    ESP_RETURN_ON_FALSE(n > 0 && n < (int)sizeof(path), ESP_ERR_INVALID_SIZE, TAG, "path");
    cJSON *request = cJSON_CreateObject();
    ESP_RETURN_ON_FALSE(request, ESP_ERR_NO_MEM, TAG, "json");
    cJSON_AddStringToObject(request, "reason", reason);
    char *json = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    ESP_RETURN_ON_FALSE(json, ESP_ERR_NO_MEM, TAG, "json print");
    int status = 0;
    char *body = NULL;
    esp_err_t err = post_body(companion, path, "application/json", json, strlen(json), &status, &body);
    cJSON_free(json);
    free(body);
    if (err == ESP_OK) {
        err = status_to_err(status);
    }
    ESP_LOGI(TAG, "Session %s finish (%s): %s", session_id, reason, esp_err_to_name(err));
    return err;
}

/* ---- Background delivery --------------------------------------------------------- */

enum {
    QUEUE_DEPTH = 24,
    EVENT_MAX = 512,
    WORKER_STACK = 6144,
    WORKER_PRIORITY = 6,
    MAX_ATTEMPTS = 5,
    RETRY_BASE_MS = 1000,
    ITEM_ID_MAX = 16,
};

typedef enum { ITEM_EVENT, ITEM_PHOTO } item_kind_t;

typedef struct {
    item_kind_t kind;
    uint32_t marker_id;
    int64_t t_dev_ms;
    char item_id[ITEM_ID_MAX];
    char *data;        /* Heap (events) or PSRAM (photos); owned by the queue item. */
    size_t len;
} uplink_item_t;

static struct {
    QueueHandle_t queue;
    SemaphoreHandle_t lock;         /* Guards companion/session_id. */
    app_config_companion_t *companion;
    char session_id[65];
    _Atomic uint32_t pending;
    _Atomic uint32_t photos_sent;
} s_worker;

static void free_item(uplink_item_t *item)
{
    free(item->data);
    item->data = NULL;
}

static bool snapshot_session(app_config_companion_t *companion, char *session_id, size_t cap)
{
    xSemaphoreTake(s_worker.lock, portMAX_DELAY);
    const bool ok = s_worker.session_id[0] != '\0';
    if (ok) {
        *companion = *s_worker.companion;
        strlcpy(session_id, s_worker.session_id, cap);
    }
    xSemaphoreGive(s_worker.lock);
    return ok;
}

static esp_err_t deliver(const uplink_item_t *item, app_config_companion_t *companion)
{
    char session_id[65];
    if (!snapshot_session(companion, session_id, sizeof(session_id))) {
        return ESP_ERR_INVALID_STATE;   /* Session cleared: drop. */
    }
    char path[192];
    if (item->kind == ITEM_EVENT) {
        snprintf(path, sizeof(path), "/api/v1/sessions/%s/events", session_id);
    } else {
        snprintf(path, sizeof(path), "/api/v1/sessions/%s/photos/%" PRIu32 "?item_id=%s&t_dev_ms=%" PRId64,
                 session_id, item->marker_id, item->item_id, item->t_dev_ms);
    }
    int status = 0;
    char *body = NULL;
    esp_err_t err = post_body(companion, path, item->kind == ITEM_EVENT ? "application/json" : "image/jpeg",
                              item->data, item->len, &status, &body);
    free(body);
    if (err == ESP_OK) {
        err = status_to_err(status);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "POST %s: HTTP %d", path, status);
        }
    }
    return err;
}

static void worker_task(void *arg)
{
    (void)arg;
    app_config_companion_t *companion = heap_caps_calloc(1, sizeof(*companion), MALLOC_CAP_SPIRAM);
    for (;;) {
        uplink_item_t item;
        if (xQueueReceive(s_worker.queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        esp_err_t err = ESP_FAIL;
        for (int attempt = 0; companion && attempt < MAX_ATTEMPTS; ++attempt) {
            err = deliver(&item, companion);
            if (err == ESP_OK || err == ESP_ERR_INVALID_STATE || err == ESP_ERR_NOT_ALLOWED) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(RETRY_BASE_MS << attempt));
        }
        if (companion) {
            memset(companion, 0, sizeof(*companion));
        }
        if (err == ESP_OK && item.kind == ITEM_PHOTO) {
            atomic_fetch_add(&s_worker.photos_sent, 1);
        } else if (err != ESP_OK) {
            ESP_LOGW(TAG, "dropping %s %" PRIu32 " after retries: %s", item.kind == ITEM_PHOTO ? "photo" : "event",
                     item.marker_id, esp_err_to_name(err));
        }
        free_item(&item);
        atomic_fetch_sub(&s_worker.pending, 1);
    }
}

esp_err_t app_uplink_start_worker(void)
{
    ESP_RETURN_ON_FALSE(!s_worker.queue, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_worker.queue = xQueueCreate(QUEUE_DEPTH, sizeof(uplink_item_t));
    s_worker.lock = xSemaphoreCreateMutex();
    s_worker.companion = heap_caps_calloc(1, sizeof(*s_worker.companion), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_worker.queue && s_worker.lock && s_worker.companion, ESP_ERR_NO_MEM, TAG, "worker");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(worker_task, "uplink", WORKER_STACK, NULL, WORKER_PRIORITY, NULL, 0)
                        == pdPASS, ESP_ERR_NO_MEM, TAG, "worker task");
    return ESP_OK;
}

esp_err_t app_uplink_set_session(const app_config_companion_t *companion, const char *session_id)
{
    ESP_RETURN_ON_FALSE(s_worker.lock, ESP_ERR_INVALID_STATE, TAG, "worker not started");
    xSemaphoreTake(s_worker.lock, portMAX_DELAY);
    if (companion && session_id) {
        *s_worker.companion = *companion;
        strlcpy(s_worker.session_id, session_id, sizeof(s_worker.session_id));
        atomic_store(&s_worker.photos_sent, 0);
    } else {
        memset(s_worker.companion, 0, sizeof(*s_worker.companion));
        s_worker.session_id[0] = '\0';
    }
    xSemaphoreGive(s_worker.lock);
    return ESP_OK;
}

static esp_err_t enqueue(uplink_item_t *item)
{
    atomic_fetch_add(&s_worker.pending, 1);
    if (xQueueSend(s_worker.queue, item, 0) != pdTRUE) {
        atomic_fetch_sub(&s_worker.pending, 1);
        free_item(item);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t app_uplink_queue_event(const char *json)
{
    ESP_RETURN_ON_FALSE(s_worker.queue && json, ESP_ERR_INVALID_STATE, TAG, "worker/json");
    const size_t len = strnlen(json, EVENT_MAX + 1);
    ESP_RETURN_ON_FALSE(len <= EVENT_MAX, ESP_ERR_INVALID_SIZE, TAG, "event too large");
    uplink_item_t item = {.kind = ITEM_EVENT, .len = len, .data = malloc(len + 1)};
    ESP_RETURN_ON_FALSE(item.data, ESP_ERR_NO_MEM, TAG, "event copy");
    memcpy(item.data, json, len + 1);
    return enqueue(&item);
}

esp_err_t app_uplink_queue_photo(uint32_t marker_id, const char *item_id, int64_t t_dev_ms,
                                 const uint8_t *jpeg, size_t len)
{
    ESP_RETURN_ON_FALSE(s_worker.queue && item_id && jpeg && len, ESP_ERR_INVALID_ARG, TAG, "photo args");
    uplink_item_t item = {.kind = ITEM_PHOTO, .marker_id = marker_id, .t_dev_ms = t_dev_ms, .len = len,
                          .data = heap_caps_malloc(len, MALLOC_CAP_SPIRAM)};
    ESP_RETURN_ON_FALSE(item.data, ESP_ERR_NO_MEM, TAG, "photo copy");
    memcpy(item.data, jpeg, len);
    strlcpy(item.item_id, item_id, sizeof(item.item_id));
    return enqueue(&item);
}

uint32_t app_uplink_pending(void)
{
    return atomic_load(&s_worker.pending);
}

uint32_t app_uplink_photos_sent(void)
{
    return atomic_load(&s_worker.photos_sent);
}
