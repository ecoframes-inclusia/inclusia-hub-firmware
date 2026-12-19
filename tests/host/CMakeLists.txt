# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# Host unit tests for the pure-C components in common/components, and for firmware components that
# have a test/ folder (FIRMWARE_TEST_ROOTS: fw-p4-hub/components, e.g. monitor_out, and
# fw-s31-tx/components, e.g. tx_app; fw-p4-enc/components and fw-p4-panel/components, e.g.
# panel_model; a root whose project is not in the tree yet adds nothing).
#
# Every component directory in common/components that has a CMakeLists.txt is added; a firmware
# component only when it has a test/ directory, and its CMakeLists.txt needs a host branch
# (if(ESP_PLATFORM) idf_component_register(...) else() add_library(<name> STATIC ...) endif()).
# Every component that has a test/ directory gets its own test executable `test_<name>` built from
# test/*.c plus test_main.c, which calls `run_<name>_tests()`. Component names must be unique across
# the roots.
#
#   cmake -S tests/host -B tests/host/build -G Ninja && cmake --build tests/host/build
#   ctest --test-dir tests/host/build --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(auracast_host_tests C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(COMPONENTS_ROOT "${REPO_ROOT}/common/components")
set(FIRMWARE_TEST_ROOTS "${REPO_ROOT}/fw-p4-hub/components" "${REPO_ROOT}/fw-s31-tx/components"
                        "${REPO_ROOT}/fw-p4-enc/components" "${REPO_ROOT}/fw-p4-panel/components")

# Same discipline as the firmware: warnings are errors.
add_compile_options(-Wall -Wextra -Werror -Wshadow -Wpointer-arith -Wstrict-prototypes -Wundef
                    -Wno-unused-parameter)
add_compile_definitions(HOST_TEST=1)

option(HOST_SANITIZE "Build with ASan/UBSan (Linux only)" ON)
if(HOST_SANITIZE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(unity STATIC unity/unity.c)
target_include_directories(unity PUBLIC unity)
target_compile_definitions(unity PUBLIC UNITY_INCLUDE_DOUBLE UNITY_SUPPORT_64)
# Third-party code: do not fail the build on its warnings.
target_compile_options(unity PRIVATE -Wno-error)

enable_testing()

# Optional: -DONLY_COMPONENTS="drift;dsp_util" restricts the build to those components.
set(ONLY_COMPONENTS "" CACHE STRING "Semicolon-separated component names to build (empty = all)")

file(GLOB component_dirs LIST_DIRECTORIES true "${COMPONENTS_ROOT}/*")
list(SORT component_dirs)
set(firmware_dirs "")
foreach(root IN LISTS FIRMWARE_TEST_ROOTS)
    file(GLOB dirs LIST_DIRECTORIES true "${root}/*")
    list(SORT dirs)
    foreach(dir IN LISTS dirs)
        if(IS_DIRECTORY "${dir}/test")
            list(APPEND firmware_dirs "${dir}")
        endif()
    endforeach()
endforeach()

set(added_names "")
foreach(dir IN LISTS component_dirs firmware_dirs)
    if(NOT IS_DIRECTORY "${dir}" OR NOT EXISTS "${dir}/CMakeLists.txt")
        continue()
    endif()
    get_filename_component(name "${dir}" NAME)
    if(ONLY_COMPONENTS AND NOT name IN_LIST ONLY_COMPONENTS)
        continue()
    endif()
    if(name IN_LIST added_names)
        message(FATAL_ERROR "host tests: two components are named '${name}' (${dir} and one added before); "
                            "component names must be unique across common/components and ${FIRMWARE_TEST_ROOTS}")
    endif()
    list(APPEND added_names "${name}")
    add_subdirectory("${dir}" "${CMAKE_BINARY_DIR}/components/${name}")

    file(GLOB test_srcs "${dir}/test/*.c")
    if(test_srcs)
        add_executable(test_${name} ${test_srcs} test_main.c)
        target_link_libraries(test_${name} PRIVATE ${name} unity Threads::Threads m)
        target_compile_definitions(test_${name} PRIVATE TEST_SUITE_FN=run_${name}_tests)
        add_test(NAME ${name} COMMAND test_${name})
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
    endif()
endforeach()
