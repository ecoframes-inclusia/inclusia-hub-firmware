/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_versions - the film's versions as the "inclusia" theme's columns (plan section 3.2, S2): one column per version, a
 * stereo pair as one version, and one per unused USB channel, in USB order. Plain data from the profile, no LVGL:
 * host-tested (test/test_ui_versions.c). Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_VERS_MAX 16 /* columns: the USB card's 16 channels */

typedef struct {
    bool used;       /* a version; false: a USB channel nothing plays (a dim "not used" column) */
    bool stereo;     /* its two channels kept apart: two bars. A mono mix of two channels is one bar */
    int8_t ch, ch2;  /* USB channels, 0-based; ch2 -1 without a second one */
    uint8_t role;    /* show_role_t */
    char board;      /* the Auracast board 'A' or 'B', 0 = not on Auracast */
    uint8_t slot;    /* its slot on that board, 0-based */
    int8_t bcast;    /* its profile broadcast, -1 = none */
    uint16_t streams; /* bit k: the hub's stream k + 1 carries it */
    char name[SHOW_BCAST_NAME_MAX];
    char lang[SHOW_LANG_MAX];
} ui_version_t;

typedef struct {
    uint8_t count;  /* columns in use */
    uint8_t versions; /* of them with a version */
    ui_version_t v[UI_VERS_MAX];
} ui_versions_t;

/** The columns of live profile `p` on a card of `usb_channels` channels. Two streams on the same route are one column. */
void ui_versions_build(const show_profile_t *p, int usb_channels, ui_versions_t *out);

/** The distinct version names (the Show Player's count of "languages"): among the versions whose bit is set in `on`
 *  (bit i = column i); pass 0xFFFF for every column. */
int ui_versions_languages(const ui_versions_t *vs, uint32_t on);

/** The column that plays USB channel `ch`, -1 = none. */
int ui_versions_of_channel(const ui_versions_t *vs, int ch);

#ifdef __cplusplus
}
#endif
