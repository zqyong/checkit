idf_component_register(SRCS "app_session.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common app_ui
    PRIV_REQUIRES app_camera app_checklist app_config app_net app_uplink app_voice mbedtls freertos esp_timer
        esp_hw_support heap log)
