/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the now-playing strip's texts (ui_np.c; docs/ui.md "Now playing", ADR-0017): from
 * hub_api's own view of the Show Player's reports (hub_api_np_report(), hub_api_np_view()), every
 * state, the countdown and late start, the alarm, two players, staleness, nothing without a report,
 * and the font fallback for a name in a script the screen cannot draw.
 */
#include <string.h>

#include "hub_api.h"
#include "ui_np.h"
#include "unity.h"

#define ORIGIN   "lan 192.168.50.20 show-player/0.9"
#define ORIGIN_2 "lan 192.168.50.31 show-player/0.9"

static hub_api_np_t s_np;
static hub_api_np_view_t s_view;
static ui_np_text_t s_t;

/* Film 1 of 5 at 2:05.400 of a 1:32:00 film, 25 fps, next "Salt" at 21:00. */
static hub_api_np_report_t playing(void)
{
    hub_api_np_report_t r;
    memset(&r, 0, sizeof r);
    r.state = HUB_API_NP_PLAYING;
    r.running = true;
    strcpy(r.show, "EcoFrames 2026, day 1");
    strcpy(r.item_id, "opening");
    strcpy(r.title, "Ο δρόμος του νερού");
    r.item = 1;
    r.items = 5;
    r.position_ms = 125400;
    r.duration_ms = 5520000;
    r.fps_milli = 25000;
    strcpy(r.next_title, "Salt");
    strcpy(r.next_at, "21:00");
    return r;
}

static void report_at(const char *origin, const hub_api_np_report_t *r, uint64_t now)
{
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&s_np, origin, r, now, NULL, NULL, NULL));
}

/* The strip at `now` (the hub's clock), with fonts that draw everything (NULL) or not. */
static const ui_np_text_t *strip_at(uint64_t now, ui_np_renders_fn renders)
{
    bool have = hub_api_np_view(&s_np, now, &s_view);
    ui_np_texts(&s_view, have, renders, &s_t);
    return &s_t;
}

/* Fonts with Latin, Greek and Cyrillic only: nothing of three bytes or more in UTF-8 but "·". */
static bool no_cjk(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 0xE0 && !(p[0] == 0xE2 && p[1] == 0x80)) { /* E2 80 xx: dashes, quotes, "…" */
            return false;
        }
    }
    return true;
}

static void reset(void)
{
    hub_api_np_init(&s_np);
}

/* ------------------------------------------------------------------------- */

static void test_nothing_without_a_report(void)
{
    reset();
    const ui_np_text_t *t = strip_at(1000, NULL);
    TEST_ASSERT_FALSE(t->shown);
    TEST_ASSERT_EQUAL_STRING("", t->title);
    TEST_ASSERT_EQUAL_STRING("", t->state);
    ui_np_texts(NULL, true, NULL, &s_t);
    TEST_ASSERT_FALSE(s_t.shown);
}

static void test_playing(void)
{
    reset();
    hub_api_np_report_t r = playing();
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(10000, NULL);
    TEST_ASSERT_TRUE(t->shown);
    TEST_ASSERT_FALSE(t->stale);
    TEST_ASSERT_TRUE(t->fast);
    TEST_ASSERT_EQUAL_STRING("PLAYING", t->state);
    TEST_ASSERT_EQUAL(UI_NP_OK, t->state_level);
    TEST_ASSERT_EQUAL_STRING("Ο δρόμος του νερού", t->title);
    TEST_ASSERT_EQUAL(UI_NP_OK, t->text_level);
    TEST_ASSERT_EQUAL_STRING("TC 00:02:05:10", t->time);
    TEST_ASSERT_EQUAL_STRING("1:29:55", t->big); /* 1:29:54.6 left, rounded up */
    TEST_ASSERT_EQUAL_STRING("LEFT", t->big_label);
    TEST_ASSERT_EQUAL(UI_NP_OK, t->big_level);
    TEST_ASSERT_TRUE(t->progress_shown);
    TEST_ASSERT_EQUAL(22, t->progress); /* 125.4 s of 5520 s */
    TEST_ASSERT_EQUAL_STRING("Next: Salt at 21:00 \xC2\xB7 film 1 of 5 \xC2\xB7 EcoFrames 2026, day 1", t->info);
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->info_level);
}

/* Between reports the hub moves the position on by its own clock: the strip counts on. */
static void test_counts_on_between_reports(void)
{
    reset();
    hub_api_np_report_t r = playing();
    report_at(ORIGIN, &r, 10000);
    TEST_ASSERT_EQUAL_STRING("TC 00:02:06:00", strip_at(10600, NULL)->time);
    TEST_ASSERT_EQUAL_STRING("1:29:54", s_t.big);
    TEST_ASSERT_EQUAL_STRING("TC 00:02:06:01", strip_at(10640, NULL)->time); /* one frame = 40 ms */
}

static void test_out_point_and_unknown_end(void)
{
    reset();
    hub_api_np_report_t r = playing();
    r.out_ms = 5490000; /* the remaining time counts to the out point */
    r.fps_milli = 0;    /* no frame rate: the elapsed time */
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(10000, NULL);
    TEST_ASSERT_EQUAL_STRING("1:29:25", t->big);
    TEST_ASSERT_EQUAL_STRING("elapsed 0:02:05", t->time);
    TEST_ASSERT_EQUAL(22, t->progress); /* 125.4 of 5490 s */

    r.out_ms = r.duration_ms = 0; /* an unknown end */
    report_at(ORIGIN, &r, 11000);
    t = strip_at(11000, NULL);
    TEST_ASSERT_EQUAL_STRING("-:--:--", t->big);
    TEST_ASSERT_EQUAL_STRING("", t->big_label);
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->big_level);
    TEST_ASSERT_FALSE(t->progress_shown);
}

static void test_states(void)
{
    static const struct {
        uint8_t state;
        bool running;
        const char *text;
        int level;
        bool fast;
    } k[] = {
        {HUB_API_NP_PAUSED, false, "PAUSED", UI_NP_WARN, false},
        {HUB_API_NP_BLACKOUT, true, "BLACKOUT", UI_NP_ERROR, true},   /* the film plays on under it */
        {HUB_API_NP_BLACKOUT, false, "BLACKOUT", UI_NP_ERROR, false},
        {HUB_API_NP_STOPPED, false, "STOPPED", UI_NP_NEUTRAL, false},
        {HUB_API_NP_HOLDING, false, "HOLDING PICTURE", UI_NP_NEUTRAL, false},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        reset();
        hub_api_np_report_t r = playing();
        r.state = k[i].state;
        r.running = k[i].running;
        report_at(ORIGIN, &r, 10000);
        const ui_np_text_t *t = strip_at(10500, NULL);
        TEST_ASSERT_EQUAL_STRING(k[i].text, t->state);
        TEST_ASSERT_EQUAL(k[i].level, t->state_level);
        TEST_ASSERT_EQUAL(k[i].fast, t->fast);
    }
}

static void test_no_film_shows_the_show(void)
{
    reset();
    hub_api_np_report_t r;
    memset(&r, 0, sizeof r);
    r.state = HUB_API_NP_HOLDING;
    strcpy(r.show, "EcoFrames 2026, day 1");
    strcpy(r.next_title, "Salt");
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(10000, NULL);
    TEST_ASSERT_EQUAL_STRING("EcoFrames 2026, day 1", t->title);
    TEST_ASSERT_EQUAL_STRING("", t->time);
    TEST_ASSERT_EQUAL_STRING("-:--:--", t->big);
    TEST_ASSERT_FALSE(t->progress_shown);
    TEST_ASSERT_EQUAL_STRING("Next: Salt, after this one", t->info); /* the show is the title already */

    r.show[0] = 0;
    r.state = HUB_API_NP_STOPPED;
    report_at(ORIGIN, &r, 11000);
    TEST_ASSERT_EQUAL_STRING("No film", strip_at(11000, NULL)->title);
}

static void test_armed_and_late(void)
{
    reset();
    hub_api_np_report_t r = playing();
    r.state = HUB_API_NP_ARMED;
    r.running = false;
    r.position_ms = 0;
    r.countdown_ms = 90000;
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(10400, NULL); /* the hub counts down too */
    TEST_ASSERT_EQUAL_STRING("ARMED", t->state);
    TEST_ASSERT_EQUAL(UI_NP_WARN, t->state_level);
    TEST_ASSERT_EQUAL_STRING("0:01:30", t->big); /* 89.6 s, rounded up */
    TEST_ASSERT_EQUAL_STRING("STARTS IN", t->big_label);
    TEST_ASSERT_EQUAL(UI_NP_WARN, t->big_level);
    TEST_ASSERT_EQUAL_STRING("TC 00:00:00:00", t->time);
    TEST_ASSERT_FALSE(t->fast);

    r.countdown_ms = -12500; /* the start is late: the operator's GO is due */
    report_at(ORIGIN, &r, 11000);
    t = strip_at(11000, NULL);
    TEST_ASSERT_EQUAL_STRING("ARMED \xC2\xB7 LATE", t->state);
    TEST_ASSERT_EQUAL(UI_NP_ERROR, t->state_level);
    TEST_ASSERT_EQUAL_STRING("0:00:12", t->big);
    TEST_ASSERT_EQUAL_STRING("LATE BY", t->big_label);
    TEST_ASSERT_EQUAL(UI_NP_ERROR, t->big_level);
}

static void test_alarm_and_two_players(void)
{
    reset();
    hub_api_np_report_t r = playing();
    report_at(ORIGIN, &r, 10000);
    report_at(ORIGIN_2, &r, 10500); /* a second player: the newest sender wins */
    const ui_np_text_t *t = strip_at(10500, NULL);
    TEST_ASSERT_EQUAL_STRING("Two players report: also " ORIGIN, t->info);
    TEST_ASSERT_EQUAL(UI_NP_WARN, t->info_level);

    strcpy(r.alarm, "Projector lamp: 1980 hours (PJLink)"); /* the alarm comes first */
    report_at(ORIGIN_2, &r, 11000);
    t = strip_at(11000, NULL);
    TEST_ASSERT_EQUAL_STRING("\xEF\x81\xB1 Projector lamp: 1980 hours (PJLink)", t->info);
    TEST_ASSERT_EQUAL(UI_NP_WARN, t->info_level);
    TEST_ASSERT_EQUAL_STRING("PLAYING", t->state);

    r.alarm[0] = 0; /* no alarm, and the first player last reported 6 s ago: the next film again */
    report_at(ORIGIN_2, &r, 16000);
    t = strip_at(16000, NULL);
    TEST_ASSERT_EQUAL_STRING("Next: Salt at 21:00 \xC2\xB7 film 1 of 5 \xC2\xB7 EcoFrames 2026, day 1", t->info);
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->info_level);
}

static void test_stale(void)
{
    reset();
    hub_api_np_report_t r = playing();
    strcpy(r.alarm, "Projector lamp: 1980 hours (PJLink)");
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(22400, NULL); /* 12.4 s without a report */
    TEST_ASSERT_TRUE(t->shown);
    TEST_ASSERT_TRUE(t->stale);
    TEST_ASSERT_FALSE(t->fast);
    TEST_ASSERT_EQUAL_STRING("The player is not reporting (12 s)", t->info); /* before the alarm */
    TEST_ASSERT_EQUAL(UI_NP_WARN, t->info_level);
    TEST_ASSERT_EQUAL_STRING("PLAYING", t->state); /* the last state and film, greyed */
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->state_level);
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->text_level);
    TEST_ASSERT_EQUAL(UI_NP_NEUTRAL, t->big_level);
    TEST_ASSERT_EQUAL_STRING("Ο δρόμος του νερού", t->title);
    TEST_ASSERT_EQUAL_STRING("TC 00:02:10:10", t->time); /* the hub stopped it 5 s past the report */

    report_at(ORIGIN, &r, 23000); /* reporting again */
    t = strip_at(23000, NULL);
    TEST_ASSERT_FALSE(t->stale);
    TEST_ASSERT_EQUAL(UI_NP_OK, t->state_level);

    r.state = HUB_API_NP_OFF; /* the player closes: nothing at all */
    report_at(ORIGIN, &r, 24000);
    TEST_ASSERT_FALSE(strip_at(24000, NULL)->shown);
}

/* A name the fonts cannot draw: the film's id, "Next film", no show. */
static void test_font_fallback(void)
{
    reset();
    hub_api_np_report_t r = playing();
    strcpy(r.title, "千と千尋の神隠し");
    strcpy(r.item_id, "spirited-away");
    strcpy(r.next_title, "東京物語");
    strcpy(r.show, "映画祭");
    report_at(ORIGIN, &r, 10000);
    const ui_np_text_t *t = strip_at(10000, no_cjk);
    TEST_ASSERT_EQUAL_STRING("spirited-away", t->title);
    TEST_ASSERT_EQUAL_STRING("Next film at 21:00 \xC2\xB7 film 1 of 5", t->info);

    r.next_at[0] = 0;
    strcpy(r.title, "Жизнь — Ελλάδα — Amélie"); /* Cyrillic, Greek, Latin, a dash: drawn */
    report_at(ORIGIN, &r, 11000);
    t = strip_at(11000, no_cjk);
    TEST_ASSERT_EQUAL_STRING("Жизнь — Ελλάδα — Amélie", t->title);
    TEST_ASSERT_EQUAL_STRING("Next film after this one \xC2\xB7 film 1 of 5", t->info);
}

void run_ui_lang_tests(void); /* test_ui_lang.c */
void run_ui_plan_tests(void); /* test_ui_plan.c */
void run_ui_perf_tests(void); /* test_ui_perf.c */
void run_ui_redesign_tests(void); /* test_ui_redesign.c */

void run_hub_ui_tests(void)
{
    RUN_TEST(test_nothing_without_a_report);
    RUN_TEST(test_playing);
    RUN_TEST(test_counts_on_between_reports);
    RUN_TEST(test_out_point_and_unknown_end);
    RUN_TEST(test_states);
    RUN_TEST(test_no_film_shows_the_show);
    RUN_TEST(test_armed_and_late);
    RUN_TEST(test_alarm_and_two_players);
    RUN_TEST(test_stale);
    RUN_TEST(test_font_fallback);
    run_ui_lang_tests();
    run_ui_plan_tests();
    run_ui_perf_tests();
    run_ui_redesign_tests();
}
