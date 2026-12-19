/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_console - operator control from a laptop over a USB cable (docs/hubctl.md): the P4's USB
 * Serial/JTAG port (the kit's "USB1.1 Type-C", H2) carries the requests of docs/control-api.md, one
 * per line, and the hub answers each with one JSON line {"status", "body"}; every action goes through
 * hub_ctl. tools/hubctl is the laptop's side (CLI, and `hubctl serve` for the operator app).
 * CONFIG_HUB_CONSOLE_ENABLE, off by default until the bench has run it. Part hubctl.
 * Decision U4 / ADR 0006 (accepted): the cable comes first, LAN control (hub_web) later.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start hook, called once by hub_app from the main task (core 0) after hub_ctl, the audio path,
 * the network core, multicast and the UI, and before hub_web. Returns quickly: it allocates the
 * buffers (PSRAM) and creates the console task on core 1 at low priority, below every audio task;
 * that task installs the USB Serial/JTAG driver (its interrupt follows the installing core).
 * ESP_OK when disabled; ESP_ERR_INVALID_STATE when the log console also uses the port;
 * ESP_ERR_NO_MEM. An error is logged by hub_app and the hub runs on without it.
 */
esp_err_t hub_console_start(void);

#ifdef __cplusplus
}
#endif
