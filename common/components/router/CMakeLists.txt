# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/router.c" "src/router_profile.c" "src/router_check.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include" REQUIRES dsp_util show_profile)
else()
    # Host build (tests/host). router_profile.c uses only show_profile's types, so its header is enough:
    # tools/test_host.sh --tsan builds router without show_profile (tests/host/tsan.txt).
    add_library(router STATIC ${srcs})
    target_include_directories(router PUBLIC include "${CMAKE_CURRENT_LIST_DIR}/../show_profile/include")
    target_link_libraries(router PUBLIC dsp_util)
    target_compile_options(router PRIVATE -Wdouble-promotion -Wfloat-conversion)
    # test/test_router_quiet.c switches the quiet-channel shortcuts off to compare both paths (router_route.h).
    target_compile_definitions(router PUBLIC ROUTER_TEST_HOOKS=1)
endif()
