# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# fw-p4-panelwire - the bench test of the panel's wires (ADR-0041, plan tests T1 and T2), for the hub kit and the third
# kit alike. Standalone and small: no audio, no PSRAM, no network. The test itself is hub_panel's panel_wire.
cmake_minimum_required(VERSION 3.22)

get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(EXTRA_COMPONENT_DIRS "${repo}/common/components/link_proto" "${repo}/fw-p4-hub/components/board")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

project(fw_p4_panelwire)
