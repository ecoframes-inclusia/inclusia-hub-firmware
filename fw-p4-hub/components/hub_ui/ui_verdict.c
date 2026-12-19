/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_verdict - the summary line and the alarms (ui_verdict.h).
 */
#include "ui_verdict.h"

#include <stdio.h>
#include <string.h>

#include "ui_lang.h"

void ui_names_join(const char *const *names, int n, char *out, size_t size)
{
    size_t used = 0;
    out[0] = '\0';
    const int listed = n > UI_NAMES_WHOLE ? UI_NAMES_WHOLE - 1 : n;
    for (int i = 0; i < listed && used < size; i++) {
        const char *sep = i == 0 ? "" : i == n - 1 ? TR(OV_AND) : ", ";
        used += (size_t)snprintf(out + used, size - used, "%s%s", sep, names[i]);
    }
    if (listed < n && used < size) {
        snprintf(out + used, size - used, TR(OV_AND_MORE), n - listed);
    }
}

bool ui_trouble_danger(const ui_trouble_t *t)
{
    switch (t->kind) {
        case UI_TR_BOARD_NO_LINK:
        case UI_TR_USB_IDLE:
        case UI_TR_WIFI_QUIET:
            return true;
        case UI_TR_CARD_LOST:
            return t->names_n > 0;
        default:
            return false;
    }
}

void ui_trouble_what(const ui_trouble_t *t, char *out, size_t size)
{
    switch (t->kind) {
        case UI_TR_BOARD_NO_LINK:
            snprintf(out, size, t->names_n == 1 ? TR(OV_TR_BOARD_WHAT_ONE) : TR(OV_TR_BOARD_WHAT), t->names, t->board);
            break;
        case UI_TR_USB_IDLE:
            snprintf(out, size, "%s", TR(OV_TR_USB_WHAT));
            break;
        case UI_TR_WIFI_QUIET:
            snprintf(out, size, t->names_n == 1 ? TR(OV_TR_QUIET_WHAT_ONE) : TR(OV_TR_QUIET_WHAT), t->names);
            break;
        case UI_TR_CARD_LOST:
            if (t->names_n) {
                snprintf(out, size, TR(OV_TR_CARD_WHAT_STOPPED), t->names);
            } else {
                snprintf(out, size, "%s", TR(OV_TR_CARD_WHAT));
            }
            break;
        case UI_TR_CLIP:
            snprintf(out, size, TR(OV_TR_CLIP_WHAT), t->names);
            break;
        case UI_TR_SILENT:
            snprintf(out, size, TR(OV_TR_SILENT_WHAT), t->names, (int)t->seconds);
            break;
        case UI_TR_PHONES_FULL:
            snprintf(out, size, TR(OV_TR_FULL_WHAT), (int)t->count, (int)t->cap);
            break;
        case UI_TR_AIR_OVER:
            snprintf(out, size, TR(OV_TR_AIR_WHAT), (int)((t->count + 5) / 10));
            break;
        case UI_TR_ETH_DOWN:
            snprintf(out, size, "%s", TR(OV_TR_ETH_WHAT));
            break;
        default:
            out[0] = '\0';
            break;
    }
}

void ui_trouble_todo(const ui_trouble_t *t, char *out, size_t size)
{
    switch (t->kind) {
        case UI_TR_BOARD_NO_LINK: {
            size_t used = (size_t)snprintf(out, size, TR(OV_TR_BOARD_TODO), t->board);
            if (t->fine_n && used < size) {
                used += (size_t)snprintf(out + used, size - used,
                                         t->fine_n == 1 ? TR(OV_TR_BOARD_FINE_ONE) : TR(OV_TR_BOARD_FINE), t->fine);
            }
            if (used < size) {
                snprintf(out + used, size - used, "%s", TR(OV_TR_BOARD_PHONES));
            }
            break;
        }
        case UI_TR_USB_IDLE:
            snprintf(out, size, "%s", TR(OV_TR_USB_TODO));
            break;
        case UI_TR_WIFI_QUIET:
            snprintf(out, size, "%s", TR(OV_TR_QUIET_TODO));
            break;
        case UI_TR_CARD_LOST:
            snprintf(out, size, "%s", TR(OV_TR_CARD_TODO));
            break;
        case UI_TR_CLIP:
            snprintf(out, size, "%s", TR(OV_TR_CLIP_TODO));
            break;
        case UI_TR_SILENT:
            snprintf(out, size, "%s", TR(OV_TR_SILENT_TODO));
            break;
        case UI_TR_PHONES_FULL:
            snprintf(out, size, "%s", TR(OV_TR_FULL_TODO));
            break;
        case UI_TR_AIR_OVER:
            snprintf(out, size, "%s", TR(OV_TR_AIR_TODO));
            break;
        case UI_TR_ETH_DOWN:
            snprintf(out, size, "%s", TR(OV_TR_ETH_TODO));
            break;
        default:
            out[0] = '\0';
            break;
    }
}

void ui_verdict_good(int languages, int phones, char *out, size_t size)
{
    size_t used;
    if (languages == 1) {
        used = (size_t)snprintf(out, size, "%s", TR(OV_GOOD_LANGS_ONE));
    } else {
        used = (size_t)snprintf(out, size, TR(OV_GOOD_LANGS), languages);
    }
    if (phones == 1 && used < size) {
        snprintf(out + used, size - used, "%s", TR(OV_GOOD_PHONES_ONE));
    } else if (phones >= 0 && used < size) {
        snprintf(out + used, size - used, TR(OV_GOOD_PHONES), phones);
    }
}

void ui_verdict_problems(int n, const ui_trouble_t *first, char *out, size_t size)
{
    size_t used;
    if (n == 1) {
        used = (size_t)snprintf(out, size, "%s: ", TR(OV_PROBLEMS_ONE));
    } else {
        used = (size_t)snprintf(out, size, TR(OV_PROBLEMS), n);
        if (used < size) {
            used += (size_t)snprintf(out + used, size - used, ": ");
        }
    }
    if (used < size) {
        ui_trouble_what(first, out + used, size - used);
    }
}

void ui_verdict_alarms(int n, char *out, size_t size)
{
    if (n == 0) {
        snprintf(out, size, "%s", TR(OV_ALARMS_NONE));
    } else if (n == 1) {
        snprintf(out, size, "%s", TR(OV_ALARMS_ONE));
    } else {
        snprintf(out, size, TR(OV_ALARMS), n);
    }
}

/* ---- the calm board ---- */

void ui_calm_reset(ui_calm_t *c)
{
    memset(c, 0, sizeof *c);
}

static const ui_trouble_t *find_now(const ui_trouble_t *now, int n, uint8_t kind, uint8_t index)
{
    for (int i = 0; i < n; i++) {
        if (now[i].kind == kind && now[i].index == index) {
            return &now[i];
        }
    }
    return NULL;
}

int ui_calm_update(ui_calm_t *c, const ui_trouble_t *now, int n, int64_t now_ms, ui_trouble_t *shown)
{
    /* What went: out, with a note if it showed. The note's sentence is written while the problem shows (below). */
    int kept = 0;
    for (int i = 0; i < c->n; i++) {
        if (find_now(now, n, c->e[i].kind, c->e[i].index)) {
            c->e[kept++] = c->e[i];
        } else if (c->e[i].shown) {
            for (int r = 0; r < UI_RECOVERED_MAX; r++) {
                if (c->recovered[r].kind == c->e[i].kind && c->recovered[r].index == c->e[i].index &&
                    c->recovered[r].at_ms == 0) {
                    c->recovered[r].at_ms = now_ms;
                }
            }
        }
    }
    c->n = kept;
    for (int i = 0; i < n; i++) {
        bool known = false;
        for (int j = 0; j < c->n && !known; j++) {
            known = c->e[j].kind == now[i].kind && c->e[j].index == now[i].index;
        }
        if (!known && c->n < UI_TROUBLES_MAX) {
            c->e[c->n++] = (ui_calm_entry_t){.kind = now[i].kind, .index = now[i].index, .since_ms = now_ms};
        }
    }
    /* What has lasted the delay, red first. */
    int out = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int j = 0; j < c->n; j++) {
            const ui_trouble_t *t = find_now(now, n, c->e[j].kind, c->e[j].index);
            if (!t || now_ms - c->e[j].since_ms < UI_CALM_DELAY_MS || ui_trouble_danger(t) != (pass == 0)) {
                continue;
            }
            if (!c->e[j].shown) {
                c->e[j].shown = true;
                /* Its note, ready for when it recovers: newest first, the oldest out. */
                memmove(&c->recovered[1], &c->recovered[0], sizeof c->recovered[0] * (UI_RECOVERED_MAX - 1));
                c->recovered[0].kind = t->kind;
                c->recovered[0].index = t->index;
                c->recovered[0].at_ms = 0;
                ui_trouble_what(t, c->recovered[0].what, sizeof c->recovered[0].what);
                c->recovered_n = c->recovered_n < UI_RECOVERED_MAX ? c->recovered_n + 1 : UI_RECOVERED_MAX;
            }
            shown[out++] = *t;
        }
    }
    return out;
}
