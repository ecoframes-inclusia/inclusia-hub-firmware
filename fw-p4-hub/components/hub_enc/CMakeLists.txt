# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "hub_enc.c" "hub_enc_card.c" "hub_enc_feed.c" "hub_enc_stereo.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES enc_link board net_mcast net_proto router esp_driver_spi esp_driver_gpio
                                         esp_hw_support esp_timer heap freertos log)
else()
    # Host build (tests/host): the encoder card's block slots (hub_enc_feed.c, test/test_hub_enc_feed.c) and its
    # stereo streams (hub_enc_stereo.c, test/test_hub_enc_stereo.c).
    add_library(hub_enc STATIC hub_enc_feed.c hub_enc_stereo.c)
    target_include_directories(hub_enc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(hub_enc PUBLIC enc_link router net_proto)
endif()
