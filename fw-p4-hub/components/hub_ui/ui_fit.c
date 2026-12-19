/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_fit - a text in a fixed box, never cut (ui_fit.h).
 */
#include "ui_fit.h"

#include <string.h>

static void set_line(char *line, const char *text, size_t bytes)
{
    if (bytes >= UI_FIT_LINE_MAX) {
        bytes = UI_FIT_LINE_MAX - 1;
    }
    memcpy(line, text, bytes);
    line[bytes] = '\0';
}

/* The space or hyphen where two lines fit best: the widest line narrowest. A hyphen stays on the first line ("Serbo-",
 * "Croatian"). false when no such place lets both lines fit. */
static bool wrap_at_break(const char *text, size_t len, int32_t max_w, int size, ui_fit_width_t width, void *ctx,
                          size_t *head, size_t *tail)
{
    int32_t best = -1;
    for (size_t i = 1; i + 1 < len; i++) {
        if (text[i] != ' ' && text[i] != '-') {
            continue;
        }
        const size_t h = text[i] == '-' ? i + 1 : i;
        const int32_t a = width(text, h, size, ctx), b = width(text + i + 1, len - i - 1, size, ctx);
        const int32_t wide = a > b ? a : b;
        if (a <= max_w && b <= max_w && (best < 0 || wide < best)) {
            best = wide;
            *head = h;
            *tail = i + 1;
        }
    }
    return best >= 0;
}

/* The longest head of text whose width with a hyphen fits, whole characters, at least two of them before the hyphen and
 * three after it: 0 = none. */
static size_t hyphen_point(const char *text, size_t len, int32_t max_w, int size, ui_fit_width_t width, void *ctx)
{
    const int32_t hyphen = width("-", 1, size, ctx);
    int total = 0;
    for (size_t i = 0; i < len; i++) {
        total += ((unsigned char)text[i] & 0xC0) != 0x80;
    }
    size_t best = 0;
    int head_chars = 0;
    for (size_t i = 0; i < len; i++) {
        if (((unsigned char)text[i] & 0xC0) == 0x80) {
            continue; /* inside a character */
        }
        if (head_chars >= 2 && total - head_chars >= 3 && width(text, i, size, ctx) + hyphen <= max_w) {
            best = i;
        }
        head_chars++;
    }
    return best;
}

void ui_fit_text(const char *text, int32_t max_w, int sizes, ui_fit_width_t width, void *ctx, ui_fit_t *out)
{
    memset(out, 0, sizeof *out);
    const size_t len = strlen(text);
    for (int size = 0; size < sizes; size++) {
        size_t head = 0, tail = 0;
        if (width(text, len, size, ctx) <= max_w) {
            out->size = (uint8_t)size;
            out->fits = true;
            set_line(out->line1, text, len);
            return;
        }
        if (wrap_at_break(text, len, max_w, size, width, ctx, &head, &tail)) {
            out->size = (uint8_t)size;
            out->fits = true;
            set_line(out->line1, text, head);
            set_line(out->line2, text + tail, len - tail);
            return;
        }
    }
    /* The smallest size: a hyphen in the word that does not fit, its first line up to there. */
    const int size = sizes - 1;
    out->size = (uint8_t)size;
    const size_t cut = hyphen_point(text, len, max_w, size, width, ctx);
    if (cut == 0) {
        set_line(out->line1, text, len); /* drawn clipped by its box: the audit fails on it */
        return;
    }
    char head[UI_FIT_LINE_MAX];
    set_line(head, text, cut);
    const size_t head_len = strlen(head);
    if (head_len + 1 < UI_FIT_LINE_MAX) {
        head[head_len] = '-';
        head[head_len + 1] = '\0';
    }
    memcpy(out->line1, head, sizeof head);
    set_line(out->line2, text + cut, len - cut);
    out->hyphen = true;
    out->fits = width(text + cut, len - cut, size, ctx) <= max_w;
}
