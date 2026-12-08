// SPDX-License-Identifier: Apache-2.0
#include "app_display.h"
#include "app_moon_watch.h"
#include "app_weather.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "nvs_flash.h"
#include "ui_bundle.h"

static const char *TAG = "Moon_Watch";

/* The composition root retains owned handles, never controller internals. */
static struct {
    esp_gsp_handle_t ui;
    app_moon_watch_handle_t controller;
    app_weather_handle_t weather;
} application;

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Vibe Mode must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();

    char initial_city[APP_MOON_WATCH_CITY_MAX_BYTES + 1] = {0};
    esp_err_t weather_err = app_weather_create(
        initial_city, sizeof(initial_city), &application.weather);
    if (weather_err != ESP_OK) {
        ESP_LOGE(TAG, "Weather storage unavailable: %s",
                 esp_err_to_name(weather_err));
    }

    esp_gsp_config_t config;
    const esp_err_t err = ui_bundle_open(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI unavailable (0x%x); Vibe Mode remains active", err);
        return;
    }
    esp_gsp_esp_lcd_config_t display;
    const esp_err_t display_err = app_display_init(&display);
    if (display_err != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable (0x%x); Recovery RPC remains active", display_err);
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    const app_moon_watch_config_t watch_config = {
        .initial_city = application.weather == NULL ? NULL : initial_city,
        .on_location_changed = application.weather == NULL
                                  ? NULL
                                  : app_weather_set_location,
        .user_ctx = application.weather,
    };
    ESP_ERROR_CHECK(app_moon_watch_create(
        application.ui, &watch_config, &application.controller));
    if (application.weather != NULL) {
        weather_err = app_weather_start(
            application.weather, application.controller);
        if (weather_err != ESP_OK) {
            ESP_LOGW(TAG, "Weather service started with limited connectivity: %s",
                     esp_err_to_name(weather_err));
        }
    }
    ESP_LOGI(TAG, "Moon Watch ready");
}
