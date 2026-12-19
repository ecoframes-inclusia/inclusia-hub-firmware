# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# panel_model: JSON answers -> the structs hub_ui reads. Pure C. It needs only the hub's headers, so it takes their folders
# here and does not depend on the stub components, whose getters depend on it through panel_store.
set(srcs "panel_model.c" "panel_json.c")
set(hub "${CMAKE_CURRENT_LIST_DIR}/../../../fw-p4-hub/components")
set(hub_headers "${hub}/audio_hub/include" "${hub}/usb_audio/include" "${hub}/hub_link/include"
                "${hub}/net_mcast/include" "${hub}/hub_ui/include")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${srcs}
                           INCLUDE_DIRS "include" ${hub_headers}
                           REQUIRES hub_api show_profile router link_proto esp_common esp_driver_uart)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host, fw-p4-panel/preview): host/ has the two ESP-IDF headers the hub's headers include.
    add_library(panel_model STATIC ${srcs})
    target_include_directories(panel_model PUBLIC . include host ${hub_headers})
    target_link_libraries(panel_model PUBLIC hub_api show_profile router link_proto m)
    target_compile_definitions(panel_model PUBLIC PANEL_MODEL_ANSWERS="${CMAKE_CURRENT_LIST_DIR}/test/answers")
endif()
