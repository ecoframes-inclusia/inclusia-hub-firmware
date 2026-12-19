/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_lang - the touchscreen's own texts in language packs (ADR-0022; docs/ui.md "Languages").
 *
 * Every text the screen writes itself comes from a pack: fw-p4-hub/components/hub_ui/lang/<code>.json,
 * one file per language, turned into C tables (ui_lang_data.c, ui_lang_ids.h) by
 * tools/fonts/make_ui_lang.py; tools/fonts/check_ui_lang.py checks every pack (keys, printf formats, the
 * fonts' glyphs, and with the preview whether each text fits its label). English (en.json) is the master
 * and has every key; a text missing from another pack falls back to its fallback pack, then English. A new
 * language is a new file and one run of make_ui_lang.py: no code changes.
 *
 * Texts that come from elsewhere stay as they come: names and program info from the profile, film titles,
 * the hub's own sentences (a profile's error, a routing-check finding, who asks for a confirmation).
 *
 * Pure C without LVGL: ui_np.c and the host tests use it too. Private to hub_ui.
 */
#pragma once

#include <stdbool.h>

#include "ui_lang_ids.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Text `id` in the active language (never NULL). */
const char *ui_text(ui_text_t id);

/* The text of key KEY (UI_T_KEY), e.g. TR(SHOW_TITLE). `en` is the English text: GCC checks a printf-like
 * call's arguments against it (format_arg); check_ui_lang.py checks that every pack keeps its conversions. */
static inline __attribute__((format_arg(2))) const char *ui_text_fmt(ui_text_t id, const char *en)
{
    (void)en;
    return ui_text(id);
}
#define TR(key) ui_text_fmt(UI_T_##key, UI_TEN_##key)

/** The packs in the firmware: 0 = English, then the others by code. */
int ui_lang_count(void);
const char *ui_lang_code(int index); /* "en", "el"; "" when out of range */
const char *ui_lang_name(int index); /* the language's own name: "English", "Ελληνικά" */

/** The pack for `code`: ISO 639-1 or ISO 639-3, any case, with or without a region ("el", "ell", "EL",
 *  "el-GR", "pt_BR"); -1 when there is none. */
int ui_lang_find(const char *code);

int ui_lang_active(void);

/** Use pack `index` from now on (out of range: English). True when the language changed. */
bool ui_lang_set(int index);

/** The language at start: the one set here (the preview's --lang), else CONFIG_HUB_UI_LANG, else English.
 *  False (nothing set) when there is no pack for `code`. */
bool ui_lang_set_start(const char *code);
int ui_lang_start_index(void);

/** The name of language `iso` (ISO 639-3 as in profile.ini, or 639-1) in the active language: "ell" ->
 *  "Greek" / "Ελληνικά". NULL when no pack names it. */
const char *ui_lang_language_name(const char *iso);

#ifdef __cplusplus
}
#endif
