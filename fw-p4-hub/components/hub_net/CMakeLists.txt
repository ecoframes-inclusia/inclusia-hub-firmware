# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# src/querier_text.c and src/querier_fsm.c (the IGMP querier's status line and decisions, docs/network.md "The IGMP
# querier") are also built for the host tests (tests/host: test/test_hub_net.c, test/test_querier_fsm.c); the rest
# needs ESP-IDF.
if(NOT ESP_PLATFORM)
    add_library(hub_net STATIC src/querier_text.c src/querier_fsm.c)
    # ../hub_ctl/host/esp_err.h: the part of ESP-IDF's esp_err.h that hub_net.h needs.
    target_include_directories(hub_net PUBLIC include src ${CMAKE_CURRENT_LIST_DIR}/../hub_ctl/host)
    return()
endif()

idf_component_register(SRCS "hub_net.c" "src/querier_text.c" "src/querier_fsm.c" "src/querier_lwip.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       PRIV_REQUIRES log esp_netif esp_timer lwip freertos)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
