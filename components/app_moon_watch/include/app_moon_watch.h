// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_MOON_WATCH_CITY_MAX_BYTES 63
#define APP_MOON_WATCH_STATUS_MAX_BYTES 31

typedef struct app_moon_watch *app_moon_watch_handle_t;

typedef esp_gsp_err_t (*app_moon_watch_location_cb_t)(
    const char *city, void *user_ctx);

typedef struct {
    const char *initial_city;
    app_moon_watch_location_cb_t on_location_changed;
    void *user_ctx;
} app_moon_watch_config_t;

typedef struct {
    bool has_weather;
    float current_c;
    float high_c;
    float low_c;
    int32_t utc_offset_seconds;
    char city[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
    char status[APP_MOON_WATCH_STATUS_MAX_BYTES + 1];
} app_moon_watch_weather_t;

typedef struct {
    uint8_t phase_index;
    uint8_t illumination_percent;
    double lunar_age_days;
    bool time_valid;
    bool details_open;
    bool location_open;
    esp_gsp_err_t last_error;
} app_moon_watch_snapshot_t;

/** Create the watch controller; ui outlives the controller and callbacks. */
esp_gsp_err_t app_moon_watch_create(esp_gsp_handle_t ui,
                                    const app_moon_watch_config_t *config,
                                    app_moon_watch_handle_t *out_handle);

/** Publish a weather snapshot from task context through GSP's queued setters. */
esp_gsp_err_t app_moon_watch_set_weather(
    app_moon_watch_handle_t handle,
    const app_moon_watch_weather_t *weather);

/** Copy diagnostics on the GSP loop or after dispatch has stopped. */
esp_gsp_err_t app_moon_watch_read(app_moon_watch_handle_t handle,
                                  app_moon_watch_snapshot_t *out_snapshot);

/** Detach callbacks and timers after GSP dispatch is quiescent. */
esp_gsp_err_t app_moon_watch_destroy(app_moon_watch_handle_t *handle);

#ifdef __cplusplus
}
#endif
