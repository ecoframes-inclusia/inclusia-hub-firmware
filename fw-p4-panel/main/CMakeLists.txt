# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "panel_main.c"
                       PRIV_REQUIRES hub_ui panel_ops panel_store panel_demo panel_link esp_driver_gpio esp_timer freertos log)

# The demo mode's recorded answers (panel_model's test files), only in that image.
if(CONFIG_PANEL_DEMO)
    set(answers "../components/panel_model/test/answers")
    target_add_binary_data(${COMPONENT_LIB} "${answers}/show_status.json" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${answers}/faults_status.json" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${answers}/show_info.json" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${answers}/show_listeners.json" TEXT)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
