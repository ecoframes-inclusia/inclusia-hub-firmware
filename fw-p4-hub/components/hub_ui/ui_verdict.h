/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_verdict - the summary line and the alarms in the Show Player's sentences (plan S2; app-player/lib/src/l10n/
 * usability_strings.dart from :135 and :432, usability_strings_el.dart from :156 and :374; its kit/inclusia_view.dart for
 * the rules): what is wrong, what to do, and the calm board that shows a problem only once it has lasted 3 s. No LVGL:
 * host-tested (test/test_ui_verdict.c). Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_TROUBLES_MAX   24
#define UI_TROUBLE_LIST   160 /* a list of names, joined */
#define UI_TROUBLE_TEXT   320 /* a sentence */
#define UI_RECOVERED_MAX  4
#define UI_CALM_DELAY_MS  3000
#define UI_NAME_LISTED    16
#define UI_NAMES_WHOLE    4   /* a longer list says its first three and how many more: the sentence stays short (R13) */

/* Red rather than amber: nobody hears it (the first ones). */
typedef enum {
    UI_TR_BOARD_NO_LINK = 0,
    UI_TR_USB_IDLE,
    UI_TR_WIFI_QUIET,
    UI_TR_CARD_LOST,
    UI_TR_CLIP,
    UI_TR_SILENT,
    UI_TR_PHONES_FULL,
    UI_TR_AIR_OVER,
    UI_TR_ETH_DOWN,
} ui_trouble_kind_t;

typedef struct {
    uint8_t kind;      /* ui_trouble_kind_t */
    uint8_t index;     /* which one of its kind: stable while the same problem lasts (a board, a column) */
    char board;
    uint8_t names_n, fine_n;
    char names[UI_TROUBLE_LIST]; /* "English, Greek AD and German" (ui_names_join()) */
    char fine[UI_TROUBLE_LIST];  /* the board's other, working languages */
    int32_t seconds, count, cap; /* silent for; full: phones and cap; air: per mille */
} ui_trouble_t;

/** Joined with the language's "and": "A", "A and B", "A, B and C"; over UI_NAMES_WHOLE names, "A, B, C and 9 more". */
void ui_names_join(const char *const *names, int n, char *out, size_t size);

/** The trouble's red: nobody hears it. A lost card only when streams stopped. */
bool ui_trouble_danger(const ui_trouble_t *t);

/** What is wrong, in a sentence. */
void ui_trouble_what(const ui_trouble_t *t, char *out, size_t size);
/** What to do about it. */
void ui_trouble_todo(const ui_trouble_t *t, char *out, size_t size);

/** "All good: 13 languages playing, 105 phones listening"; phones < 0 = not known. */
void ui_verdict_good(int languages, int phones, char *out, size_t size);
/** "3 problems: <what the first one is>". */
void ui_verdict_problems(int n, const ui_trouble_t *first, char *out, size_t size);
/** "No alarms", "1 alarm", "3 alarms". */
void ui_verdict_alarms(int n, char *out, size_t size);

/* ---- the calm board ---- */

typedef struct {
    uint8_t kind, index;
    bool shown;
    int64_t since_ms;
} ui_calm_entry_t;

typedef struct {
    uint8_t kind, index;
    int64_t at_ms;
    char what[UI_TROUBLE_TEXT];
} ui_recovered_t;

typedef struct {
    int n;
    ui_calm_entry_t e[UI_TROUBLES_MAX];
    int recovered_n;
    ui_recovered_t recovered[UI_RECOVERED_MAX]; /* newest first */
} ui_calm_t;

void ui_calm_reset(ui_calm_t *c);

/** Takes the problems of now (they may differ from the last call's) and writes those that have lasted the delay to shown[],
 *  the red ones first, in the order they came. A shown one that went leaves a recovered note. Returns how many. */
int ui_calm_update(ui_calm_t *c, const ui_trouble_t *now, int n, int64_t now_ms, ui_trouble_t *shown);

#ifdef __cplusplus
}
#endif
