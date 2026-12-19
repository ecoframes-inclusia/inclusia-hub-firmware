# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# fw-p4-panel - the third ESP32-P4: the touchscreen on its own board (ADR-0024, ADR-0041, docs/panel.md). The hub's hub_ui,
# unchanged, on a local copy of the hub's state that travels over a UART; no audio, no network, no radio on this board.
# Today: the demo mode (variant demo: recorded answers, no link). The link comes after contract/link-panel-family.
cmake_minimum_required(VERSION 3.22)

# hub_ui is the hub's own folder (not a fork); its PRIV_REQUIRES (audio_hub, usb_audio, hub_link, net_mcast) resolve to
# this project's stub components, the hub's real headers with getters from the copy.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common/components"
                         "${CMAKE_CURRENT_LIST_DIR}/../fw-p4-hub/components/hub_ui")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

# As the other P4 projects: the rev_lt_v3 variant has its own lock file; dependencies.lock stays the default build's.
if(SDKCONFIG_DEFAULTS MATCHES "rev_lt_v3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.rev_lt_v3")
endif()

project(fw_p4_panel)
