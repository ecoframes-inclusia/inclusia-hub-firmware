# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/audio_ring.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host)
    add_library(audio_ring STATIC ${srcs})
    target_include_directories(audio_ring PUBLIC include)
endif()
