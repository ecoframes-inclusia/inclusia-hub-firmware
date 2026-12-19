# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "mon_app.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES monitor mon_audio board link_uart link_proto
                                     esp_app_format app_update esp_system freertos log)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
