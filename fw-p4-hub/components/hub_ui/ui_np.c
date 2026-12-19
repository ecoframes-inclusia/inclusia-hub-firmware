/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_np - the now-playing strip's texts (ui_np.h). The words follow docs/control-api.md "How to show
 * it"; how they look is up to the theme.
 */
#include "ui_np.h"

#include <stdio.h>
#include <string.h>

#include "ui_lang.h"

#define SEP          " \xC2\xB7 "  /* " · " between the parts of a line, as ui_model.c */
#define SYMBOL_ALARM "\xEF\x81\xB1 " /* LV_SYMBOL_WARNING (in the fonts' Montserrat part) and a space */

static bool draws(ui_np_renders_fn renders, const char *s)
{
    return s[0] != 0 && (renders == NULL || renders(s));
}

/* A count down as H:MM:SS, rounded up: it shows 0:00:00 only when the time is up (a remaining time,
 * a countdown to the start). */
static void hms_up(uint32_t ms, char *buf, size_t len)
{
    hub_api_np_hms(ms > UINT32_MAX - 999u ? ms : ms + 999u, buf, len);
}

static void append(char *buf, size_t len, const char *part)
{
    size_t n = strlen(buf);
    if (part[0] != 0 && n + 1 < len) {
        snprintf(buf + n, len - n, "%s%s", n ? SEP : "", part);
    }
}

static void state_text(const hub_api_np_report_t *r, ui_np_text_t *out)
{
    static const struct {
        ui_text_t text;
        int level;
    } k[HUB_API_NP_STATES] = {
        [HUB_API_NP_OFF] = {UI_T_NP_OFF, UI_NP_NEUTRAL},
        [HUB_API_NP_PLAYING] = {UI_T_NP_PLAYING, UI_NP_OK},
        [HUB_API_NP_PAUSED] = {UI_T_NP_PAUSED, UI_NP_WARN},
        [HUB_API_NP_STOPPED] = {UI_T_NP_STOPPED, UI_NP_NEUTRAL},
        [HUB_API_NP_HOLDING] = {UI_T_NP_HOLDING, UI_NP_NEUTRAL},
        [HUB_API_NP_BLACKOUT] = {UI_T_NP_BLACKOUT, UI_NP_ERROR},
        [HUB_API_NP_ARMED] = {UI_T_NP_ARMED, UI_NP_WARN},
    };
    if (r->state == HUB_API_NP_ARMED && r->countdown_ms < 0) {
        snprintf(out->state, sizeof out->state, "%s", TR(NP_ARMED_LATE)); /* the operator's GO is due */
        out->state_level = UI_NP_ERROR;
    } else if (r->state < HUB_API_NP_STATES) {
        snprintf(out->state, sizeof out->state, "%s", ui_text(k[r->state].text));
        out->state_level = k[r->state].level;
    } else {
        snprintf(out->state, sizeof out->state, "?");
        out->state_level = UI_NP_NEUTRAL;
    }
}

/* The big number: the time left to the end, or the countdown to a timed start. */
static void big_text(const hub_api_np_view_t *v, ui_np_text_t *out)
{
    const hub_api_np_report_t *r = &v->r;
    if (r->state == HUB_API_NP_ARMED && r->countdown_ms >= 0) {
        hms_up((uint32_t)r->countdown_ms, out->big, sizeof out->big);
        snprintf(out->big_label, sizeof out->big_label, "%s", TR(NP_STARTS_IN));
        out->big_level = UI_NP_WARN;
    } else if (r->state == HUB_API_NP_ARMED) {
        hub_api_np_hms((uint32_t)(-(int64_t)r->countdown_ms), out->big, sizeof out->big);
        snprintf(out->big_label, sizeof out->big_label, "%s", TR(NP_LATE_BY));
        out->big_level = UI_NP_ERROR;
    } else if (v->remaining_known) {
        hms_up(v->remaining_ms, out->big, sizeof out->big);
        snprintf(out->big_label, sizeof out->big_label, "%s", TR(NP_LEFT));
        out->big_level = UI_NP_OK;
    } else {
        snprintf(out->big, sizeof out->big, "-:--:--");
        out->big_level = UI_NP_NEUTRAL;
    }
}

/* The line under the name: what needs the operator first, else what comes next. */
static void info_text(const hub_api_np_view_t *v, ui_np_renders_fn renders, ui_np_text_t *out)
{
    const hub_api_np_report_t *r = &v->r;
    out->info_level = UI_NP_WARN;
    if (v->stale) {
        snprintf(out->info, sizeof out->info, TR(NP_STALE), (unsigned long)(v->age_ms / 1000u));
    } else if (r->alarm[0] != 0) {
        snprintf(out->info, sizeof out->info, SYMBOL_ALARM "%s", draws(renders, r->alarm) ? r->alarm : TR(NP_ALARM_UNKNOWN));
    } else if (v->other_origin[0] != 0) {
        snprintf(out->info, sizeof out->info, TR(NP_TWO_PLAYERS), v->other_origin);
    } else {
        out->info_level = UI_NP_NEUTRAL;
        char part[HUB_API_NP_TITLE_MAX + 40];
        if (r->next_title[0] != 0) {
            bool named = draws(renders, r->next_title);
            if (r->next_at[0] != 0 && named) {
                snprintf(part, sizeof part, TR(NP_NEXT_AT), r->next_title, r->next_at);
            } else if (r->next_at[0] != 0) {
                snprintf(part, sizeof part, TR(NP_NEXT_FILM_AT), r->next_at);
            } else if (named) {
                snprintf(part, sizeof part, TR(NP_NEXT_AFTER), r->next_title);
            } else {
                snprintf(part, sizeof part, "%s", TR(NP_NEXT_FILM_AFTER));
            }
            append(out->info, sizeof out->info, part);
        }
        if (r->item > 0 && r->items > 0) {
            snprintf(part, sizeof part, TR(NP_FILM_OF), (unsigned)r->item, (unsigned)r->items);
            append(out->info, sizeof out->info, part);
        }
        if (r->item_id[0] != 0 && draws(renders, r->show)) { /* without a film the show is the title */
            append(out->info, sizeof out->info, r->show);
        }
    }
}

void ui_np_texts(const hub_api_np_view_t *v, bool have, ui_np_renders_fn renders, ui_np_text_t *out)
{
    memset(out, 0, sizeof *out);
    out->text_level = UI_NP_OK;
    if (!have || v == NULL) {
        return; /* no player reports: nothing at all */
    }
    const hub_api_np_report_t *r = &v->r;
    bool film = r->item_id[0] != 0;
    out->shown = true;
    out->stale = v->stale;
    out->fast = r->running && !v->stale;

    state_text(r, out);
    if (film) {
        snprintf(out->title, sizeof out->title, "%s", draws(renders, r->title) ? r->title : r->item_id);
    } else {
        snprintf(out->title, sizeof out->title, "%s", draws(renders, r->show) ? r->show : TR(NP_NO_FILM));
    }
    if (film && r->fps_milli != 0) {
        char tc[16];
        snprintf(out->time, sizeof out->time, TR(NP_TIMECODE), hub_api_np_timecode(r->position_ms, r->fps_milli, tc, sizeof tc));
    } else if (film) {
        char t[16];
        snprintf(out->time, sizeof out->time, TR(NP_ELAPSED), hub_api_np_hms(r->position_ms, t, sizeof t));
    }
    big_text(v, out);
    uint32_t end = r->out_ms ? r->out_ms : r->duration_ms;
    if (film && end > 0) {
        uint64_t p = (uint64_t)r->position_ms * 1000u / end;
        out->progress = p > 1000u ? 1000 : (int)p;
        out->progress_shown = true;
    }
    info_text(v, renders, out);
    if (v->stale) { /* the last film and state, greyed */
        out->state_level = out->text_level = out->big_level = UI_NP_NEUTRAL;
    }
}
