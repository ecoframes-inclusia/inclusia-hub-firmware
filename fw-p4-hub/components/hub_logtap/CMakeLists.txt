# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "logtap.c" "hub_logtap_esp.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES log heap freertos)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): the whole tap but the ESP-IDF glue (test/test_hub_logtap.c).
    find_package(Threads REQUIRED)
    add_library(hub_logtap STATIC logtap.c)
    target_include_directories(hub_logtap PUBLIC include ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(hub_logtap PUBLIC Threads::Threads)
    # The tests check docs/storage.md against the code.
    get_filename_component(HUB_LOGTAP_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    target_compile_definitions(hub_logtap INTERFACE HUB_LOGTAP_REPO_DIR="${HUB_LOGTAP_REPO}")
endif()
