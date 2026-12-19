/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The encoder over the SPI link (fw-p4-enc's default image; docs/p4-enc.md section 11). */
#pragma once

#include "esp_err.h"

/** Start the link task, the two encoder workers and the reporter. Returns at once. */
esp_err_t encoder_start(void);
