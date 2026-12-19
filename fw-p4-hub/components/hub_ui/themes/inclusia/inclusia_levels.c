/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": the vertical levels, one object that draws every column (plan section 3.2, R7, R8, R13). A column per
 * version and per unused USB channel: a warning line, the bars (stereo two of 9 px, mono one of 20 px), the level, USB n,
 * the name in up to two lines, its role and its chips. Text on the flat page background only, nothing on a shape (R6).
 *
 * Why one object: 16 columns of labels would be about 130 objects, with their styles and bindings, and each would
 * take part in every layout. Here a change invalidates exactly its own rectangle (a bar's moved segments, a number's
 * box, a lamp), and the draw callback queues only what crosses the area being redrawn.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_fit.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_ov.h"
#include "ui_route.h"

/* Screen coordinates (the object covers the columns' part of the page). */
#define OBJ_Y      190
#define OBJ_H      (INC_H - INC_BOTTOM_H - OBJ_Y)
#define COLS_X     72
#define COLS_W     (INC_W - INC_MARGIN - COLS_X)
#define SCALE_X2   64   /* the scale's labels end here */
#define METER_TOP  228
#define SEG_PITCH  8    /* 6 px lit + 2 px gap: 30 segments in 240 px */
#define SEG_GAP    2
#define METER_H    (UI_METER_SEGS * SEG_PITCH)
#define METER_BOT  (METER_TOP + METER_H - 1)
#define TAG_Y      198  /* STEREO */
#define LAMP_Y     212  /* CLIP, SILENT, ROUTE? */
#define VALUE_Y    472
#define VALUE_H    38
#define VALUE_HALF_W 34 /* "L -17.0" at 14 px */
#define VALUE_MONO_Y (VALUE_Y + 8)
#define VALUE_MONO_H 24
#define USB_Y      512
#define NAME_Y     530  /* a two-line box, bottom-aligned, so the rows under it stay aligned */
#define NAME_LINE  19
#define ROLE_Y     570
#define CHIP_Y     588
#define CHIP_LINE  18
#define SEP_TOP    222
#define BAR_W      20   /* mono; stereo: 9 + 2 + 9 */
#define BAR_STEREO 9

#define NUMS_PER_TICK 4 /* numbers refresh in rotation, so one tick stays small (speed list P5) */

typedef struct {
    ui_meter_state_t drawn[2];
    char val[2][12];
    char usb[16];
    char role[32];
    ui_fit_t name;
    uint8_t lamp;            /* 0 CLIP dim, 1 CLIP, 2 SILENT, 3 ROUTE? */
    char chip[3][20];
    uint32_t chip_color[3];
} col_t;

static struct {
    lv_obj_t *obj;
    col_t col[UI_VERS_MAX];
    uint32_t gen;
    bool built;
    int next_num;
    int unfit;
} l;

static const lv_font_t *const k_name_font[4] = {&ui_font_inc_l, &ui_font_inc_m, &ui_font_inc_s, &ui_font_inc_xs}; /* 16, 14, 13, 12 px */

/* ---- geometry ---- */

static int32_t col_x(int c)
{
    const int n = ui_ov_get()->vers.count ? ui_ov_get()->vers.count : 1;
    return COLS_X + (int32_t)c * COLS_W / n;
}

static int32_t col_w(int c)
{
    return col_x(c + 1) - col_x(c);
}

static int32_t bar_x(int c, int side, bool stereo)
{
    const int32_t x0 = col_x(c) + (col_w(c) - BAR_W) / 2;
    return stereo && side == 1 ? x0 + BAR_STEREO + 2 : x0;
}

static int32_t bar_w(bool stereo)
{
    return stereo ? BAR_STEREO : BAR_W;
}

/* The top row of segment s (0 = bottom). */
static int32_t seg_top(int s)
{
    return METER_TOP + (UI_METER_SEGS - 1 - s) * SEG_PITCH;
}

/* The bottom row of segment s, without its gap. */
static int32_t seg_bot(int s)
{
    return seg_top(s) + SEG_PITCH - SEG_GAP - 1;
}

/* ---- drawing ---- */

#define fill inc_fill
#define text inc_text

static uint32_t seg_color(ui_seg_look_t look)
{
    /* The peak: 45 % of the zone's colour over the background, as one opaque colour (R6). */
    static const uint32_t colors[UI_SEG_LOOKS] = {
        [UI_SEG_TRACK] = INC_TRACK,      [UI_SEG_LOW] = INC_METER_LOW,     [UI_SEG_MID] = INC_METER_MID,
        [UI_SEG_HIGH] = INC_METER_HI,    [UI_SEG_LOW_PEAK] = 0x286041,     [UI_SEG_MID_PEAK] = 0x655A24,
        [UI_SEG_HIGH_PEAK] = 0x6A3120,   [UI_SEG_HOLD] = INC_HOLD,
    };
    return colors[look];
}

/* One bar, runs of one look as one fill: the gaps are drawn over all of them at once (draw_gaps). */
static void draw_bar(lv_layer_t *layer, const ui_meter_state_t *m, int32_t x, int32_t w)
{
    int start = 0;
    for (int s = 1; s <= UI_METER_SEGS; s++) {
        const ui_seg_look_t look = ui_meter_seg_look(m, start);
        if (s < UI_METER_SEGS && ui_meter_seg_look(m, s) == look) {
            continue;
        }
        fill(layer, seg_color(look), x, seg_top(s - 1), x + w - 1, seg_top(start) + SEG_PITCH - 1);
        start = s;
    }
}

static void draw_gaps(lv_layer_t *layer)
{
    for (int s = 0; s < UI_METER_SEGS; s++) {
        const int32_t y = seg_bot(s) + 1;
        fill(layer, INC_BG, COLS_X, y, COLS_X + COLS_W - 1, y + SEG_GAP - 1);
    }
}

static void draw_scale(lv_layer_t *layer)
{
    static const char *const labels[11] = {"0", "-6", "-12", "-18", "-24", "-30", "-36", "-42", "-48", "-54", "-60"};
    for (int k = 0; k <= 10; k++) {
        /* A line every 6 dB (three segments), in the gap above that segment; -6 and -18 in their zones' colours. */
        const int32_t y = METER_TOP + k * 3 * SEG_PITCH;
        const uint32_t color = k == 1 ? 0x8C4535 : k == 3 ? 0x857838 : INC_LINE;
        fill(layer, color, COLS_X, y - 1, COLS_X + COLS_W - 1, y - 1);
        text(layer, labels[k], &ui_font_inc_xs, INC_DIM, INC_MARGIN, y - 9, SCALE_X2, y + 8, LV_TEXT_ALIGN_RIGHT, 0);
    }
}

static void draw_column(lv_layer_t *layer, int c, const ui_ov_t *ov)
{
    const ui_version_t *v = &ov->vers.v[c];
    const ui_ov_col_t *d = &ov->col[c];
    const col_t *k = &l.col[c];
    const int32_t x1 = col_x(c), x2 = x1 + col_w(c) - 1;
    const uint32_t main = v->used ? INC_TEXT : INC_FAINT;

    if (v->stereo) {
        text(layer, TR(OV_STEREO), &ui_font_inc_xs, INC_ACCENT, x1, TAG_Y, x2, TAG_Y + 13, LV_TEXT_ALIGN_CENTER, 1);
    }
    static const uint32_t lamp_color[4] = {INC_FAINT, INC_ERR, INC_WARN, INC_WARN};
    const char *const lamp[4] = {TR(OV_CLIP), TR(OV_CLIP), TR(OV_SILENT), TR(OV_ROUTE)};
    text(layer, lamp[k->lamp], &ui_font_inc_xs, lamp_color[k->lamp], x1, LAMP_Y, x2, LAMP_Y + 13, LV_TEXT_ALIGN_CENTER, 1);

    if (v->stereo) {
        draw_bar(layer, &k->drawn[0], bar_x(c, 0, true), BAR_STEREO);
        draw_bar(layer, &k->drawn[1], bar_x(c, 1, true), BAR_STEREO);
        text(layer, k->val[0], &ui_font_inc_m, INC_TEXT, x1, VALUE_Y, x2, VALUE_Y + 18, LV_TEXT_ALIGN_CENTER, 0);
        text(layer, k->val[1], &ui_font_inc_m, INC_TEXT, x1, VALUE_Y + 18, x2, VALUE_Y + VALUE_H - 1, LV_TEXT_ALIGN_CENTER, 0);
    } else {
        draw_bar(layer, &k->drawn[0], bar_x(c, 0, false), BAR_W);
        text(layer, k->val[0], &ui_font_inc_num, main, x1, VALUE_Y + 8, x2, VALUE_Y + VALUE_H - 1, LV_TEXT_ALIGN_CENTER, 0);
    }
    text(layer, k->usb, &ui_font_inc_s, v->used ? INC_DIM : INC_FAINT, x1, USB_Y, x2, USB_Y + 16, LV_TEXT_ALIGN_CENTER, 0);

    if (v->used) {
        const lv_font_t *font = k_name_font[k->name.size];
        const int32_t lh = NAME_LINE;
        if (k->name.line2[0]) {
            text(layer, k->name.line1, font, INC_TEXT, x1, NAME_Y, x2, NAME_Y + lh - 1, LV_TEXT_ALIGN_CENTER, 0);
            text(layer, k->name.line2, font, INC_TEXT, x1, NAME_Y + lh, x2, NAME_Y + 2 * lh - 1, LV_TEXT_ALIGN_CENTER, 0);
        } else {
            text(layer, k->name.line1, font, INC_TEXT, x1, NAME_Y + lh, x2, NAME_Y + 2 * lh - 1, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
    text(layer, k->role, &ui_font_inc_s, INC_DIM, x1, ROLE_Y, x2, ROLE_Y + 16, LV_TEXT_ALIGN_CENTER, 0);
    for (int i = 0; i < 3; i++) {
        const int32_t y = CHIP_Y + i * CHIP_LINE;
        text(layer, k->chip[i], &ui_font_inc_s, k->chip_color[i], x1, y, x2, y + CHIP_LINE - 1, LV_TEXT_ALIGN_CENTER, 0);
    }
    (void)d;
}

static void levels_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const ui_ov_t *ov = ui_ov_get();
    const lv_area_t *clip = &layer->_clip_area;
    for (int c = 0; c < ov->vers.count; c++) {
        if (col_x(c) <= clip->x2 && col_x(c) + col_w(c) > clip->x1) { /* a tick redraws a few small areas of 16 columns */
            draw_column(layer, c, ov);
        }
    }
    draw_gaps(layer);
    draw_scale(layer);
    for (int c = 1; c < ov->vers.count; c++) {
        const int32_t x = col_x(c);
        fill(layer, INC_LINE, x, SEP_TOP, x, INC_H - INC_BOTTOM_H - 8);
    }
}

/* ---- the texts of a column: once per film, and when a chip changes ---- */

static int32_t fit_width(const char *s, size_t bytes, int size, void *ctx)
{
    (void)ctx;
    /* lv_text_get_size wants a terminated string. */
    char buf[UI_FIT_LINE_MAX * 2];
    bytes = bytes < sizeof buf - 1 ? bytes : sizeof buf - 1;
    memcpy(buf, s, bytes);
    buf[bytes] = '\0';
    lv_point_t p;
    lv_text_get_size(&p, buf, k_name_font[size], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

static const char *role_word(const ui_version_t *v)
{
    /* The name already says it ("Greek HOH"): the language code says more (plan section 3.2, R13). */
    if ((v->role == SHOW_ROLE_AD && strstr(v->name, "AD")) || (v->role == SHOW_ROLE_HOH && strstr(v->name, "HOH"))) {
        return v->lang;
    }
    switch (v->role) {
        case SHOW_ROLE_ORIGINAL:
            return TR(OV_ROLE_ORIGINAL);
        case SHOW_ROLE_DUB:
            return TR(OV_ROLE_DUB);
        case SHOW_ROLE_AD:
            return TR(OV_ROLE_AD);
        case SHOW_ROLE_HOH:
            return TR(OV_ROLE_HOH);
        case SHOW_ROLE_KIDS:
            return TR(OV_ROLE_KIDS);
        case SHOW_ROLE_EASY:
            return TR(OV_ROLE_EASY);
        case SHOW_ROLE_COMMENTARY:
            return TR(OV_ROLE_COMMENTARY);
        case SHOW_ROLE_SPOKEN:
            return TR(OV_ROLE_SPOKEN);
        default:
            return v->lang; /* not said: the language code */
    }
}

static void refit(void)
{
    const ui_ov_t *ov = ui_ov_get();
    l.unfit = 0;
    for (int c = 0; c < ov->vers.count; c++) {
        const ui_version_t *v = &ov->vers.v[c];
        col_t *k = &l.col[c];
        memset(k, 0, sizeof *k);
        if (v->ch2 >= 0) {
            snprintf(k->usb, sizeof k->usb, TR(OV_USB_TWO), v->ch + 1, v->ch2 + 1);
        } else {
            snprintf(k->usb, sizeof k->usb, TR(OV_USB_ONE), v->ch + 1);
        }
        if (v->used) {
            ui_fit_text(v->name, col_w(c) - 2, 4, fit_width, NULL, &k->name);
            l.unfit += !k->name.fits;
            snprintf(k->role, sizeof k->role, "%s", role_word(v));
        } else {
            snprintf(k->role, sizeof k->role, "%s", TR(OV_NOT_USED));
        }
        l.unfit += !inc_line_fits(k->usb, &ui_font_inc_s, col_w(c)) + !inc_line_fits(k->role, &ui_font_inc_s, col_w(c));
    }
    l.next_num = 0;
}

/* The number in a bar's box. Equal-width digits: only the box redraws (R8). */
static void format_value(char *out, size_t size, const char *prefix, float db, bool running, bool used)
{
    if (!used || !running || !(db > -60.0f)) {
        snprintf(out, size, "%s--", prefix);
    } else if (db < 0.0f) {
        snprintf(out, size, "%s\xE2\x88\x92%.1f", prefix, (double)-db); /* the minus sign */
    } else {
        snprintf(out, size, "%s%.1f", prefix, (double)db);
    }
}

static void invalidate(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    lv_area_t a = {x1, y1, x2, y2};
    lv_obj_invalidate_area(l.obj, &a);
}

static int32_t num_width(const char *s, size_t bytes)
{
    char b[12];
    bytes = bytes < sizeof b - 1 ? bytes : sizeof b - 1;
    memcpy(b, s, bytes);
    b[bytes] = '\0';
    lv_point_t p;
    lv_text_get_size(&p, b, &ui_font_inc_num, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

/* A mono column's number: only the characters that changed, so "-16.5" to "-16.7" redraws one digit and not its box of
 * 69 x 24 px. The font's digits are all one width and it has no kerning, so the text starts at the same place when its width
 * stays. 2 px either way: the centring's rounding. */
static void invalidate_number(int c, const char *was, const char *now)
{
    const int32_t mid = col_x(c) + col_w(c) / 2;
    const int32_t w_was = num_width(was, strlen(was)), w_now = num_width(now, strlen(now));
    int32_t x1, x2;
    if (w_was == w_now) {
        size_t same = 0;
        while (was[same] && was[same] == now[same]) {
            same++;
        }
        x1 = mid - w_now / 2 + num_width(now, same) - 2;
        x2 = mid + w_now / 2 + 2;
    } else {
        const int32_t half = (w_was > w_now ? w_was : w_now) / 2 + 2;
        x1 = mid - half;
        x2 = mid + half;
    }
    invalidate(x1, VALUE_MONO_Y, x2, VALUE_MONO_Y + VALUE_MONO_H - 1);
}

static void chips_of(int c, char chip[3][20], uint32_t color[3])
{
    const ui_ov_t *ov = ui_ov_get();
    const ui_version_t *v = &ov->vers.v[c];
    const ui_ov_col_t *d = &ov->col[c];
    int row = 0;
    memset(chip, 0, sizeof(char[3][20]));
    if (!v->used) {
        return;
    }
    if (v->board) {
        snprintf(chip[row], 20, UI_ICON_HEADPHONES " %c%d", v->board, v->slot + 1);
        color[row++] = d->air == UI_OV_AIR_ON ? INC_TEXT : d->air == UI_OV_AIR_NO_LINK ? INC_ERR : INC_WARN;
    }
    if (d->phones_known) {
        snprintf(chip[row], 20, UI_ICON_PHONE " %u", (unsigned)d->phones);
        color[row++] = INC_TEXT;
    }
    if (d->speaker && row < 3) {
        snprintf(chip[row], 20, "%s", UI_ICON_SPEAKER);
        color[row++] = INC_ACCENT;
    }
    if (d->line && row < 3) {
        snprintf(chip[row], 20, "%s", UI_ICON_LINE);
        color[row++] = INC_ACCENT;
    }
}

void inc_levels_slow(void)
{
    const ui_ov_t *ov = ui_ov_get();
    if (l.obj == NULL) {
        return;
    }
    if (!l.built || l.gen != ov->vers_gen) {
        l.built = true;
        l.gen = ov->vers_gen;
        refit();
        lv_obj_invalidate(l.obj);
    }
    for (int c = 0; c < ov->vers.count; c++) {
        col_t *k = &l.col[c];
        char chip[3][20];
        uint32_t color[3] = {0, 0, 0};
        chips_of(c, chip, color);
        if (memcmp(chip, k->chip, sizeof chip) != 0 || memcmp(color, k->chip_color, sizeof color) != 0) {
            memcpy(k->chip, chip, sizeof chip);
            memcpy(k->chip_color, color, sizeof color);
            invalidate(col_x(c), CHIP_Y, col_x(c) + col_w(c) - 1, CHIP_Y + 3 * CHIP_LINE - 1);
        }
    }
}

static bool ticking(const ui_ov_t *ov)
{
    return l.obj != NULL && l.built && l.gen == ov->vers_gen;
}

/* Column c's bars: their changed segments, one rectangle per bar. */
static void tick_bars(const ui_ov_t *ov, int c)
{
    const ui_version_t *v = &ov->vers.v[c];
    const ui_ov_col_t *d = &ov->col[c];
    col_t *k = &l.col[c];
    for (int side = 0; side < (v->stereo ? 2 : 1); side++) {
        int lo, hi;
        if (ui_meter_diff(&k->drawn[side], &d->meter[side], &lo, &hi)) {
            const int32_t x = bar_x(c, side, v->stereo);
            k->drawn[side] = d->meter[side];
            invalidate(x, seg_top(hi), x + bar_w(v->stereo) - 1, seg_bot(lo));
        }
    }
}

void inc_levels_bars(void)
{
    const ui_ov_t *ov = ui_ov_get();
    for (int c = 0; ticking(ov) && c < ov->vers.count; c++) {
        tick_bars(ov, c);
    }
}

/* Only what moved: a bar's changed segments, a number's box, a lamp. One rectangle per bar, so a tick stays well under
 * LVGL's 32 invalid areas (LV_INV_BUF_SIZE: more would redraw the whole screen). */
void inc_levels_tick(void)
{
    const ui_ov_t *ov = ui_ov_get();
    if (!ticking(ov)) {
        return;
    }
    for (int c = 0; c < ov->vers.count; c++) {
        const ui_ov_col_t *d = &ov->col[c];
        col_t *k = &l.col[c];
        tick_bars(ov, c);
        const uint8_t lamp = d->clip ? 1 : d->route ? 3 : d->silent ? 2 : 0;
        if (lamp != k->lamp) {
            k->lamp = lamp;
            invalidate(col_x(c), LAMP_Y, col_x(c) + col_w(c) - 1, LAMP_Y + 13);
        }
    }
    /* The numbers in rotation: each about 2.5 times a second at the most. */
    for (int i = 0; i < NUMS_PER_TICK && ov->vers.count; i++) {
        const int c = l.next_num;
        l.next_num = (l.next_num + 1) % ov->vers.count;
        const ui_version_t *v = &ov->vers.v[c];
        const ui_ov_col_t *d = &ov->col[c];
        col_t *k = &l.col[c];
        char val[2][12] = {"", ""};
        if (v->stereo) {
            format_value(val[0], sizeof val[0], "L ", d->rms_db[0], ov->running, true);
            format_value(val[1], sizeof val[1], "R ", d->rms_db[1], ov->running, true);
        } else {
            format_value(val[0], sizeof val[0], "", d->rms_db[0], ov->running, v->used);
        }
        if (memcmp(val, k->val, sizeof val) != 0) {
            if (v->stereo) {
                const int32_t mid = col_x(c) + col_w(c) / 2;
                invalidate(mid - VALUE_HALF_W, VALUE_Y, mid + VALUE_HALF_W, VALUE_Y + VALUE_H - 1);
            } else {
                invalidate_number(c, k->val[0], val[0]);
            }
            memcpy(k->val, val, sizeof val);
        }
    }
}

void inc_levels_sync(void)
{
    const ui_ov_t *ov = ui_ov_get();
    if (l.obj == NULL) {
        return;
    }
    inc_levels_slow();
    for (int c = 0; c <= ov->vers.count / NUMS_PER_TICK; c++) {
        inc_levels_tick();
    }
}

int inclusia_levels_unfit(void)
{
    return l.unfit;
}

/* A tap: on ROUTE? the channel router's suggestion (plan 3.2), elsewhere on a column its details. */
static void levels_clicked(lv_event_t *e)
{
    (void)e;
    const ui_ov_t *ov = ui_ov_get();
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (p.x < COLS_X || ov->vers.count == 0) {
        return;
    }
    const int c = (int)((p.x - COLS_X) * ov->vers.count / COLS_W);
    if (c < 0 || c >= ov->vers.count) {
        return;
    }
    if (p.y < METER_TOP && l.col[c].lamp == 3 && ov->vers.v[c].bcast >= 0) {
        ui_route_show(ov->vers.v[c].bcast);
    } else {
        inc_details_column(c);
    }
}

static void on_delete(lv_event_t *e)
{
    (void)e;
    l.obj = NULL;
}

lv_obj_t *inc_levels_create(lv_obj_t *page)
{
    memset(&l, 0, sizeof l);
    lv_obj_t *o = l.obj = lv_obj_create(page);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, 0, OBJ_Y - INC_TOP_H);
    lv_obj_set_size(o, INC_W, OBJ_H);
    lv_obj_set_clickable(o, true);
    lv_obj_set_scrollable(o, false);
    lv_obj_add_event_cb(o, levels_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(o, levels_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(o, on_delete, LV_EVENT_DELETE, NULL);
    return o;
}
