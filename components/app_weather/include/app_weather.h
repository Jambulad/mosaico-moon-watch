// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>

#include "app_moon_watch.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_weather *app_weather_handle_t;

/** Load the saved city and create the app-owned weather service state. */
esp_err_t app_weather_create(char *initial_city, size_t capacity,
                             app_weather_handle_t *out_handle);

/** Start Wi-Fi, SNTP and background weather updates for the watch. */
esp_err_t app_weather_start(app_weather_handle_t handle,
                            app_moon_watch_handle_t watch);

/** Queue a location change from the watch event callback. */
esp_gsp_err_t app_weather_set_location(const char *city, void *user_ctx);

#ifdef __cplusplus
}
#endif
