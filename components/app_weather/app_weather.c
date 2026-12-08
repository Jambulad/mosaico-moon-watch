// SPDX-License-Identifier: Apache-2.0
#include "app_weather.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_config.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"

#define WEATHER_NVS_PARTITION "nvs"
#define WEATHER_NVS_NAMESPACE "moon_watch"
#define WEATHER_NVS_CITY_KEY "city"
#define WEATHER_WIFI_CONNECTED BIT0
#define WEATHER_HTTP_BODY_MAX 4096
#define WEATHER_REFRESH_MS (15U * 60U * 1000U)
#define WEATHER_RETRY_MS (60U * 1000U)
#define WEATHER_TASK_STACK_BYTES 8192U

static const char *TAG = "moon_watch_weather";
static const char DEFAULT_CITY[] = "Guntakal, India";

typedef struct {
    char city[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
} location_request_t;

typedef struct {
    char body[WEATHER_HTTP_BODY_MAX + 1];
    size_t length;
    bool overflow;
} http_response_t;

struct app_weather {
    app_moon_watch_handle_t watch;
    QueueHandle_t location_queue;
    EventGroupHandle_t events;
    TaskHandle_t task;
    esp_netif_t *netif;
    esp_event_handler_instance_t wifi_handler;
    esp_event_handler_instance_t ip_handler;
    char city[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
    bool created;
    bool started;
    bool network_ready;
    bool sntp_started;
    bool has_weather;
    float current_c;
    float high_c;
    float low_c;
    int32_t utc_offset_seconds;
};

static struct app_weather service;

static void notify_weather_task(void)
{
    if (service.task != NULL) {
        xTaskNotifyGive(service.task);
    }
}

static bool city_is_valid(const char *city)
{
    const size_t length = city == NULL ? 0 : strlen(city);
    if (length == 0 || length > APP_MOON_WATCH_CITY_MAX_BYTES) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const unsigned char value = (unsigned char)city[i];
        if (value < 0x20 || value > 0x7e) {
            return false;
        }
    }
    return true;
}

static esp_err_t read_saved_city(char *city, size_t capacity)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open_from_partition(
        WEATHER_NVS_PARTITION, WEATHER_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        city[0] = '\0';
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    size_t required = capacity;
    err = nvs_get_str(handle, WEATHER_NVS_CITY_KEY, city, &required);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        city[0] = '\0';
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    if (!city_is_valid(city)) {
        city[0] = '\0';
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t save_city(const char *city)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open_from_partition(
        WEATHER_NVS_PARTITION, WEATHER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(handle, WEATHER_NVS_CITY_KEY, city);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static void publish_snapshot(const char *status)
{
    app_moon_watch_weather_t weather = {
        .has_weather = service.has_weather,
        .current_c = service.current_c,
        .high_c = service.high_c,
        .low_c = service.low_c,
        .utc_offset_seconds = service.utc_offset_seconds,
    };
    snprintf(weather.city, sizeof(weather.city), "%s", service.city);
    snprintf(weather.status, sizeof(weather.status), "%s", status);
    const esp_gsp_err_t err = app_moon_watch_set_weather(service.watch, &weather);
    if (err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "Could not publish weather snapshot: %d", (int)err);
    }
}

static void wifi_event_handler(void *ctx, esp_event_base_t base, int32_t id,
                               void *event_data)
{
    (void)ctx;
    (void)event_data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        const esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Could not start Wi-Fi connection: %s",
                     esp_err_to_name(err));
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(service.events, WEATHER_WIFI_CONNECTED);
        notify_weather_task();
        const esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi reconnect request failed: %s",
                     esp_err_to_name(err));
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP &&
               !service.sntp_started) {
        const esp_sntp_config_t config =
            ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        const esp_err_t err = esp_netif_sntp_init(&config);
        if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
            service.sntp_started = true;
        } else {
            ESP_LOGE(TAG, "Could not initialize SNTP: %s", esp_err_to_name(err));
        }
        xEventGroupSetBits(service.events, WEATHER_WIFI_CONNECTED);
        notify_weather_task();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(service.events, WEATHER_WIFI_CONNECTED);
        notify_weather_task();
    }
}

static esp_err_t wifi_start(void)
{
    app_config_wifi_t credentials;
    esp_err_t err = app_config_load_wifi(&credentials);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Saved Vibe Mode Wi-Fi settings are unavailable: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto exit;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto exit;
    }
    service.netif = esp_netif_create_default_wifi_sta();
    if (service.netif == NULL) {
        err = ESP_FAIL;
        goto exit;
    }

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK) {
        goto exit;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        goto exit;
    }
    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL,
        &service.wifi_handler);
    if (err != ESP_OK) {
        goto exit;
    }
    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL,
        &service.ip_handler);
    if (err != ESP_OK) {
        goto exit;
    }

    wifi_config_t config = {0};
    const size_t ssid_length = strlen(credentials.ssid);
    const size_t password_length = strlen(credentials.password);
    memcpy(config.sta.ssid, credentials.ssid, ssid_length);
    memcpy(config.sta.password, credentials.password, password_length);
    config.sta.threshold.authmode =
        password_length == 0 ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
    }
    mbedtls_platform_zeroize(&config, sizeof(config));
    mbedtls_platform_zeroize(&credentials, sizeof(credentials));
    if (err != ESP_OK) {
        goto exit;
    }
    err = esp_wifi_start();
    if (err == ESP_OK) {
        service.network_ready = true;
    }
    return err;

exit:
    mbedtls_platform_zeroize(&credentials, sizeof(credentials));
    ESP_LOGE(TAG, "Could not initialize Wi-Fi: %s", esp_err_to_name(err));
    return err;
}

static esp_err_t append_url_encoded_city(const char *city, char *out,
                                         size_t capacity)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)city; *p; ++p) {
        const bool unreserved = (*p >= 'a' && *p <= 'z') ||
                                (*p >= 'A' && *p <= 'Z') ||
                                (*p >= '0' && *p <= '9') ||
                                *p == '-' || *p == '_' || *p == '.' ||
                                *p == '~';
        const size_t needed = unreserved ? 1 : 3;
        if (used + needed >= capacity) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (unreserved) {
            out[used++] = (char)*p;
        } else {
            out[used++] = '%';
            out[used++] = hex[*p >> 4];
            out[used++] = hex[*p & 0x0f];
        }
    }
    out[used] = '\0';
    return ESP_OK;
}

static esp_err_t http_event(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) {
        return ESP_OK;
    }
    http_response_t *response = event->user_data;
    const size_t incoming = (size_t)event->data_len;
    if (incoming > WEATHER_HTTP_BODY_MAX - response->length) {
        response->overflow = true;
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(response->body + response->length, event->data, incoming);
    response->length += incoming;
    response->body[response->length] = '\0';
    return ESP_OK;
}

static esp_err_t http_get_json(const char *url, http_response_t *response)
{
    memset(response, 0, sizeof(*response));
    const esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 12000,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .event_handler = http_event,
        .user_data = response,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_http_client_perform(client);
    const int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (response->overflow) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        return err;
    }
    if (status_code < 200 || status_code >= 300) {
        ESP_LOGW(TAG, "Weather endpoint returned HTTP %d", status_code);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static cJSON *json_item(cJSON *object, const char *key)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsObject(item) || cJSON_IsArray(item) || cJSON_IsNumber(item)
               ? item
               : NULL;
}

static bool json_number(cJSON *object, const char *key, double *out)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble)) {
        return false;
    }
    *out = item->valuedouble;
    return true;
}

static esp_err_t geocode_city(const char *city, double *latitude,
                              double *longitude)
{
    char encoded[APP_MOON_WATCH_CITY_MAX_BYTES * 3 + 1];
    char url[384];
    esp_err_t err = append_url_encoded_city(city, encoded, sizeof(encoded));
    if (err != ESP_OK) {
        return err;
    }
    const int written = snprintf(
        url, sizeof(url),
        "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=1"
        "&language=en&format=json",
        encoded);
    if (written < 0 || (size_t)written >= sizeof(url)) {
        return ESP_ERR_INVALID_SIZE;
    }

    http_response_t response;
    err = http_get_json(url, &response);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = cJSON_Parse(response.body);
    if (root == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    cJSON *first = cJSON_IsArray(results) ? cJSON_GetArrayItem(results, 0) : NULL;
    const bool found = cJSON_IsObject(first) &&
                       json_number(first, "latitude", latitude) &&
                       json_number(first, "longitude", longitude);
    cJSON_Delete(root);
    return found ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t format_coordinate(double value, char *out, size_t capacity)
{
    const long scaled = lround(value * 1000000.0);
    const long absolute = labs(scaled);
    const int written = snprintf(out, capacity, "%s%ld.%06ld",
                                 scaled < 0 ? "-" : "", absolute / 1000000,
                                 absolute % 1000000);
    return written >= 0 && (size_t)written < capacity
               ? ESP_OK
               : ESP_ERR_INVALID_SIZE;
}

static esp_err_t fetch_forecast(double latitude, double longitude,
                               app_moon_watch_weather_t *weather)
{
    char lat[20];
    char lon[20];
    char url[320];
    esp_err_t err = format_coordinate(latitude, lat, sizeof(lat));
    if (err == ESP_OK) {
        err = format_coordinate(longitude, lon, sizeof(lon));
    }
    if (err != ESP_OK) {
        return err;
    }
    const int written = snprintf(
        url, sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
        "&current=temperature_2m&daily=temperature_2m_max,temperature_2m_min"
        "&timezone=auto&forecast_days=1",
        lat, lon);
    if (written < 0 || (size_t)written >= sizeof(url)) {
        return ESP_ERR_INVALID_SIZE;
    }

    http_response_t response;
    err = http_get_json(url, &response);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = cJSON_Parse(response.body);
    if (root == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *current = json_item(root, "current");
    cJSON *daily = json_item(root, "daily");
    double current_c;
    double offset;
    cJSON *highs = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    cJSON *lows = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_min");
    const bool valid = current != NULL && daily != NULL &&
                       json_number(current, "temperature_2m", &current_c) &&
                       json_number(root, "utc_offset_seconds", &offset) &&
                       cJSON_IsArray(highs) && cJSON_IsArray(lows) &&
                       cJSON_IsNumber(cJSON_GetArrayItem(highs, 0)) &&
                       cJSON_IsNumber(cJSON_GetArrayItem(lows, 0));
    if (valid) {
        weather->current_c = (float)current_c;
        weather->high_c = (float)cJSON_GetArrayItem(highs, 0)->valuedouble;
        weather->low_c = (float)cJSON_GetArrayItem(lows, 0)->valuedouble;
        weather->utc_offset_seconds = (int32_t)offset;
    }
    cJSON_Delete(root);
    return valid ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t update_weather(void)
{
    double latitude;
    double longitude;
    esp_err_t err = geocode_city(service.city, &latitude, &longitude);
    if (err == ESP_OK) {
        app_moon_watch_weather_t result = {0};
        err = fetch_forecast(latitude, longitude, &result);
        if (err == ESP_OK) {
            service.has_weather = true;
            service.current_c = result.current_c;
            service.high_c = result.high_c;
            service.low_c = result.low_c;
            service.utc_offset_seconds = result.utc_offset_seconds;
            publish_snapshot("LIVE WEATHER");
            ESP_LOGI(TAG, "Weather updated for %s", service.city);
            return ESP_OK;
        }
    }
    ESP_LOGW(TAG, "Weather update failed for %s: %s", service.city,
             esp_err_to_name(err));
    publish_snapshot(service.has_weather ? "OFFLINE / LAST DATA"
                                         : "WEATHER UNAVAILABLE");
    return err;
}

static bool wait_for_clock(void)
{
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(20000);
    while ((int32_t)(deadline - xTaskGetTickCount()) > 0) {
        time_t now;
        time(&now);
        if (now >= 1577836800) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return false;
}

static void weather_task(void *argument)
{
    (void)argument;
    bool fetch_requested = service.city[0] != '\0';
    TickType_t next_refresh = xTaskGetTickCount();
    for (;;) {
        location_request_t request;
        if (xQueueReceive(service.location_queue, &request, 0) == pdTRUE) {
            snprintf(service.city, sizeof(service.city), "%s", request.city);
            const esp_err_t save_err = save_city(service.city);
            if (save_err != ESP_OK) {
                ESP_LOGE(TAG, "Could not save city: %s",
                         esp_err_to_name(save_err));
            }
            publish_snapshot(service.network_ready ? "FETCHING WEATHER"
                                                    : "WI-FI UNAVAILABLE");
            fetch_requested = true;
            next_refresh = xTaskGetTickCount();
        }

        const TickType_t now = xTaskGetTickCount();
        if (service.city[0] != '\0' &&
            (fetch_requested || (int32_t)(now - next_refresh) >= 0)) {
            fetch_requested = false;
            next_refresh = xTaskGetTickCount() +
                           pdMS_TO_TICKS(WEATHER_REFRESH_MS);
            if (!service.network_ready ||
                (xEventGroupGetBits(service.events) &
                 WEATHER_WIFI_CONNECTED) == 0) {
                publish_snapshot(service.has_weather ? "OFFLINE / LAST DATA"
                                                     : "WAITING FOR WI-FI");
                continue;
            }
            publish_snapshot("SYNCING TIME");
            if (!wait_for_clock()) {
                ESP_LOGW(TAG, "Waiting for SNTP before verified HTTPS request");
                publish_snapshot("TIME SYNC UNAVAILABLE");
                next_refresh = xTaskGetTickCount() + pdMS_TO_TICKS(WEATHER_RETRY_MS);
                continue;
            }
            if (update_weather() != ESP_OK) {
                next_refresh = xTaskGetTickCount() + pdMS_TO_TICKS(WEATHER_RETRY_MS);
            }
            continue;
        }

        TickType_t wait_ticks = portMAX_DELAY;
        if (service.city[0] != '\0') {
            const int32_t remaining = (int32_t)(next_refresh - now);
            wait_ticks = remaining > 0 ? (TickType_t)remaining : 0;
        }
        if (ulTaskNotifyTake(pdTRUE, wait_ticks) > 0 &&
            service.city[0] != '\0' &&
            (xEventGroupGetBits(service.events) & WEATHER_WIFI_CONNECTED) != 0) {
            fetch_requested = true;
        }
    }
}

esp_err_t app_weather_create(char *initial_city, size_t capacity,
                             app_weather_handle_t *out_handle)
{
    if (initial_city == NULL || capacity < APP_MOON_WATCH_CITY_MAX_BYTES + 1 ||
        out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    initial_city[0] = '\0';
    if (service.created) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_flash_init_partition(WEATHER_NVS_PARTITION);
    if (err != ESP_OK) {
        return err;
    }
    err = read_saved_city(service.city, sizeof(service.city));
    if (err != ESP_OK) {
        return err;
    }
    if (service.city[0] == '\0') {
        snprintf(service.city, sizeof(service.city), "%s", DEFAULT_CITY);
    }
    service.location_queue = xQueueCreate(1, sizeof(location_request_t));
    service.events = xEventGroupCreate();
    if (service.location_queue == NULL || service.events == NULL) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(initial_city, capacity, "%s", service.city);
    service.created = true;
    *out_handle = &service;
    return ESP_OK;
}

esp_err_t app_weather_start(app_weather_handle_t handle,
                            app_moon_watch_handle_t watch)
{
    if (handle == NULL || handle != &service || watch == NULL ||
        !service.created || service.started) {
        return ESP_ERR_INVALID_ARG;
    }
    service.watch = watch;
    const esp_err_t wifi_err = wifi_start();
    if (wifi_err != ESP_OK) {
        publish_snapshot("WI-FI UNAVAILABLE");
    }
    const BaseType_t task_err = xTaskCreate(
        weather_task, "moon_weather", WEATHER_TASK_STACK_BYTES, NULL, 4,
        &service.task);
    if (task_err != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    service.started = true;
    return wifi_err;
}

esp_gsp_err_t app_weather_set_location(const char *city, void *user_ctx)
{
    app_weather_handle_t handle = user_ctx;
    if (handle == NULL || handle != &service || !service.started ||
        !city_is_valid(city)) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    location_request_t request = {0};
    snprintf(request.city, sizeof(request.city), "%s", city);
    if (xQueueOverwrite(service.location_queue, &request) != pdPASS) {
        return ESP_GSP_ERR_INVALID_STATE;
    }
    notify_weather_task();
    return ESP_GSP_OK;
}
