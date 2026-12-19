# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# The test is hub_panel's, by source: hub_panel itself also needs the hub's whole control API.
set(hub_panel "../../fw-p4-hub/components/hub_panel")
idf_component_register(SRCS "main.c" "${hub_panel}/src/panel_wire.c" "${hub_panel}/src/panel_wire_esp.c"
                       INCLUDE_DIRS "${hub_panel}/include"
                       PRIV_REQUIRES board link_proto esp_driver_gpio esp_driver_uart esp_hw_support esp_system
                                     esp_timer esp_rom soc freertos log)
