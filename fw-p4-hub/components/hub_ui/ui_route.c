/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_route - the channel router's source picker (ui_route.h).
 */
#include "ui_route.h"

#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "ui_actions.h"
#include "ui_kit.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_theme.h"

#define MAX_CH  16 /* the 16-channel card (ADR-0020) */
#define CHOICES (1 + MAX_CH + MAX_CH / 2)
#define ROW_CH  8  /* USB channels in one row of choices: 9..16 get a row of their own */
#define ROW_H   76 /* one row of choices */
#define BUTTON_H 72

static struct {
    lv_obj_t *box;
    const ui_route_style_t *style;
} s_host;

static int s_page = -1; /* the theme's channel router page */

/* The open picker. Built only while open: it covers the page and costs the LVGL heap. */
static struct {
    lv_obj_t *panel, *choices, *note, *warn, *ask, *finding;
    lv_obj_t *cancel, *dismiss, *next, *back, *confirm; /* step 1: CANCEL (DISMISS) CHANGE;
                                                          on air, step 2: BACK CHANGE ON AIR */
    bool reset; /* the "back to the profile's routes" prompt: BACK and next only */
    int index, channels;
    int now;    /* the choice of the route it plays now, -1 if none */
    int choice; /* the choice made, -1 if none */
    bool asking;
    char labels[CHOICES][24];
    const char *map[CHOICES + 3];
} p;

/* ------------------------------------------------------------------------- */
/* Choices and values                                                         */
/* ------------------------------------------------------------------------- */

int ui_route_choice_count(int channels)
{
    return 1 + channels + channels / 2;
}

void ui_route_choice(int choice, int channels, int *ch, int *ch2)
{
    *ch = -1;
    *ch2 = -1;
    if (choice >= 1 && choice <= channels) {
        *ch = choice - 1;
    } else if (choice > channels && choice < ui_route_choice_count(channels)) {
        int pair = choice - channels - 1;
        *ch = 2 * pair;
        *ch2 = 2 * pair + 1;
    }
}

int ui_route_choice_of(int ch, int ch2, int channels)
{
    if (ch < 0) {
        return 0;
    }
    if (ch2 < 0) {
        return ch < channels ? 1 + ch : -1;
    }
    int lo = ch < ch2 ? ch : ch2, hi = ch < ch2 ? ch2 : ch;
    return lo % 2 == 0 && hi == lo + 1 && hi < channels ? 1 + channels + lo / 2 : -1;
}

int32_t ui_route_value(int index, int ch, int ch2)
{
    return (int32_t)((uint32_t)(index & 0xFF) | (uint32_t)((ch + 1) & 0xFF) << 8 | (uint32_t)((ch2 + 1) & 0xFF) << 16);
}

void ui_route_unpack(int32_t v, int *index, int *ch, int *ch2)
{
    *index = (int)(v & 0xFF);
    *ch = (int)((v >> 8) & 0xFF) - 1;
    *ch2 = (int)((v >> 16) & 0xFF) - 1;
}

/* ------------------------------------------------------------------------- */
/* The picker                                                                 */
/* ------------------------------------------------------------------------- */

/* On air (or about to be): a change is heard at once, so it is confirmed first. */
static bool on_air(int index)
{
    if (index < 0 || index >= UI_NB) {
        return false;
    }
    int32_t air = ui_get_int(UI_BC_AIR, index);
    return air != UI_AIR_DISABLED && air != UI_AIR_NO_BOARD && air != UI_AIR_OFF;
}

const char *const *ui_listen_map(int channels)
{
    static char labels[MAX_CH][32];
    static const char *map[MAX_CH + 3];
    int n = channels >= 2 && channels <= MAX_CH ? channels : 4, m = 0;
    bool eight = n == 8; /* the 8-channel card sends stereo pairs: each channel is half of one */
    map[m++] = TR(LISTEN_OFF);
    for (int c = 1; c <= n; c++) {
        if (c == ROW_CH + 1) {
            map[m++] = "\n"; /* USB 9..16: a second row */
        }
        if (eight) { /* "USB 3" over "L of 3+4" */
            int lo = c % 2 ? c : c - 1;
            snprintf(labels[c - 1], sizeof labels[c - 1], TR(LISTEN_HALF), c, c % 2 ? TR(COMMON_SIDE_L) : TR(COMMON_SIDE_R),
                     lo, lo + 1);
        } else {
            snprintf(labels[c - 1], sizeof labels[c - 1], TR(LISTEN_USB), c);
        }
        map[m++] = labels[c - 1];
    }
    map[m] = "";
    return map;
}

static void set_hidden(lv_obj_t *o, bool hidden)
{
    if (o) {
        lv_obj_set_hidden(o, hidden);
    }
}

static void update_step(void)
{
    if (p.reset) {
        return;
    }
    bool air = on_air(p.index);
    set_hidden(p.choices, p.asking);
    set_hidden(p.note, p.asking || p.finding != NULL); /* the finding says more, and room is short */
    set_hidden(p.finding, p.asking);
    set_hidden(p.warn, p.asking || !air);
    set_hidden(p.ask, !p.asking);
    set_hidden(p.cancel, p.asking);
    set_hidden(p.dismiss, p.asking);
    set_hidden(p.next, p.asking);
    set_hidden(p.back, !p.asking);
    set_hidden(p.confirm, !p.asking);
    lv_obj_set_state(p.next, LV_STATE_DISABLED, p.choice < 0 || p.choice == p.now);
    if (p.asking) { /* the same sentence as op-app's dialog: "Cinema EL will carry USB 3+4 (mono mix)." */
        int ch, ch2;
        char what[SHOW_BCAST_NAME_MAX + 96], route[48];
        ui_route_choice(p.choice, p.channels, &ch, &ch2);
        /* hub_api_route_confirm_text()'s sentence, in the screen's language */
        const char *name = ui_get_str(UI_BC_NAME, p.index);
        if (ch < 0) {
            snprintf(what, sizeof what, TR(ROUTE_SILENT), name);
        } else {
            if (ch2 >= 0) {
                snprintf(route, sizeof route, TR(ROUTE_CARRY_PAIR), (ch < ch2 ? ch : ch2) + 1, (ch < ch2 ? ch2 : ch) + 1);
            } else {
                snprintf(route, sizeof route, TR(ROUTE_SINGLE), ch + 1);
            }
            snprintf(what, sizeof what, TR(ROUTE_CARRY), name, route);
        }
        lv_label_set_text_fmt(p.ask, TR(ROUTE_ASK), what);
    }
}

void ui_route_picker_close(void)
{
    lv_obj_t *old = p.panel;
    memset(&p, 0, sizeof p);
    if (old) {
        lv_obj_delete_async(old); /* may be called from one of its own buttons */
    }
}

static void panel_deleted(lv_event_t *e)
{
    if (p.panel == lv_event_get_current_target_obj(e)) {
        memset(&p, 0, sizeof p); /* the page went away with the picker on it */
    }
}

static void host_deleted(lv_event_t *e)
{
    if (s_host.box == lv_event_get_current_target_obj(e)) {
        memset(&s_host, 0, sizeof s_host);
    }
}

/* Show mode starts: the picker goes, like every other setting. */
static void show_observer(lv_observer_t *o, lv_subject_t *s)
{
    if (lv_subject_get_int(s) != 0 && p.panel == lv_observer_get_target_obj(o)) {
        ui_route_picker_close();
    }
}

static void on_choice(lv_event_t *e)
{
    uint32_t b = lv_buttonmatrix_get_selected_button(p.choices);
    p.choice = b < (uint32_t)ui_route_choice_count(p.channels) ? (int)b : -1;
    update_step();
}

static void commit(void)
{
    int ch, ch2;
    ui_route_choice(p.choice, p.channels, &ch, &ch2);
    if (p.reset ? ui_action(UI_ACT_ROUTE_RESET, 0) : ui_action(UI_ACT_ROUTE, ui_route_value(p.index, ch, ch2))) {
        ui_route_picker_close();
        return;
    }
    if (p.reset) {
        lv_label_set_text(p.ask, TR(ROUTE_REFUSED_RESET));
        return;
    }
    lv_label_set_text(p.note, TR(ROUTE_REFUSED));
    lv_obj_set_style_text_color(p.note, lv_color_hex(ui_kit_tokens()->level_text[UI_LEVEL_ERROR]), 0);
    p.asking = false;
    update_step();
}

static void on_next(lv_event_t *e)
{
    if (p.reset) {
        commit();
        return;
    }
    if (p.choice < 0 || p.choice == p.now) {
        return;
    }
    if (on_air(p.index) && !p.asking) {
        p.asking = true; /* on air: ask first */
        update_step();
        return;
    }
    commit();
}

static void on_dismiss(lv_event_t *e)
{
    int index = p.index;
    ui_route_picker_close();
    ui_action(UI_ACT_ROUTE_DISMISS, index);
}

static void on_back(lv_event_t *e)
{
    if (p.asking) {
        p.asking = false;
        update_step();
    } else {
        ui_route_picker_close();
    }
}

static lv_obj_t *wrapped(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = ui_label(parent, font, color, text);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

void ui_route_host(lv_obj_t *box, const ui_route_style_t *style)
{
    s_host.box = box;
    s_host.style = style;
    lv_obj_add_event_cb(box, host_deleted, LV_EVENT_DELETE, NULL);
}

/* A panel over the whole page (it ignores the page's layout); taps do not reach the rows. */
static lv_obj_t *new_panel(void)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *panel = p.panel = lv_obj_create(s_host.box);
    lv_obj_remove_style_all(panel);
    lv_obj_set_floating(panel, true);
    lv_obj_set_size(panel, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(panel, lv_color_hex(tk->bg), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(panel, 14, 0);
    lv_obj_set_scrollable(panel, false);
    lv_obj_set_clickable(panel, true);
    lv_obj_add_event_cb(panel, panel_deleted, LV_EVENT_DELETE, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), show_observer, panel, NULL);
    return panel;
}

/* "Back to the profile's routes": what changes, then BACK and RESTORE (on air: RESTORE ON AIR). */
static void pick_reset(void)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    const ui_route_style_t *st = s_host.style;
    p.reset = true;
    p.index = -1;
    lv_obj_t *panel = new_panel();
    ui_label(panel, tk->font_l, tk->text, TR(ROUTE_RESET_TITLE));
    char list[4 * 112] = "";
    bool air = false;
    for (int i = 0; i < UI_NB; i++) {
        if (ui_get_int(UI_BC_ROUTE_CHANGED, i)) {
            size_t len = strlen(list);
            if (len) {
                snprintf(list + len, sizeof list - len, "\n");
                len = strlen(list);
            }
            snprintf(list + len, sizeof list - len, TR(ROUTE_RESET_LINE), ui_get_str(UI_BC_NAME, i),
                     ui_get_str(UI_BC_ROUTE, i), ui_get_str(UI_BC_ROUTE_PROFILE, i));
            air |= on_air(i);
        }
    }
    p.ask = wrapped(panel, tk->font_l, tk->text, list[0] ? list : TR(ROUTE_RESET_NONE));
    wrapped(panel, tk->font_m, tk->dim, TR(ROUTE_RESET_NOTE));
    if (air) {
        wrapped(panel, tk->font_m, tk->level_text[UI_LEVEL_WARN], TR(ROUTE_ON_AIR_WARN));
    }
    lv_obj_t *row = ui_box(panel, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(row, 24, 0);
    p.back = st->button(row, TR(ROUTE_BACK), st->quiet, 260, BUTTON_H);
    p.next = st->button(row, air ? TR(ROUTE_RESTORE_ON_AIR) : TR(ROUTE_RESTORE), air ? st->warn : st->go, 380, BUTTON_H);
    lv_obj_add_event_cb(p.back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(p.next, on_next, LV_EVENT_CLICKED, NULL);
}

void ui_route_pick(int index)
{
    if (s_host.box == NULL || index < 0 || index > UI_NB) {
        return;
    }
    ui_route_picker_close();
    if (index == UI_NB) {
        pick_reset();
        return;
    }
    const ui_tokens_t *tk = ui_kit_tokens();
    const ui_route_style_t *st = s_host.style;
    int n = (int)ui_get_int(UI_USB_CHANNELS, 0);
    p.index = index;
    p.channels = n >= 2 && n <= MAX_CH ? n : 4;
    p.now = p.choice = ui_route_choice_of((int)ui_get_int(UI_BC_ROUTE_CH, index),
                                          (int)ui_get_int(UI_BC_ROUTE_CH2, index), p.channels);
    bool finding = ui_get_int(UI_BC_FINDING, index) != 0;
    if (finding && ui_get_int(UI_BC_FINDING_SUG_CH, index) >= 0) { /* Apply: the suggestion, already chosen */
        int sug = ui_route_choice_of((int)ui_get_int(UI_BC_FINDING_SUG_CH, index),
                                     (int)ui_get_int(UI_BC_FINDING_SUG_CH2, index), p.channels);
        p.choice = sug >= 0 ? sug : p.choice;
    }

    lv_obj_t *panel = new_panel();
    lv_obj_t *title = ui_label(panel, tk->font_l, tk->text, "");
    lv_label_set_text_fmt(title, TR(ROUTE_PICKER_TITLE),
                          ui_get_str(UI_BC_NAME, index)[0] ? ui_get_str(UI_BC_NAME, index) : TR(COMMON_UNUSED));
    lv_obj_t *now = ui_label(panel, tk->font_m, tk->dim, "");
    lv_label_set_text_fmt(now, TR(ROUTE_NOW), ui_get_str(UI_BC_ROUTE_TEXT, index));
    if (finding) { /* the routing check's finding: why the picker suggests a route */
        p.finding = wrapped(panel, tk->font_m, tk->level_text[UI_LEVEL_WARN], ui_get_str(UI_BC_FINDING_TEXT, index));
    }

    /* off, USB 1..n; then the stereo pairs */
    int k = 0, m = 0;
    snprintf(p.labels[k], sizeof p.labels[k], "%s", TR(ROUTE_OFF));
    p.map[m++] = p.labels[k++];
    for (int c = 1; c <= p.channels; c++, k++) {
        if (c == ROW_CH + 1) {
            p.map[m++] = "\n"; /* USB 9..16: a row of their own */
        }
        snprintf(p.labels[k], sizeof p.labels[k], TR(ROUTE_SINGLE), c);
        p.map[m++] = p.labels[k];
    }
    p.map[m++] = "\n";
    for (int c = 1; c < p.channels; c += 2, k++) {
        snprintf(p.labels[k], sizeof p.labels[k], TR(ROUTE_PAIR_MONO), c, c + 1);
        p.map[m++] = p.labels[k];
    }
    p.map[m] = "";
    p.choices = lv_buttonmatrix_create(panel);
    lv_buttonmatrix_set_map(p.choices, p.map);
    int rows = p.channels > ROW_CH ? 3 : 2;
    st->segments(p.choices, rows * ROW_H + (rows - 1) * 14);
    lv_buttonmatrix_set_one_checked(p.choices, true);
    lv_buttonmatrix_set_button_ctrl_all(p.choices, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    if (p.choice >= 0) {
        lv_buttonmatrix_set_button_ctrl(p.choices, (uint32_t)p.choice, LV_BUTTONMATRIX_CTRL_CHECKED);
    }
    lv_obj_add_event_cb(p.choices, on_choice, LV_EVENT_VALUE_CHANGED, NULL);

    p.note = wrapped(panel, tk->font_m, tk->dim, TR(ROUTE_PAIR_NOTE));
    p.warn = wrapped(panel, tk->font_m, tk->level_text[UI_LEVEL_WARN], TR(ROUTE_ON_AIR_WARN));
    p.ask = wrapped(panel, tk->font_l, tk->text, "");

    lv_obj_t *row = ui_box(panel, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(row, 24, 0);
    p.cancel = st->button(row, TR(ROUTE_CANCEL), st->quiet, 260, BUTTON_H);
    if (finding && ui_action_available(UI_ACT_ROUTE_DISMISS)) {
        p.dismiss = st->button(row, TR(ROUTE_DISMISS), st->quiet, 260, BUTTON_H);
        lv_obj_add_event_cb(p.dismiss, on_dismiss, LV_EVENT_CLICKED, NULL);
    }
    p.next = st->button(row, TR(ROUTE_CHANGE), st->go, 320, BUTTON_H);
    p.back = st->button(row, TR(ROUTE_BACK), st->quiet, 260, BUTTON_H);
    p.confirm = st->button(row, TR(ROUTE_CHANGE_ON_AIR), st->warn, 380, BUTTON_H);
    lv_obj_add_event_cb(p.cancel, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(p.back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(p.next, on_next, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(p.confirm, on_next, LV_EVENT_CLICKED, NULL);
    update_step();
}

lv_obj_t *ui_route_picker_choices(void)
{
    return p.panel ? p.choices : NULL;
}

lv_obj_t *ui_route_picker_dismiss(void)
{
    return p.panel && !p.asking ? p.dismiss : NULL;
}

void ui_route_set_page(int page)
{
    s_page = page;
}

static void show_async(void *arg)
{
    int index = (int)(intptr_t)arg;
    if (s_page < 0) {
        return;
    }
    ui_theme_show_page(s_page);
    ui_action(UI_ACT_ROUTE_PICK, index); /* the picker only where the locks allow it */
}

void ui_route_show(int index)
{
    lv_async_call(show_async, (void *)(intptr_t)index);
}

lv_obj_t *ui_route_picker_next(void)
{
    return p.panel ? (p.asking ? p.confirm : p.next) : NULL;
}
