/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_hub - console_hub_t on the hub: every action through hub_ctl_do(), the profile library
 * through hub_ctl, and the status snapshot copied from hub_ctl, usb_audio, audio_hub, hub_link,
 * net_mcast and monitor_out. ESP-IDF only (the host tests use fakes of console_hub_t).
 */
#pragma once

#include "console_api.h"

/**
 * The live hub for console_api_answer() / console_api_answer_as(). Its functions keep no state:
 * several tasks may use it at the same time, each with its own console_snapshot_t.
 */
const console_hub_t *console_hub(void);
