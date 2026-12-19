# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "hub_ota.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES log)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
