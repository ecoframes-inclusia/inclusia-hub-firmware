# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "src/drift.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host)
    add_library(drift STATIC ${srcs})
    target_include_directories(drift PUBLIC include)
    target_link_libraries(drift PUBLIC m)
    # Runtime code must stay single precision (no hardware double on ESP32-S31/P4).
    target_compile_options(drift PRIVATE -Wdouble-promotion -Wfloat-conversion)
endif()
