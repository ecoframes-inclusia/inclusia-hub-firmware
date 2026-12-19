/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_versions - the film's versions as columns (ui_versions.h).
 */
#include "ui_versions.h"

#include <string.h>

static void copy_text(char *out, size_t size, const char *in)
{
    size_t n = strlen(in);
    n = n < size - 1 ? n : size - 1;
    memcpy(out, in, n);
    out[n] = '\0';
}

/* One stream's version: joined with a column on the same route, else a new column. */
static void add(ui_versions_t *vs, const char *name, const char *lang, uint8_t role, bool stereo, bool mix, int ch,
                int with, int stream, char board, uint8_t slot, int bcast)
{
    const int ch2 = stereo || mix ? with : -1;
    for (int i = 0; i < vs->count; i++) {
        ui_version_t *c = &vs->v[i];
        if (c->ch == ch && c->ch2 == ch2 && c->stereo == stereo) {
            c->streams |= (uint16_t)(1U << stream);
            if (board && !c->board) { /* a phone-only stream came first: the column's name stays, its slot joins */
                c->board = board;
                c->slot = slot;
                c->bcast = (int8_t)bcast;
            }
            return;
        }
    }
    if (vs->count >= UI_VERS_MAX) {
        return;
    }
    ui_version_t *v = &vs->v[vs->count++];
    memset(v, 0, sizeof *v);
    v->used = true;
    v->stereo = stereo;
    v->ch = (int8_t)ch;
    v->ch2 = (int8_t)ch2;
    v->role = role;
    v->board = board;
    v->slot = slot;
    v->bcast = (int8_t)bcast;
    v->streams = (uint16_t)(1U << stream);
    copy_text(v->name, sizeof v->name, name);
    copy_text(v->lang, sizeof v->lang, lang);
    vs->versions++;
}

void ui_versions_build(const show_profile_t *p, int usb_channels, ui_versions_t *out)
{
    memset(out, 0, sizeof *out);
    if (usb_channels > UI_VERS_MAX) {
        usb_channels = UI_VERS_MAX;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        if (b->enabled) {
            add(out, b->name, b->lang, b->role, b->stereo, b->mix, b->usb_channel, b->mix_with, i, b->board, b->slot, i);
        }
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *s = &p->phone[i];
        if (s->enabled) {
            add(out, s->name, s->lang, s->role, s->stereo, s->mix, s->usb_channel, s->mix_with, SHOW_MAX_BROADCASTS + i, 0,
                0, -1);
        }
    }
    uint32_t taken = 0;
    for (int i = 0; i < out->count; i++) {
        taken |= 1U << out->v[i].ch;
        if (out->v[i].ch2 >= 0) {
            taken |= 1U << out->v[i].ch2;
        }
    }
    for (int c = 0; c < usb_channels && out->count < UI_VERS_MAX; c++) {
        if (!(taken >> c & 1U)) {
            ui_version_t *v = &out->v[out->count++];
            memset(v, 0, sizeof *v);
            v->ch = (int8_t)c;
            v->ch2 = -1;
            v->bcast = -1;
        }
    }
    /* In USB order: a short insertion sort, stable. */
    for (int i = 1; i < out->count; i++) {
        const ui_version_t t = out->v[i];
        int j = i - 1;
        while (j >= 0 && out->v[j].ch > t.ch) {
            out->v[j + 1] = out->v[j];
            j--;
        }
        out->v[j + 1] = t;
    }
}

int ui_versions_languages(const ui_versions_t *vs, uint32_t on)
{
    int n = 0;
    for (int i = 0; i < vs->count; i++) {
        if (!vs->v[i].used || !(on >> i & 1U) || !vs->v[i].name[0]) {
            continue;
        }
        bool seen = false;
        for (int j = 0; j < i && !seen; j++) {
            seen = vs->v[j].used && (on >> j & 1U) && strcmp(vs->v[j].name, vs->v[i].name) == 0;
        }
        n += !seen;
    }
    return n;
}

int ui_versions_of_channel(const ui_versions_t *vs, int ch)
{
    for (int i = 0; i < vs->count; i++) {
        if (vs->v[i].ch == ch || vs->v[i].ch2 == ch) {
            return i;
        }
    }
    return -1;
}
