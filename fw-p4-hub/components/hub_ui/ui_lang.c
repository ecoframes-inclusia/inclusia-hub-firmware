/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_lang - the active language pack and its texts (ui_lang.h).
 */
#include "ui_lang.h"

#include <ctype.h>
#include <stddef.h>
#include <string.h>

#include "ui_lang_pack.h"

#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif
#ifndef CONFIG_HUB_UI_LANG
#define CONFIG_HUB_UI_LANG "en" /* host tests */
#endif

_Static_assert(UI_LANG_PACKS >= 1, "the English pack is always there");

static int s_active;
static int s_start = -1;

const char *ui_text(ui_text_t id)
{
    if ((unsigned)id >= UI_TEXTS) {
        return "";
    }
    /* the active pack, its fallbacks, then English (which has every text) */
    for (int p = s_active, hops = 0; p > 0 && p < UI_LANG_PACKS && hops < UI_LANG_PACKS; hops++) {
        const char *t = ui_lang_packs[p].text[id];
        if (t) {
            return t;
        }
        p = ui_lang_packs[p].fallback;
    }
    return ui_lang_packs[0].text[id];
}

int ui_lang_count(void)
{
    return UI_LANG_PACKS;
}

const char *ui_lang_code(int index)
{
    return index >= 0 && index < UI_LANG_PACKS ? ui_lang_packs[index].code : "";
}

const char *ui_lang_name(int index)
{
    return index >= 0 && index < UI_LANG_PACKS ? ui_lang_packs[index].name : "";
}

/* The language part of a tag in lower case ("pt-BR" -> "pt"); false when it is not 2 or 3 letters. */
static bool base_code(const char *code, char out[4])
{
    size_t n = 0;
    while (code && code[n] && code[n] != '-' && code[n] != '_') {
        if (n >= 3 || !isalpha((unsigned char)code[n])) {
            return false;
        }
        out[n] = (char)tolower((unsigned char)code[n]);
        n++;
    }
    out[n] = '\0';
    return n == 2 || n == 3;
}

int ui_lang_find(const char *code)
{
    char c[4];
    if (!base_code(code, c)) {
        return -1;
    }
    for (int i = 0; i < UI_LANG_PACKS; i++) {
        if (strcmp(c, ui_lang_packs[i].code) == 0 || strcmp(c, ui_lang_packs[i].iso639_3) == 0) {
            return i;
        }
    }
    return -1;
}

int ui_lang_active(void)
{
    return s_active;
}

bool ui_lang_set(int index)
{
    if (index < 0 || index >= UI_LANG_PACKS) {
        index = 0;
    }
    bool changed = index != s_active;
    s_active = index;
    return changed;
}

bool ui_lang_set_start(const char *code)
{
    int i = ui_lang_find(code);
    if (i >= 0) {
        s_start = i;
    }
    return i >= 0;
}

int ui_lang_start_index(void)
{
    if (s_start >= 0) {
        return s_start;
    }
    int i = ui_lang_find(CONFIG_HUB_UI_LANG);
    return i >= 0 ? i : 0;
}

const char *ui_lang_language_name(const char *iso)
{
    char c[4];
    if (!base_code(iso, c)) {
        return NULL;
    }
    for (int k = 0; k < UI_LANG_NAMES; k++) {
        if (strcmp(c, ui_lang_name_iso[k][0]) != 0 && strcmp(c, ui_lang_name_iso[k][1]) != 0) {
            continue;
        }
        for (int p = s_active, hops = 0; p >= 0 && p < UI_LANG_PACKS && hops <= UI_LANG_PACKS; hops++) {
            if (ui_lang_packs[p].names[k]) {
                return ui_lang_packs[p].names[k];
            }
            p = p == 0 ? -1 : ui_lang_packs[p].fallback;
        }
        return NULL;
    }
    return NULL;
}
