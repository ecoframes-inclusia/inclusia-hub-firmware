/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": FILM (plan section 3.2): what the Show Player reports: state, title, the big time, timecode and progress;
 * the versions of this film, captions, the next film and the player. On today's kit it is seen between films (the screen is
 * dark while a film plays); on the third P4 it runs during the film. The time refreshes 5 times a second at the most (R8).
 */
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"

/* Page coordinates. */
#define LEFT_W     720
#define PILL_Y     20
#define TITLE_Y    54
#define BIG_LINE   46
#define SUB_Y      102
#define HUGE_Y     132
#define HUGE_H     120
#define HUGE_W     460 /* "10:29:54" */
#define TIME_W     560
#define LABEL_Y    254
#define TIME_Y     280
#define BAR_Y      316
#define RIGHT_X    784
#define RIGHT_W    472
#define NOTE_Y     556
#define BLOCK_H    90
#define SEP        " \xC2\xB7 "

static struct {
    lv_obj_t *pill, *title, *sub, *huge, *label, *time, *bar, *bar_fill;
    lv_obj_t *versions, *captions, *next, *player;
    int shift;      /* a title on two lines moves what is under it */
    uint8_t ticks;
} s;

static hub_api_np_view_t s_np;

/* The model's alarm starts with LVGL's warning symbol, which this theme's fonts do not have: here its colour says it. */
static const char *without_symbol(const char *text)
{
    if ((unsigned char)text[0] == 0xEF && text[1] && text[2]) {
        text += 3;
        while (*text == ' ') {
            text++;
        }
    }
    return text;
}

static void clock_text(char *out, size_t size, uint32_t ms)
{
    const unsigned t = (unsigned)(ms / 1000);
    snprintf(out, size, "%u:%02u:%02u", t / 3600, t / 60 % 60, t % 60);
}

/* The title whole (R13): the large size on up to two lines, else the next one down. Sets what stands under it. */
static void set_title(const char *text)
{
    lv_point_t p;
    lv_text_get_size(&p, text, &ui_font_inc_big, 0, 0, LEFT_W, LV_TEXT_FLAG_NONE);
    const lv_font_t *font = p.y <= 2 * BIG_LINE ? &ui_font_inc_big : &ui_font_inc_xl;
    if (font != &ui_font_inc_big) {
        lv_text_get_size(&p, text, font, 0, 0, LEFT_W, LV_TEXT_FLAG_NONE);
    }
    inc_font(s.title, font);
    lv_obj_set_height(s.title, p.y);
    inc_set_text(s.title, text);
    const int shift = p.y > BIG_LINE ? (int)p.y - BIG_LINE : 0;
    if (shift != s.shift) {
        s.shift = shift;
        lv_obj_set_y(s.sub, SUB_Y + shift);
        lv_obj_set_y(s.huge, HUGE_Y + shift);
        lv_obj_set_y(s.label, LABEL_Y + shift);
        lv_obj_set_y(s.time, TIME_Y + shift);
        lv_obj_set_y(s.bar, BAR_Y + shift);
        lv_obj_set_y(s.bar_fill, BAR_Y + shift);
    }
}

void inc_film_tick(void)
{
    if (s.time == NULL || ++s.ticks % 2) {
        return;
    }
    const bool shown = ui_get_int(UI_NP_SHOWN, 0) != 0;
    char line[96] = "";
    if (shown) {
        size_t used = (size_t)snprintf(line, sizeof line, "%s", ui_get_str(UI_NP_TIME, 0));
        if (s_np.r.out_ms && used < sizeof line) {
            char t[16];
            clock_text(t, sizeof t, s_np.r.out_ms);
            used += (size_t)snprintf(line + used, sizeof line - used, "%s", used ? SEP : "");
            snprintf(line + used, sizeof line - used, TR(OV_FI_OUT), t);
        }
    }
    inc_set_text(s.time, line);
    inc_set_text(s.huge, shown ? ui_get_str(UI_NP_BIG, 0) : "");
    inc_text_color(s.huge, ui_get_int(UI_NP_BIG_LEVEL, 0) == UI_LEVEL_ERROR ? INC_ERR
                                                     : ui_get_int(UI_NP_BIG_LEVEL, 0) == UI_LEVEL_WARN ? INC_WARN
                                                                                                        : INC_TEXT);
    const bool bar = shown && ui_get_int(UI_NP_PROGRESS_SHOWN, 0);
    inc_hidden(s.bar, !bar);
    inc_hidden(s.bar_fill, !bar);
    if (bar) {
        lv_obj_set_width(s.bar_fill, (int32_t)ui_get_int(UI_NP_PROGRESS, 0) * LEFT_W / 1000);
    }
}

static void fill_versions(void)
{
    const ui_ov_t *ov = ui_ov_get();
    int versions = 0, stereo = 0, channels = 0;
    for (int c = 0; c < ov->vers.count; c++) {
        const ui_version_t *v = &ov->vers.v[c];
        if (v->used) {
            versions++;
            stereo += v->stereo;
            channels += v->ch2 >= 0 ? 2 : 1;
        }
    }
    char t[96];
    snprintf(t, sizeof t, TR(OV_FI_VERSIONS), versions, channels, stereo);
    inc_set_text(s.versions, t);
}

static void fill_captions(void)
{
    const hub_ui_captions_t *cc = ui_ov_captions();
    char t[224] = "";
    size_t n = 0;
    for (int i = 0; cc->accepts && i < HUB_API_CC_SESSIONS && n < sizeof t; i++) {
        if (cc->session[i].used) {
            n += (size_t)snprintf(t + n, sizeof t - n, "%s%s", n ? ", " : "", cc->session[i].label);
        }
    }
    inc_set_text(s.captions, t[0] ? t : TR(OV_PH_NONE));
}

void inc_film_slow(void)
{
    if (s.pill == NULL) {
        return;
    }
    const hub_ui_ops_t *ops = ui_ov_ops();
    const bool have = ops && ops->get_now_playing && ops->get_now_playing(&s_np);
    const bool shown = ui_get_int(UI_NP_SHOWN, 0) != 0 && have;

    inc_hidden(s.pill, !shown);
    if (shown) {
        inc_pill_set(s.pill, ui_get_str(UI_NP_STATE, 0), inc_level_color((int)ui_get_int(UI_NP_STATE_LEVEL, 0)));
    }
    set_title(shown ? ui_get_str(UI_NP_TITLE, 0) : TR(OV_FILM_NONE));
    inc_text_color(s.title, shown ? INC_TEXT : INC_DIM);

    char t[192] = "";
    if (shown) {
        size_t used = 0;
        if (s_np.r.items) {
            used = (size_t)snprintf(t, sizeof t, TR(OV_FI_ITEM), (unsigned)s_np.r.item, (unsigned)s_np.r.items);
        }
        if (s_np.r.show[0] && used < sizeof t) {
            used += (size_t)snprintf(t + used, sizeof t - used, "%s%s", used ? SEP : "", s_np.r.show);
        }
        if (s_np.r.duration_ms && used < sizeof t) {
            char d[16];
            clock_text(d, sizeof d, s_np.r.duration_ms);
            snprintf(t + used, sizeof t - used, "%s%s", used ? SEP : "", d);
        }
    }
    inc_set_text(s.sub, t);
    inc_set_text(s.label, shown ? ui_get_str(UI_NP_BIG_LABEL, 0) : "");

    fill_versions();
    fill_captions();
    if (shown && s_np.r.next_title[0]) {
        if (s_np.r.next_at[0]) {
            snprintf(t, sizeof t, "%s" SEP "%s", s_np.r.next_title, s_np.r.next_at);
        } else {
            snprintf(t, sizeof t, "%s", s_np.r.next_title);
        }
    } else {
        snprintf(t, sizeof t, "%s", TR(OV_PH_NONE));
    }
    inc_set_text(s.next, t);
    /* The info line says what is wrong (stale, the player's alarm, two players); else that the player reports. */
    const bool warn = shown && ui_get_int(UI_NP_INFO_LEVEL, 0) != UI_LEVEL_NEUTRAL;
    inc_set_text(s.player, warn ? without_symbol(ui_get_str(UI_NP_INFO, 0)) : shown ? TR(OV_FI_REPORTING) : TR(OV_FI_NO_PLAYER));
    inc_text_color(s.player, warn ? INC_WARN : INC_TEXT);
    s.ticks = 1;
    inc_film_tick();
}

static lv_obj_t *block(lv_obj_t *page, int i, ui_text_t head)
{
    const int32_t y = PILL_Y + i * BLOCK_H;
    inc_rule(page, INC_LINE, RIGHT_X, y, RIGHT_W, 1);
    inc_caps(page, ui_text(head), RIGHT_X, y + 10, RIGHT_W);
    return inc_wrap(page, &ui_font_inc_l, INC_TEXT, RIGHT_X, y + 30, RIGHT_W, i == 3 ? 108 : 50);
}

void inc_film_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&s, 0, sizeof s);
    s.pill = inc_pill(page, INC_MARGIN, PILL_Y);
    s.title = inc_wrap(page, &ui_font_inc_big, INC_TEXT, INC_MARGIN, TITLE_Y, LEFT_W, BIG_LINE);
    s.sub = inc_label(page, &ui_font_inc_l, INC_DIM, INC_MARGIN, SUB_Y, LEFT_W, 22, LV_TEXT_ALIGN_LEFT);
    s.huge = inc_label(page, ui_font_inc_huge, INC_TEXT, INC_MARGIN, HUGE_Y, HUGE_W, HUGE_H, LV_TEXT_ALIGN_LEFT);
    s.label = inc_caps(page, "", INC_MARGIN, LABEL_Y, LEFT_W);
    s.time = inc_label(page, &ui_font_inc_l, INC_DIM, INC_MARGIN, TIME_Y, TIME_W, 22, LV_TEXT_ALIGN_LEFT);
    s.bar = inc_rule(page, INC_TRACK, INC_MARGIN, BAR_Y, LEFT_W, 4);
    s.bar_fill = inc_rule(page, INC_TEXT, INC_MARGIN, BAR_Y, 0, 4);

    s.versions = block(page, 0, UI_T_OV_FI_VERSIONS_HEAD);
    s.captions = block(page, 1, UI_T_OV_FI_CAPTIONS_HEAD);
    s.next = block(page, 2, UI_T_OV_FI_NEXT_HEAD);
    s.player = block(page, 3, UI_T_OV_FI_PLAYER_HEAD);

    lv_obj_t *note = inc_wrap(page, &ui_font_inc_m, INC_DIM, INC_MARGIN, NOTE_Y, INC_W - 2 * INC_MARGIN, 40);
    lv_label_set_text(note, TR(OV_FI_NOTE));
}
