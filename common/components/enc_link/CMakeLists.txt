# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/enc_link.c")

if(ESP_PLATFORM)
    # esp/enc_wire.c: the SPI wire test of both ends (ESP-IDF drivers; not host-tested).
    idf_component_register(SRCS ${srcs} "esp/enc_wire.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES esp_rom esp_driver_spi esp_driver_gpio esp_timer)
else()
    # Host build (tests/host)
    add_library(enc_link STATIC ${srcs})
    target_include_directories(enc_link PUBLIC include)
endif()
