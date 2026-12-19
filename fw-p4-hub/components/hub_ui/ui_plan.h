/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_plan - the film audio plan's texts (ADR-0025, ADR-0023; docs/ui.md "The film audio plan"): the plan
 * line ("6 phone streams - 96 kbit/s (by stream count); 4 by the hub, 2 by the laptop."), the plan's warning,
 * the profile's plan keys, and each phone stream's source and health ("laptop", "quiet: missing"), with a
 * level for each. Pure C without LVGL: ui_model.c publishes the results as the plan.* fields and the
 * streams' source fields; test/test_ui_plan.c checks that the English line is hub_api_plan_text()'s exactly.
 * Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hub_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Levels: ui_level_t's numbers (ui_model.c checks). */
typedef enum { UI_PLAN_NEUTRAL = 0, UI_PLAN_OK, UI_PLAN_WARN, UI_PLAN_ERROR } ui_plan_level_t;

#define UI_PLAN_TEXT_LEN 224 /* the plan line in any pack */
#define UI_PLAN_SRC_LEN  64  /* a stream's source and health */

/** The plan line in the screen's language: in English hub_api_plan_text()'s words exactly. Returns buf. */
const char *ui_plan_text(const hub_api_plan_t *plan, char *buf, size_t len);

/** The plan's level: ERROR while the hub overloads (laptop->hub_overload), WARN while a stream is quiet,
 *  NEUTRAL without phone streams, else OK. */
ui_plan_level_t ui_plan_level(const hub_api_plan_t *plan, const hub_api_laptop_t *laptop);

/**
 * The plan's warning, or "" when all is well: the hub overloads (its encoder misses its deadline and nothing
 * could go to the laptop); the laptop is heard but its streams cannot be placed; streams are quiet (no
 * laptop frames), `quiet_names` naming them ("Cinema FR, Cinema DE"; "" = not named). Returns buf.
 */
const char *ui_plan_note(const hub_api_plan_t *plan, const hub_api_laptop_t *laptop, const char *quiet_names,
                         char *buf, size_t len);

/** The profile's plan keys ([multicast] hub_encode_max and quality, show-profile.md "The film audio plan"):
 *  "Phone streams: hub encodes up to 8 · quality auto (by stream count)". hub_encode_max 0 = the build's; quality_kbps 0 =
 *  auto. Returns buf. */
const char *ui_plan_setting(unsigned hub_encode_max, unsigned quality_kbps, char *buf, size_t len);

/** A stream's health in a word: "waiting", "late", "missing", "not placed", "overload"; "" for ok. */
const char *ui_plan_health_text(unsigned health);

/** A stream's source and health in a few words: "hub", "laptop", "laptop: late", "quiet: missing",
 *  "hub: overload"; "" for a stream not sent (source off). Returns buf. */
const char *ui_plan_source_text(const hub_api_stream_src_t *src, char *buf, size_t len);

/** Its level: NEUTRAL not sent, OK sent and well, WARN late, waiting or quiet, ERROR the hub overloads. */
ui_plan_level_t ui_plan_source_level(const hub_api_stream_src_t *src);

#ifdef __cplusplus
}
#endif
