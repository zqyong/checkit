cmake_minimum_required(VERSION 3.16)
set(MOSAICO_UTILS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../submodule/esp-mosaico-utils")
# Project-local BSP pin; see main/idf_component.yml.
set(MOSAICO_BSP_ROOT "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-mosaico-bsp")
if(NOT SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()
if(NOT SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.application.defaults")
    # Developer-only values (companion URL/token fallback); git-ignored, never in releases.
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local.defaults")
        list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.local.defaults")
    endif()
endif()
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/gsp_compiler.cmake")
list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_gsp_bundle"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_gsp_iris")
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_idf_project.cmake")
project(inspector VERSION 0.1.0)
# esp_asrc has a uint32_t/%d diagnostic promoted to an error (same as agora_demo).
if(TARGET __idf_espressif__esp_asrc)
    target_compile_options(__idf_espressif__esp_asrc PRIVATE -Wno-error=format)
endif()
# Applications update only main_app through retained Vibe Mode; the base bootloader
# is immutable and installed only by `mosaico.py recover`. Keep it out of the default
# build, as the Mosaico game build wrapper does for games (the
# template's bootloader exceeds 0x6000 with ESP-IDF 7b9cc1ac). Explicit `bootloader`
# targets keep IDF's size checks.
if(TARGET bootloader)
    set_property(TARGET bootloader PROPERTY EXCLUDE_FROM_ALL TRUE)
endif()
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/system_update.cmake")
