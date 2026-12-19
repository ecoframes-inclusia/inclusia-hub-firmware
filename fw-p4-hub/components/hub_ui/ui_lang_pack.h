/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_lang_pack - the language packs as C tables: the layout of ui_lang_data.c, which
 * tools/fonts/make_ui_lang.py writes from lang/<code>.json (ui_lang.h). Private to ui_lang.c.
 */
#pragma once

#include "ui_lang_ids.h"

typedef struct {
    const char *code;         /* ISO 639-1 ("el"), the file's name */
    const char *iso639_3;     /* "ell" */
    const char *name;         /* the language's own name: "Ελληνικά" */
    int fallback;             /* the pack a missing text comes from; English (0) at the end */
    const char *const *text;  /* UI_TEXTS entries, NULL = not in this pack */
    const char *const *names; /* UI_LANG_NAMES entries (ui_lang_name_iso order), NULL = not in this pack */
} ui_lang_pack_t;

extern const ui_lang_pack_t ui_lang_packs[UI_LANG_PACKS]; /* [0] = English, every text there */
extern const char *const ui_lang_name_iso[UI_LANG_NAMES][2]; /* {ISO 639-3, ISO 639-1 or ""} of each name */
