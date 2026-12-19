# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# fw-p4-hub — ESP32-P4 USB sound card, router, I2S master for two S31 transmitters, control, UI.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

# The rev_lt_v3 variant resolves different component versions (esp_audio_codec ~2.5 for P4 < v3.0),
# so it gets its own lock file; dependencies.lock stays the default build's.
if(SDKCONFIG_DEFAULTS MATCHES "rev_lt_v3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.rev_lt_v3")
endif()

project(fw_p4_hub)
