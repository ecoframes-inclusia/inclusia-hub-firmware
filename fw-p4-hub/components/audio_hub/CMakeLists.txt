# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "audio_hub.c" "clock_check.c" "hub_cost.c" "hub_delay.c" "hub_fb.c" "hub_feed.c" "hub_input.c" "hub_jobs.c" "hub_stall.c"
                                "hub_pace.c"
                                "hub_pattern.c" "hub_pause.c" "hub_tdm.c" "tdm_pattern.c" "tdm_test.c" "hub_line.c"
                                "line_dac.c"
                           INCLUDE_DIRS "include"
                           LDFRAGMENTS "linker.lf"
                           REQUIRES router
                           PRIV_REQUIRES usb_audio dsp_util esp_driver_i2s esp_driver_pcnt esp_driver_i2c esp_driver_gpio
                                         esp_driver_uart esp_hw_support esp_mm esp_system esp_timer freertos log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
    # hubpattern24 (hub_pattern.c) calls p4-usb's 24-bit pattern checker as it is: usb_pattern.c is in usb_audio's
    # library, its header in usb_audio's own folder (not its public include folder).
    idf_component_get_property(usb_audio_dir usb_audio COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${usb_audio_dir}")
    if(CONFIG_AUDIO_HUB_TDMTEST)
        # The TDM bus test times every esp_cache_msync() call (tdm_test.c "msync" line; bench only).
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_cache_msync")
    endif()
else()
    # Host build (tests/host): the pure-C parts, the clock self-check arithmetic (clock_check.c,
    # test/test_clock_check.c), the USB input state machine (hub_input.c, test/test_hub_input.c) and the
    # presentation time's delays (hub_delay.c, test/test_hub_delay.c) and the USB feedback controller
    # (hub_fb.c, test/test_hub_fb.c); the feed blocks of the phone feeds (hub_feed.c, test/test_hub_feed.c,
    # which runs them with the router and show_profile as the audio task does, and measures the budget);
    # the stall watchdog (hub_stall.c, test/test_hub_stall.c); the per-job timers (hub_jobs.c, test/test_hub_jobs.c) and
    # their cycle-count cost line (hub_cost.c, test/test_hub_cost.c);
    # the TDM bus test's pattern and checker (tdm_pattern.c, test/test_tdm_pattern.c; variant tdmtest); the 24-bit
    # pattern check after the router (hub_pattern.c, test/test_hub_pattern.c; variant hubpattern24); the S31 TDM buses'
    # blocks (hub_tdm.c, test/test_hub_tdm.c; variant s31tdm) and their clock pause after an S31 restart (hub_pause.c,
    # test/test_hub_pause.c); the PCM5122 line out's register sequence, slot fill and delay (hub_line.c,
    # test/test_hub_line.c; variant dac5122); the audio task's lag behind its I2S pace (hub_pace.c, test/test_hub_pace.c).
    add_library(audio_hub STATIC clock_check.c hub_cost.c hub_delay.c hub_fb.c hub_feed.c hub_input.c hub_jobs.c hub_pattern.c hub_pause.c hub_stall.c
                                 hub_tdm.c tdm_pattern.c hub_line.c hub_pace.c)
    target_include_directories(audio_hub PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    # test/test_hub_sample_true.c runs the USB input chain with usb_audio's pure-C parts (gap fill, ring) and
    # usb_fb's slot count.
    target_link_libraries(audio_hub PUBLIC m router show_profile usb_audio usb_fb)
endif()
