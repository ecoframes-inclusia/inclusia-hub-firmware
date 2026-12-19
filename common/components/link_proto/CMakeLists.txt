# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/link_frame.c" "src/link_msg.c" "src/link_session.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host)
    add_library(link_proto STATIC ${srcs})
    target_include_directories(link_proto PUBLIC include)
endif()
