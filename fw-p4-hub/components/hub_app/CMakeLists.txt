# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "hub_app.c" "hub_app_taskload.c" "task_load.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES audio_hub usb_audio hub_link board router show_profile hub_api
                                         hub_ctl hub_enc hub_ui hub_storage monitor_out net_mcast
                                         hub_ota hub_net hub_console hub_web hub_panel
                                         app_update esp_app_format esp_timer freertos log
                                         esp_psram) # MINIMAL_BUILD drops PSRAM (and CONFIG_SPIRAM) otherwise
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): only the pure part, task_load.c (test/test_hub_app.c).
    add_library(hub_app STATIC task_load.c)
    target_include_directories(hub_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
endif()
