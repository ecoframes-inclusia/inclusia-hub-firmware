# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# Themes: every themes/<id>/*.c is built in (docs/ui.md, "Themes"). CONFIGURE_DEPENDS globs again at
# build time, so a new theme folder needs no reconfigure; ESP-IDF's requirements scan runs this file
# in script mode, where that option is not allowed (and the sources do not matter).
if(NOT ESP_PLATFORM)
    # Host build (tests/host): only the pure part, ui_np.c (the now-playing strip's texts,
    # test/test_ui_np.c), the language packs (ui_lang.c, test/test_ui_lang.c), the film audio plan's
    # texts (ui_plan.c, test/test_ui_plan.c) and the measurements' arithmetic (ui_perf_calc.c, test/test_ui_perf.c),
    # with hub_api (common/components, added to tests/host before this).
    add_library(hub_ui STATIC ui_np.c ui_lang.c ui_lang_data.c ui_plan.c ui_perf_calc.c
                              ui_versions.c ui_meter.c ui_fit.c ui_verdict.c)
    target_include_directories(hub_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(hub_ui PUBLIC hub_api show_profile)
    return()
endif()
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB theme_srcs "${CMAKE_CURRENT_LIST_DIR}/themes/*/*.c")
else()
    file(GLOB theme_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/themes/*/*.c")
endif()
idf_component_register(SRCS "hub_ui.c" "ui_display.c" "ui_screens.c" "ui_model.c" "ui_actions.c" "ui_route.c"
                            "ui_confirm.c" "ui_theme.c" "ui_np.c" "ui_lang.c" "ui_lang_data.c" "ui_plan.c"
                            "ui_kit.c" "ui_fonts.c" "ui_perf.c" "ui_perf_calc.c" "ui_versions.c" "ui_meter.c"
                            "ui_fit.c" "ui_verdict.c" "ui_ov.c" ${theme_srcs}
                            "fonts/ui_font_intl_20.c" "fonts/ui_font_intl_28.c" "fonts/ui_font_intl_40.c"
                            "fonts/ui_font_hifi_20.c" "fonts/ui_font_hifi_28.c" "fonts/ui_font_hifi_40.c"
                            "fonts/ui_font_inc_12.c" "fonts/ui_font_inc_13.c" "fonts/ui_font_inc_14.c"
                            "fonts/ui_font_inc_16.c" "fonts/ui_font_inc_20.c" "fonts/ui_font_inc_32.c" "fonts/ui_font_inc_huge_96.c" "fonts/ui_font_inc_num_17.c"
                            "fonts/ui_font_inc_icons_14.c" "fonts/ui_font_inc_icons_16.c" "fonts/ui_font_inc_icons_22.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "."
                       LDFRAGMENTS "linker.lf"
                       REQUIRES show_profile hub_api
                       PRIV_REQUIRES audio_hub usb_audio hub_link net_mcast esp_app_format
                                     esp_lcd esp_driver_i2c esp_hw_support esp_mm esp_timer freertos hal log)
# esp_lvgl_port, lvgl and the panel/touch drivers come from idf_component.yml.
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
