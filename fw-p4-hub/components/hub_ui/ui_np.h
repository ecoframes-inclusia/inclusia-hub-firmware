/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_np - the now-playing strip's texts from status.now_playing (docs/ui.md "Now playing", ADR-0017;
 * docs/control-api.md "How to show it"). Pure C without LVGL, so it runs in the host tests
 * (test/test_ui_np.c); ui_model.c publishes the result as the np.* fields. Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ui_level_t's values (ui_model.h, which needs LVGL): ui_model.c checks that they agree. */
enum { UI_NP_NEUTRAL = 0, UI_NP_OK, UI_NP_WARN, UI_NP_ERROR };

#define UI_NP_TITLE_LEN 132 /* HUB_API_NP_TITLE_MAX bytes and the terminator, rounded up */
#define UI_NP_INFO_LEN  256

/** What the strip shows. Texts are "" when there is nothing to show. */
typedef struct {
    bool shown;        /* a report is held (fresh or stale): the strip is there; false: nothing at all */
    bool stale;        /* no report for more than 5 s: everything greyed, the info line says so */
    bool fast;         /* the position moves and the report is fresh: refresh often (the timecode's frames) */
    char state[48];    /* "PLAYING", "PAUSED", "BLACKOUT", "HOLDING PICTURE", "STOPPED", "ARMED", "ARMED · LATE" */
    int state_level;   /* OK playing, WARN paused / armed, ERROR blackout / late, NEUTRAL holding, stopped, stale */
    char title[UI_NP_TITLE_LEN]; /* the film's name; its id when the fonts cannot draw it; else the show's */
    int text_level;    /* OK fresh, NEUTRAL stale (greyed) */
    char info[UI_NP_INFO_LEN];   /* stale > alarm > two players > "Next: Salt at 21:00 · film 1 of 5 · <show>" */
    int info_level;    /* WARN for the stale note, the alarm and two players; NEUTRAL otherwise */
    char big[16];      /* the big number: "1:29:54" (remaining or countdown), "-:--:--" without one */
    char big_label[32];/* "LEFT", "STARTS IN", "LATE BY", "" */
    int big_level;     /* OK normal, WARN armed, ERROR late, NEUTRAL stale or nothing to count */
    char time[40];     /* "TC 00:02:05:10" with the frame rate, "elapsed 0:02:05" without; "" without a film */
    int progress;      /* 0..1000 of the end (out point, else duration) */
    bool progress_shown; /* a film with a known end */
} ui_np_text_t;

/** True when every character of the UTF-8 text has a glyph in the screen's fonts (ui_font_renders()). */
typedef bool (*ui_np_renders_fn)(const char *utf8);

/**
 * The strip for view `v` (hub_ui_ops_t.get_now_playing()'s, NULL or `have` false: no report held).
 * `renders` decides which texts the fonts can draw (NULL: all): a film's name in a script the fonts
 * lack (CJK, Arabic, ...) shows as its item id, a next film's as "Next film", a show's not at all.
 */
void ui_np_texts(const hub_api_np_view_t *v, bool have, ui_np_renders_fn renders, ui_np_text_t *out);

#ifdef __cplusplus
}
#endif
