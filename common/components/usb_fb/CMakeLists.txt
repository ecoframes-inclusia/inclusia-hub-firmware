# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# usb_fb: what the hub's USB audio input needs beside the FIFO, pure C. Today the packet-slot count of
# usb_slots.c (the concealment of packets lost behind a late USB interrupt, p4-audio/sample-true 2026-10-09),
# called by fw-p4-hub's usb_audio in its USB interrupt.
set(srcs "src/usb_slots.c")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs} INCLUDE_DIRS "include")
else()
    # Host build (tests/host): test/test_usb_slots.c, and audio_hub's chain test (test_hub_sample_true.c).
    add_library(usb_fb STATIC ${srcs})
    target_include_directories(usb_fb PUBLIC include)
endif()
