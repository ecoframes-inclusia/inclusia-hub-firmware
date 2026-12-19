/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** Load configuration, bring up broadcast + audio + control link, then run the app loop forever. */
void tx_app_run(void);

#ifdef __cplusplus
}
#endif
