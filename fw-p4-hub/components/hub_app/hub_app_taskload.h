/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Bench-only task load log (CONFIG_HUB_TASK_LOAD, default n; never in a show build). */
#pragma once

/** Start the low-priority task that logs one "task load" line per core every 10 s. No-op unless
 *  CONFIG_HUB_TASK_LOAD. */
void hub_app_taskload_start(void);
