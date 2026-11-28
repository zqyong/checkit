idf_component_register(SRCS "main.c"
    PRIV_REQUIRES app_camera app_config app_display app_keys app_net app_session app_ui app_uplink app_voice
        esp-mosaico-bsp esp_iris esp_mosaico_app_recovery esp_mosaico_gsp_bundle esp_mosaico_gsp_iris
        esp_app_format mbedtls nvs_flash log)
