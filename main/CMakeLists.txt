idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi esp_wifi_remote nvs_flash esp_netif esp_event esp_driver_gpio
)
