# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# The pure part (request lines, JSON, the answers) is also built for the host tests (tests/host).
# include/ holds console_api.h (pure) and console_hub.h for hub_web, which answers the LAN with them.
set(pure_srcs "src/console_api.c" "src/console_req.c" "src/json_w.c")

if(ESP_PLATFORM)
    # hub_logtap: console_api.h names its line type, console_api.c formats log.txt with it.
    idf_component_register(SRCS "hub_console.c" "console_hub.c" ${pure_srcs}
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "src"
                           REQUIRES hub_api hub_storage show_profile router link_proto hub_logtap
                           PRIV_REQUIRES hub_ctl audio_hub usb_audio hub_link net_mcast esp_driver_usb_serial_jtag
                                         esp_app_format esp_timer freertos log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): test/test_hub_console.c with a fake hub and hub_logtap's host build as
    # its log. console_api.h needs only hub_storage's plain types header, not its library.
    add_library(hub_console STATIC ${pure_srcs})
    target_include_directories(hub_console PUBLIC include src ${CMAKE_CURRENT_LIST_DIR}/../hub_storage/include)
    target_link_libraries(hub_console PUBLIC hub_api show_profile router link_proto hub_logtap m)
endif()
