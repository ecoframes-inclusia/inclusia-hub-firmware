/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the language packs (ui_lang.c and the generated ui_lang_data.c; ADR-0022, docs/ui.md
 * "Languages"): English at start, finding a pack by its codes, switching, the names of languages, every
 * pack's texts there and with English's printf conversions, and the now-playing strip's texts in each
 * pack within their buffers.
 */
#include <string.h>

#include "hub_api.h"
#include "ui_lang.h"
#include "ui_np.h"
#include "unity.h"

static void test_english_at_start(void)
{
    TEST_ASSERT_EQUAL(0, ui_lang_active());
    TEST_ASSERT_EQUAL_STRING("en", ui_lang_code(0));
    TEST_ASSERT_EQUAL_STRING("English", ui_lang_name(0));
    TEST_ASSERT_EQUAL_STRING("START", TR(COMMON_START));
    TEST_ASSERT_EQUAL_STRING("", ui_lang_code(ui_lang_count()));
    TEST_ASSERT_EQUAL_STRING("", ui_text(UI_TEXTS));
}

static void test_find(void)
{
    int el = ui_lang_find("el");
    TEST_ASSERT_TRUE(el > 0);
    TEST_ASSERT_EQUAL(el, ui_lang_find("ell"));
    TEST_ASSERT_EQUAL(el, ui_lang_find("EL"));
    TEST_ASSERT_EQUAL(el, ui_lang_find("el-GR"));
    TEST_ASSERT_EQUAL(el, ui_lang_find("ell_GR"));
    TEST_ASSERT_EQUAL(0, ui_lang_find("eng"));
    TEST_ASSERT_EQUAL(-1, ui_lang_find(""));
    TEST_ASSERT_EQUAL(-1, ui_lang_find(NULL));
    TEST_ASSERT_EQUAL(-1, ui_lang_find("english"));
    TEST_ASSERT_EQUAL(-1, ui_lang_find("e1"));
    TEST_ASSERT_EQUAL(-1, ui_lang_find("zz"));
}

static void test_switch_and_back(void)
{
    int el = ui_lang_find("el");
    TEST_ASSERT_TRUE(ui_lang_set(el));
    TEST_ASSERT_FALSE(ui_lang_set(el));
    TEST_ASSERT_EQUAL_STRING("ΕΝΑΡΞΗ", TR(COMMON_START));
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", ui_lang_name(el));
    TEST_ASSERT_TRUE(ui_lang_set(-3)); /* out of range: English */
    TEST_ASSERT_EQUAL(0, ui_lang_active());
    TEST_ASSERT_EQUAL_STRING("START", TR(COMMON_START));
}

static void test_language_names(void)
{
    TEST_ASSERT_EQUAL_STRING("Greek", ui_lang_language_name("ell"));
    TEST_ASSERT_EQUAL_STRING("Greek", ui_lang_language_name("el"));
    TEST_ASSERT_EQUAL_STRING("Portuguese", ui_lang_language_name("por"));
    TEST_ASSERT_NULL(ui_lang_language_name("qaa"));
    TEST_ASSERT_NULL(ui_lang_language_name(""));
    ui_lang_set(ui_lang_find("el"));
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", ui_lang_language_name("ell"));
    TEST_ASSERT_EQUAL_STRING("Αγγλικά", ui_lang_language_name("eng"));
    ui_lang_set(0);
}

/* The printf conversions of `s` in order ("%s %lu %%" -> "s lu %"), as check_ui_lang.py compares them. */
static void conversions(const char *s, char *out, size_t size)
{
    size_t n = 0;
    for (const char *p = s; *p && n + 4 < size; p++) {
        if (*p != '%') {
            continue;
        }
        p++;
        while (*p && strchr("-+ #0123456789.", *p)) {
            p++;
        }
        while (*p && strchr("hlzjtL", *p) && n + 2 < size) {
            out[n++] = *p++;
        }
        if (*p) {
            out[n++] = *p;
            out[n++] = ' ';
        } else {
            break;
        }
    }
    out[n] = '\0';
}

static void test_every_text_with_its_conversions(void)
{
    for (int k = 0; k < ui_lang_count(); k++) {
        for (int id = 0; id < UI_TEXTS; id++) {
            char en[64], tr[64];
            ui_lang_set(0);
            conversions(ui_text((ui_text_t)id), en, sizeof en);
            ui_lang_set(k);
            const char *t = ui_text((ui_text_t)id);
            TEST_ASSERT_NOT_NULL(t);
            TEST_ASSERT_TRUE(t[0] != 0);
            conversions(t, tr, sizeof tr);
            TEST_ASSERT_EQUAL_STRING(en, tr);
        }
    }
    ui_lang_set(0);
}

/* Each state of the now-playing strip in each pack: no text cut by its buffer (ui_np.h's sizes). */
static void test_np_texts_fit_their_buffers(void)
{
    static hub_api_np_view_t v;
    static ui_np_text_t t;
    for (int k = 0; k < ui_lang_count(); k++) {
        ui_lang_set(k);
        for (int st = 0; st < HUB_API_NP_STATES; st++) {
            for (int late = 0; late < 2; late++) {
                memset(&v, 0, sizeof v);
                v.r.state = (uint8_t)st;
                v.r.countdown_ms = late ? -5000 : 15000;
                strcpy(v.r.item_id, "opening");
                strcpy(v.r.title, "Salt");
                v.r.position_ms = 3600000u * 9u;
                v.r.duration_ms = 3600000u * 10u;
                v.r.fps_milli = late ? 0 : 25000;
                v.remaining_known = true;
                v.remaining_ms = 3600000u;
                ui_np_texts(&v, true, NULL, &t);
                TEST_ASSERT_TRUE(strlen(t.state) < sizeof t.state - 1);
                TEST_ASSERT_TRUE(strlen(t.big_label) < sizeof t.big_label - 1);
                TEST_ASSERT_TRUE(strlen(t.time) < sizeof t.time - 1);
                TEST_ASSERT_TRUE(t.state[0] != 0);
            }
        }
    }
    ui_lang_set(0);
}

void run_ui_lang_tests(void)
{
    RUN_TEST(test_english_at_start);
    RUN_TEST(test_find);
    RUN_TEST(test_switch_and_back);
    RUN_TEST(test_language_names);
    RUN_TEST(test_every_text_with_its_conversions);
    RUN_TEST(test_np_texts_fit_their_buffers);
}
