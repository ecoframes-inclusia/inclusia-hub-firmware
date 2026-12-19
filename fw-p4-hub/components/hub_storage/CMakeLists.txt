# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "hub_storage.c" "storage_files.c"
                           INCLUDE_DIRS "include"
                           REQUIRES show_profile
                           # hub_logtap: the log tap of the same contract (docs/storage.md); listed so that
                           # every P4 build compiles it (MINIMAL_BUILD). Its users REQUIRE hub_logtap themselves.
                           PRIV_REQUIRES fatfs sdmmc esp_driver_sdmmc esp_driver_gpio vfs freertos log hub_logtap)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): the pure file logic, storage_files.c (test/test_hub_storage.c).
    add_library(hub_storage STATIC storage_files.c)
    target_include_directories(hub_storage PUBLIC include ${CMAKE_CURRENT_SOURCE_DIR})
    # hub_api: only the kit.ini round-trip test (hub_api_kit_format/parse) uses it.
    # net_proto: only the test that hub_storage_venue_rate_ok agrees with np_air_rate_ok.
    target_link_libraries(hub_storage PUBLIC show_profile hub_api net_proto)
    # The tests check docs/storage.md against the code.
    get_filename_component(HUB_STORAGE_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    target_compile_definitions(hub_storage INTERFACE HUB_STORAGE_REPO_DIR="${HUB_STORAGE_REPO}")
endif()
