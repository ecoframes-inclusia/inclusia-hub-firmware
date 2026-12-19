# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "hub_link.c"
                       INCLUDE_DIRS "include"
                       REQUIRES link_proto show_profile esp_driver_uart
                       PRIV_REQUIRES audio_hub hub_link_sm link_uart esp_app_format esp_timer freertos log)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
