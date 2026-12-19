# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# panel_link - the panel's end of its UART to the hub (ADR-0041). panel_link_core is pure and also built for the host tests
# (tests/host and fw-p4-panel/preview); panel_link.c gives it link_uart, a task and the store.
set(pure_srcs "src/panel_link_core.c")

if(ESP_PLATFORM)
    # panel_link.c needs CONFIG_PANEL_LINK_* (Kconfig, only with CONFIG_PANEL_LINK): the demo image leaves it out.
    set(idf_srcs ${pure_srcs})
    if(CONFIG_PANEL_LINK)
        list(APPEND idf_srcs "panel_link.c")
    endif()
    idf_component_register(SRCS ${idf_srcs}
                           INCLUDE_DIRS "include"
                           REQUIRES link_proto panel_model esp_common
                           PRIV_REQUIRES link_uart panel_store esp_app_format esp_timer freertos heap log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build: the core alone. The tests run it against recorded frames and answers, and against hub_panel_core (the
    # hub's side, fw-p4-hub/components/hub_panel) when the build has that target (PANEL_LINK_WITH_HUB_PANEL).
    add_library(panel_link STATIC ${pure_srcs})
    target_include_directories(panel_link PUBLIC include)
    target_link_libraries(panel_link PUBLIC link_proto)
    target_compile_definitions(panel_link PUBLIC
        PANEL_LINK_ANSWERS="${CMAKE_CURRENT_LIST_DIR}/../panel_model/test/answers")
    if(TARGET hub_panel)
        target_link_libraries(panel_link PUBLIC hub_panel)
        target_compile_definitions(panel_link PUBLIC PANEL_LINK_WITH_HUB_PANEL=1)
    endif()
endif()
