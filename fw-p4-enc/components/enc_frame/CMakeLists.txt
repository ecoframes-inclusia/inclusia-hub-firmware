# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
set(srcs "enc_frame.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include" REQUIRES enc_link PRIV_REQUIRES router dsp_util)
else()
    # Host build (tests/host): test/test_enc_frame.c.
    add_library(enc_frame STATIC ${srcs})
    target_include_directories(enc_frame PUBLIC include)
    target_link_libraries(enc_frame PUBLIC enc_link router dsp_util)
endif()
