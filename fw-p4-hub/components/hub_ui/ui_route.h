/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_route - the channel router's source picker (router-mix, ADR-0009), shared by the themes.
 *
 * A theme's channel-router page lists the broadcasts. It wires each row with
 * ui_connect_index(row, UI_ACT_ROUTE_PICK, i) and registers the container the picker covers with
 * ui_route_host(). A tap on a row opens the picker over that container: the choices (off, USB 1..n,
 * the stereo pairs mixed to mono), CANCEL and CHANGE. While the broadcast is on air, CHANGE asks
 * for a confirmation first. The change itself is ui_action(UI_ACT_ROUTE), so the show-mode lock is
 * ui_actions'; the picker also closes when show mode starts.
 *
 * A routing-check finding (hub_ui_ops_t.get_finding) shows at the top of the picker, with its
 * suggested route already chosen (Apply = CHANGE, on air with the same confirmation) and a
 * DISMISS button. Index UI_NB opens the prompt "back to the profile's routes" instead. Private to
 * hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The picker's parts in the theme's look. */
typedef struct {
    /* a button: text in (or on) `color`, size in pixels; its label is child 0 */
    lv_obj_t *(*button)(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h);
    /* style a button matrix as a row of the theme's buttons, one checked (size included) */
    void (*segments)(lv_obj_t *m, int32_t h);
    uint32_t quiet; /* CANCEL, BACK */
    uint32_t go;    /* CHANGE */
    uint32_t warn;  /* CHANGE ON AIR */
} ui_route_style_t;

/** `box` (a page's container, deleted with the page) hosts the picker, which covers it. */
void ui_route_host(lv_obj_t *box, const ui_route_style_t *style);

/** Open the picker of broadcast `index` over the host (what UI_ACT_ROUTE_PICK does); UI_NB = the
 * "back to the profile's routes" prompt. */
void ui_route_pick(int index);

/** The theme's channel router page (a ui_theme page index); -1 = none (ui_theme_build() clears it). */
void ui_route_set_page(int page);

/**
 * From elsewhere, e.g. a broadcast's ROUTE notice: show the channel router page and open broadcast
 * `index`'s picker there when it is allowed now (in show mode: the page only). Deferred to the next
 * timer run, so the tapped widget may be deleted by the page change.
 */
void ui_route_show(int index);

/** Close the picker without a change. */
void ui_route_picker_close(void);

/* The choices of a USB build with `channels` channels: 0 = off, 1..n = USB 1..n, then the pairs
 * 1+2, 3+4, ... mixed to mono. */
int ui_route_choice_count(int channels);
void ui_route_choice(int choice, int channels, int *ch, int *ch2);
int ui_route_choice_of(int ch, int ch2, int channels); /* -1: a mix that is not a stereo pair */

/* UI_ACT_ROUTE's value: broadcast index and channels in one int. */
int32_t ui_route_value(int index, int ch, int ch2);
void ui_route_unpack(int32_t v, int *index, int *ch, int *ch2);

/* The open picker's parts for the preview's self-test: the choices (a button matrix) and the
 * button that goes on (CHANGE; on air CHANGE, then CHANGE ON AIR). NULL while closed. */
lv_obj_t *ui_route_picker_choices(void);
lv_obj_t *ui_route_picker_next(void);
lv_obj_t *ui_route_picker_dismiss(void); /* DISMISS, when the picker shows a finding */

/*
 * Local listening's button rows (UI_ACT_MONITOR, button index = UI_MONITOR): Off, then USB 1..4, or
 * USB 1..8 with each channel named as one half of the stereo pair the laptop sends on the 8-channel
 * card ("USB 3" over "L of 3+4"; a theme sets a smaller font for those two lines). In the screen's
 * language; one map at a time (the button matrix keeps the pointer: a page builds one row).
 */
const char *const *ui_listen_map(int channels);

#ifdef __cplusplus
}
#endif
