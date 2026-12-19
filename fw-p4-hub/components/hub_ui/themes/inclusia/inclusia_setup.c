/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": SETUP (plan section 3.2): six sections on the left, the chosen one on the right, each built once and only
 * shown or hidden (R3). Every control goes through ui_connect(), so the show-mode locks and the 2 s holds are those of
 * ui_actions.c: in show mode everything but brightness, the volume, RELOAD and LEAVE SHOW MODE is greyed, as in the other themes.
 */
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_actions.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_perf.h"
#include "ui_route.h"
#include "ui_theme.h"

#define MENU_W     260
#define ITEM_H     58
#define ITEM_Y0    10
#define RIGHT_X    316
#define RIGHT_W    (INC_W - INC_MARGIN - RIGHT_X)

static struct {
    lv_obj_t *item[INC_SETUP_SECTIONS], *sel, *section[INC_SETUP_SECTIONS];
    lv_obj_t *show_sub, *show_state, *show_text;
} u;
static int s_section; /* the section on show: it survives a rebuild for another language */

/* ---- the sections ---- */

void inc_setup_section(int section)
{
    if (section < 0 || section >= INC_SETUP_SECTIONS || u.sel == NULL) {
        return;
    }
    if (section != s_section) {
        lv_obj_set_hidden(u.section[s_section], true);
        lv_obj_set_hidden(u.section[section], false);
        s_section = section;
    }
    lv_obj_set_y(u.sel, ITEM_Y0 + section * ITEM_H);
}

int inc_setup_section_now(void)
{
    return s_section;
}

/* As a tab: on the press (inclusia.c, tab_pressed). */
static void item_pressed(lv_event_t *e)
{
    inc_press_answered();
    ui_perf_tap_acted();
    inc_setup_section((int)(intptr_t)lv_event_get_user_data(e));
}

static lv_obj_t *section_box(lv_obj_t *page)
{
    lv_obj_t *o = lv_obj_create(page);
    lv_obj_remove_style_all(o);
    lv_obj_set_clickable(o, false);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_pos(o, RIGHT_X, 0);
    lv_obj_set_size(o, RIGHT_W, INC_PAGE_H);
    return o;
}

/* ---- show mode ---- */

static void show_observer(lv_observer_t *ob, lv_subject_t *subj)
{
    (void)ob;
    const bool show = lv_subject_get_int(subj) != 0;
    lv_label_set_text(u.show_state, show ? TR(OV_SE_SHOW_ON) : TR(OV_SE_SHOW_OFF));
    lv_obj_set_style_text_color(u.show_state, lv_color_hex(show ? INC_ERR : INC_OK), 0);
    lv_label_set_text(u.show_text, show ? TR(OV_SE_SHOW_ON_TEXT) : TR(OV_SE_SHOW_OFF_TEXT));
    lv_label_set_text(u.show_sub, show ? TR(OV_SE_SUB_SHOW_ON) : TR(OV_SE_SUB_SHOW_OFF));
}

static void build_show(lv_obj_t *o)
{
    inc_caps(o, TR(OV_SE_SHOW), 0, 12, RIGHT_W);
    u.show_state = inc_wrap(o, &ui_font_inc_big, INC_OK, 0, 34, RIGHT_W, 46);
    u.show_text = inc_wrap(o, &ui_font_inc_l, INC_DIM, 0, 84, RIGHT_W, 72);
    lv_obj_t *enter = inc_button(o, TR(COMMON_ENTER_SHOW), INC_WARN, 240, 64);
    lv_obj_set_pos(enter, 0, 164);
    ui_connect(enter, UI_ACT_SHOW_ENTER);
    lv_obj_t *leave = inc_button(o, TR(COMMON_LEAVE_SHOW_HOLD), INC_ERR, 240, 64);
    lv_obj_set_pos(leave, 252, 164);
    ui_connect(leave, UI_ACT_SHOW_LEAVE);
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), show_observer, u.show_state, NULL);
}

/* ---- sound checks ---- */

static void routing_label(lv_observer_t *ob, lv_subject_t *subj)
{
    lv_label_set_text(lv_observer_get_target_obj(ob), lv_subject_get_int(subj) ? TR(COMMON_ROUTING_ON) : TR(HIFI_ROUTING_START));
}

static void listen_state(lv_observer_t *ob, lv_subject_t *subj)
{
    lv_obj_set_state(lv_observer_get_target_obj(ob), LV_STATE_CHECKED, lv_subject_get_int(subj) != 0);
}

static void build_checks(lv_obj_t *o)
{
    inc_caps(o, TR(OV_SE_ROUTING), 0, 12, RIGHT_W);
    lv_obj_t *t = inc_wrap(o, &ui_font_inc_m, INC_TEXT, 0, 32, RIGHT_W, 40);
    lv_label_set_text(t, TR(HIFI_ROUTING_TEXT));
    t = inc_wrap(o, &ui_font_inc_s, INC_DIM, 0, 74, RIGHT_W, 20);
    lv_label_set_text(t, TR(HIFI_ROUTING_NOTE));
    lv_obj_t *b = inc_button(o, "", INC_WARN, 340, 54);
    lv_obj_set_pos(b, 0, 100);
    lv_obj_set_checkable(b, true);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTING_TEST, 0), routing_label, lv_obj_get_child(b, 0), NULL);
    ui_connect(b, UI_ACT_ROUTING_TEST);
    inc_rule(o, INC_LINE, 0, 170, RIGHT_W, 1);

    const int channels = (int)ui_get_int(UI_USB_CHANNELS, 0);
    const bool bc = ui_action_available(UI_ACT_MONITOR_BC);
    inc_caps(o, TR(OV_SE_LISTEN), 0, 182, RIGHT_W);
    t = inc_wrap(o, &ui_font_inc_m, INC_TEXT, 0, 202, RIGHT_W, 20);
    lv_label_set_text(t, bc ? TR(COMMON_LISTEN_INTRO_BC) : TR(COMMON_LISTEN_INTRO));
    lv_obj_t *note = inc_wrap(o, &ui_font_inc_m, INC_WARN, 0, 224, RIGHT_W, 20);
    ui_bind_text(note, UI_MONITOR_NOTE, 0, NULL);
    ui_bind_visible(note, UI_MONITOR_NOTE_SHOWN, 0);

    lv_obj_t *m = lv_buttonmatrix_create(o);
    lv_buttonmatrix_set_map(m, ui_listen_map(channels));
    const int32_t mh = channels > 8 ? 2 * 44 + 6 : 52;
    inc_segments(m, mh);
    lv_obj_set_pos(m, 0, 250);
    ui_connect(m, UI_ACT_MONITOR);

    int32_t y = 250 + mh + 10;
    if (bc) {
        for (int i = 0; i < UI_NB; i++) {
            const int32_t w = (RIGHT_W - 3 * 8) / 4;
            lv_obj_t *r = inc_button(o, "", INC_TEXT, w, 52);
            lv_obj_set_pos(r, i * (w + 8), y);
            ui_bind_text(lv_obj_get_child(r, 0), UI_BC_NAME, i, TR(COMMON_UNUSED));
            ui_bind_visible(r, UI_BC_ENABLED, i);
            lv_subject_add_observer_obj(ui_subject(UI_BC_LISTEN, i), listen_state, r, NULL);
            ui_connect_index(r, UI_ACT_MONITOR_BC, i);
        }
        y += 62;
    }
    if (ui_action_available(UI_ACT_MONITOR_VOLUME)) {
        inc_caps(o, TR(HIFI_VOLUME), 0, y + 8, 120);
        lv_obj_t *s = inc_slider(o, 140, y + 14, 600, 0);
        ui_connect(s, UI_ACT_MONITOR_VOLUME);
        lv_obj_t *pc = inc_label(o, &ui_font_inc_l, INC_TEXT, 780, y + 4, 80, 22, LV_TEXT_ALIGN_LEFT);
        lv_label_bind_text(pc, ui_subject(UI_MONITOR_VOLUME, 0), "%d %%");
    }
}

/* ---- the channel router ---- */

/* Why the rows cannot be tapped, when they cannot: this firmware, or show mode. */
static void route_lock_note(lv_observer_t *ob, lv_subject_t *subj)
{
    (void)subj;
    lv_obj_t *l = lv_observer_get_target_obj(ob);
    const char *t = !ui_get_int(UI_ROUTE_CHANGE, 0) ? TR(COMMON_ROUTE_LOCK_FIRMWARE) : ui_get_int(UI_SHOW_MODE, 0) ? TR(COMMON_ROUTE_LOCK_SHOW) : "";
    lv_label_set_text(l, t);
    lv_obj_set_hidden(l, !*t);
}

static void build_router(lv_obj_t *o)
{
    static ui_route_style_t style;
    style = (ui_route_style_t){inc_button, inc_segments, INC_DIM, INC_ACCENT, INC_WARN};

    inc_caps(o, TR(HIFI_COL_BROADCAST), 0, 12, 340);
    inc_caps(o, TR(HIFI_COL_SOURCE), 350, 12, 400);
    inc_rule(o, INC_LINE, 0, 32, RIGHT_W, 1);
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *r = lv_obj_create(o);
        lv_obj_remove_style_all(r);
        lv_obj_set_scrollable(r, false);
        lv_obj_set_clickable(r, true);
        lv_obj_set_pos(r, 0, 33 + i * 84);
        lv_obj_set_size(r, RIGHT_W, 84);
        /* A fill of its own only while pressed: 4 x 75,600 px painted twice made this the second slowest page (bench
         * 2026-11-02, 240 ms of drawing). */
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(r, lv_color_hex(INC_RAISED), LV_STATE_PRESSED);
        inc_rule(r, INC_LINE, 0, 83, RIGHT_W, 1);
        lv_obj_t *name = inc_wrap(r, &ui_font_inc_l, INC_TEXT, 0, 8, 340, 24);
        ui_bind_text(name, UI_BC_NAME, i, TR(COMMON_UNUSED));
        lv_obj_t *prog = inc_wrap(r, &ui_font_inc_s, INC_DIM, 0, 32, 340, 40);
        ui_bind_text(prog, UI_BC_PROGRAM, i, NULL);
        lv_obj_t *src = inc_wrap(r, &ui_font_inc_l, INC_TEXT, 350, 8, 520, 24);
        ui_bind_text(src, UI_BC_ROUTE_TEXT, i, "-");
        lv_obj_t *note = inc_wrap(r, &ui_font_inc_s, INC_WARN, 350, 32, 540, 50);
        ui_bind_text(note, UI_BC_ROUTE_NOTE, i, NULL);
        ui_bind_visible(note, UI_BC_ROUTE_NOTE_SHOWN, i);
        lv_obj_t *go = inc_label(r, &ui_font_inc_l, INC_DIM, RIGHT_W - 20, 28, 20, 24, LV_TEXT_ALIGN_RIGHT);
        lv_label_set_text_static(go, "\xE2\x80\xBA");
        ui_connect_index(r, UI_ACT_ROUTE_PICK, i);
    }
    lv_obj_t *n = inc_wrap(o, &ui_font_inc_m, INC_DIM, 0, 378, RIGHT_W - 270, 60);
    lv_label_set_text(n, TR(COMMON_ROUTER_NOTE));
    lv_obj_t *reset = inc_button(o, TR(COMMON_PROFILE_ROUTES), INC_ACCENT, 250, 52);
    lv_obj_set_pos(reset, RIGHT_W - 250, 378);
    ui_bind_visible(reset, UI_ROUTE_RESET_SHOWN, 0);
    ui_connect_index(reset, UI_ACT_ROUTE_PICK, UI_NB);
    lv_obj_t *lock = inc_wrap(o, &ui_font_inc_m, INC_WARN, 0, 446, RIGHT_W, 40);
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), route_lock_note, lock, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTE_CHANGE, 0), route_lock_note, lock, NULL);
    ui_route_host(o, &style);
}

/* ---- the profile ---- */

static void build_profile(lv_obj_t *o)
{
    inc_caps(o, TR(HIFI_SETUP_PROFILE), 0, 12, RIGHT_W);
    lv_obj_t *name = inc_wrap(o, &ui_font_inc_xl, INC_TEXT, 0, 32, RIGHT_W, 58);
    ui_bind_text(name, UI_PROFILE_NAME, 0, "-");
    inc_caps(o, TR(HIFI_SETUP_DELAY), 0, 96, RIGHT_W);
    lv_obj_t *delay = inc_label(o, &ui_font_inc_l, INC_TEXT, 0, 116, 200, 22, LV_TEXT_ALIGN_LEFT);
    lv_label_bind_text(delay, ui_subject(UI_PROFILE_DELAY_MS, 0), "+%d ms");
    if (ui_get_int(UI_PLAN_SHOWN, 0)) {
        lv_obj_t *set = inc_wrap(o, &ui_font_inc_m, INC_DIM, 210, 116, RIGHT_W - 210, 40);
        ui_bind_text(set, UI_PLAN_SETTING, 0, NULL);
    }
    inc_rule(o, INC_LINE, 0, 160, RIGHT_W, 1);
    inc_caps(o, TR(HIFI_SETUP_MICROSD), 0, 172, RIGHT_W);
    lv_obj_t *reload = inc_button(o, TR(HIFI_SETUP_RELOAD), INC_ACCENT, 240, 56);
    lv_obj_set_pos(reload, 0, 194);
    ui_connect(reload, UI_ACT_RELOAD);
    lv_obj_t *res = inc_wrap(o, &ui_font_inc_m, INC_DIM, 256, 190, RIGHT_W - 256, 64);
    ui_bind_text(res, UI_RELOAD_TEXT, 0, NULL);
    static uint32_t levels[UI_LEVELS] = {INC_DIM, INC_OK, INC_WARN, INC_ERR};
    ui_bind_text_color(res, UI_RELOAD_LEVEL, 0, levels);
    lv_obj_t *sd = inc_wrap(o, &ui_font_inc_m, INC_WARN, 0, 262, RIGHT_W, 40);
    ui_bind_text(sd, UI_CARD_NOTE, 0, NULL);
    ui_bind_visible(sd, UI_CARD_NOTE_SHOWN, 0);
    if (ui_get_int(UI_USB_AUTO, 0)) { /* the usbauto build: which card the laptop got (ADR-0011) */
        inc_rule(o, INC_LINE, 0, 310, RIGHT_W, 1);
        inc_caps(o, TR(HIFI_LAPTOP_USB), 0, 322, RIGHT_W);
        lv_obj_t *card = inc_wrap(o, &ui_font_inc_l, INC_TEXT, 0, 342, RIGHT_W, 48);
        ui_bind_text(card, UI_USB_CARD, 0, "-");
        lv_obj_t *hint = inc_wrap(o, &ui_font_inc_m, INC_DIM, 0, 392, RIGHT_W, 40);
        ui_bind_text(hint, UI_USB_HINT, 0, NULL);
        ui_bind_visible(hint, UI_USB_HINT_SHOWN, 0);
    }
}

/* ---- the display ---- */

static void build_display(lv_obj_t *o)
{
    inc_caps(o, TR(HIFI_SETUP_BRIGHTNESS), 0, 12, RIGHT_W);
    lv_obj_t *s = inc_slider(o, 12, 52, 700, 5);
    ui_connect(s, UI_ACT_BRIGHTNESS);
    lv_obj_t *pc = inc_label(o, &ui_font_inc_l, INC_TEXT, 750, 42, 90, 22, LV_TEXT_ALIGN_LEFT);
    lv_label_bind_text(pc, ui_subject(UI_BRIGHTNESS, 0), "%d %%");
    inc_rule(o, INC_LINE, 0, 96, RIGHT_W, 1);
    inc_caps(o, TR(HIFI_SETUP_THEME), 0, 108, RIGHT_W);
    lv_obj_t *t = ui_theme_buttons(o);
    inc_segments(t, 60);
    lv_obj_set_pos(t, 0, 130);
    lv_obj_set_width(t, 720);
}

/* ---- about ---- */

static void about_observer(lv_observer_t *ob, lv_subject_t *subj)
{
    (void)subj;
    char s[256];
    snprintf(s, sizeof s, TR(OV_SE_ABOUT), ui_ov_firmware(), ui_get_str(UI_TX_FIRMWARE, 0), ui_get_str(UI_TX_FIRMWARE, 1));
    inc_set_text(lv_observer_get_target_obj(ob), s);
}

static void build_about(lv_obj_t *o)
{
    lv_obj_t *t = inc_label(o, &ui_font_inc_xl, INC_TEXT, 0, 16, RIGHT_W, 28, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(t, UI_PRODUCT_NAME);
    lv_obj_t *v = inc_wrap(o, &ui_font_inc_l, INC_DIM, 0, 56, RIGHT_W, 100);
    lv_subject_add_observer_obj(ui_subject(UI_TX_FIRMWARE, 0), about_observer, v, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_TX_FIRMWARE, 1), about_observer, v, NULL);
    inc_rule(o, INC_LINE, 0, 170, RIGHT_W, 1);
    inc_caps(o, TR(OV_SE_LANGUAGE), 0, 182, RIGHT_W);
    lv_obj_t *lang = inc_wrap(o, &ui_font_inc_l, INC_TEXT, 0, 202, RIGHT_W, 48);
    char s[96];
    snprintf(s, sizeof s, TR(OV_SE_LANGUAGE_TEXT), ui_lang_name(ui_lang_active()));
    lv_label_set_text(lang, s);
}

/* ---- the menu ---- */

void inc_setup_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&u, 0, sizeof u);
    static const ui_text_t names[INC_SETUP_SECTIONS] = {UI_T_OV_SE_SHOW_ITEM, UI_T_OV_SE_CHECKS,  UI_T_OV_SE_ROUTER,
                                                        UI_T_OV_SE_PROFILE,   UI_T_OV_SE_DISPLAY, UI_T_OV_SE_ABOUT_ITEM};
    static const ui_text_t subs[INC_SETUP_SECTIONS] = {UI_T_OV_SE_SUB_SHOW_OFF, UI_T_OV_SE_SUB_CHECKS,  UI_T_OV_SE_SUB_ROUTER,
                                                       UI_T_OV_SE_SUB_PROFILE,  UI_T_OV_SE_SUB_DISPLAY, UI_T_OV_SE_SUB_ABOUT};
    /* The chosen item: a flat fill and a line, moved, never redrawn item by item. */
    u.sel = inc_rule(page, INC_PANEL, INC_MARGIN, ITEM_Y0, MENU_W, ITEM_H - 2);
    inc_rule(u.sel, INC_ACCENT, 0, 0, 2, ITEM_H - 2);
    for (int i = 0; i < INC_SETUP_SECTIONS; i++) {
        const int32_t y = ITEM_Y0 + i * ITEM_H;
        lv_obj_t *n = inc_label(page, &ui_font_inc_l, INC_TEXT, INC_MARGIN + 18, y + 6, MENU_W - 24, 22, LV_TEXT_ALIGN_LEFT);
        lv_label_set_text(n, ui_text(names[i]));
        lv_obj_t *s = inc_label(page, &ui_font_inc_xs, INC_DIM, INC_MARGIN + 18, y + 30, MENU_W - 24, 18, LV_TEXT_ALIGN_LEFT);
        lv_label_set_text(s, ui_text(subs[i]));
        if (i == 0) {
            u.show_sub = s;
        }
        u.item[i] = inc_hit_press(page, INC_MARGIN, y, MENU_W, ITEM_H, item_pressed, (void *)(intptr_t)i);
    }
    for (int i = 0; i < INC_SETUP_SECTIONS; i++) {
        u.section[i] = section_box(page);
    }
    build_show(u.section[0]);
    build_checks(u.section[1]);
    build_router(u.section[INC_SETUP_ROUTER]);
    build_profile(u.section[3]);
    build_display(u.section[4]);
    build_about(u.section[5]);
    for (int i = 0; i < INC_SETUP_SECTIONS; i++) {
        lv_obj_set_hidden(u.section[i], i != s_section);
    }
    lv_obj_set_y(u.sel, ITEM_Y0 + s_section * ITEM_H);
}
