/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_web - the operator web API on the P4's Ethernet: the HTTP side of docs/control-api.md
 * (/api/v1, X-Hub-Client, the PIN and its lockout, no CORS, the event stream) and the operator app
 * (www/, contract "operator-web-bundle") from the same origin. CONFIG_HUB_WEB_ENABLE, on wherever
 * multicast is built in. Part p4-web; README.md in this folder.
 *
 * For the admins' phones (ADR-0013, accepted 2026-09-29): the admin app opens the operator app from
 * the hub on the same open Wi-Fi as the audience. Every action goes through hub_ctl, which decides
 * whether the LAN needs a PIN (its no-PIN setting of ADR-0013, else the PIN of ADR-0006) and journals
 * every action with the phone's address; the server runs at low priority on core 1. The laptop cable
 * (hub_console) keeps working beside it.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start hook, called once by hub_app from the main task (core 0) as the last start step: after
 * hub_ctl, the audio path, the network core (hub_net), multicast, the UI and hub_console.
 * Must return quickly and must not install drivers on this task: anything whose interrupt or worker
 * task follows the calling core is set up from the component's own core-1 task, and the server's own
 * tasks go on core 1 below every audio task. ESP_OK when disabled; an error is logged by hub_app and
 * the hub runs on without it.
 */
esp_err_t hub_web_start(void);

#ifdef __cplusplus
}
#endif
