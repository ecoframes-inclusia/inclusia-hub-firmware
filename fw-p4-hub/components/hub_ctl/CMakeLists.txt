# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# src/hub_ctl_cc.c (the captions' calls to net_mcast, ADR-0026) is also built for the host tests (tests/host:
# test/test_hub_ctl_cc.c, with net_mcast's caption calls faked), and src/hub_ctl_stereo.c (stereo and roles, ADR-0036:
# test/test_hub_ctl_stereo.c); the rest needs ESP-IDF.
if(NOT ESP_PLATFORM)
    # host/esp_err.h: the part of ESP-IDF's esp_err.h that hub_ctl.h and net_mcast.h need.
    add_library(hub_ctl STATIC src/hub_ctl_cc.c src/hub_ctl_stereo.c)
    target_include_directories(hub_ctl PUBLIC include src host ${CMAKE_CURRENT_LIST_DIR}/../net_mcast/include
                                              ${CMAKE_CURRENT_LIST_DIR}/../hub_storage/include)
    target_link_libraries(hub_ctl PUBLIC hub_api net_proto router show_profile enc_link)
    return()
endif()

idf_component_register(SRCS "hub_ctl.c" "src/hub_ctl_cc.c" "src/hub_ctl_stereo.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES hub_api hub_storage router show_profile
                       PRIV_REQUIRES audio_hub enc_link hub_link hub_net monitor_out net_mcast net_proto usb_audio dsp_util esp_timer freertos log heap esp_netif)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
