# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs
    "src/am_presets.c"
    "src/am_airtime.c"
    "src/am_ltv.c"
    "src/am_base.c"
    "src/am_adv.c"
    "src/am_uri.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "src")
else()
    # Host build (tests/host)
    add_library(auracast_meta STATIC ${srcs})
    target_include_directories(auracast_meta PUBLIC include PRIVATE src)
endif()
