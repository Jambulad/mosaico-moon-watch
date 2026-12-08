// SPDX-License-Identifier: Apache-2.0
#include "app_moon_watch.h"

#include <stdio.h>
#include <string.h>

#include "gsp_sim_bridge.h"

static struct {
    app_moon_watch_handle_t controller;
} backend;

static const char DEFAULT_CITY[] = "Guntakal, India";

static esp_gsp_err_t set_demo_location(const char *city, void *user_ctx)
{
    (void)user_ctx;
    app_moon_watch_weather_t sample = {
        .has_weather = true,
        .current_c = 18.0f,
        .high_c = 30.0f,
        .low_c = 15.0f,
        .utc_offset_seconds = 0,
    };
    if (strlen(city) >= sizeof(sample.city)) {
        return ESP_GSP_ERR_INVALID_SIZE;
    }
    memcpy(sample.city, city, strlen(city) + 1);
    snprintf(sample.status, sizeof(sample.status), "SIMULATED DATA");
    return app_moon_watch_set_weather(backend.controller, &sample);
}

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    const app_moon_watch_config_t config = {
        .initial_city = DEFAULT_CITY,
        .on_location_changed = set_demo_location,
        .user_ctx = &backend,
    };
    esp_gsp_err_t err = app_moon_watch_create(
        ui, &config, &backend.controller);
    if (err == ESP_GSP_OK) {
        err = set_demo_location(DEFAULT_CITY, &backend);
    }
    return err;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    (void)ui;
    app_moon_watch_snapshot_t snapshot;
    if (app_moon_watch_read(backend.controller, &snapshot) == ESP_GSP_OK) {
        fprintf(stderr,
                "moon_watch_backend: phase=%u illumination=%u%% "
                "age=%.2f days error=%d\n",
                (unsigned)snapshot.phase_index,
                (unsigned)snapshot.illumination_percent,
                snapshot.lunar_age_days,
                (int)snapshot.last_error);
    }
    const esp_gsp_err_t err = app_moon_watch_destroy(&backend.controller);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "moon_watch_backend: cleanup failed (%d)\n", err);
    }
}
