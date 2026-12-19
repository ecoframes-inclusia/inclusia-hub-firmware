/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_actions - what the operator can do on the touchscreen, and when (docs/ui.md, "Themes").
 *
 * Every theme wires its controls with ui_connect(); the rules live here, so no theme can break
 * them: the gesture (tap, or the 2 s hold for STOP and "leave show mode"), the show-mode lock
 * (p.37: only viewing, STOP and "leave show mode" remain) and the value a switch, dropdown or
 * slider shows (the model's, so it survives a theme switch). Actions reach the hub only through
 * hub_ui_ops_t. Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_ui.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_ACT_START,        /* tap: on air (not in show mode) */
    UI_ACT_STOP,         /* hold 2 s: stop broadcasting (also in show mode) */
    UI_ACT_SHOW_ENTER,   /* tap: enter show mode */
    UI_ACT_SHOW_LEAVE,   /* hold 2 s: leave show mode (only in show mode) */
    UI_ACT_RELOAD,       /* tap: reload the profile from microSD; UI_RELOAD_TEXT. In show mode the hub takes it
                            only when it changes names, languages and program info between films (U16) */
    UI_ACT_ROUTING_TEST, /* switch, checkbox or checkable button: identification beeps (not in show mode) */
    UI_ACT_MONITOR,      /* dropdown, roller or button matrix: 0 = off, n = USB ch n (not in show mode); while
                            a broadcast plays (UI_ACT_MONITOR_BC) a button matrix shows no button checked */
    UI_ACT_BRIGHTNESS,   /* slider: backlight 5..100 % (always); UI_BRIGHTNESS */
    UI_ACT_THEME,        /* dropdown, roller or button matrix: theme index (not in show mode); UI_THEME */
    /* Channel router (router-mix, ADR-0009). Not in show mode, and not while the hub cannot change
     * routes (hub_ui_ops_t.set_route NULL): the widgets are greyed out then. */
    UI_ACT_ROUTE_PICK,   /* tap, ui_connect_index(obj, a, broadcast): open its source picker (ui_route.h) */
    UI_ACT_ROUTE,        /* the picker's CHANGE: value = ui_route_value(broadcast, ch, ch2); the suggested
                            route of a routing-check finding goes through hub_ui_ops_t.apply_suggestion */
    UI_ACT_ROUTE_DISMISS, /* the picker's DISMISS: value = broadcast; hides its routing-check finding */
    UI_ACT_ROUTE_RESET,  /* the "profile routes" prompt: every broadcast back to the profile's route */
    /* Local listening to a broadcast (ADR-0009 point 4): not in show mode, and not while the hub cannot
     * play one (hub_ui_ops_t.monitor_select_broadcast NULL). */
    UI_ACT_MONITOR_BC,   /* tap, ui_connect_index(obj, a, broadcast): hear it as its listeners do; replaces a
                            USB channel; UI_MONITOR = UI_MONITOR_BROADCAST + broadcast, UI_BC_LISTEN */
    UI_ACT_MONITOR_VOLUME, /* slider 0..100 %, when the finger lifts: the speaker volume of local listening (also in
                              show mode, like the brightness; not without hub_ui_ops_t.monitor_set_volume) */
    /* The hub confirmation (ADR-0006): the answer to the request another front end left waiting
     * (UI_PENDING_ID; the dialog of ui_confirm.h). A tap, in every state, show mode included; not
     * without hub_ui_ops_t.get_pending and answer_pending. */
    UI_ACT_PENDING_CONFIRM, /* tap: carry it out, as if asked here */
    UI_ACT_PENDING_DECLINE, /* tap: refuse it; nothing changes */
    UI_ACTS
} ui_action_t;

void ui_actions_init(const hub_ui_ops_t *ops);

/**
 * Wire `obj` to action `a`: the event that triggers it, the disabled state in the modes where the
 * action is not allowed and, for value actions, the widget's value (checked state, selected
 * option or slider value) kept equal to the model. Set a dropdown's options and a slider's range
 * before calling this.
 */
void ui_connect(lv_obj_t *obj, ui_action_t a);

/** ui_connect() for an action about one of several items (UI_ACT_ROUTE_PICK, UI_ACT_MONITOR_BC: the
 * broadcast). */
void ui_connect_index(lv_obj_t *obj, ui_action_t a, int index);

/**
 * Run an action directly (value: on/off, option index, percent, broadcast or ui_route_value();
 * ignored by the buttons). False if it is not allowed now or the hub refused it.
 */
bool ui_action(ui_action_t a, int32_t value);

/** The hub offers what `a` needs (e.g. the channel router needs hub_ui_ops_t.set_route). */
bool ui_action_available(ui_action_t a);

/** The language changed (ui_lang.h): the last reload's line again, in the new language. */
void ui_actions_relabel(void);

/** The first widget under `root` wired to `a` by ui_connect(), or NULL (the preview's self-test). */
lv_obj_t *ui_actions_find(lv_obj_t *root, ui_action_t a);

/** The widget under `root` wired to `a` for item `index` by ui_connect_index(), or NULL. */
lv_obj_t *ui_actions_find_index(lv_obj_t *root, ui_action_t a, int index);

#ifdef __cplusplus
}
#endif
