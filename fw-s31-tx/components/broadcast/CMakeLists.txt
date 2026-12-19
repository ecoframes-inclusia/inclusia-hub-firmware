# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "bcast.c" "bcast_layout.c"
                           INCLUDE_DIRS "include"
                           REQUIRES bt audio_ring
                           PRIV_REQUIRES freertos log auracast_meta)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): only the pure part, bcast_layout.c (test/test_bcast_layout.c): the
    # slot-to-BIG plan, the presets, the extended-advertising data and the BASE budget.
    add_library(broadcast STATIC bcast_layout.c)
    target_include_directories(broadcast PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(broadcast PUBLIC auracast_meta)
endif()
