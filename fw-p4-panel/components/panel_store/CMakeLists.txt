# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "panel_store.c"
                       INCLUDE_DIRS "include"
                       REQUIRES panel_model esp_common
                       PRIV_REQUIRES esp_timer freertos heap)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
