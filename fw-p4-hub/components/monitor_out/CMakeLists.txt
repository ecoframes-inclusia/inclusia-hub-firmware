# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "monitor_out.c" "monitor_src.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES audio_hub audio_ring esp_driver_i2s esp_driver_i2c esp_driver_gpio
                                         freertos log)
    # espressif/esp_codec_dev comes from idf_component.yml (added automatically).
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): only the pure part, monitor_src.c (test/test_monitor_out.c): selection,
    # the tap side into an audio_ring (common/components, added to tests/host before this) and timing.
    add_library(monitor_out STATIC monitor_src.c)
    target_include_directories(monitor_out PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(monitor_out PUBLIC audio_ring)
endif()
