# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/hub_api.c" "src/hub_api_np.c" "src/hub_api_cc.c" "src/hub_api_lsn.c" "src/hub_api_chain.c"
         "src/hub_api_cache.c" "src/hub_api_net.c" "src/hub_api_stereo.c" "src/hub_api_role.c"
         "src/hub_api_panel.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include" REQUIRES router show_profile)
    include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host).
    add_library(hub_api STATIC ${srcs})
    target_include_directories(hub_api PUBLIC include)
    target_link_libraries(hub_api PUBLIC router show_profile)
endif()
