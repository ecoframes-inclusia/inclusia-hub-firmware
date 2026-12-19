# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# Same name as the hub's component, so hub_ui's PRIV_REQUIRES resolve to it: the hub's real header, getters from the copy.
idf_component_register(SRCS "net_mcast_stub.c"
                       INCLUDE_DIRS "../../../fw-p4-hub/components/net_mcast/include"
                       REQUIRES hub_api show_profile esp_common
                       PRIV_REQUIRES panel_store)
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})
