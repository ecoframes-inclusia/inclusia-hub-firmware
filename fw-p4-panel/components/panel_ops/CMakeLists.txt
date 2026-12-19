# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "panel_ops.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_ui panel_model
                       PRIV_REQUIRES panel_store)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
