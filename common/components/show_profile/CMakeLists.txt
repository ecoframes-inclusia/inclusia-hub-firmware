# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/show_profile.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host)
    add_library(show_profile STATIC ${srcs})
    target_include_directories(show_profile PUBLIC include)
    # The host tests also check docs/show-profile.md and tools/ui_sim/profiles/*.ini against the code.
    get_filename_component(SHOW_PROFILE_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    target_compile_definitions(show_profile INTERFACE SHOW_PROFILE_REPO_DIR="${SHOW_PROFILE_REPO}")
endif()
