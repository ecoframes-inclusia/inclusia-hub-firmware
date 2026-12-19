/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_fit - no word is ever cut with "..." (plan R13): a text in a fixed box wraps at a space or a hyphen onto a second line,
 * else steps down a size, else breaks its long word with a hyphen. Runs once per film and language change, not per frame. The
 * caller measures: no LVGL here, so it is host-tested (test/test_ui_fit.c). Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_FIT_LINE_MAX 48

/** The width in pixels of `bytes` bytes of UTF-8 `text` at size step `size` (0 = the largest). */
typedef int32_t (*ui_fit_width_t)(const char *text, size_t bytes, int size, void *ctx);

typedef struct {
    uint8_t size;                 /* the size step it fits at */
    bool hyphen;                  /* its long word was broken */
    bool fits;                    /* false: not even broken at the smallest size; the audit fails on it (never dots) */
    char line1[UI_FIT_LINE_MAX];
    char line2[UI_FIT_LINE_MAX];  /* "" = one line */
} ui_fit_t;

/** Fit `text` into two lines of `max_w` pixels, at `sizes` size steps. */
void ui_fit_text(const char *text, int32_t max_w, int sizes, ui_fit_width_t width, void *ctx, ui_fit_t *out);

#ifdef __cplusplus
}
#endif
