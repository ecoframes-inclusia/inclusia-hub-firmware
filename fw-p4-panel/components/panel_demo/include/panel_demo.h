/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_demo - the panel with no hub (CONFIG_PANEL_DEMO): recorded answers instead of the link, so every page shows on a
 * kit before any wire exists (plan step 7). The meters, the counters and the film move on their own; an operator's action
 * is logged and takes effect on the local copy, so touch can be tried on every page. All numbers are invented.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *status, *faults_status, *info, *listeners; /* the answers; faults_status may be NULL */
    size_t status_len, faults_status_len, info_len, listeners_len;
    uint32_t rotate_s; /* > 0 and faults_status: change between the two every so many seconds */
} panel_demo_answers_t;

/** Take the answers into the store. false if one does not parse: the pages then stay empty (logged). */
bool panel_demo_load(const panel_demo_answers_t *answers);

/** One step: meters at about 10 Hz. Only the writer's task calls it. */
void panel_demo_tick(void);

/** The sender for panel_ops_get(): logs the action's request line and carries it out on the local copy. */
bool panel_demo_send(const panel_action_t *act, bool wait, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif
