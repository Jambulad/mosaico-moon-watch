idf_component_register(SRCS "app_weather.c"
    INCLUDE_DIRS "include"
    REQUIRES app_moon_watch
    PRIV_REQUIRES app_config esp_event esp_http_client esp_netif esp_wifi
        espressif__cjson mbedtls nvs_flash)
