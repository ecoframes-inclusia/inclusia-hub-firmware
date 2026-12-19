/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "hifi-blue": tokens, shared pieces, the status bar, the bottom bar and the sliding pages
 * (hifi.h).
 */
#include "hifi.h"

#include <stdio.h>
#include <string.h>

#include "ui_confirm.h"
#include "ui_fonts.h"
#include "ui_perf.h"
#include "ui_route.h"
#include "ui_theme.h"

const ui_tokens_t hifi_tk = {
    .bg = 0x060C17,      /* deep navy */
    .panel = 0x0B1628,
    .text = 0xE8F1FF,    /* cool white */
    .dim = 0x7D92B0,     /* steel blue */
    .on_fill = 0xFFFFFF,
    .track = 0x0D1B30,   /* empty part of the meters */
    .bar = 0x060C17,
    .line = 0x1E3558,    /* the thin lines */
    .control = 0x0F2038,
    .level = {0x3B4F6E, 0x2FD1A5, 0xF2B84B, 0xFF5468},      /* grey-blue, teal, amber, red */
    .level_text = {0x7D92B0, 0x4FE6BD, 0xFFCA6E, 0xFF7B8A}, /* the same, brighter, as text */
    .primary = 0x3D9BFF,
    .secondary = HIFI_CYAN,
    .dark = true,
    .font_xl = &ui_font_hifi_xl,
    .font_l = &ui_font_hifi_l,
    .font_m = &ui_font_hifi_m,
    .radius = 12,
    .pad = 16,
    .gap = 12,
    .badge_radius = 20,
    .badge_pad_h = 14,
    .badge_pad_v = 4,
    .button_pad_h = 20,
    .button_pad_v = 12,
};

/* Only the page on show is built. A slide builds the page coming into view as soon as it starts
 * to show and drops the one that left when it ends: the SHOW page alone takes a good part of the
 * 128 KB LVGL heap. The tileview has two rows: the main pages (row 0) and the setup pages (row 1);
 * a slide stays in its row, the SETUP button jumps between them. */
static struct {
    lv_obj_t *tiles;
    lv_obj_t *tile[HIFI_PAGES];
    bool built[HIFI_PAGES];
    lv_obj_t *num, *title, *pager, *mode;
    int page;
    int last_main; /* where the SETUP button goes back to */
    bool jumping;  /* go_page() is moving the tileview: its scroll events are not a slide */
    int phones;    /* PHONE ONLY pages in the main row (UI_PS_PAGES: 0..HIFI_PHONE_PAGES) */
} h;

static bool in_setup(int page)
{
    return page >= HIFI_MAIN_PAGES;
}

/* The first page and the number of pages of the row that holds `page`. */
static int row_first(int page)
{
    return in_setup(page) ? HIFI_MAIN_PAGES : 0;
}

static int row_count(int page)
{
    return in_setup(page) ? HIFI_SETUP_PAGES : HIFI_MAIN_PAGES - (HIFI_PHONE_PAGES - h.phones);
}

/* The page is in its row now (a PHONE ONLY page only while the plan has its phone-only streams). */
static bool page_there(int page)
{
    return page < HIFI_PHONE_PAGE || page >= HIFI_PHONE_PAGE + HIFI_PHONE_PAGES || page - HIFI_PHONE_PAGE < h.phones;
}

/* ------------------------------------------------------------------------- */
/* Shared pieces                                                              */
/* ------------------------------------------------------------------------- */

lv_obj_t *hifi_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h_px)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h_px);
    lv_obj_set_style_radius(b, h_px / 2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_20, LV_STATE_CHECKED);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(tk->line), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(b, lv_color_hex(tk->level[UI_LEVEL_NEUTRAL]), LV_STATE_DISABLED);
    lv_obj_set_style_text_font(b, tk->font_m, 0);
    lv_obj_set_style_text_letter_space(b, 2, 0);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* The LED is drawn by the label itself, in its left padding: no extra objects. Its colour and
 * whether it is lit are kept in the label's user data (0x00RRGGBB, bit 24 = lit). */
static void led_draw(lv_event_t *e)
{
    lv_obj_t *l = lv_event_get_current_target_obj(e);
    uintptr_t u = (uintptr_t)lv_obj_get_user_data(l);
    lv_area_t a;
    lv_obj_get_coords(l, &a);
    int32_t x = a.x1 + lv_obj_get_style_pad_left(l, LV_PART_MAIN) - HIFI_LED_D - HIFI_LED_GAP;
    int32_t y = (a.y1 + a.y2 + 1 - HIFI_LED_D) / 2;
    lv_area_t d = {x, y, x + HIFI_LED_D - 1, y + HIFI_LED_D - 1};
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.radius = LV_RADIUS_CIRCLE;
    r.bg_color = lv_color_hex((uint32_t)(u & 0xFFFFFF));
    r.bg_opa = u >> 24 ? LV_OPA_COVER : LV_OPA_TRANSP;
    r.border_color = r.bg_color;
    r.border_width = u >> 24 ? 0 : 1;
    r.border_opa = LV_OPA_COVER;
    lv_draw_rect(lv_event_get_layer(e), &r, &d);
}

lv_obj_t *hifi_led(lv_obj_t *parent, const lv_font_t *font, uint32_t text_color, const char *text)
{
    lv_obj_t *l = ui_label(parent, font, text_color, text);
    lv_obj_set_style_pad_left(l, HIFI_LED_D + HIFI_LED_GAP, 0);
    lv_obj_set_user_data(l, (void *)(uintptr_t)ui_kit_tokens()->line);
    lv_obj_add_event_cb(l, led_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    return l;
}

void hifi_led_set(lv_obj_t *led, uint32_t color, bool lit)
{
    uintptr_t u = (color & 0xFFFFFF) | (uintptr_t)lit << 24;
    if (u != (uintptr_t)lv_obj_get_user_data(led)) {
        lv_obj_set_user_data(led, (void *)u);
        lv_obj_invalidate(led);
    }
}

/* user_data: 1 = outlined pill (outline and text follow the level too). */
static void pill_observer(lv_observer_t *o, lv_subject_t *s)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *l = lv_observer_get_target_obj(o);
    int32_t v = lv_subject_get_int(s);
    int lvl = v < 0 ? 0 : v >= UI_LEVELS ? UI_LEVELS - 1 : (int)v;
    hifi_led_set(l, tk->level[lvl], true);
    if (lv_observer_get_user_data(o)) {
        lv_obj_set_style_border_color(l, lv_color_hex(tk->level[lvl]), 0);
        lv_obj_set_style_text_color(l, lv_color_hex(tk->level_text[lvl]), 0);
    }
}

static lv_obj_t *status_led(lv_obj_t *parent, ui_field_t text, ui_field_t level, int index, bool outline,
                            bool dim_text)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *l = hifi_led(parent, tk->font_m, dim_text ? tk->dim : tk->text, "-");
    lv_obj_set_style_text_letter_space(l, 1, 0);
    if (outline) {
        lv_obj_set_style_border_width(l, 1, 0);
        lv_obj_set_style_radius(l, tk->badge_radius, 0);
        lv_obj_set_style_pad_left(l, tk->badge_pad_h + HIFI_LED_D + HIFI_LED_GAP, 0);
        lv_obj_set_style_pad_right(l, tk->badge_pad_h, 0);
        lv_obj_set_style_pad_ver(l, 5, 0);
    }
    ui_bind_text(l, text, index, "-");
    lv_subject_add_observer_obj(ui_subject(level, index), pill_observer, l, (void *)(uintptr_t)outline);
    return l;
}

lv_obj_t *hifi_pill(lv_obj_t *parent, ui_field_t text, ui_field_t level, int index)
{
    return status_led(parent, text, level, index, true, false);
}

lv_obj_t *hifi_status(lv_obj_t *parent, ui_field_t text, ui_field_t level, int index, bool dim_text)
{
    return status_led(parent, text, level, index, false, dim_text);
}

lv_obj_t *hifi_caps(lv_obj_t *parent, const char *text)
{
    lv_obj_t *l = ui_label(parent, ui_kit_tokens()->font_m, ui_kit_tokens()->dim, text);
    lv_obj_set_style_text_letter_space(l, 2, 0);
    return l;
}

lv_obj_t *hifi_row(lv_obj_t *parent, const char *label)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *r = ui_box(parent, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_ver(r, 6, 0);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(tk->line), 0);
    lv_obj_set_width(hifi_caps(r, label), HIFI_LABEL_W);
    return r;
}

lv_obj_t *hifi_value(lv_obj_t *row, const lv_font_t *font, ui_field_t f, int index)
{
    lv_obj_t *l = ui_label(row, font, ui_kit_tokens()->text, "-");
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    ui_bind_text(l, f, index, "-");
    return l;
}

lv_obj_t *hifi_title(lv_obj_t *page, const char *title, const char *sub)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(r, 18, 0);
    lv_obj_set_style_pad_bottom(r, 6, 0);
    ui_label(r, tk->font_xl, tk->text, title);
    lv_obj_t *s = ui_label(r, tk->font_m, tk->dim, sub);
    lv_obj_set_style_text_letter_space(s, 2, 0);
    lv_obj_set_flex_grow(s, 1);
    return r;
}

void hifi_segments(lv_obj_t *m, int32_t h_px)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_set_size(m, lv_pct(100), h_px);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_set_style_pad_gap(m, 14, 0);
    lv_obj_set_style_text_font(m, tk->font_l, 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(tk->primary), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(m, LV_OPA_20, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_width(m, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(m, lv_color_hex(tk->line), LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 2, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(m, lv_color_hex(tk->primary), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(tk->dim), LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, lv_color_hex(tk->text), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(m, lv_color_hex(tk->line), LV_PART_ITEMS | LV_STATE_DISABLED); /* show mode */
    lv_obj_set_style_text_color(m, lv_color_hex(tk->level[UI_LEVEL_NEUTRAL]), LV_PART_ITEMS | LV_STATE_DISABLED);
    lv_obj_set_style_radius(m, h_px / 2, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(m, 0, LV_PART_ITEMS);
}

/* ------------------------------------------------------------------------- */
/* Status bar: page number and title; on air, broadcasts, USB, uptime         */
/* ------------------------------------------------------------------------- */

static lv_obj_t *vline(lv_obj_t *parent, int32_t len)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 1, len);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(ui_kit_tokens()->line), 0);
    return o;
}

static void build_top(lv_obj_t *scr, const ui_tokens_t *tk)
{
    lv_obj_t *t = ui_box(scr, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(t, lv_pct(100), HIFI_TOP_H);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(t, HIFI_PAD_X, 0);
    lv_obj_set_style_pad_gap(t, 16, 0);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(tk->line), 0);

    h.num = ui_label(t, tk->font_l, tk->primary, "01");
    h.title = ui_label(t, tk->font_m, tk->text, "");
    lv_obj_set_style_text_letter_space(h.title, 3, 0);
    lv_obj_set_flex_grow(h.title, 1);

    hifi_status(t, UI_AIR_TEXT, UI_AIR_LEVEL, 0, false);
    for (int i = 0; i < UI_NB; i++) {
        hifi_status(t, UI_BC_SHORT, UI_BC_BADGE_LEVEL, i, true);
    }
    vline(t, 28);
    hifi_status(t, UI_USB_SHORT, UI_USB_LEVEL, 0, true);
    vline(t, 28);
    lv_obj_t *up = ui_label(t, tk->font_l, tk->text, "");
    lv_obj_set_style_min_width(up, 150, 0); /* Manrope's digits differ in width: the bar keeps still */
    lv_obj_set_style_text_align(up, LV_TEXT_ALIGN_RIGHT, 0);
    ui_bind_text(up, UI_UPTIME_TEXT, 0, NULL);
}

/* ------------------------------------------------------------------------- */
/* The pages                                                                  */
/* ------------------------------------------------------------------------- */

static void build_page(int k)
{
    if (k >= 0 && k < HIFI_PAGES && !h.built[k]) {
        ui_perf_build_page(hifi_pages[k].id, hifi_pages[k].build, h.tile[k], ui_kit_tokens());
        h.built[k] = true;
    }
}

static void drop_others(int keep)
{
    for (int k = 0; k < HIFI_PAGES; k++) {
        if (k != keep && h.built[k]) {
            lv_obj_clean(h.tile[k]); /* its widgets and their bindings */
            h.built[k] = false;
        }
    }
}

static void go_page(int page, lv_anim_enable_t anim)
{
    if (page < 0 || page >= HIFI_PAGES || !page_there(page)) {
        return;
    }
    if (in_setup(page) != in_setup(h.page)) {
        anim = LV_ANIM_OFF; /* between the rows: a jump, not a slide */
    }
    if (!anim) {
        drop_others(page); /* a jump never holds two pages: the old one goes first */
    }
    build_page(page);
    h.page = page;
    if (!in_setup(page)) {
        h.last_main = page;
    }
    int col = page - row_first(page);
    uint32_t row = in_setup(page) ? 1 : 0;
    /* A jump between the rows scrolls sideways, then down: half-way the tileview takes the tile
     * under the middle of the view (another page) for the new one. Ignore the scroll events of the
     * jump, and name the tile once more when it is there. */
    h.jumping = !anim;
    lv_tileview_set_tile_by_index(h.tiles, (uint32_t)col, row, anim);
    if (!anim) {
        lv_tileview_set_tile_by_index(h.tiles, (uint32_t)col, row, LV_ANIM_OFF);
        h.jumping = false;
        drop_others(page); /* with a slide, the page leaving stays until the slide ends */
    }
    lv_label_set_text_fmt(h.num, in_setup(page) ? "S%d" : "%02d", col + 1);
    lv_label_set_text(h.title, ui_text(hifi_pages[page].title));
    lv_obj_set_state(h.mode, LV_STATE_CHECKED, in_setup(page)); /* the SETUP button lit */
    lv_obj_invalidate(h.pager);
    if (page >= HIFI_PHONE_PAGE && page < HIFI_PHONE_PAGE + HIFI_PHONE_PAGES) {
        ui_model_phone_page(page - HIFI_PHONE_PAGE); /* a slide back from the next one: its streams again */
    }
}

/* A slide is under way (finger or animation): build the pages of this row coming into view. */
static void on_scroll(lv_event_t *e)
{
    if (h.jumping) {
        return;
    }
    int32_t w = lv_obj_get_width(h.tiles);
    int32_t x = lv_obj_get_scroll_x(h.tiles);
    int first = row_first(h.page), n = row_count(h.page);
    if (w > 0 && x >= 0) {
        int left = (int)(x / w), right = (int)((x + w - 1) / w);
        if (left < n) {
            build_page(first + left);
        }
        if (right < n) {
            build_page(first + right);
        }
    }
}

/* The slide ended (the tileview has picked its tile by now): keep only that page. */
static void on_scroll_end(lv_event_t *e)
{
    if (h.jumping) {
        return;
    }
    lv_indev_t *indev = lv_indev_active();
    if (indev && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) {
        return; /* the finger stopped but is still down: the slide goes on */
    }
    lv_obj_t *tile = lv_tileview_get_tile_active(h.tiles);
    int page = tile ? (int)lv_obj_get_index(tile) : h.page;
    build_page(page);
    drop_others(page);
    if (page != h.page) {
        go_page(page, LV_ANIM_OFF); /* number, title and page lines */
    } else if (page >= HIFI_PHONE_PAGE && page < HIFI_PHONE_PAGE + HIFI_PHONE_PAGES) {
        ui_model_phone_page(page - HIFI_PHONE_PAGE); /* a slide that came back: its streams again */
    }
}

/* ------------------------------------------------------------------------- */
/* Bottom bar: mode, page lines, START, STOP                                  */
/* ------------------------------------------------------------------------- */

#define PAGER_SLOT 52 /* a finger-sized target around each thin line */

static int32_t pager_x0(const lv_area_t *a)
{
    return (a->x1 + a->x2 + 1 - PAGER_SLOT * row_count(h.page)) / 2;
}

/* One line per page of the row on show, the page on show long and cyan: drawn without
 * objects. */
static void pager_draw(lv_event_t *e)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t x0 = pager_x0(&a), cy = (a.y1 + a.y2) / 2;
    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    f.radius = 2;
    for (int k = 0; k < row_count(h.page); k++) {
        bool on = row_first(h.page) + k == h.page;
        int32_t w = on ? 44 : 22, t = on ? 4 : 2;
        int32_t x = x0 + PAGER_SLOT * k + (PAGER_SLOT - w) / 2, y = cy - t / 2;
        lv_area_t r = {x, y, x + w - 1, y + t - 1};
        f.color = lv_color_hex(on ? HIFI_CYAN : tk->dim);
        lv_draw_fill(lv_event_get_layer(e), &f, &r);
    }
}

/* A tap on the page lines or the mode button: slide to a neighbour, jump anywhere else. */
static void jump(int page)
{
    go_page(page, page == h.page - 1 || page == h.page + 1 ? UI_PAGE_ANIM : LV_ANIM_OFF);
}

static void pager_clicked(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t dx = p.x - pager_x0(&a);
    if (dx >= 0 && dx < PAGER_SLOT * row_count(h.page)) {
        jump(row_first(h.page) + (int)(dx / PAGER_SLOT));
    }
}

/* The film's plan lists more or fewer phone-only streams (ADR-0019, ADR-0025): PHONE ONLY pages come into
 * the main row or leave it. Their tiles stay (the tileview's columns never move) but are hidden: a hidden
 * tile is not part of what the row scrolls through. The operator on a page that goes moves to the last
 * PHONE ONLY page left, or to SHOW without one. target: the page lines. */
static void phones_observer(lv_observer_t *o, lv_subject_t *s)
{
    int32_t n = lv_subject_get_int(s);
    h.phones = n < 0 ? 0 : n > HIFI_PHONE_PAGES ? HIFI_PHONE_PAGES : (int)n;
    int back = h.phones ? HIFI_PHONE_PAGE + h.phones - 1 : 0;
    for (int k = 0; k < HIFI_PHONE_PAGES; k++) {
        lv_obj_set_hidden(h.tile[HIFI_PHONE_PAGE + k], k >= h.phones);
    }
    if (!page_there(h.last_main)) {
        h.last_main = back;
    }
    if (!page_there(h.page)) {
        go_page(back, LV_ANIM_OFF);
    }
    lv_obj_invalidate(h.pager);
}

/* The SETUP button opens the setup pages; a second tap brings back the page it came from. In
 * show mode it reads SHOW MODE (in red) and does the same: brightness stays usable there. */
static void mode_clicked(lv_event_t *e)
{
    go_page(in_setup(h.page) ? h.last_main : HIFI_MAIN_PAGES, LV_ANIM_OFF);
}

static void mode_observer(lv_observer_t *o, lv_subject_t *s)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *b = lv_observer_get_target_obj(o);
    bool show = lv_subject_get_int(s) != 0;
    uint32_t accent = show ? tk->level[UI_LEVEL_ERROR] : tk->primary;
    lv_label_set_text(b, show ? TR(HIFI_MODE_SHOW) : TR(HIFI_MODE_SETUP));
    lv_obj_set_style_border_color(b, lv_color_hex(show ? accent : tk->line), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(show ? tk->level_text[UI_LEVEL_ERROR] : tk->dim), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(accent), 0); /* the fill while pressed or open */
    lv_obj_set_style_border_color(b, lv_color_hex(accent), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, lv_color_hex(show ? tk->level_text[UI_LEVEL_ERROR] : tk->text),
                                LV_STATE_CHECKED);
}

static void build_bottom(lv_obj_t *scr, const ui_tokens_t *tk)
{
    lv_obj_t *b = ui_box(scr, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(b, lv_pct(100), HIFI_BOTTOM_H);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(b, HIFI_PAD_X, 0);
    lv_obj_set_style_pad_gap(b, 16, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(tk->line), 0);

    /* The SETUP button, which also shows the mode: SETUP, or SHOW MODE in red. Lit while the setup
     * pages are open. */
    lv_obj_t *mode = h.mode = ui_label(b, tk->font_m, tk->dim, TR(HIFI_MODE_SETUP));
    lv_obj_set_style_text_letter_space(mode, 2, 0);
    lv_obj_set_style_border_width(mode, 1, 0);
    lv_obj_set_style_radius(mode, tk->badge_radius, 0);
    lv_obj_set_style_pad_hor(mode, 16, 0);
    lv_obj_set_style_pad_ver(mode, 8, 0);
    lv_obj_set_width(mode, 170);
    lv_obj_set_style_text_align(mode, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_opa(mode, LV_OPA_20, LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(mode, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_set_clickable(mode, true);
    lv_obj_set_ext_click_area(mode, 12); /* 64 px high for a finger */
    lv_obj_add_event_cb(mode, mode_clicked, LV_EVENT_CLICKED, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), mode_observer, mode, NULL);

    h.pager = lv_obj_create(b);
    lv_obj_remove_style_all(h.pager);
    lv_obj_set_height(h.pager, HIFI_BOTTOM_H);
    lv_obj_set_flex_grow(h.pager, 1);
    lv_obj_set_clickable(h.pager, true);
    lv_obj_add_event_cb(h.pager, pager_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(h.pager, pager_clicked, LV_EVENT_CLICKED, NULL);

    ui_connect(hifi_button(b, TR(COMMON_START), tk->level[UI_LEVEL_OK], 150, HIFI_BUTTON_H), UI_ACT_START);
    ui_connect(hifi_button(b, TR(COMMON_STOP_HOLD), tk->level[UI_LEVEL_ERROR], 170, HIFI_BUTTON_H), UI_ACT_STOP);
}

/* ------------------------------------------------------------------------- */

void hifi_build(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk)
{
    memset(&h, 0, sizeof h);
    ui_kit_begin(disp, scr, tk);
    lv_obj_set_style_bg_color(scr, lv_color_hex(tk->bg), 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_pad_row(scr, 0, 0);
    lv_obj_set_scrollable(scr, false);

    build_top(scr, tk);

    h.tiles = lv_tileview_create(scr);
    lv_obj_set_width(h.tiles, lv_pct(100));
    lv_obj_set_flex_grow(h.tiles, 1);
    lv_obj_set_style_bg_opa(h.tiles, LV_OPA_TRANSP, 0);
    ui_scrollbar_off(h.tiles);
    for (int k = 0; k < HIFI_PAGES; k++) { /* with every page of a row: PHONE ONLY's tiles are hidden when not used */
        int col = k - row_first(k), n = in_setup(k) ? HIFI_SETUP_PAGES : HIFI_MAIN_PAGES;
        lv_dir_t dir = n == 1 ? LV_DIR_NONE : col == 0 ? LV_DIR_RIGHT : col == n - 1 ? LV_DIR_LEFT : LV_DIR_HOR;
        h.tile[k] = lv_tileview_add_tile(h.tiles, (uint8_t)col, in_setup(k) ? 1 : 0, dir);
        lv_obj_set_style_pad_hor(h.tile[k], HIFI_PAD_X, 0);
        lv_obj_set_style_pad_ver(h.tile[k], HIFI_PAGE_Y, 0);
        ui_scrollbar_off(h.tile[k]);
    }
    lv_obj_add_event_cb(h.tiles, on_scroll, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(h.tiles, on_scroll_end, LV_EVENT_SCROLL_END, NULL);

    build_bottom(scr, tk);
    lv_subject_add_observer_obj(ui_subject(UI_PS_PAGES, 0), phones_observer, h.pager, NULL); /* hides them now */
    for (int k = 0; k < HIFI_PAGES; k++) {
        if (strcmp(hifi_pages[k].id, "router") == 0) {
            ui_route_set_page(k); /* where a ROUTE notice leads */
        }
    }
    go_page(0, LV_ANIM_OFF);
    ui_confirm_host(scr, hifi_button, tk->dim, tk->level[UI_LEVEL_WARN]); /* over every page, last */
}

static void build(lv_display_t *disp, lv_obj_t *scr)
{
    hifi_build(disp, scr, &hifi_tk);
}

static void show_page(int page)
{
    go_page(page, LV_ANIM_OFF);
}

static bool page_shown(int page)
{
    return page_there(page);
}

static int page_now(void)
{
    return h.page;
}

static const char *s_ids[HIFI_PAGES];
static uint8_t s_roles[HIFI_PAGES];

static void build_theme(lv_display_t *disp, lv_obj_t *scr)
{
    for (int k = 0; k < HIFI_PAGES; k++) {
        s_ids[k] = hifi_pages[k].id;
        s_roles[k] = (uint8_t)hifi_pages[k].role;
    }
    build(disp, scr);
}

const ui_theme_t ui_theme_hifi_blue = {
    .id = "hifi-blue",
    .label = UI_T_THEME_HIFI_BLUE,
    .build = build_theme,
    .pages = HIFI_PAGES,
    .page_ids = s_ids,
    .page_roles = s_roles,
    .show_page = show_page,
    .page_shown = page_shown,
    .page_now = page_now,
};
