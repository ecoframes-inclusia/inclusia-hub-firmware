/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The encoder kit's Opus capacity bench (variant enccap; enccap.c).
 */
#pragma once

#include "esp_err.h"

/* Leaves the link pins as inputs, starts the encoder tasks and the console, and sweeps at once. */
esp_err_t enccap_start(void);
