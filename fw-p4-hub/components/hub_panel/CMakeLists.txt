# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# hub_panel - the hub's side of the panel's UART (ADR-0041). The pure parts are also built for the host tests.
set(pure_srcs "src/hub_panel_core.c" "src/panel_wire.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS "hub_panel.c" "src/panel_wire_esp.c" ${pure_srcs}
                           INCLUDE_DIRS "include"
                           REQUIRES link_proto
                           PRIV_REQUIRES audio_hub hub_api hub_console hub_ctl router show_profile esp_app_format
                                         esp_driver_gpio esp_driver_uart esp_hw_support esp_rom esp_timer hal heap
                                         freertos log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): test/*.c.
    add_library(hub_panel STATIC ${pure_srcs})
    target_include_directories(hub_panel PUBLIC include)
    target_link_libraries(hub_panel PUBLIC link_proto)
endif()
