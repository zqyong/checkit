idf_component_register(SRCS "app_net.c"
    INCLUDE_DIRS "include"
    REQUIRES app_config esp_common
    PRIV_REQUIRES esp_wifi esp_netif esp_event mbedtls freertos log)
