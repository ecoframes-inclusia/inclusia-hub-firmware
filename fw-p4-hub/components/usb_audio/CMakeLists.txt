# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "usb_audio.c" "usb_conceal.c" "usb_pattern.c" "usb_ring.c" "usb_rx_stats.c"
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "." "tusb"
                           PRIV_REQUIRES esp_driver_dma esp_hw_support esp_mm esp_timer freertos heap log usb_fb
                           LDFRAGMENTS "linker.lf")

    # Our tusb_config.h and descriptors become part of the TinyUSB library (same mechanism as
    # Espressif's usb_device_uac component).
    idf_build_get_property(build_components BUILD_COMPONENTS)
    if(tinyusb IN_LIST build_components)
        set(tinyusb_name tinyusb)
    else()
        set(tinyusb_name espressif__tinyusb)
    endif()
    idf_component_get_property(tusb_lib ${tinyusb_name} COMPONENT_LIB)
    target_include_directories(${tusb_lib} PUBLIC "${COMPONENT_DIR}/tusb")
    target_sources(${tusb_lib} PRIVATE "${COMPONENT_DIR}/tusb/usb_descriptors.c")
    target_link_libraries(${COMPONENT_LIB} PRIVATE ${tusb_lib})

    # usb_audio.c counts the feedback packets the host reads: TinyUSB 0.19 has no callback for them, so
    # usbd.c's call of the audio class's transfer handler goes through __wrap_audiod_xfer_isr (usb_audio.c).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=audiod_xfer_isr")
    # usb_audio.c allocates the USB interrupt itself (its level, CONFIG_HUB_USB_INTR_LEVEL, and each packet's receive
    # (micro)frame read before TinyUSB pops it): usbd.c's calls of dcd_int_enable/disable go through its wrappers.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=dcd_int_enable" "-Wl,--wrap=dcd_int_disable")

    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): the USB arrival counters (usb_rx_stats.c, test/test_usb_rx_stats.c) and the
    # 24-bit pattern check (usb_pattern.c, test/test_usb_pattern24.c), the 16-channel card's ring (usb_ring.c,
    # test/test_usb_ring.c).
    add_library(usb_audio STATIC usb_rx_stats.c usb_pattern.c usb_ring.c usb_conceal.c)
    target_include_directories(usb_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    # usb_rx_stats.h formats usb_fb's slot counts (usb_slots.h); test/test_usb_slots_wiring.c runs the gap fill
    # and usb_slots together, in the order usb_audio.c's USB interrupt calls them.
    target_link_libraries(usb_audio PUBLIC usb_fb)
endif()
