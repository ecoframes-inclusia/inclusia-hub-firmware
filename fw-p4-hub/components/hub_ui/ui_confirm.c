/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_confirm - the hub confirmation dialog (ui_confirm.h).
 */
#include "ui_confirm.h"

#include <string.h>

#include "ui_actions.h"
#include "ui_kit.h"
#include "ui_lang.h"
#include "ui_model.h"

#define CARD_W   820
#define BUTTON_W 260
#define BUTTON_H 72

static struct {
    lv_obj_t *scr; /* the host: the active theme's screen */
    ui_confirm_button_t button;
    uint32_t quiet, warn;
} s_host;

/* The open dialog. Built only while a request waits: it costs the LVGL heap. */
static struct {
    lv_obj_t *veil; /* covers the screen: taps do not reach the page under it */
    lv_obj_t *confirm;
    lv_timer_t *arm;
    int32_t id; /* the request it shows */
} d;

static void close_dialog(void)
{
    lv_obj_t *old = d.veil;
    if (d.arm) {
        lv_timer_delete(d.arm);
    }
    memset(&d, 0, sizeof d);
    if (old) {
        /* Now, also from one of its own buttons: LVGL 9 stops the event of a deleted object. A
         * deferred delete could outlive the screen (a theme switch) and free it twice. */
        lv_obj_delete(old);
    }
}

static void veil_deleted(lv_event_t *e)
{
    if (d.veil == lv_event_get_current_target_obj(e)) { /* the screen went, with the dialog on it */
        if (d.arm) {
            lv_timer_delete(d.arm);
        }
        memset(&d, 0, sizeof d);
    }
}

static void arm_cb(lv_timer_t *t)
{
    d.arm = NULL; /* a one-shot timer: LVGL deletes it after this call */
    if (d.confirm) {
        lv_obj_remove_state(d.confirm, LV_STATE_DISABLED);
    }
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, uint32_t color, ui_field_t f, const char *fmt)
{
    lv_obj_t *l = ui_label(parent, font, color, "");
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_label_bind_text(l, ui_subject(f, 0), fmt);
    return l;
}

static void open_dialog(int32_t id)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    d.id = id;

    lv_obj_t *veil = d.veil = lv_obj_create(s_host.scr);
    lv_obj_remove_style_all(veil);
    lv_obj_set_floating(veil, true); /* over the theme's layout */
    lv_obj_set_pos(veil, 0, 0);
    lv_obj_set_size(veil, lv_pct(100), lv_pct(100));
    /* Opaque: LVGL then draws nothing of the page under it, which a see-through veil would cost in
     * draw tasks on the LVGL heap (the camera LIVE page: +8 KB at the preview's peak). */
    lv_obj_set_style_bg_color(veil, lv_color_hex(tk->bg), 0);
    lv_obj_set_style_bg_opa(veil, LV_OPA_COVER, 0);
    lv_obj_set_clickable(veil, true);
    lv_obj_set_scrollable(veil, false);
    lv_obj_add_event_cb(veil, veil_deleted, LV_EVENT_DELETE, NULL);

    lv_obj_t *card = ui_box(veil, LV_FLEX_FLOW_COLUMN, true);
    lv_obj_set_size(card, CARD_W, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_pad_all(card, 28, 0);
    lv_obj_set_style_pad_gap(card, 12, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(tk->level[UI_LEVEL_WARN]), 0);
    lv_obj_set_clickable(card, true);

    lv_obj_t *head = ui_box(card, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = ui_label(head, tk->font_m, tk->level_text[UI_LEVEL_WARN], TR(CONFIRM_TITLE));
    lv_obj_set_style_text_letter_space(title, 2, 0);
    lv_obj_set_flex_grow(title, 1);
    lv_obj_t *left = ui_label(head, tk->font_l, tk->text, "");
    ui_bind_text(left, UI_PENDING_LEFT, 0, NULL);

    text(card, tk->font_l, tk->dim, UI_PENDING_WHO, TR(CONFIRM_WHO));
    text(card, tk->font_xl, tk->text, UI_PENDING_WHAT, NULL);
    lv_obj_t *note = ui_label(card, tk->font_m, tk->dim, TR(CONFIRM_NOTE));
    lv_obj_set_width(note, lv_pct(100));
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *row = ui_box(card, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(row, 8, 0);
    lv_obj_set_style_pad_gap(row, 24, 0);
    ui_connect(s_host.button(row, TR(CONFIRM_DECLINE), s_host.quiet, BUTTON_W, BUTTON_H), UI_ACT_PENDING_DECLINE);
    d.confirm = s_host.button(row, TR(CONFIRM_CONFIRM), s_host.warn, BUTTON_W, BUTTON_H);
    ui_connect(d.confirm, UI_ACT_PENDING_CONFIRM);
    lv_obj_add_state(d.confirm, LV_STATE_DISABLED);
    d.arm = lv_timer_create(arm_cb, UI_CONFIRM_ARM_MS, NULL);
    lv_timer_set_repeat_count(d.arm, 1);
    lv_obj_move_foreground(veil);
}

/* A request starts or stops waiting (or another one replaces it): open, close or rebuild. */
static void id_observer(lv_observer_t *o, lv_subject_t *s)
{
    int32_t id = lv_subject_get_int(s);
    if (id == d.id && (id == 0 || d.veil)) {
        return;
    }
    close_dialog();
    if (id != 0 && s_host.scr && ui_action_available(UI_ACT_PENDING_CONFIRM)) {
        open_dialog(id);
    }
}

static void host_deleted(lv_event_t *e)
{
    if (s_host.scr == lv_event_get_current_target_obj(e)) {
        memset(&s_host, 0, sizeof s_host);
    }
}

void ui_confirm_host(lv_obj_t *scr, ui_confirm_button_t button, uint32_t quiet, uint32_t warn)
{
    s_host.scr = scr;
    s_host.button = button;
    s_host.quiet = quiet;
    s_host.warn = warn;
    lv_obj_add_event_cb(scr, host_deleted, LV_EVENT_DELETE, NULL);
    /* Calls id_observer at once: a request that still waits after a theme switch shows again. */
    lv_subject_add_observer_obj(ui_subject(UI_PENDING_ID, 0), id_observer, scr, NULL);
}

lv_obj_t *ui_confirm_dialog(void)
{
    return d.veil;
}
