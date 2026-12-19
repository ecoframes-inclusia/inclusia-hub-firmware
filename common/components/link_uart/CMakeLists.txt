# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# ESP-IDF only (the protocol logic itself is host-tested in link_proto).
if(ESP_PLATFORM)
    idf_component_register(SRCS "link_uart.c"
                           INCLUDE_DIRS "include"
                           REQUIRES link_proto esp_driver_uart freertos
                           PRIV_REQUIRES esp_timer log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
endif()
