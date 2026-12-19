# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# fw-p4-enc — the second ESP32-P4: the phone-stream encoder (ADR-0032 P4 B, contract docs/p4-enc.md).
# Today: the SPI wire test (slave; the wiremaster variant is the master for the hub kit) and the Opus capacity
# bench (variant enccap).
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

# The rev_lt_v3 variant resolves different component versions (esp_audio_codec ~2.5 for P4 < v3.0),
# so it gets its own lock file; dependencies.lock stays the default build's (as fw-p4-hub).
if(SDKCONFIG_DEFAULTS MATCHES "rev_lt_v3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.rev_lt_v3")
endif()

project(fw_p4_enc)
