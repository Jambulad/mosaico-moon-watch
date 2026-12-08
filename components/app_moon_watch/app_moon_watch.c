// SPDX-License-Identifier: Apache-2.0
#include "app_moon_watch.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GSP_BUNDLE_ENABLE_RAW_IDS
#include "bundle_gsp.h"

#define WATCH_TICK_MS 1000U
#define MOON_PI 3.14159265358979323846
#define SYNODIC_MONTH_DAYS 29.530588853
#define KNOWN_NEW_MOON_JD 2451550.1
#define UNIX_EPOCH_JD 2440587.5
#define MIN_VALID_EPOCH 1577836800
#define TIMEZONE_OFFSET_LIMIT_SECONDS (14 * 60 * 60)

struct app_moon_watch {
    esp_gsp_handle_t ui;
    void *timer;
    app_moon_watch_location_cb_t on_location_changed;
    void *user_ctx;
    char city[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
    atomic_int_least32_t utc_offset_seconds;
    atomic_int last_error;
    double lunar_age_days;
    uint8_t phase_index;
    uint8_t illumination_percent;
    bool time_valid;
    bool phase_initialized;
    bool details_open;
    bool location_open;
};

static const char *const phase_names[] = {
    "NEW MOON",
    "WAXING CRESCENT",
    "FIRST QUARTER",
    "WAXING GIBBOUS",
    "FULL MOON",
    "WANING GIBBOUS",
    "LAST QUARTER",
    "WANING CRESCENT",
};

static esp_gsp_err_t remember_error(struct app_moon_watch *state,
                                    esp_gsp_err_t err)
{
    if (err != ESP_GSP_OK) {
        atomic_store(&state->last_error, err);
    }
    return err;
}

static esp_gsp_err_t attach_city_keyboard(esp_gsp_handle_t ui,
                                           size_t max_bytes)
{
#ifdef ESP_PLATFORM
    return esp_gsp_keyboard_attach_ex(
        ui, GSP_MOON_WATCH_ACT_ID_CITY_KEYBOARD_KEY,
        GSP_MOON_WATCH_BIND_CITY_INPUT, max_bytes);
#else
    (void)max_bytes;
    return esp_gsp_keyboard_attach(
        ui, GSP_MOON_WATCH_ACT_ID_CITY_KEYBOARD_KEY,
        GSP_MOON_WATCH_BIND_CITY_INPUT);
#endif
}

static esp_gsp_err_t read_city_keyboard(esp_gsp_handle_t ui, char *out,
                                         size_t capacity)
{
#ifdef ESP_PLATFORM
    return esp_gsp_keyboard_text(ui, out, capacity);
#else
    static const char simulator_city[] = "Seattle";
    (void)ui;
    if (capacity < sizeof(simulator_city)) {
        return ESP_GSP_ERR_INVALID_SIZE;
    }
    memcpy(out, simulator_city, sizeof(simulator_city));
    return ESP_GSP_OK;
#endif
}

static double moon_age(time_t utc_now)
{
    const double julian_day = (double)utc_now / 86400.0 + UNIX_EPOCH_JD;
    double age = fmod(julian_day - KNOWN_NEW_MOON_JD, SYNODIC_MONTH_DAYS);
    if (age < 0.0) {
        age += SYNODIC_MONTH_DAYS;
    }
    return age;
}

static struct tm *utc_time(const time_t *value, struct tm *out_tm)
{
#ifdef _WIN32
    return gmtime_s(out_tm, value) == 0 ? out_tm : NULL;
#else
    return gmtime_r(value, out_tm);
#endif
}

static uint8_t moon_phase_index(double age)
{
    const unsigned index = (unsigned)floor(age / SYNODIC_MONTH_DAYS * 8.0 + 0.5);
    return (uint8_t)(index % 8U);
}

static uint8_t moon_illumination(double age)
{
    const double angle = 2.0 * MOON_PI * age / SYNODIC_MONTH_DAYS;
    const double fraction = (1.0 - cos(angle)) * 50.0;
    return (uint8_t)lround(fraction);
}

static const char *moon_phase_name(double age)
{
    const double first_quarter = SYNODIC_MONTH_DAYS / 4.0;
    if (age < 1.845) return phase_names[0];
    if (age < first_quarter - 1.845) return phase_names[1];
    if (age < first_quarter + 1.845) return phase_names[2];
    if (age < SYNODIC_MONTH_DAYS / 2.0 - 1.845) return phase_names[3];
    if (age < SYNODIC_MONTH_DAYS / 2.0 + 1.845) return phase_names[4];
    if (age < 3.0 * SYNODIC_MONTH_DAYS / 4.0 - 1.845) return phase_names[5];
    if (age < 3.0 * SYNODIC_MONTH_DAYS / 4.0 + 1.845) return phase_names[6];
    if (age < SYNODIC_MONTH_DAYS - 1.845) return phase_names[7];
    return phase_names[0];
}

static void next_major_phase(double age, time_t now, int32_t offset_seconds,
                             char *out, size_t out_size)
{
    static const struct {
        double age;
        const char *name;
    } phases[] = {
        {SYNODIC_MONTH_DAYS / 4.0, "FIRST QUARTER"},
        {SYNODIC_MONTH_DAYS / 2.0, "FULL MOON"},
        {3.0 * SYNODIC_MONTH_DAYS / 4.0, "LAST QUARTER"},
        {SYNODIC_MONTH_DAYS, "NEW MOON"},
    };
    double next_days = SYNODIC_MONTH_DAYS;
    const char *next_name = phases[3].name;
    for (size_t i = 0; i < sizeof(phases) / sizeof(phases[0]); ++i) {
        const double delta = phases[i].age - age;
        if (delta > 0.0 && delta < next_days) {
            next_days = delta;
            next_name = phases[i].name;
        }
    }
    const time_t next_utc = now + (time_t)lround(next_days * 86400.0);
    const time_t next_local = next_utc + offset_seconds;
    struct tm next_tm;
    if (utc_time(&next_local, &next_tm) == NULL) {
        snprintf(out, out_size, "NEXT %s", next_name);
        return;
    }
    char date[16];
    if (strftime(date, sizeof(date), "%b %d", &next_tm) == 0) {
        snprintf(out, out_size, "NEXT %s", next_name);
        return;
    }
    for (char *p = date; *p; ++p) {
        *p = (char)toupper((unsigned char)*p);
    }
    snprintf(out, out_size, "NEXT %s · %s", next_name, date);
}

static int wrap_degrees(int degrees)
{
    degrees %= 360;
    if (degrees > 180) {
        degrees -= 360;
    } else if (degrees < -180) {
        degrees += 360;
    }
    return degrees;
}

static esp_gsp_err_t set_phase_visibility(esp_gsp_handle_t ui, uint8_t index)
{
    static const uint16_t phase_binds[] = {
        GSP_MOON_WATCH_OBJ_MOON_PHASE_0_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_1_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_2_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_3_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_4_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_5_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_6_VISIBLE,
        GSP_MOON_WATCH_OBJ_MOON_PHASE_7_VISIBLE,
    };
    for (uint8_t i = 0; i < sizeof(phase_binds) / sizeof(phase_binds[0]); ++i) {
        const esp_gsp_err_t err = esp_gsp_set_visible(
            ui, phase_binds[i], i == index);
        if (err != ESP_GSP_OK) {
            return err;
        }
    }
    return ESP_GSP_OK;
}

static esp_gsp_err_t update_lunar_labels(struct app_moon_watch *state,
                                         time_t now, int32_t offset_seconds)
{
    const double age = moon_age(now);
    const uint8_t phase = moon_phase_index(age);
    const uint8_t illumination = moon_illumination(age);
    char text[48];

    if (!state->phase_initialized || phase != state->phase_index) {
        esp_gsp_err_t err = set_phase_visibility(state->ui, phase);
        if (err != ESP_GSP_OK) {
            return err;
        }
        state->phase_index = phase;
        state->phase_initialized = true;
    }
    snprintf(text, sizeof(text), "%u%% ILLUMINATED", illumination);
    esp_gsp_err_t err = gsp_moon_watch_phase_name_set_text(
        state->ui, moon_phase_name(age));
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_illumination_set_text(state->ui, text);
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_detail_phase_set_text(
            state->ui, moon_phase_name(age));
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_detail_illumination_set_text(state->ui, text);
    }
    if (err == ESP_GSP_OK) {
        snprintf(text, sizeof(text), "LUNAR AGE %.1f DAYS", age);
        err = gsp_moon_watch_detail_age_set_text(state->ui, text);
    }
    if (err == ESP_GSP_OK) {
        next_major_phase(age, now, offset_seconds, text, sizeof(text));
        err = gsp_moon_watch_detail_next_phase_set_text(state->ui, text);
    }
    if (err == ESP_GSP_OK) {
        state->lunar_age_days = age;
        state->illumination_percent = illumination;
    }
    return err;
}

static esp_gsp_err_t update_clock(struct app_moon_watch *state, time_t now)
{
    const int32_t offset = atomic_load(&state->utc_offset_seconds);
    if (now < MIN_VALID_EPOCH) {
        state->time_valid = false;
        return gsp_moon_watch_date_set_text(state->ui, "WAITING FOR TIME");
    }
    const time_t local_epoch = now + offset;
    struct tm local_tm;
    if (utc_time(&local_epoch, &local_tm) == NULL) {
        return ESP_GSP_ERR_INVALID_STATE;
    }
    state->time_valid = true;

    char date[24];
    if (strftime(date, sizeof(date), "%a %d %b", &local_tm) == 0) {
        return ESP_GSP_ERR_INVALID_SIZE;
    }
    for (char *p = date; *p; ++p) {
        *p = (char)toupper((unsigned char)*p);
    }

    const int hour_angle = wrap_degrees(
        ((local_tm.tm_hour % 12) * 30) + (local_tm.tm_min / 2));
    const int minute_angle = wrap_degrees(local_tm.tm_min * 6);
    const int second_angle = wrap_degrees(local_tm.tm_sec * 6);
    esp_gsp_err_t err = gsp_moon_watch_date_set_text(state->ui, date);
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_hour_hand_set_rotation(state->ui, hour_angle);
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_minute_hand_set_rotation(state->ui, minute_angle);
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_second_hand_set_rotation(state->ui, second_angle);
    }
    if (err == ESP_GSP_OK) {
        err = update_lunar_labels(state, now, offset);
    }
    return err;
}

static bool normalize_city(const char *input, char *out, size_t out_size)
{
    if (input == NULL || out == NULL || out_size < 2) {
        return false;
    }
    while (isspace((unsigned char)*input)) {
        ++input;
    }
    size_t length = strlen(input);
    while (length > 0 && isspace((unsigned char)input[length - 1])) {
        --length;
    }
    if (length == 0 || length >= out_size) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)input[i];
        if (c < 0x20 || c > 0x7e) {
            return false;
        }
    }
    memcpy(out, input, length);
    out[length] = '\0';
    return true;
}

static void event(esp_gsp_handle_t ui, const esp_gsp_event_t *event,
                  void *user_ctx)
{
    struct app_moon_watch *state = user_ctx;
    if (atomic_load(&state->last_error) != ESP_GSP_OK) {
        return;
    }
    if (gsp_moon_watch_event_is_show_details(event)) {
        state->details_open = true;
        remember_error(state, gsp_moon_watch_details_panel_set_visible(
            ui, true));
        return;
    }
    if (gsp_moon_watch_event_is_close_details(event)) {
        state->details_open = false;
        remember_error(state, gsp_moon_watch_details_panel_set_visible(
            ui, false));
        return;
    }
    if (gsp_moon_watch_event_is_edit_location(event)) {
        state->details_open = false;
        state->location_open = true;
        esp_gsp_err_t err = gsp_moon_watch_details_panel_set_visible(
            ui, false);
        if (err == ESP_GSP_OK) {
            err = gsp_moon_watch_city_input_set_text(ui, state->city);
        }
        if (err == ESP_GSP_OK) {
            err = gsp_moon_watch_location_panel_set_visible(ui, true);
        }
        if (err == ESP_GSP_OK) {
            err = esp_gsp_set_cursor(ui, GSP_MOON_WATCH_BIND_CITY_INPUT);
        }
        remember_error(state, err);
        return;
    }
    if (gsp_moon_watch_event_is_close_location(event)) {
        state->location_open = false;
        esp_gsp_err_t err = gsp_moon_watch_location_panel_set_visible(
            ui, false);
        if (err == ESP_GSP_OK) {
            err = esp_gsp_set_cursor(ui, ESP_GSP_NO_CURSOR);
        }
        remember_error(state, err);
        return;
    }
    if (!gsp_moon_watch_event_is_city_keyboard_key(event)) {
        return;
    }

    char input[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
    char city[APP_MOON_WATCH_CITY_MAX_BYTES + 1];
    esp_gsp_err_t err = read_city_keyboard(ui, input, sizeof(input));
    if (err != ESP_GSP_OK) {
        remember_error(state, err);
        return;
    }
    if (!normalize_city(input, city, sizeof(city))) {
        remember_error(state, gsp_moon_watch_weather_status_set_text(
            ui, "ENTER A CITY"));
        return;
    }
    strcpy(state->city, city);
    err = gsp_moon_watch_location_button_set_text(ui, city);
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_temperature_set_text(ui, "--°C");
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_weather_range_set_text(ui, "H --° / L --°");
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_weather_status_set_text(ui, "FETCHING WEATHER");
    }
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_location_panel_set_visible(ui, false);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_cursor(ui, ESP_GSP_NO_CURSOR);
    }
    if (err == ESP_GSP_OK) {
        state->location_open = false;
        if (state->on_location_changed != NULL) {
            const esp_gsp_err_t save_err = state->on_location_changed(
                city, state->user_ctx);
            if (save_err != ESP_GSP_OK) {
                err = gsp_moon_watch_weather_status_set_text(
                    ui, "LOCATION NOT SAVED");
            }
        }
    }
    remember_error(state, err);
}

static void tick(esp_gsp_handle_t ui, void *user_ctx)
{
    struct app_moon_watch *state = user_ctx;
    (void)ui;
    if (atomic_load(&state->last_error) != ESP_GSP_OK) {
        return;
    }
    remember_error(state, update_clock(state, time(NULL)));
}

esp_gsp_err_t app_moon_watch_create(esp_gsp_handle_t ui,
                                    const app_moon_watch_config_t *config,
                                    app_moon_watch_handle_t *out_handle)
{
    if (out_handle == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    if (ui == NULL || config == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }

    struct app_moon_watch *state = calloc(1, sizeof(*state));
    if (state == NULL) {
        return ESP_GSP_ERR_NO_MEM;
    }
    state->ui = ui;
    state->on_location_changed = config->on_location_changed;
    state->user_ctx = config->user_ctx;
    atomic_init(&state->utc_offset_seconds, 0);
    atomic_init(&state->last_error, ESP_GSP_OK);
    if (config->initial_city != NULL) {
        if (!normalize_city(config->initial_city, state->city,
                            sizeof(state->city))) {
            free(state);
            return ESP_GSP_ERR_INVALID_ARG;
        }
    }

    esp_gsp_err_t err = gsp_moon_watch_location_button_set_text(
        ui, state->city[0] == '\0' ? "SET LOCATION" : state->city);
    if (err == ESP_GSP_OK) {
        err = attach_city_keyboard(ui, APP_MOON_WATCH_CITY_MAX_BYTES);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_on_event(ui, event, state);
    }
    if (err == ESP_GSP_OK) {
        state->timer = esp_gsp_timer_create(ui, WATCH_TICK_MS, tick, state);
        if (state->timer == NULL) {
            err = ESP_GSP_ERR_NO_MEM;
        }
    }
    if (err == ESP_GSP_OK) {
        err = update_clock(state, time(NULL));
    }
    if (err != ESP_GSP_OK) {
        if (state->timer != NULL) {
            (void)esp_gsp_timer_delete(ui, state->timer);
        }
        (void)esp_gsp_on_event(ui, NULL, NULL);
        (void)esp_gsp_keyboard_attach(ui, ESP_GSP_KEYBOARD_NONE,
                                      GSP_MOON_WATCH_BIND_CITY_INPUT);
        free(state);
        return err;
    }
    *out_handle = state;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_moon_watch_set_weather(
    app_moon_watch_handle_t handle,
    const app_moon_watch_weather_t *weather)
{
    if (handle == NULL || weather == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    if (weather->utc_offset_seconds < -TIMEZONE_OFFSET_LIMIT_SECONDS ||
        weather->utc_offset_seconds > TIMEZONE_OFFSET_LIMIT_SECONDS ||
        memchr(weather->city, '\0', sizeof(weather->city)) == NULL ||
        memchr(weather->status, '\0', sizeof(weather->status)) == NULL ||
        (weather->has_weather &&
         (!isfinite(weather->current_c) || !isfinite(weather->high_c) ||
          !isfinite(weather->low_c) || weather->current_c < -100.0f ||
          weather->current_c > 100.0f || weather->high_c < -100.0f ||
          weather->high_c > 100.0f || weather->low_c < -100.0f ||
          weather->low_c > 100.0f || weather->high_c < weather->low_c))) {
        return ESP_GSP_ERR_INVALID_ARG;
    }

    char temperature[16];
    char range[32];
    if (weather->has_weather) {
        snprintf(temperature, sizeof(temperature), "%.0f°C",
                 (double)weather->current_c);
        snprintf(range, sizeof(range), "H %.0f° / L %.0f°",
                 (double)weather->high_c, (double)weather->low_c);
    } else {
        snprintf(temperature, sizeof(temperature), "--°C");
        snprintf(range, sizeof(range), "H --° / L --°");
    }

    esp_gsp_err_t err = gsp_moon_watch_temperature_set_text(
        handle->ui, temperature);
    if (err == ESP_GSP_OK) {
        err = gsp_moon_watch_weather_range_set_text(handle->ui, range);
    }
    if (err == ESP_GSP_OK && weather->city[0] != '\0') {
        err = gsp_moon_watch_location_button_set_text(handle->ui, weather->city);
    }
    if (err == ESP_GSP_OK && weather->status[0] != '\0') {
        err = gsp_moon_watch_weather_status_set_text(
            handle->ui, weather->status);
    }
    if (err == ESP_GSP_OK) {
        atomic_store(&handle->utc_offset_seconds,
                     weather->utc_offset_seconds);
    }
    return remember_error(handle, err);
}

esp_gsp_err_t app_moon_watch_read(app_moon_watch_handle_t handle,
                                  app_moon_watch_snapshot_t *out_snapshot)
{
    if (handle == NULL || out_snapshot == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_snapshot = (app_moon_watch_snapshot_t) {
        .phase_index = handle->phase_index,
        .illumination_percent = handle->illumination_percent,
        .lunar_age_days = handle->lunar_age_days,
        .time_valid = handle->time_valid,
        .details_open = handle->details_open,
        .location_open = handle->location_open,
        .last_error = atomic_load(&handle->last_error),
    };
    return ESP_GSP_OK;
}

esp_gsp_err_t app_moon_watch_destroy(app_moon_watch_handle_t *handle)
{
    if (handle == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_moon_watch *state = *handle;
    if (state == NULL) {
        return ESP_GSP_OK;
    }
    esp_gsp_err_t err = esp_gsp_on_event(state->ui, NULL, NULL);
    if (err != ESP_GSP_OK) {
        return err;
    }
    err = esp_gsp_keyboard_attach(state->ui, ESP_GSP_KEYBOARD_NONE,
                                  GSP_MOON_WATCH_BIND_CITY_INPUT);
    if (err != ESP_GSP_OK) {
        return err;
    }
    if (state->timer != NULL) {
        err = esp_gsp_timer_delete(state->ui, state->timer);
        if (err != ESP_GSP_OK) {
            return err;
        }
        state->timer = NULL;
    }
    free(state);
    *handle = NULL;
    return ESP_GSP_OK;
}
