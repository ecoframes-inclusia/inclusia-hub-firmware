/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the "inclusia" theme's plain logic: the version table (ui_versions.c), the segment meters (ui_meter.c),
 * no word cut (ui_fit.c) and the summary line and alarms (ui_verdict.c).
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "show_profile.h"
#include "ui_fit.h"
#include "ui_lang.h"
#include "ui_meter.h"
#include "ui_verdict.h"
#include "ui_versions.h"
#include "unity.h"

/* ---- the version table ---- */

static show_profile_t s_p;

static void bcast(int i, const char *name, char board, int slot, int ch)
{
    show_broadcast_t *b = &s_p.bcast[i];
    b->enabled = true;
    strcpy(b->name, name);
    strcpy(b->lang, "eng");
    b->board = board;
    b->slot = (uint8_t)slot;
    b->usb_channel = (uint8_t)ch;
}

static void phone(int i, const char *name, int ch)
{
    show_phone_stream_t *s = &s_p.phone[i];
    s->enabled = true;
    strcpy(s->name, name);
    strcpy(s->lang, "ell");
    s->usb_channel = (uint8_t)ch;
}

static void test_versions_in_usb_order_with_unused_channels(void)
{
    static ui_versions_t vs;
    memset(&s_p, 0, sizeof s_p);
    bcast(0, "English", 'A', 0, 2);
    phone(0, "Greek", 0);
    ui_versions_build(&s_p, 4, &vs);
    TEST_ASSERT_EQUAL_INT(4, vs.count);
    TEST_ASSERT_EQUAL_INT(2, vs.versions);
    TEST_ASSERT_EQUAL_STRING("Greek", vs.v[0].name);
    TEST_ASSERT_EQUAL_INT(0, vs.v[0].ch);
    TEST_ASSERT_EQUAL_INT(0, vs.v[0].board);
    TEST_ASSERT_FALSE(vs.v[1].used); /* USB 2 */
    TEST_ASSERT_EQUAL_INT(1, vs.v[1].ch);
    TEST_ASSERT_EQUAL_STRING("English", vs.v[2].name);
    TEST_ASSERT_EQUAL_INT('A', vs.v[2].board);
    TEST_ASSERT_EQUAL_HEX(1U << 0, vs.v[2].streams);
    TEST_ASSERT_EQUAL_HEX(1U << SHOW_MAX_BROADCASTS, vs.v[0].streams);
    TEST_ASSERT_FALSE(vs.v[3].used);
}

static void test_stereo_pair_is_one_version_a_mix_is_one_bar(void)
{
    static ui_versions_t vs;
    memset(&s_p, 0, sizeof s_p);
    bcast(0, "English", 'A', 0, 0);
    s_p.bcast[0].stereo = true;
    s_p.bcast[0].mix = true;
    s_p.bcast[0].mix_with = 1;
    phone(0, "Greek", 2);
    s_p.phone[0].mix = true;
    s_p.phone[0].mix_with = 3;
    ui_versions_build(&s_p, 4, &vs);
    TEST_ASSERT_EQUAL_INT(2, vs.count); /* no unused column: all four channels play */
    TEST_ASSERT_TRUE(vs.v[0].stereo);
    TEST_ASSERT_EQUAL_INT(1, vs.v[0].ch2);
    TEST_ASSERT_FALSE(vs.v[1].stereo);
    TEST_ASSERT_EQUAL_INT(3, vs.v[1].ch2);
    TEST_ASSERT_EQUAL_INT(1, ui_versions_of_channel(&vs, 3));
    TEST_ASSERT_EQUAL_INT(-1, ui_versions_of_channel(&vs, 9));
}

static void test_two_streams_on_one_route_are_one_column(void)
{
    static ui_versions_t vs;
    memset(&s_p, 0, sizeof s_p);
    bcast(0, "English", 'B', 1, 1);
    phone(3, "English 2", 1);
    ui_versions_build(&s_p, 2, &vs);
    TEST_ASSERT_EQUAL_INT(2, vs.count);
    TEST_ASSERT_FALSE(vs.v[0].used);
    TEST_ASSERT_EQUAL_STRING("English", vs.v[1].name);
    TEST_ASSERT_EQUAL_HEX(1U << 0 | 1U << (SHOW_MAX_BROADCASTS + 3), vs.v[1].streams);
}

static void test_sixteen_versions_and_the_languages_count(void)
{
    static ui_versions_t vs;
    memset(&s_p, 0, sizeof s_p);
    char name[16];
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        snprintf(name, sizeof name, "Lang %d", i);
        bcast(i, name, 'A', i, i);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        snprintf(name, sizeof name, "Lang %d", i < 2 ? 0 : 100 + i); /* two share the first name */
        phone(i, name, SHOW_MAX_BROADCASTS + i);
    }
    ui_versions_build(&s_p, 16, &vs);
    TEST_ASSERT_EQUAL_INT(16, vs.count);
    TEST_ASSERT_EQUAL_INT(16, vs.versions);
    TEST_ASSERT_EQUAL_INT(14, ui_versions_languages(&vs, 0xFFFF));
    TEST_ASSERT_EQUAL_INT(1, ui_versions_languages(&vs, 1U << 0 | 1U << 4)); /* the same name twice */
    TEST_ASSERT_EQUAL_INT(0, ui_versions_languages(&vs, 0));
}

/* ---- the meters ---- */

static void test_meter_segments(void)
{
    TEST_ASSERT_EQUAL_INT(0, ui_meter_segs(-90.0f));
    TEST_ASSERT_EQUAL_INT(0, ui_meter_segs(-60.0f));
    TEST_ASSERT_EQUAL_INT(0, ui_meter_segs(-59.0f));
    TEST_ASSERT_EQUAL_INT(1, ui_meter_segs(-58.0f));
    TEST_ASSERT_EQUAL_INT(UI_METER_SEG_LOW, ui_meter_segs(-18.0f));
    TEST_ASSERT_EQUAL_INT(UI_METER_SEG_MID, ui_meter_segs(-6.0f));
    TEST_ASSERT_EQUAL_INT(UI_METER_SEGS, ui_meter_segs(0.0f));
    TEST_ASSERT_EQUAL_INT(UI_METER_SEGS, ui_meter_segs(3.0f));
}

static void test_meter_looks(void)
{
    const ui_meter_state_t m = {.rms = 22, .peak = 24, .hold = 28};
    TEST_ASSERT_EQUAL_INT(UI_SEG_LOW, ui_meter_seg_look(&m, 0));
    TEST_ASSERT_EQUAL_INT(UI_SEG_LOW, ui_meter_seg_look(&m, 20));
    TEST_ASSERT_EQUAL_INT(UI_SEG_MID, ui_meter_seg_look(&m, 21));
    TEST_ASSERT_EQUAL_INT(UI_SEG_MID_PEAK, ui_meter_seg_look(&m, 23));
    TEST_ASSERT_EQUAL_INT(UI_SEG_TRACK, ui_meter_seg_look(&m, 24));
    TEST_ASSERT_EQUAL_INT(UI_SEG_HOLD, ui_meter_seg_look(&m, 27));
    TEST_ASSERT_EQUAL_INT(UI_SEG_TRACK, ui_meter_seg_look(&m, 29));
    const ui_meter_state_t hot = {.rms = 30, .peak = 30, .hold = 0};
    TEST_ASSERT_EQUAL_INT(UI_SEG_HIGH, ui_meter_seg_look(&hot, 29));
}

/* Only what moved: the base of redrawing a few hundred pixels instead of the whole bar. */
static void test_meter_diff_is_only_what_moved(void)
{
    int lo = -1, hi = -1;
    const ui_meter_state_t a = {.rms = 10, .peak = 12, .hold = 14};
    TEST_ASSERT_FALSE(ui_meter_diff(&a, &a, &lo, &hi));
    const ui_meter_state_t b = {.rms = 11, .peak = 12, .hold = 14};
    TEST_ASSERT_TRUE(ui_meter_diff(&a, &b, &lo, &hi));
    TEST_ASSERT_EQUAL_INT(10, lo);
    TEST_ASSERT_EQUAL_INT(10, hi);
    const ui_meter_state_t c = {.rms = 10, .peak = 12, .hold = 16};
    TEST_ASSERT_TRUE(ui_meter_diff(&a, &c, &lo, &hi));
    TEST_ASSERT_EQUAL_INT(13, lo); /* the old hold segment and the new one */
    TEST_ASSERT_EQUAL_INT(15, hi);
}

static void test_meter_hold_rises_holds_falls(void)
{
    ui_meter_hold_t h;
    ui_meter_hold_reset(&h);
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, ui_meter_hold(&h, -10.0f, 1000));
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, ui_meter_hold(&h, -30.0f, 2400)); /* within 1.5 s */
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, ui_meter_hold(&h, -30.0f, 2500));
    TEST_ASSERT_EQUAL_FLOAT(-12.0f, ui_meter_hold(&h, -30.0f, 2600)); /* 100 ms at 20 dB/s after the hold */
    TEST_ASSERT_EQUAL_FLOAT(-14.0f, ui_meter_hold(&h, -30.0f, 2700));
    TEST_ASSERT_EQUAL_FLOAT(-30.0f, ui_meter_hold(&h, -30.0f, 9000)); /* never below the reading */
    TEST_ASSERT_EQUAL_FLOAT(-5.0f, ui_meter_hold(&h, -5.0f, 9100));   /* rises at once */
}

/* A bar drawn every 20 ms between the hub's frames (10 Hz): up at once, down at most 20 dB/s, by the time, not the calls. */
static void test_meter_follow_rises_at_once_falls_20_db_s(void)
{
    ui_meter_follow_t f;
    ui_meter_follow_reset(&f);
    TEST_ASSERT_EQUAL_FLOAT(-10.0f, ui_meter_follow(&f, -10.0f, 1000)); /* rises at once */
    TEST_ASSERT_EQUAL_FLOAT(-12.0f, ui_meter_follow(&f, -40.0f, 1100)); /* 100 ms at 20 dB/s */
    for (int64_t t = 1120; t <= 1200; t += 20) {                        /* five calls of 20 ms: the same 2 dB */
        ui_meter_follow(&f, -40.0f, t);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -14.0f, f.db);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -14.0f, ui_meter_follow(&f, -40.0f, 1200)); /* no time, no fall */
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -13.0f, ui_meter_follow(&f, -13.0f, 1220)); /* a higher reading: at once */
    TEST_ASSERT_EQUAL_FLOAT(-5.0f, ui_meter_follow(&f, -5.0f, 1240));
}

static void test_meter_follow_never_falls_past_the_reading(void)
{
    ui_meter_follow_t f;
    ui_meter_follow_reset(&f);
    ui_meter_follow(&f, -10.0f, 1000);
    TEST_ASSERT_EQUAL_FLOAT(-20.0f, ui_meter_follow(&f, -20.0f, 3000)); /* 2 s could fall 40 dB: stops at -20 */
    TEST_ASSERT_EQUAL_FLOAT(-20.0f, ui_meter_follow(&f, -20.0f, 3100));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -21.0f, ui_meter_follow(&f, -50.0f, 3150));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -21.0f, ui_meter_follow(&f, -50.0f, 3000)); /* the clock went back: no fall */
}

/* Silence (the hub's -90, -120 or NaN) ends at the scale's floor: the bar empties, the follower stays there. */
static void test_meter_follow_floor_and_reset(void)
{
    ui_meter_follow_t f;
    ui_meter_follow_reset(&f);
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, f.db);
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, ui_meter_follow(&f, -90.0f, 5000)); /* nothing below the floor, from the start */
    TEST_ASSERT_EQUAL_FLOAT(0.0f, ui_meter_follow(&f, 0.0f, 5100));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -20.0f, ui_meter_follow(&f, -120.0f, 6100));
    TEST_ASSERT_EQUAL_INT(20, ui_meter_segs(f.db));
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, ui_meter_follow(&f, NAN, 9100)); /* 3 s later: at the floor, not below */
    TEST_ASSERT_EQUAL_INT(0, ui_meter_segs(f.db));
    ui_meter_follow(&f, -6.0f, 9200);
    ui_meter_follow_reset(&f); /* the columns moved: nothing of the old bar stays */
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, f.db);
    TEST_ASSERT_EQUAL_FLOAT(-30.0f, ui_meter_follow(&f, -30.0f, 9220));
}

/* As OVERVIEW uses them (ui_ov.c read_bar): RMS and peak followed, the held peak from the raw peak. The bar's segments
 * stay in order: the followed RMS never above the followed peak, the hold never below it. */
static void test_meter_follow_keeps_rms_peak_hold_in_order(void)
{
    ui_meter_follow_t rms, peak;
    ui_meter_hold_t hold;
    ui_meter_follow_reset(&rms);
    ui_meter_follow_reset(&peak);
    ui_meter_hold_reset(&hold);
    uint32_t seed = 12345U;
    float raw_peak = -60.0f, raw_rms = -60.0f;
    for (int64_t t = 0; t < 60000; t += 20) {
        if (t % 100 == 0) { /* a new frame every 100 ms: one 5 ms block's peak and RMS, anywhere on the scale */
            seed = seed * 1103515245U + 12345U;
            raw_peak = -70.0f + (float)(seed >> 16 & 0x7FFF) / 32767.0f * 72.0f;
            seed = seed * 1103515245U + 12345U;
            raw_rms = raw_peak - (float)(seed >> 16 & 0x7FFF) / 32767.0f * 20.0f;
        }
        const float r = ui_meter_follow(&rms, raw_rms, t);
        const float p = ui_meter_follow(&peak, raw_peak, t);
        const float h = ui_meter_hold(&hold, raw_peak, t);
        TEST_ASSERT_TRUE(r <= p);
        TEST_ASSERT_TRUE(p <= h + 0.001f);
        TEST_ASSERT_TRUE(p >= raw_peak || raw_peak < -60.0f);
    }
}

/* ---- no word cut ---- */

/* 10 px a character at size 0, 8 at size 1, 7 at size 2 (bytes of UTF-8 counted as characters). */
static int32_t fake_width(const char *text, size_t bytes, int size, void *ctx)
{
    static const int per[3] = {10, 8, 7};
    int chars = 0;
    for (size_t i = 0; i < bytes; i++) {
        chars += ((unsigned char)text[i] & 0xC0) != 0x80;
    }
    return chars * per[size];
}

static void test_fit_order(void)
{
    ui_fit_t f;
    ui_fit_text("Greek", 74, 3, fake_width, NULL, &f); /* fits */
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_EQUAL_INT(0, f.size);
    TEST_ASSERT_EQUAL_STRING("Greek", f.line1);
    TEST_ASSERT_EQUAL_STRING("", f.line2);

    ui_fit_text("English AD", 74, 3, fake_width, NULL, &f); /* wraps at the space at the largest size */
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_EQUAL_INT(0, f.size);
    TEST_ASSERT_EQUAL_STRING("English", f.line1);
    TEST_ASSERT_EQUAL_STRING("AD", f.line2);

    ui_fit_text("Portuguese", 74, 3, fake_width, NULL, &f); /* one word: steps down a size, 7 px x 10 = 70 */
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_EQUAL_INT(2, f.size);
    TEST_ASSERT_EQUAL_STRING("Portuguese", f.line1);
    TEST_ASSERT_FALSE(f.hyphen);
}

static void test_fit_hyphen_as_the_last_resort_and_never_dots(void)
{
    ui_fit_t f;
    ui_fit_text("Luxembourgish", 74, 3, fake_width, NULL, &f);
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_TRUE(f.hyphen);
    TEST_ASSERT_EQUAL_STRING("Luxembour-", f.line1); /* 10 characters of 7 px: 70 of the 74 */
    TEST_ASSERT_EQUAL_STRING("gish", f.line2);
    TEST_ASSERT_NULL(strstr(f.line1, "..."));

    /* Whole Greek characters: never inside one. */
    ui_fit_text("Λουξεμβουργιανά", 74, 3, fake_width, NULL, &f);
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_EQUAL_STRING("Λουξεμβου-", f.line1);
    TEST_ASSERT_EQUAL_STRING("ργιανά", f.line2);

    /* A word's own hyphen is the place to wrap, and it stays on the first line. */
    ui_fit_text("Serbo-Croatian", 74, 3, fake_width, NULL, &f);
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_FALSE(f.hyphen);
    TEST_ASSERT_EQUAL_STRING("Serbo-", f.line1);
    TEST_ASSERT_EQUAL_STRING("Croatian", f.line2);

    /* One character over: the break leaves three characters, not a stray last letter. */
    ui_fit_text("Abcdefghijk", 74, 3, fake_width, NULL, &f);
    TEST_ASSERT_TRUE(f.fits);
    TEST_ASSERT_TRUE(f.hyphen);
    TEST_ASSERT_EQUAL_STRING("Abcdefgh-", f.line1);
    TEST_ASSERT_EQUAL_STRING("ijk", f.line2);

    /* Too long even broken: not reported as fitting, and still no dots. */
    ui_fit_text("Aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 74, 3, fake_width, NULL, &f);
    TEST_ASSERT_FALSE(f.fits);
    TEST_ASSERT_NULL(strstr(f.line1, "..."));
}

/* ---- the summary line and alarms: the Show Player's sentences ---- */

static void test_verdict_sentences_en(void)
{
    char s[UI_TROUBLE_TEXT];
    ui_lang_set(0);
    ui_verdict_good(13, 105, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("All good: 13 languages playing, 105 phones listening", s);
    ui_verdict_good(1, 1, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("All good: 1 language playing, 1 phone listening", s);
    ui_verdict_good(4, -1, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("All good: 4 languages playing", s);
    ui_verdict_alarms(0, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("No alarms", s);
    ui_verdict_alarms(3, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("3 alarms", s);

    const char *const names[3] = {"English", "English AD", "German"};
    ui_trouble_t t = {.kind = UI_TR_BOARD_NO_LINK, .board = 'B', .names_n = 3, .fine_n = 1};
    ui_names_join(names, 3, t.names, sizeof t.names);
    TEST_ASSERT_EQUAL_STRING("English, English AD and German", t.names);
    const char *const five[5] = {"A", "B", "C", "D", "E"};
    char list[UI_TROUBLE_LIST];
    ui_names_join(five, 4, list, sizeof list);
    TEST_ASSERT_EQUAL_STRING("A, B, C and D", list);
    ui_names_join(five, 5, list, sizeof list); /* a long list stays short (R13) */
    TEST_ASSERT_EQUAL_STRING("A, B, C and 2 more", list);
    strcpy(t.fine, "Greek");
    ui_verdict_problems(3, &t, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("3 problems: English, English AD and German reach no headphones: board B has no link.", s);
    ui_trouble_todo(&t, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("Check board B's cable and power. Greek is fine. Phones still get every language.", s);
    TEST_ASSERT_TRUE(ui_trouble_danger(&t));
}

static void test_verdict_sentences_el(void)
{
    char s[UI_TROUBLE_TEXT];
    int el = -1;
    for (int i = 0; i < ui_lang_count(); i++) {
        if (strcmp(ui_lang_code(i), "el") == 0) {
            el = i;
        }
    }
    TEST_ASSERT_TRUE(el >= 0);
    ui_lang_set(el);
    ui_verdict_good(13, 105, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("Όλα καλά: παίζουν 13 γλώσσες, ακούν 105 κινητά", s);
    ui_trouble_t t = {.kind = UI_TR_CLIP, .names_n = 1};
    strcpy(t.names, "German");
    ui_trouble_what(&t, s, sizeof s);
    TEST_ASSERT_EQUAL_STRING("German: πολύ δυνατά (CLIP)· οι θεατές ακούν παραμόρφωση.", s);
    ui_lang_set(0);
}

static void test_calm_board_waits_three_seconds_red_first_and_notes_recovery(void)
{
    static ui_calm_t c;
    static ui_trouble_t now[3], shown[UI_TROUBLES_MAX];
    ui_calm_reset(&c);
    memset(now, 0, sizeof now);
    now[0] = (ui_trouble_t){.kind = UI_TR_CLIP, .index = 2, .names_n = 1};
    strcpy(now[0].names, "German");
    TEST_ASSERT_EQUAL_INT(0, ui_calm_update(&c, now, 1, 1000, shown));
    TEST_ASSERT_EQUAL_INT(0, ui_calm_update(&c, now, 1, 3900, shown));
    TEST_ASSERT_EQUAL_INT(1, ui_calm_update(&c, now, 1, 4000, shown));

    now[1] = (ui_trouble_t){.kind = UI_TR_BOARD_NO_LINK, .index = 'B', .board = 'B', .names_n = 1};
    strcpy(now[1].names, "Greek");
    TEST_ASSERT_EQUAL_INT(1, ui_calm_update(&c, now, 2, 5000, shown));
    TEST_ASSERT_EQUAL_INT(2, ui_calm_update(&c, now, 2, 8000, shown));
    TEST_ASSERT_EQUAL_INT(UI_TR_BOARD_NO_LINK, shown[0].kind); /* red first */
    TEST_ASSERT_EQUAL_INT(UI_TR_CLIP, shown[1].kind);

    /* The clip goes: the note says what recovered and when. A problem that never showed leaves none. */
    now[0] = now[1];
    TEST_ASSERT_EQUAL_INT(1, ui_calm_update(&c, now, 1, 9000, shown));
    TEST_ASSERT_EQUAL_INT(2, c.recovered_n);
    TEST_ASSERT_EQUAL_INT64(0, c.recovered[0].at_ms); /* the board: still wrong */
    TEST_ASSERT_EQUAL_INT64(9000, c.recovered[1].at_ms);
    TEST_ASSERT_EQUAL_STRING("German is too loud (CLIP): guests hear distortion.", c.recovered[1].what);
}

void run_ui_redesign_tests(void)
{
    RUN_TEST(test_versions_in_usb_order_with_unused_channels);
    RUN_TEST(test_stereo_pair_is_one_version_a_mix_is_one_bar);
    RUN_TEST(test_two_streams_on_one_route_are_one_column);
    RUN_TEST(test_sixteen_versions_and_the_languages_count);
    RUN_TEST(test_meter_segments);
    RUN_TEST(test_meter_looks);
    RUN_TEST(test_meter_diff_is_only_what_moved);
    RUN_TEST(test_meter_hold_rises_holds_falls);
    RUN_TEST(test_meter_follow_rises_at_once_falls_20_db_s);
    RUN_TEST(test_meter_follow_never_falls_past_the_reading);
    RUN_TEST(test_meter_follow_floor_and_reset);
    RUN_TEST(test_meter_follow_keeps_rms_peak_hold_in_order);
    RUN_TEST(test_fit_order);
    RUN_TEST(test_fit_hyphen_as_the_last_resort_and_never_dots);
    RUN_TEST(test_verdict_sentences_en);
    RUN_TEST(test_verdict_sentences_el);
    RUN_TEST(test_calm_board_waits_three_seconds_red_first_and_notes_recovery);
}
