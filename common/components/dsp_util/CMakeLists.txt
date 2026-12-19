# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs
    "src/dsp_delay.c"
    "src/dsp_format.c"
    "src/dsp_halfband.c"
    "src/dsp_meter.c"
    "src/dsp_tone.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host)
    add_library(dsp_util STATIC ${srcs})
    target_include_directories(dsp_util PUBLIC include)
    target_link_libraries(dsp_util PUBLIC m)
    # Runtime code must stay single precision (no hardware double on ESP32-S31/P4).
    target_compile_options(dsp_util PRIVATE -Wdouble-promotion -Wfloat-conversion)
endif()
