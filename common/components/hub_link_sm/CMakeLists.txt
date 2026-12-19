# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/hub_link_sm.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
    include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host).
    add_library(hub_link_sm STATIC ${srcs})
    target_include_directories(hub_link_sm PUBLIC include)
endif()
