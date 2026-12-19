# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs
    "src/np_rtp.c"
    "src/np_sdp_sap.c"
    "src/np_sdp_parse.c"
    "src/np_mcast.c"
    "src/np_direct.c"
    "src/np_laptop.c"
    "src/np_quality.c"
    "src/np_caption.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "src")
else()
    # Host build (tests/host)
    add_library(net_proto STATIC ${srcs})
    target_include_directories(net_proto PUBLIC include PRIVATE src)
endif()
