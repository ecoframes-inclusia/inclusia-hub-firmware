/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "camera": tokens, the main tabs, the pager and the status strip (camera.h).
 *
 *   +----------------------------------------------------------------------+
 *   |  LIVE  |  TRANSMIT  |  CHECKS  |  SETUP                  main tabs     |
 *   +----------------------------------------------------------------------+
 *   | PLAYING  Ο δρόμος του νερού                          LEFT 1:29:55    |  now playing (ADR-0017):
 *   |          TC 00:02:05:10   Next: Salt at 21:00 . film 1 of 5          |  LIVE only, while a Show
 *   | ======------------------------------------------------ (progress)    |  Player reports
 *   +---+--------------------------------------------------------------+---+
 *   | < |  page (swipe left / right)                                   | > |
 *   |   |                      o o o   2 / 3  Title                    |   |
 *   +---+--------------------------------------------------------------+---+
 *   | ON AIR  INT EL AD KIDS  USB streaming          up 01:14:03  START STOP |
 *   +----------------------------------------------------------------------+
 *
 * In show mode a red SHOW MODE badge comes first in the strip.
 */
#include "camera.h"

#include <stdio.h>
#include <string.h>

#include "ui_confirm.h"
#include "ui_fonts.h"
#include "ui_perf.h"
#include "ui_route.h"
#include "ui_theme.h"

const ui_tokens_t camera_tk = {
    .bg = 0x0B0B0C,
    .panel = 0x1C1C1F,
    .text = 0xFFFFFF,
    .dim = 0x9A9AA2,
    .on_fill = 0xFFFFFF,
    .track = 0x2E2E33,
    .bar = 0x16161A,
    .line = 0x2E2E33,
    .control = 0x2C2C32,
    .level = {0x4E4E56, 0x1FA64A, 0xD99A00, 0xE0352B},      /* grey, green, amber, red */
    .level_text = {0x9A9AA2, 0x4CD964, 0xF5B800, 0xFF5A4F}, /* dim, and brighter green, amber, red */
    .primary = 0x3D8BFF,
    .secondary = 0xE0352B,
    .dark = true,
    .font_xl = &ui_font_xl,
    .font_l = &ui_font_l,
    .font_m = &ui_font_m,
    .radius = 12,
    .pad = 16,
    .gap = 12,
    .badge_radius = 8,
    .badge_pad_h = 14,
    .badge_pad_v = 6,
    .button_pad_h = 24,
    .button_pad_v = 16,
};

#define MAX_PAGES 6 /* per tab */

/* Only the tab on show is built; a tab switch deletes it and builds the next one, the way a theme
 * switch replaces the screen. Of its pages only the one on show is built: a slide builds the page coming
 * into view as soon as it starts to show and drops the one that left when it ends (as Hi-Fi blue does;
 * all of LIVE's pages at once no longer fit the 128 KB LVGL heap with the phone-only streams' page). */
static struct {
    lv_obj_t *tab_btn[CAMERA_TABS];
    lv_obj_t *content; /* holds the pager of the tab on show */
    int tab;           /* the tab on show, -1 before the first */
    int pages[CAMERA_TABS];
    int first[CAMERA_TABS]; /* index in camera_pages[] of the tab's first page */
    /* the pager of the tab on show */
    lv_obj_t *tiles, *tile[MAX_PAGES], *dot[MAX_PAGES], *title, *prev, *next;
    bool built[MAX_PAGES];
    /* LIVE's phone-only streams pages (ADR-0019): the first one's index in camera_pages[], and how many are there
     * (UI_PS_SHOWN; its tile is hidden and empty otherwise) */
    int phone_page;
    int phones;
} c;

/* ------------------------------------------------------------------------- */
/* Helpers for the pages                                                      */
/* ------------------------------------------------------------------------- */

lv_obj_t *camera_big_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h)
{
    lv_obj_t *b = ui_button(parent, text, color);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(b, 0), ui_kit_tokens()->font_l, 0);
    return b;
}

lv_obj_t *camera_row(lv_obj_t *parent, const char *label, int32_t label_w)
{
    lv_obj_t *r = ui_box(parent, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *l = ui_label(r, ui_kit_tokens()->font_m, ui_kit_tokens()->dim, label);
    lv_obj_set_width(l, label_w);
    return r;
}

/* ------------------------------------------------------------------------- */
/* Status strip: mode, on air, USB, uptime, START, STOP                       */
/* ------------------------------------------------------------------------- */

static void build_strip(lv_obj_t *parent)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *s = ui_box(parent, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(s, lv_pct(100), CAM_STRIP_H);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s, lv_color_hex(tk->panel), 0);
    lv_obj_set_style_pad_hor(s, 12, 0);
    lv_obj_set_style_pad_gap(s, 8, 0);
    lv_obj_set_flex_align(s, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Red SHOW MODE while show mode locks the settings; nothing while preparing (user decision:
     * a SETUP badge here only repeated the SETUP tab at the top). */
    lv_obj_t *mode = ui_badge(s, TR(CAM_SHOW_MODE));
    lv_obj_set_style_bg_color(mode, lv_color_hex(tk->level[UI_LEVEL_ERROR]), 0);
    ui_bind_visible(mode, UI_SHOW_MODE, 0);

    lv_obj_t *air = ui_badge(s, "-");
    lv_obj_set_style_text_font(air, tk->font_l, 0);
    ui_bind_text(air, UI_AIR_TEXT, 0, NULL);
    ui_bind_bg(air, UI_AIR_LEVEL, 0, tk->level);

    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *b = ui_badge(s, "-");
        lv_obj_set_style_pad_hor(b, 6, 0);
        ui_bind_text(b, UI_BC_SHORT, i, "-");
        ui_bind_bg(b, UI_BC_BADGE_LEVEL, i, tk->level);
    }

    lv_obj_t *usb = ui_box(s, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_size(usb, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(usb, 2, 0);
    lv_obj_set_flex_grow(usb, 1);
    lv_obj_t *u1 = ui_label(usb, tk->font_m, tk->text, "");
    lv_obj_set_width(u1, lv_pct(100));
    lv_label_set_long_mode(u1, LV_LABEL_LONG_MODE_DOTS);
    ui_bind_text(u1, UI_USB_SHORT, 0, NULL);
    ui_bind_text_color(u1, UI_USB_LEVEL, 0, tk->level_text);
    lv_obj_t *u2 = ui_label(usb, tk->font_m, tk->dim, "");
    lv_obj_set_width(u2, lv_pct(100));
    lv_label_set_long_mode(u2, LV_LABEL_LONG_MODE_DOTS);
    ui_bind_text(u2, UI_USB_DETAIL, 0, NULL);

    lv_obj_t *up = ui_label(s, tk->font_l, tk->text, "");
    ui_bind_text(up, UI_UPTIME_TEXT, 0, NULL);

    ui_connect(camera_big_button(s, TR(COMMON_START), tk->level[UI_LEVEL_OK], 124, 68), UI_ACT_START);
    lv_obj_t *stop = camera_big_button(s, TR(COMMON_STOP_HOLD), tk->level[UI_LEVEL_ERROR], 140, 68);
    lv_obj_set_style_text_font(lv_obj_get_child(stop, 0), tk->font_m, 0);
    ui_connect(stop, UI_ACT_STOP);
}

/* ------------------------------------------------------------------------- */
/* ------------------------------------------------------------------------- */
/* Now playing (ADR-0017): a band over the LIVE tab while a Show Player reports */
/* ------------------------------------------------------------------------- */

/* The band is one object that draws itself: the LIVE tab already takes most of the LVGL heap, and as
 * widgets the band needed 11 objects more. Its parts, left to right: the state badge; the film's name,
 * under it the timecode and the next film (or the alarm); "LEFT" and the big time; the progress line
 * along the bottom. */
#define NP_PAD     12
#define NP_GAP     16
#define NP_BADGE_W 200 /* at least: the badge keeps its size from state to state */
#define NP_BIG_W   170 /* room kept for the big time: the band keeps still as the digits change */
#define NP_BAR_H   4

static lv_obj_t *s_np;     /* the band, NULL while none is built */
static int32_t s_np_big_w; /* the width of the big time it last drew */

enum { NP_PART_ALL = 0, NP_PART_LINE2, NP_PART_RIGHT, NP_PART_BAR };

typedef struct {
    lv_area_t badge, title, line2, label, big, bar;
} np_layout_t;

static int32_t text_w(const char *s, const lv_font_t *font)
{
    lv_point_t p;
    lv_text_get_size(&p, s, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

static void np_layout(lv_obj_t *band, np_layout_t *l)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_area_t a;
    lv_obj_get_coords(band, &a);
    int32_t lh_l = lv_font_get_line_height(tk->font_l), lh_m = lv_font_get_line_height(tk->font_m);
    int32_t lh_xl = lv_font_get_line_height(tk->font_xl);
    int32_t x1 = a.x1 + NP_PAD, x2 = a.x2 - NP_PAD, top = a.y1 + 8, mid_y = top + (lh_l + lh_m) / 2;
    int32_t bw = text_w(ui_get_str(UI_NP_STATE, 0), tk->font_l) + 2 * tk->badge_pad_h;
    int32_t bh = lh_l + 2 * tk->badge_pad_v;
    l->badge = (lv_area_t){x1, mid_y - bh / 2, x1 + LV_MAX(bw, NP_BADGE_W) - 1, mid_y - bh / 2 + bh - 1};
    int32_t big_w = text_w(ui_get_str(UI_NP_BIG, 0), tk->font_xl);
    l->big = (lv_area_t){x2 - big_w + 1, mid_y - lh_xl / 2, x2, mid_y - lh_xl / 2 + lh_xl - 1};
    const char *label = ui_get_str(UI_NP_BIG_LABEL, 0); /* "LEFT" next to the digits */
    int32_t lw = label[0] ? text_w(label, tk->font_m) : 0;
    l->label = (lv_area_t){l->big.x1 - (lw ? 12 + lw : 0), mid_y - lh_m / 2, l->big.x1 - (lw ? 13 : 1),
                           mid_y - lh_m / 2 + lh_m - 1};
    /* the middle ends where the widest time would begin: it keeps still as the digits change */
    int32_t mx1 = l->badge.x2 + 1 + NP_GAP, mx2 = LV_MIN(l->label.x1, x2 - NP_BIG_W - (lw ? 12 + lw : 0)) - NP_GAP;
    l->title = (lv_area_t){mx1, top, mx2, top + lh_l - 1};
    l->line2 = (lv_area_t){mx1, top + lh_l, mx2, top + lh_l + lh_m - 1};
    l->bar = (lv_area_t){x1, a.y2 - 8 - NP_BAR_H + 1, x2, a.y2 - 8};
}

/* `s` cut to `w` pixels, with "..." (U+2026) when it does not fit; out holds len bytes. */
static const char *np_fit(const char *s, const lv_font_t *font, int32_t w, char *out, size_t len)
{
    if (text_w(s, font) <= w) {
        return s;
    }
    size_t n = strnlen(s, len - 4);
    for (;;) {
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) { /* s[n] continues a character: cut before it */
            n--;
        }
        memcpy(out, s, n);
        memcpy(out + n, "\xE2\x80\xA6", 4);
        if (n == 0 || text_w(out, font) <= w) {
            return out;
        }
        n--;
    }
}

/* Draw `s` in `a`, cut to fit. `slot` names a buffer of its own for the cut text: the draw task reads it
 * later, during this refresh (no copy on the LVGL heap). The model's texts do not change during it. */
static void np_text(lv_layer_t *layer, const lv_area_t *a, const char *s, const lv_font_t *font, uint32_t color,
                    lv_text_align_t align, int slot)
{
    static char fit[6][UI_NP_INFO_LEN + 4];
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = font;
    d.color = lv_color_hex(color);
    d.align = align;
    d.text = np_fit(s, font, lv_area_get_width(a), fit[slot], sizeof fit[slot]);
    d.text_static = 1;
    lv_draw_label(layer, &d, a);
}

static uint32_t level_of(ui_field_t f)
{
    int32_t v = ui_get_int(f, 0);
    return (uint32_t)(v < 0 ? 0 : v >= UI_LEVELS ? UI_LEVELS - 1 : v);
}

static void np_draw(lv_event_t *e)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *band = lv_event_get_current_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    np_layout_t l;
    np_layout(band, &l);
    s_np_big_w = lv_area_get_width(&l.big);
    bool fresh = ui_get_int(UI_NP_TEXT_LEVEL, 0) != UI_LEVEL_NEUTRAL; /* greyed while stale */
    uint32_t text = fresh ? tk->text : tk->dim;

    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.radius = tk->badge_radius;
    r.bg_color = lv_color_hex(tk->level[level_of(UI_NP_STATE_LEVEL)]);
    lv_draw_rect(layer, &r, &l.badge);
    lv_area_t in = l.badge; /* the text's line in the badge */
    in.y1 += tk->badge_pad_v;
    np_text(layer, &in, ui_get_str(UI_NP_STATE, 0), tk->font_l, tk->on_fill, LV_TEXT_ALIGN_CENTER, 0);

    np_text(layer, &l.title, ui_get_str(UI_NP_TITLE, 0), tk->font_l, text, LV_TEXT_ALIGN_LEFT, 1);
    lv_area_t line2 = l.line2;
    const char *tc = ui_get_str(UI_NP_TIME, 0);
    if (tc[0]) {
        lv_area_t t = line2;
        t.x2 = t.x1 + text_w(tc, tk->font_m) - 1;
        np_text(layer, &t, tc, tk->font_m, tk->dim, LV_TEXT_ALIGN_LEFT, 2);
        line2.x1 = t.x2 + 1 + NP_GAP;
    }
    uint32_t il = level_of(UI_NP_INFO_LEVEL);
    if (line2.x2 > line2.x1) {
        np_text(layer, &line2, ui_get_str(UI_NP_INFO, 0), tk->font_m, il >= UI_LEVEL_WARN ? tk->level_text[il] : tk->dim,
                LV_TEXT_ALIGN_LEFT, 3);
    }

    np_text(layer, &l.label, ui_get_str(UI_NP_BIG_LABEL, 0), tk->font_m, tk->dim, LV_TEXT_ALIGN_RIGHT, 4);
    uint32_t bl = level_of(UI_NP_BIG_LEVEL);
    uint32_t big = bl >= UI_LEVEL_WARN ? tk->level_text[bl] : bl == UI_LEVEL_NEUTRAL ? tk->dim : text; /* grey: none */
    np_text(layer, &l.big, ui_get_str(UI_NP_BIG, 0), tk->font_xl, big,
            LV_TEXT_ALIGN_RIGHT, 5);

    if (ui_get_int(UI_NP_PROGRESS_SHOWN, 0)) { /* how far the film is: of its out point, else of its length */
        lv_draw_fill_dsc_t f;
        lv_draw_fill_dsc_init(&f);
        f.radius = NP_BAR_H / 2;
        f.color = lv_color_hex(tk->track);
        lv_draw_fill(layer, &f, &l.bar);
        int32_t p = ui_get_int(UI_NP_PROGRESS, 0);
        lv_area_t done = l.bar;
        done.x2 = done.x1 + (int32_t)((int64_t)lv_area_get_width(&l.bar) * LV_CLAMP(0, p, 1000) / 1000) - 1;
        if (done.x2 >= done.x1) {
            f.color = lv_color_hex(fresh ? tk->primary : tk->level[UI_LEVEL_NEUTRAL]);
            lv_draw_fill(layer, &f, &done);
        }
    }
}

/* A field changed: redraw the part that shows it (the timecode changes 25 times a second). */
static void np_part_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *band = lv_observer_get_target_obj(o);
    np_layout_t l;
    np_layout(band, &l);
    switch ((int)(intptr_t)lv_observer_get_user_data(o)) {
        case NP_PART_LINE2:
            lv_obj_invalidate_area(band, &l.line2);
            break;
        case NP_PART_RIGHT: { /* the label and the time, in the room kept for them (wider: all of it) */
            if (LV_MAX(lv_area_get_width(&l.big), s_np_big_w) > NP_BIG_W) {
                lv_obj_invalidate(band);
                break;
            }
            lv_area_t r = {l.title.x2 + 1, LV_MIN(l.label.y1, l.big.y1), l.big.x2, LV_MAX(l.label.y2, l.big.y2)};
            lv_obj_invalidate_area(band, &r);
            break;
        }
        case NP_PART_BAR:
            lv_obj_invalidate_area(band, &l.bar);
            break;
        default:
            lv_obj_invalidate(band);
            break;
    }
}

static void np_deleted(lv_event_t *e)
{
    s_np = NULL;
}

static void np_build(lv_obj_t *content, const ui_tokens_t *tk)
{
    static const struct {
        ui_field_t f;
        int part;
    } k[] = {
        {UI_NP_STATE, NP_PART_ALL},          {UI_NP_STATE_LEVEL, NP_PART_ALL}, {UI_NP_TITLE, NP_PART_ALL},
        {UI_NP_TEXT_LEVEL, NP_PART_ALL},     {UI_NP_INFO, NP_PART_LINE2},      {UI_NP_INFO_LEVEL, NP_PART_LINE2},
        {UI_NP_TIME, NP_PART_LINE2},         {UI_NP_BIG, NP_PART_RIGHT},       {UI_NP_BIG_LABEL, NP_PART_ALL},
        {UI_NP_BIG_LEVEL, NP_PART_RIGHT},    {UI_NP_PROGRESS, NP_PART_BAR},    {UI_NP_PROGRESS_SHOWN, NP_PART_BAR},
    };
    lv_obj_t *band = s_np = lv_obj_create(content);
    lv_obj_remove_style_all(band);
    lv_obj_move_to_index(band, 0); /* over the pager */
    lv_obj_set_size(band, lv_pct(100),
                    8 + lv_font_get_line_height(tk->font_l) + lv_font_get_line_height(tk->font_m) + 10 + NP_BAR_H + 8);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(band, lv_color_hex(tk->panel), 0);
    lv_obj_set_style_radius(band, tk->radius, 0);
    lv_obj_add_event_cb(band, np_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(band, np_deleted, LV_EVENT_DELETE, NULL);
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        lv_subject_add_observer_obj(ui_subject(k[i].f, 0), np_part_observer, band, (void *)(intptr_t)k[i].part);
    }
}

/* A player starts or stops reporting: the band comes or goes over the LIVE tab, whose tiles give up or
 * take back its height. target: the LIVE tab's body (deleted with the tab, and with it this observer). */
static void np_observer(lv_observer_t *o, lv_subject_t *subj)
{
    bool shown = lv_subject_get_int(subj) != 0;
    if (shown && s_np == NULL) {
        np_build(c.content, ui_kit_tokens());
    } else if (!shown && s_np != NULL) {
        lv_obj_delete(s_np);
    }
}
/* ------------------------------------------------------------------------- */
/* The pager of the tab on show                                               */
/* ------------------------------------------------------------------------- */

static int current_page(void)
{
    lv_obj_t *tile = lv_tileview_get_tile_active(c.tiles);
    return tile ? (int)lv_obj_get_index(tile) : 0;
}

/* The pages of the tab on show that are there now: LIVE's phone-only pages (its last) only as many as the
 * plan fills. */
static int tab_pages(void)
{
    bool has_phones = c.first[c.tab] <= c.phone_page && c.phone_page < c.first[c.tab] + c.pages[c.tab];
    return c.pages[c.tab] - (has_phones ? CAMERA_PHONE_PAGES - c.phones : 0);
}

static void update_pager(void)
{
    int k = current_page(), n = tab_pages();
    int ph = c.first[c.tab] + k - c.phone_page; /* the phone-only page on show: the entries show its streams */
    if (c.phone_page >= 0 && ph >= 0 && ph < CAMERA_PHONE_PAGES) {
        ui_model_phone_page(ph);
    }
    for (int p = 0; p < c.pages[c.tab]; p++) {
        lv_obj_set_hidden(c.dot[p], p >= n); /* no dot for a page that is not there */
    }
    for (int p = 0; p < n; p++) {
        const ui_tokens_t *tk = ui_kit_tokens();
        lv_obj_set_style_bg_color(c.dot[p], lv_color_hex(p == k ? tk->text : tk->level[UI_LEVEL_NEUTRAL]), 0);
    }
    char buf[96];
    snprintf(buf, sizeof buf, "%d / %d   %s", k + 1, n, ui_text(camera_pages[c.first[c.tab] + k].title));
    lv_label_set_text(c.title, buf);
    if (k == 0) {
        lv_obj_add_state(c.prev, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(c.prev, LV_STATE_DISABLED);
    }
    if (k == n - 1) {
        lv_obj_add_state(c.next, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(c.next, LV_STATE_DISABLED);
    }
}

static void build_page(int k)
{
    if (k >= 0 && k < tab_pages() && !c.built[k]) {
        const camera_page_t *pg = &camera_pages[c.first[c.tab] + k];
        ui_perf_build_page(pg->id, pg->build, c.tile[k], ui_kit_tokens());
        c.built[k] = true;
    }
}

static void drop_others(int keep)
{
    for (int k = 0; k < c.pages[c.tab]; k++) {
        if (k != keep && c.built[k]) {
            lv_obj_clean(c.tile[k]); /* its widgets and their bindings */
            c.built[k] = false;
        }
    }
}

static void go_page(int k, lv_anim_enable_t anim)
{
    if (k >= 0 && k < tab_pages()) {
        if (!anim) {
            drop_others(k); /* a jump never holds two pages: the old one goes first */
        }
        build_page(k);
        lv_tileview_set_tile_by_index(c.tiles, (uint32_t)k, 0, anim);
        if (!anim) {
            drop_others(k); /* with a slide, the page leaving stays until the slide ends */
        }
        update_pager();
    }
}

static void on_tile(lv_event_t *e)
{
    update_pager(); /* a swipe ended on another page */
}

/* A slide is under way (finger or animation): build the pages coming into view. */
static void on_scroll(lv_event_t *e)
{
    int32_t w = lv_obj_get_width(c.tiles), x = lv_obj_get_scroll_x(c.tiles);
    if (w > 0 && x >= 0) {
        build_page((int)(x / w));
        build_page((int)((x + w - 1) / w));
    }
}

/* The slide ended (the tileview has picked its tile by now): keep only that page. */
static void on_scroll_end(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    if (indev && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) {
        return; /* the finger stopped but is still down: the slide goes on */
    }
    int k = current_page();
    build_page(k);
    drop_others(k);
    update_pager();
}

static void on_prev(lv_event_t *e)
{
    go_page(current_page() - 1, UI_PAGE_ANIM);
}

static void on_next(lv_event_t *e)
{
    go_page(current_page() + 1, UI_PAGE_ANIM);
}

static lv_obj_t *arrow(lv_obj_t *parent, const char *symbol, lv_event_cb_t cb)
{
    lv_obj_t *b = camera_big_button(parent, symbol, ui_kit_tokens()->control, CAM_ARROW_W, lv_pct(100));
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

/* The film's plan lists more or fewer phone-only streams (ADR-0019, ADR-0025): LIVE's last pages come or go.
 * Their tiles stay (the tileview's columns never move) but are hidden while unused: a hidden tile is not part
 * of what the pages scroll through. The operator on a page that goes moves to the last phone page left, or
 * to the first page. target: the tiles. */
static void phones_observer(lv_observer_t *o, lv_subject_t *s)
{
    int k0 = c.phone_page - c.first[c.tab];
    int32_t n = lv_subject_get_int(s);
    c.phones = n < 0 ? 0 : n > CAMERA_PHONE_PAGES ? CAMERA_PHONE_PAGES : (int)n;
    for (int k = 0; k < CAMERA_PHONE_PAGES; k++) {
        lv_obj_set_hidden(c.tile[k0 + k], k >= c.phones);
    }
    if (current_page() >= k0 + c.phones) {
        go_page(c.phones ? k0 + c.phones - 1 : 0, LV_ANIM_OFF);
    }
    update_pager();
}

static void build_pager(lv_obj_t *body)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_gap(body, 8, 0);

    c.prev = arrow(body, LV_SYMBOL_LEFT, on_prev);
    lv_obj_t *mid = ui_box(body, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_height(mid, lv_pct(100));
    lv_obj_set_flex_grow(mid, 1);
    lv_obj_set_style_pad_gap(mid, 4, 0);

    c.tiles = lv_tileview_create(mid);
    lv_obj_set_width(c.tiles, lv_pct(100));
    lv_obj_set_flex_grow(c.tiles, 1);
    lv_obj_set_style_bg_opa(c.tiles, LV_OPA_TRANSP, 0);
    ui_scrollbar_off(c.tiles);
    memset(c.built, 0, sizeof c.built);
    bool phones = false;
    for (int k = 0; k < c.pages[c.tab]; k++) { /* empty: a page is built when it comes into view */
        lv_obj_t *tile = c.tile[k] = lv_tileview_add_tile(c.tiles, (uint8_t)k, 0, LV_DIR_HOR);
        lv_obj_set_style_pad_all(tile, 12, 0);
        ui_scrollbar_off(tile);
        phones |= c.first[c.tab] + k == c.phone_page;
    }
    lv_obj_add_event_cb(c.tiles, on_tile, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(c.tiles, on_scroll, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(c.tiles, on_scroll_end, LV_EVENT_SCROLL_END, NULL);

    /* Page dots and "2 / 3  Title" under the page. */
    lv_obj_t *bar = ui_box(mid, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(bar, lv_pct(100), CAM_DOTS_H);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(bar, 12, 0);
    for (int p = 0; p < c.pages[c.tab]; p++) {
        lv_obj_t *dot = lv_obj_create(bar);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 16, 16);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        c.dot[p] = dot;
    }
    c.title = ui_label(bar, tk->font_m, tk->dim, "");
    lv_obj_set_style_margin_left(c.title, 12, 0);

    c.next = arrow(body, LV_SYMBOL_RIGHT, on_next);
    c.phones = 0;
    if (phones) { /* the tab with the phone-only streams' pages: hidden now, unless the plan has some */
        lv_subject_add_observer_obj(ui_subject(UI_PS_PAGES, 0), phones_observer, c.tiles, NULL);
    }
    build_page(0);
    update_pager();
}

/* ------------------------------------------------------------------------- */
/* Main tabs                                                                  */
/* ------------------------------------------------------------------------- */

static void select_tab(int tab)
{
    for (int t = 0; t < CAMERA_TABS; t++) {
        if (t == tab) {
            lv_obj_add_state(c.tab_btn[t], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(c.tab_btn[t], LV_STATE_CHECKED);
        }
    }
    if (tab == c.tab) {
        return;
    }
    lv_obj_clean(c.content); /* the old tab's pages and their bindings */
    c.tab = tab;
    lv_obj_t *body = ui_box(c.content, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1); /* all of the content, or what the now-playing band leaves */
    build_pager(body);
    if (tab == 0) {
        lv_subject_add_observer_obj(ui_subject(UI_NP_SHOWN, 0), np_observer, body, NULL);
    }
}

static void on_tab(lv_event_t *e)
{
    select_tab((int)(intptr_t)lv_event_get_user_data(e));
}

static lv_obj_t *tab_button(lv_obj_t *parent, int tab)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *b = lv_button_create(parent); /* not checkable: only select_tab() sets LV_STATE_CHECKED */
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(tk->bar), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(tk->control), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, lv_color_hex(tk->dim), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(tk->text), LV_STATE_CHECKED);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(b, 5, 0); /* in both states: the label does not jump */
    lv_obj_set_style_border_color(b, lv_color_hex(tk->bar), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(tk->primary), LV_STATE_CHECKED);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, tk->font_l, 0);
    lv_label_set_text_fmt(l, "%s  %s", camera_tab_icons[tab], ui_text(camera_tab_names[tab]));
    lv_obj_center(l);
    lv_obj_set_height(b, lv_pct(100));
    lv_obj_set_flex_grow(b, 1);
    lv_obj_add_event_cb(b, on_tab, LV_EVENT_CLICKED, (void *)(intptr_t)tab);
    return b;
}

void camera_build(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk)
{
    memset(&c, 0, sizeof c);
    c.tab = -1;
    c.phone_page = -1;
    for (int p = 0; p < CAMERA_PAGES; p++) {
        if (strcmp(camera_pages[p].id, CAMERA_PHONE_PAGE) == 0) {
            c.phone_page = p;
        }
    }
    for (int p = CAMERA_PAGES - 1; p >= 0; p--) {
        c.first[camera_pages[p].tab] = p;
        c.pages[camera_pages[p].tab]++;
    }

    ui_kit_begin(disp, scr, tk);
    lv_obj_set_style_bg_color(scr, lv_color_hex(tk->bg), 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_pad_row(scr, 0, 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *tabs = ui_box(scr, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(tabs, lv_pct(100), CAM_TAB_H);
    lv_obj_set_style_bg_opa(tabs, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(tabs, lv_color_hex(tk->bar), 0);
    lv_obj_set_style_pad_gap(tabs, 2, 0);
    for (int t = 0; t < CAMERA_TABS; t++) {
        c.tab_btn[t] = tab_button(tabs, t);
    }

    c.content = ui_box(scr, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_width(c.content, lv_pct(100));
    lv_obj_set_flex_grow(c.content, 1);
    lv_obj_set_style_pad_all(c.content, 8, 0);

    build_strip(scr);
    select_tab(0);
    ui_confirm_host(scr, camera_big_button, tk->level[UI_LEVEL_NEUTRAL], tk->level[UI_LEVEL_WARN]); /* over every tab */
}

/* ------------------------------------------------------------------------- */

static void show_page(int p)
{
    if (p >= 0 && p < CAMERA_PAGES) {
        select_tab(camera_pages[p].tab);
        go_page(p - c.first[c.tab], LV_ANIM_OFF);
    }
}

static bool page_shown(int p)
{
    return p < c.phone_page || p >= c.phone_page + CAMERA_PHONE_PAGES || p - c.phone_page < c.phones;
}

static int page_now(void)
{
    return c.tab >= 0 ? c.first[c.tab] + current_page() : 0;
}

static const char *s_page_ids[CAMERA_PAGES];
static uint8_t s_page_roles[CAMERA_PAGES];

static void build_theme(lv_display_t *disp, lv_obj_t *scr)
{
    for (int p = 0; p < CAMERA_PAGES; p++) {
        s_page_ids[p] = camera_pages[p].id;
        s_page_roles[p] = (uint8_t)camera_pages[p].role;
        if (strcmp(camera_pages[p].id, "setup-4") == 0) {
            ui_route_set_page(p); /* where a ROUTE? badge leads */
        }
    }
    camera_build(disp, scr, &camera_tk);
}

const ui_theme_t ui_theme_camera = {
    .id = "camera",
    .label = UI_T_THEME_CAMERA,
    .build = build_theme,
    .pages = CAMERA_PAGES,
    .page_ids = s_page_ids,
    .page_roles = s_page_roles,
    .show_page = show_page,
    .page_shown = page_shown,
    .page_now = page_now,
};
