idf_component_register(SRCS "app_uplink.c"
    INCLUDE_DIRS "include"
    REQUIRES app_config esp_common
    PRIV_REQUIRES esp_http_client mbedtls espressif__cjson freertos heap log)
