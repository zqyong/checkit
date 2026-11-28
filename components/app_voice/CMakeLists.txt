# agora_signaling.c (Agora duplex WHIP client) is compiled straight from the pinned
# esp-webrtc-solution submodule rather than copied; see README.md.
set(AGORA_DEMO_DIR "${CMAKE_CURRENT_LIST_DIR}/../../third_party/esp-webrtc-solution/solutions/agora_demo/main")
idf_component_register(SRCS "app_voice.c" "${AGORA_DEMO_DIR}/agora_signaling.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "${AGORA_DEMO_DIR}"
    REQUIRES esp_common
    PRIV_REQUIRES esp-mosaico-bsp esp_webrtc espressif__esp_peer tempotian__av_render espressif__esp_capture espressif__esp_codec_dev
        espressif__esp_audio_codec espressif__media_lib_sal esp_http_client esp_driver_i2s esp_timer mbedtls freertos log)
