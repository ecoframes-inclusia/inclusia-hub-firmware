/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** Load the screening profile, start USB audio, the I2S buses and the S31 links; supervise forever. */
void hub_app_run(void);

#ifdef __cplusplus
}
#endif
