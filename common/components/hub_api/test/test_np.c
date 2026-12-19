/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's now playing (docs/control-api.md "Now playing", ADR-0017): the fields and
 * their rules, the UTF-8 cut, the senders' rate, status.now_playing between reports, staleness, the
 * as-run journal lines and the timecode (the same as tools/api_sim writes), the film title handed to the
 * phones (a fake net_mcast_set_title()).
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

/* The transport's form fields: NULL-terminated key/value pairs. */
typedef struct {
    const char *kv[40];
} form_t;

static const char *get(void *ctx, const char *key)
{
    const form_t *f = ctx;
    for (int i = 0; f->kv[i] != NULL; i += 2) {
        if (strcmp(f->kv[i], key) == 0) {
            return f->kv[i + 1];
        }
    }
    return NULL;
}

static hub_api_err_t parse(hub_api_np_report_t *r, const form_t *f, const char **field, char *msg, size_t len)
{
    return hub_api_np_parse(r, get, (void *)f, field, msg, len);
}

/* One report from a form that must parse. */
static hub_api_np_report_t rep(const form_t *f)
{
    hub_api_np_report_t r;
    char msg[96];
    const char *field;
    TEST_ASSERT_EQUAL_MESSAGE(HUB_API_OK, parse(&r, f, &field, msg, sizeof msg), msg);
    return r;
}

static void expect_bad(const form_t *f, const char *field, const char *msg)
{
    hub_api_np_report_t r;
    char m[96];
    const char *got = NULL;
    TEST_ASSERT_EQUAL_MESSAGE(HUB_API_ERR_BAD_ARG, parse(&r, f, &got, m, sizeof m), msg);
    TEST_ASSERT_EQUAL_STRING(field, got);
    TEST_ASSERT_EQUAL_STRING(msg, m);
}

#define PLAYING_OPENING                                                                                      \
    "state", "playing", "show", "EcoFrames 2026", "item_id", "opening", "title", "Opening film", "item", "1", \
        "items", "5", "duration_ms", "5520000", "fps", "25"

/* ------------------------------------------------------------------------- */

static void test_parse_full_and_defaults(void)
{
    const form_t only_state = {{"state", "holding", NULL}};
    hub_api_np_report_t r = rep(&only_state);
    TEST_ASSERT_EQUAL(HUB_API_NP_HOLDING, r.state);
    TEST_ASSERT_FALSE(r.running);
    TEST_ASSERT_EQUAL_STRING("", r.item_id);
    TEST_ASSERT_EQUAL_UINT32(0, r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(0, r.fps_milli);
    TEST_ASSERT_EQUAL_STRING("", r.next_at);

    const form_t full = {{"state", "armed", "running", "1", "show", "Day 1", "item_id", "salt-2", "title",
                          "Αλάτι", "item", "2", "items", "5", "position_ms", "0", "duration_ms", "5400000",
                          "out_ms", "5300000", "fps", "23.976", "countdown_ms", "-1500", "next_title", "Τρίτη",
                          "next_at", "22:30:15", "alarm", "Film file missing", "clock", "2026-10-03T20:59:58.5",
                          "unknown_field", "ignored", NULL}};
    r = rep(&full);
    TEST_ASSERT_EQUAL(HUB_API_NP_ARMED, r.state);
    TEST_ASSERT_FALSE(r.running); /* running counts under blackout only */
    TEST_ASSERT_EQUAL_STRING("salt-2", r.item_id);
    TEST_ASSERT_EQUAL_STRING("Αλάτι", r.title);
    TEST_ASSERT_EQUAL(2, r.item);
    TEST_ASSERT_EQUAL(5, r.items);
    TEST_ASSERT_EQUAL_UINT32(5300000, r.out_ms);
    TEST_ASSERT_EQUAL_UINT32(23976, r.fps_milli);
    TEST_ASSERT_EQUAL_INT32(-1500, r.countdown_ms);
    TEST_ASSERT_EQUAL_STRING("22:30:15", r.next_at);
    TEST_ASSERT_EQUAL_STRING("2026-10-03T20:59:58.5", r.clock);
    TEST_ASSERT_EQUAL_STRING("Film file missing", r.alarm);

    const form_t blackout = {{"state", "blackout", "running", "1", "countdown_ms", "500", NULL}};
    r = rep(&blackout);
    TEST_ASSERT_TRUE(r.running);
    TEST_ASSERT_EQUAL_INT32(0, r.countdown_ms); /* armed only */
    const form_t paused = {{"state", "paused", "running", "1", NULL}};
    TEST_ASSERT_FALSE(rep(&paused).running);
    const form_t playing = {{"state", "playing", "running", "0", "fps", "29.97", NULL}};
    r = rep(&playing);
    TEST_ASSERT_TRUE(r.running);
    TEST_ASSERT_EQUAL_UINT32(29970, r.fps_milli);
    const form_t empty_values = {{"state", "stopped", "item", "", "fps", "", "next_at", "", "clock", "", NULL}};
    TEST_ASSERT_EQUAL(HUB_API_NP_STOPPED, rep(&empty_values).state); /* empty = not sent */
}

static void test_parse_rules(void)
{
    const char *states = "state: playing, paused, stopped, holding, blackout, armed or off";
    expect_bad(&(form_t){{NULL}}, "state", states);
    expect_bad(&(form_t){{"state", "Playing", NULL}}, "state", states);
    expect_bad(&(form_t){{"state", "playing", "running", "2", NULL}}, "running", "running: 0 or 1");
    expect_bad(&(form_t){{"state", "playing", "items", "1000", NULL}}, "items", "items: 0..999");
    expect_bad(&(form_t){{"state", "playing", "items", "5", "item", "6", NULL}}, "item", "item: 0..items");
    expect_bad(&(form_t){{"state", "playing", "item", "1", NULL}}, "item", "item: 0..items");
    expect_bad(&(form_t){{"state", "playing", "position_ms", "-1", NULL}}, "position_ms", "position_ms: 0..86400000");
    expect_bad(&(form_t){{"state", "playing", "duration_ms", "86400001", NULL}}, "duration_ms",
               "duration_ms: 0..86400000");
    expect_bad(&(form_t){{"state", "playing", "out_ms", "1e3", NULL}}, "out_ms", "out_ms: 0..86400000");
    expect_bad(&(form_t){{"state", "playing", "position_ms", " 5", NULL}}, "position_ms", "position_ms: 0..86400000");
    const char *fps = "fps: 0, or 1..300 with up to 3 decimals";
    expect_bad(&(form_t){{"state", "playing", "fps", "0.5", NULL}}, "fps", fps);
    expect_bad(&(form_t){{"state", "playing", "fps", "301", NULL}}, "fps", fps);
    expect_bad(&(form_t){{"state", "playing", "fps", "23.9761", NULL}}, "fps", fps);
    expect_bad(&(form_t){{"state", "playing", "fps", "25.", NULL}}, "fps", fps);
    expect_bad(&(form_t){{"state", "playing", "fps", "-25", NULL}}, "fps", fps);
    expect_bad(&(form_t){{"state", "armed", "countdown_ms", "-86400001", NULL}}, "countdown_ms",
               "countdown_ms: -86400000..86400000");
    expect_bad(&(form_t){{"state", "playing", "item_id", "a b", NULL}}, "item_id", "item_id: 1..40 of A-Z a-z 0-9 _ -");
    expect_bad(&(form_t){{"state", "playing", "item_id", "x123456789x123456789x123456789x123456789y", NULL}},
               "item_id", "item_id: 1..40 of A-Z a-z 0-9 _ -");
    expect_bad(&(form_t){{"state", "playing", "next_at", "24:00", NULL}}, "next_at", "next_at: HH:MM or HH:MM:SS");
    expect_bad(&(form_t){{"state", "playing", "next_at", "9:00", NULL}}, "next_at", "next_at: HH:MM or HH:MM:SS");
    expect_bad(&(form_t){{"state", "playing", "next_at", "21:00:", NULL}}, "next_at", "next_at: HH:MM or HH:MM:SS");
    const char *clock = "clock: YYYY-MM-DDTHH:MM:SS[.fff]";
    expect_bad(&(form_t){{"state", "playing", "clock", "2026-10-03 21:00:00", NULL}}, "clock", clock);
    expect_bad(&(form_t){{"state", "playing", "clock", "2026-13-03T21:00:00", NULL}}, "clock", clock);
    expect_bad(&(form_t){{"state", "playing", "clock", "2026-10-03T21:00:00.", NULL}}, "clock", clock);
    expect_bad(&(form_t){{"state", "playing", "clock", "2026-10-03T21:00:00.1234", NULL}}, "clock", clock);
    expect_bad(&(form_t){{"state", "playing", "title", "\xC3\x28", NULL}}, "title", "title: UTF-8 text");
    expect_bad(&(form_t){{"state", "playing", "alarm", "\xE2\x82", NULL}}, "alarm", "alarm: UTF-8 text");
    /* field and msg may be NULL */
    hub_api_np_report_t r;
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_np_parse(&r, get, &(form_t){{NULL}}, NULL, NULL, 0));
}

static void test_utf8_cut(void)
{
    char b[8];
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, sizeof b, "abc"));
    TEST_ASSERT_EQUAL_STRING("abc", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, sizeof b, "αβγδ")); /* 8 bytes into 7: three letters */
    TEST_ASSERT_EQUAL_STRING("αβγ", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, 6, "αβγ")); /* 5 bytes room: two letters, never half of one */
    TEST_ASSERT_EQUAL_STRING("αβ", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, sizeof b, "a\tb\nc\x7f"));
    TEST_ASSERT_EQUAL_STRING("a b c ", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, 7, "ab\xF0\x9F\x8E\xAC" "cd")); /* 4-byte clapper board */
    TEST_ASSERT_EQUAL_STRING("ab\xF0\x9F\x8E\xAC", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, 6, "ab\xF0\x9F\x8E\xAC"));
    TEST_ASSERT_EQUAL_STRING("ab", b);
    TEST_ASSERT_FALSE(hub_api_utf8_cut(b, sizeof b, "abcdefgh\xC3\x28")); /* invalid after the cut too */
    TEST_ASSERT_EQUAL_STRING("", b);
    TEST_ASSERT_TRUE(hub_api_utf8_cut(b, sizeof b, NULL));
    TEST_ASSERT_EQUAL_STRING("", b);

    /* The report's limits: 128 bytes of title = 64 Greek letters, the 65th is cut. */
    char title[200] = "";
    for (int i = 0; i < 65; i++) {
        strcat(title, "λ");
    }
    hub_api_np_report_t r = rep(&(form_t){{"state", "playing", "title", title, "show", title, NULL}});
    TEST_ASSERT_EQUAL(128, strlen(r.title));
    TEST_ASSERT_EQUAL(64, strlen(r.show));
    strcpy(title, "a");
    for (int i = 0; i < 64; i++) {
        strcat(title, "λ"); /* 129 bytes: the last letter would end at byte 129 */
    }
    r = rep(&(form_t){{"state", "playing", "next_title", title, NULL}});
    TEST_ASSERT_EQUAL(127, strlen(r.next_title));
}

/* ------------------------------------------------------------------------- */

static void test_rate_per_sender(void)
{
    hub_api_np_t np;
    hub_api_np_init(&np);
    const hub_api_np_report_t r = rep(&(form_t){{PLAYING_OPENING, NULL}});
    uint32_t retry = 0;
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1000, NULL, &retry, NULL));
    }
    TEST_ASSERT_EQUAL(HUB_API_ERR_BUSY, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1000, NULL, &retry, NULL));
    TEST_ASSERT_EQUAL_UINT32(500, retry);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BUSY, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1300, NULL, &retry, NULL));
    TEST_ASSERT_EQUAL_UINT32(200, retry);
    TEST_ASSERT_EQUAL_UINT32(4, np.reports); /* a refused report is not taken */
    /* another sender has its own budget */
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "cable hubctl", &r, 1300, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1500, NULL, &retry, NULL));

    /* A player that reports once a second plus two quick changes is never refused, for an hour. */
    hub_api_np_init(&np);
    for (uint64_t t = 0; t < 3600u * 1000u; t += 1000u) {
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.3 p/1", &r, t, NULL, NULL, NULL));
        if (t % 60000u == 0) {
            TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.3 p/1", &r, t + 100, NULL, NULL, NULL));
            TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.3 p/1", &r, t + 200, NULL, NULL, NULL));
        }
    }
    /* Three a second for long is refused part of the time. */
    hub_api_np_init(&np);
    int busy = 0;
    for (uint64_t t = 0; t < 10000u; t += 333u) {
        busy += hub_api_np_report(&np, "lan 10.0.0.4 p/1", &r, t, NULL, NULL, NULL) == HUB_API_ERR_BUSY;
    }
    TEST_ASSERT_TRUE(busy >= 6 && busy <= 12);
    /* Five senders: the least recent one is forgotten (and starts again with a full budget). */
    hub_api_np_init(&np);
    const char *who[5] = {"a", "b", "c", "d", "e"};
    for (int i = 0; i < 5; i++) {
        for (int k = 0; k < 4; k++) {
            TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, who[i], &r, 100u + (uint64_t)i, NULL, NULL, NULL));
        }
    }
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "a", &r, 105, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL(HUB_API_ERR_BUSY, hub_api_np_report(&np, "e", &r, 105, NULL, NULL, NULL));
}

static void test_view_between_reports(void)
{
    hub_api_np_t np;
    hub_api_np_view_t v;
    hub_api_np_init(&np);
    TEST_ASSERT_FALSE(hub_api_np_view(&np, 0, &v)); /* null: nothing reported since the start */
    TEST_ASSERT_EQUAL_UINT32(0, v.reports);

    hub_api_np_report_t r = rep(&(form_t){{PLAYING_OPENING, "position_ms", "1000", "out_ms", "8000", NULL}});
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 10000, NULL, NULL, NULL));
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 12500, &v));
    TEST_ASSERT_EQUAL_STRING("lan 10.0.0.2 player/1", v.origin);
    TEST_ASSERT_EQUAL_STRING("", v.other_origin);
    TEST_ASSERT_EQUAL_UINT32(2500, v.age_ms);
    TEST_ASSERT_FALSE(v.stale);
    TEST_ASSERT_EQUAL_UINT32(3500, v.r.position_ms); /* moved on by the hub's clock */
    TEST_ASSERT_TRUE(v.remaining_known);
    TEST_ASSERT_EQUAL_UINT32(4500, v.remaining_ms); /* to the out point */
    TEST_ASSERT_EQUAL_STRING("Opening film", v.r.title);
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 15000, &v));
    TEST_ASSERT_FALSE(v.stale); /* 5000: not yet */
    TEST_ASSERT_EQUAL_UINT32(6000, v.r.position_ms);
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 15001, &v));
    TEST_ASSERT_TRUE(v.stale);
    TEST_ASSERT_EQUAL_UINT32(6000, v.r.position_ms); /* at most 5 s past the report */
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 99999, &v));
    TEST_ASSERT_EQUAL_UINT32(6000, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(89999, v.age_ms);

    /* never past the end: the out point at 7.5 s of a report at 4 s */
    r = rep(&(form_t){{PLAYING_OPENING, "position_ms", "4000", "out_ms", "7500", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 100000, NULL, NULL, NULL);
    hub_api_np_view(&np, 104900, &v);
    TEST_ASSERT_EQUAL_UINT32(7500, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(0, v.remaining_ms);
    /* a position already past the end does not move back */
    r = rep(&(form_t){{PLAYING_OPENING, "position_ms", "9000", "out_ms", "7500", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 110000, NULL, NULL, NULL);
    hub_api_np_view(&np, 111000, &v);
    TEST_ASSERT_EQUAL_UINT32(9000, v.r.position_ms);
    TEST_ASSERT_EQUAL_UINT32(0, v.remaining_ms);
    /* without out_ms the duration is the end */
    r = rep(&(form_t){{PLAYING_OPENING, "position_ms", "5519000", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 120000, NULL, NULL, NULL);
    hub_api_np_view(&np, 122000, &v);
    TEST_ASSERT_EQUAL_UINT32(5520000, v.r.position_ms);

    /* paused: the position stays */
    r = rep(&(form_t){{"state", "paused", "item_id", "x", "position_ms", "1000", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 130000, NULL, NULL, NULL);
    hub_api_np_view(&np, 133000, &v);
    TEST_ASSERT_EQUAL_UINT32(1000, v.r.position_ms);
    TEST_ASSERT_FALSE(v.remaining_known); /* no end known */
    /* blackout with the film running moves, without it it does not */
    r = rep(&(form_t){{"state", "blackout", "running", "1", "item_id", "x", "position_ms", "1000", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 140000, NULL, NULL, NULL);
    hub_api_np_view(&np, 141000, &v);
    TEST_ASSERT_EQUAL_UINT32(2000, v.r.position_ms);
    TEST_ASSERT_TRUE(v.r.running);
    /* armed: the countdown counts down, and below 0 once late */
    r = rep(&(form_t){{"state", "armed", "item_id", "salt", "countdown_ms", "3000", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 150000, NULL, NULL, NULL);
    hub_api_np_view(&np, 152000, &v);
    TEST_ASSERT_EQUAL_INT32(1000, v.r.countdown_ms);
    hub_api_np_view(&np, 154500, &v);
    TEST_ASSERT_EQUAL_INT32(-1500, v.r.countdown_ms);
    hub_api_np_view(&np, 190000, &v);
    TEST_ASSERT_EQUAL_INT32(-2000, v.r.countdown_ms); /* stale: it stops at 5 s past the report */
    /* no item: no remaining time */
    r = rep(&(form_t){{"state", "holding", "duration_ms", "1000", NULL}});
    hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 200000, NULL, NULL, NULL);
    hub_api_np_view(&np, 200000, &v);
    TEST_ASSERT_FALSE(v.remaining_known);
}

/* One step: the report, its answer, whether it changed, and its journal lines joined by " | ". */
static void step(hub_api_np_t *np, const char *origin, const form_t *f, uint64_t now, bool want_changed,
                 const char *want_lines)
{
    const hub_api_np_report_t r = rep(f);
    hub_api_np_journal_t jl;
    bool changed;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(np, origin, &r, now, &changed, NULL, &jl));
    char got[600] = "";
    for (int i = 0; i < jl.n; i++) {
        if (i > 0) {
            strcat(got, " | ");
        }
        strcat(got, jl.line[i]);
    }
    TEST_ASSERT_EQUAL_STRING(want_lines, got);
    TEST_ASSERT_EQUAL_MESSAGE(want_changed, changed, want_lines);
}

#define P "lan 192.168.50.20 show-player/0.9"

static void test_as_run_journal(void)
{
    hub_api_np_t np;
    hub_api_np_view_t v;
    hub_api_np_init(&np);
    uint32_t changes = 0;

    step(&np, P, &(form_t){{"state", "holding", "items", "5", "next_title", "Opening film", "next_at", "21:00", NULL}},
         1000, true, "now_playing " P ": holding");
    step(&np, P, &(form_t){{"state", "holding", "items", "5", "next_title", "Opening film", "next_at", "21:00", NULL}},
         2000, false, ""); /* the same again: no line, no event */
    step(&np, P,
         &(form_t){{"state", "armed", "item_id", "opening", "item", "1", "items", "5", "countdown_ms", "60000", NULL}},
         3000, true, "now_playing " P ": armed 1/5 opening");
    step(&np, P,
         &(form_t){{"state", "armed", "item_id", "opening", "item", "1", "items", "5", "countdown_ms", "59000", NULL}},
         4000, false, ""); /* only the countdown moved */
    step(&np, P, &(form_t){{"state", "playing", "item_id", "opening", "title", "Ο \"δρόμος\" του νερού", "item", "1",
                            "items", "5", "show", "EcoFrames 2026", NULL}},
         5000, true,
         "now_playing " P ": start 1/5 opening \"Ο 'δρόμος' του νερού\" at 0:00:00");
    step(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "1000", NULL}}, 6000, false, ""); /* once a second */
    step(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "286000", "alarm", "Dropped frames", NULL}}, 7000, true,
         ""); /* an alarm: an event, not a journal line */
    step(&np, P, &(form_t){{"state", "paused", "item_id", "opening", "item", "1", "items", "5", "position_ms", "286400",
                            "alarm", "Dropped frames", NULL}},
         8000, true, "now_playing " P ": paused 1/5 opening at 0:04:46");
    step(&np, P, &(form_t){{"state", "blackout", "running", "1", "item_id", "opening", "item", "1", "items", "5",
                            "position_ms", "286400", NULL}},
         9000, true, "now_playing " P ": blackout (sound on) 1/5 opening at 0:04:46");
    step(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "287400", NULL}}, 10000, true,
         "now_playing " P ": playing 1/5 opening at 0:04:47");
    /* the next item: the end of this one and the start of the next */
    step(&np, P, &(form_t){{"state", "playing", "item_id", "salt", "title", "Salt", "item", "2", "items", "5", NULL}},
         11500, true, "now_playing " P ": end 1/5 opening at 0:04:48 | now_playing " P ": start 2/5 salt \"Salt\" at 0:00:00");
    step(&np, P, &(form_t){{"state", "holding", "items", "5", NULL}}, 12000, true,
         "now_playing " P ": end 2/5 salt at 0:00:00 | now_playing " P ": holding");
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 12000, &v));
    changes = v.changes;

    /* stale: one line from the tick, the change counted once (the view counted it already) */
    hub_api_np_journal_t jl;
    TEST_ASSERT_FALSE(hub_api_np_tick(&np, 17000, &jl));
    TEST_ASSERT_EQUAL(0, jl.n);
    hub_api_np_view(&np, 17001, &v);
    TEST_ASSERT_TRUE(v.stale);
    TEST_ASSERT_EQUAL_UINT32(changes + 1, v.changes);
    TEST_ASSERT_TRUE(hub_api_np_tick(&np, 17001, &jl));
    TEST_ASSERT_EQUAL(1, jl.n);
    TEST_ASSERT_EQUAL_STRING("now_playing " P ": not reporting (no report for 5 s)", jl.line[0]);
    TEST_ASSERT_FALSE(hub_api_np_tick(&np, 18000, &jl));
    hub_api_np_view(&np, 18000, &v);
    TEST_ASSERT_EQUAL_UINT32(changes + 1, v.changes);
    step(&np, P, &(form_t){{"state", "holding", "items", "5", NULL}}, 30000, true,
         "now_playing " P ": reporting again: holding");
    hub_api_np_view(&np, 30000, &v);
    TEST_ASSERT_FALSE(v.stale);
    TEST_ASSERT_EQUAL_UINT32(changes + 2, v.changes);

    /* stale without a tick (a hub that never ticks): the return is still counted as a change */
    changes = v.changes;
    hub_api_np_view(&np, 36000, &v);
    TEST_ASSERT_EQUAL_UINT32(changes + 1, v.changes);
    step(&np, P, &(form_t){{"state", "holding", "items", "5", NULL}}, 36000, true,
         "now_playing " P ": reporting again: holding");
    hub_api_np_view(&np, 36000, &v);
    TEST_ASSERT_EQUAL_UINT32(changes + 2, v.changes);

    /* off: an end line if a film had started, then off; status null */
    step(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 37000, true, "now_playing " P ": start 1/5 opening \"Opening film\" at 0:00:00");
    step(&np, P, &(form_t){{"state", "off", NULL}}, 38000, true,
         "now_playing " P ": end 1/5 opening at 0:00:01 | now_playing " P ": off");
    TEST_ASSERT_FALSE(hub_api_np_view(&np, 38000, &v));
    TEST_ASSERT_EQUAL_UINT32(16, v.reports);
    TEST_ASSERT_FALSE(hub_api_np_tick(&np, 60000, &jl)); /* nothing held: never stale */
    step(&np, P, &(form_t){{"state", "stopped", NULL}}, 61000, true, "now_playing " P ": stopped");
}

static void test_two_senders(void)
{
    hub_api_np_t np;
    hub_api_np_view_t v;
    hub_api_np_init(&np);
    const char *b = "lan 192.168.50.30 show-player/0.9";
    step(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 1000, true, "now_playing " P ": start 1/5 opening \"Opening film\" at 0:00:00");
    /* another player takes over: named once, as the newest sender */
    step(&np, b, &(form_t){{PLAYING_OPENING, "position_ms", "1000", NULL}}, 1500, true,
         "now_playing lan 192.168.50.30 show-player/0.9: playing 1/5 opening at 0:00:01");
    hub_api_np_view(&np, 1600, &v);
    TEST_ASSERT_EQUAL_STRING(b, v.origin);
    TEST_ASSERT_EQUAL_STRING(P, v.other_origin);
    /* both keep reporting: no line and no event each second */
    step(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "1000", NULL}}, 2000, false, "");
    step(&np, b, &(form_t){{PLAYING_OPENING, "position_ms", "2000", NULL}}, 2500, false, "");
    hub_api_np_view(&np, 2600, &v);
    TEST_ASSERT_EQUAL_STRING(P, v.other_origin);
    /* the first one stops: after 5 s no other sender is shown */
    hub_api_np_view(&np, 7001, &v);
    TEST_ASSERT_EQUAL_STRING("", v.other_origin);
    step(&np, b, &(form_t){{PLAYING_OPENING, "position_ms", "6000", NULL}}, 7001, false, "");
    TEST_ASSERT_EQUAL_STRING(b, np.origin);
}

/* ------------------------------------------------------------------------- */
/* The film title on phones: hub_ctl's control task with a fake net_mcast     */
/* ------------------------------------------------------------------------- */

/* A fake net_mcast_set_title(): what it was handed, how often. */
static struct {
    int calls;
    char title[512];
} fake_mcast;

static void fake_net_mcast_set_title(const char *title)
{
    fake_mcast.calls++;
    snprintf(fake_mcast.title, sizeof fake_mcast.title, "%s", title != NULL ? title : "");
}

/* hub_ctl's control task: one tick (twice a second on the hub). */
static void control_tick(hub_api_np_title_t *t, const hub_api_np_t *np, uint64_t now)
{
    if (hub_api_np_title_follow(t, np, now)) {
        fake_net_mcast_set_title(t->title);
    }
}

static void take(hub_api_np_t *np, const char *origin, const form_t *f, uint64_t now)
{
    const hub_api_np_report_t r = rep(f);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(np, origin, &r, now, NULL, NULL, NULL));
}

/* After a tick at now: the calls so far and the title net_mcast holds. */
static void expect_mcast(hub_api_np_title_t *t, const hub_api_np_t *np, uint64_t now, int calls, const char *title)
{
    control_tick(t, np, now);
    TEST_ASSERT_EQUAL_INT_MESSAGE(calls, fake_mcast.calls, title);
    TEST_ASSERT_EQUAL_STRING(title, fake_mcast.title);
    TEST_ASSERT_EQUAL_STRING(title, hub_api_np_phone_title(np, now));
}

static void test_phone_title_states(void)
{
    hub_api_np_t np;
    hub_api_np_title_t t = {0};
    hub_api_np_init(&np);
    memset(&fake_mcast, 0, sizeof fake_mcast);
    expect_mcast(&t, &np, 0, 0, ""); /* nothing reported since the start: net_mcast keeps its default */

    /* the holding picture with the next film cued as next_title: no film named */
    take(&np, P, &(form_t){{"state", "holding", "items", "5", "next_title", "Salt", NULL}}, 1000);
    expect_mcast(&t, &np, 1000, 0, "");
    /* armed: the film about to start */
    take(&np, P, &(form_t){{"state", "armed", "item_id", "salt", "title", "Salt", "item", "2", "items", "5",
                             "countdown_ms", "60000", NULL}}, 2000);
    expect_mcast(&t, &np, 2000, 1, "Salt");
    /* the same title, report after report and tick after tick: handed over once */
    for (uint64_t ms = 3000; ms < 13000; ms += 1000) {
        take(&np, P, &(form_t){{"state", "playing", "item_id", "salt", "title", "Salt", "item", "2", "items", "5",
                                 NULL}}, ms);
        expect_mcast(&t, &np, ms, 1, "Salt");
        expect_mcast(&t, &np, ms + 500, 1, "Salt");
    }
    /* paused, BLACKOUT with and without the film running: still that film */
    take(&np, P, &(form_t){{"state", "paused", "item_id", "salt", "title", "Salt", NULL}}, 13000);
    expect_mcast(&t, &np, 13000, 1, "Salt");
    take(&np, P, &(form_t){{"state", "blackout", "running", "1", "item_id", "salt", "title", "Salt", NULL}}, 14000);
    expect_mcast(&t, &np, 14000, 1, "Salt");
    take(&np, P, &(form_t){{"state", "blackout", "item_id", "salt", "title", "Salt", NULL}}, 15000);
    expect_mcast(&t, &np, 15000, 1, "Salt");
    /* another item with the same title, then from another sender: nothing to hand over */
    take(&np, P, &(form_t){{"state", "playing", "item_id", "salt_again", "title", "Salt", NULL}}, 16000);
    expect_mcast(&t, &np, 16000, 1, "Salt");
    take(&np, "cable hubctl", &(form_t){{"state", "playing", "item_id", "salt", "title", "Salt", NULL}}, 16500);
    expect_mcast(&t, &np, 16500, 1, "Salt");
    /* the item changes: the new title at once */
    take(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 17000);
    expect_mcast(&t, &np, 17000, 2, "Opening film");
    /* the film ends on the holding picture: cleared at once */
    take(&np, P, &(form_t){{"state", "holding", "next_title", "Salt", "next_at", "21:00", NULL}}, 18000);
    expect_mcast(&t, &np, 18000, 3, "");
    take(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 19000);
    expect_mcast(&t, &np, 19000, 4, "Opening film");
    /* a stop to black: cleared at once */
    take(&np, P, &(form_t){{"state", "stopped", NULL}}, 20000);
    expect_mcast(&t, &np, 20000, 5, "");
    /* a film without an item, or an item without a title: no title */
    take(&np, P, &(form_t){{"state", "playing", "title", "Opening film", NULL}}, 21000);
    expect_mcast(&t, &np, 21000, 5, "");
    take(&np, P, &(form_t){{"state", "playing", "item_id", "opening", NULL}}, 22000);
    expect_mcast(&t, &np, 22000, 5, "");
    /* playing again, then the player closes: cleared at once */
    take(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 23000);
    expect_mcast(&t, &np, 23000, 6, "Opening film");
    take(&np, P, &(form_t){{"state", "off", NULL}}, 24000);
    expect_mcast(&t, &np, 24000, 7, "");
    expect_mcast(&t, &np, 25000, 7, "");
}

static void test_phone_title_stale(void)
{
    hub_api_np_t np;
    hub_api_np_title_t t = {0};
    hub_api_np_init(&np);
    memset(&fake_mcast, 0, sizeof fake_mcast);
    take(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 1000);
    expect_mcast(&t, &np, 1000, 1, "Opening film");
    /* the player stops reporting: stale after 5 s, the title stays for 60 s after the last report */
    hub_api_np_view_t v;
    TEST_ASSERT_TRUE(hub_api_np_view(&np, 6001, &v));
    TEST_ASSERT_TRUE(v.stale);
    TEST_ASSERT_TRUE(hub_api_np_tick(&np, 6001, NULL));
    expect_mcast(&t, &np, 6001, 1, "Opening film");
    expect_mcast(&t, &np, 1000 + HUB_API_NP_TITLE_KEEP_MS, 1, "Opening film");
    expect_mcast(&t, &np, 1001 + HUB_API_NP_TITLE_KEEP_MS, 2, "");
    expect_mcast(&t, &np, 600000, 2, "");
    /* the report comes back: the title again at once */
    take(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "599000", NULL}}, 600500);
    expect_mcast(&t, &np, 600500, 3, "Opening film");
    /* a gap shorter than 60 s: no change at all */
    take(&np, P, &(form_t){{PLAYING_OPENING, "position_ms", "640000", NULL}}, 640000);
    expect_mcast(&t, &np, 640000, 3, "Opening film");
    /* stale on the holding picture: nothing to keep */
    take(&np, P, &(form_t){{"state", "holding", NULL}}, 641000);
    expect_mcast(&t, &np, 700000, 4, "");

    /* a hub restart: RAM only, nothing until the next report with a film */
    hub_api_np_init(&np);
    memset(&t, 0, sizeof t);
    memset(&fake_mcast, 0, sizeof fake_mcast);
    expect_mcast(&t, &np, 10, 0, "");
    take(&np, P, &(form_t){{PLAYING_OPENING, NULL}}, 500);
    expect_mcast(&t, &np, 500, 1, "Opening film");
}

static void test_phone_title_cut(void)
{
    hub_api_np_t np;
    hub_api_np_title_t t = {0};
    hub_api_np_init(&np);
    memset(&fake_mcast, 0, sizeof fake_mcast);
    /* 100 Greek letters (200 bytes): cut to 128 bytes, 64 letters, as status shows it */
    char greek[256] = "";
    for (int i = 0; i < 100; i++) {
        strcat(greek, "\xce\xb1"); /* alpha */
    }
    take(&np, P, &(form_t){{"state", "playing", "item_id", "gr", "title", greek, NULL}}, 1000);
    control_tick(&t, &np, 1000);
    TEST_ASSERT_EQUAL_INT(1, fake_mcast.calls);
    TEST_ASSERT_EQUAL_size_t(HUB_API_NP_TITLE_MAX, strlen(fake_mcast.title));
    TEST_ASSERT_EQUAL_MEMORY(greek, fake_mcast.title, HUB_API_NP_TITLE_MAX);
    TEST_ASSERT_TRUE(strlen(fake_mcast.title) <= 160); /* net_mcast's NP_TITLE_MAX: it never cuts it again */
    /* 50 euro signs (150 bytes, 3 each): cut before the one that does not fit, 42 of them (126 bytes) */
    char euro[256] = "";
    for (int i = 0; i < 50; i++) {
        strcat(euro, "\xe2\x82\xac");
    }
    take(&np, P, &(form_t){{"state", "playing", "item_id", "eu", "title", euro, NULL}}, 2000);
    control_tick(&t, &np, 2000);
    TEST_ASSERT_EQUAL_INT(2, fake_mcast.calls);
    TEST_ASSERT_EQUAL_size_t(126, strlen(fake_mcast.title));
    TEST_ASSERT_EQUAL_MEMORY(euro, fake_mcast.title, 126);
    /* exactly 128 bytes: taken whole; a line break and a tab become spaces */
    char exact[HUB_API_NP_TITLE_MAX + 1];
    memset(exact, 'x', HUB_API_NP_TITLE_MAX);
    exact[HUB_API_NP_TITLE_MAX] = '\0';
    take(&np, P, &(form_t){{"state", "playing", "item_id", "x", "title", exact, NULL}}, 3000);
    control_tick(&t, &np, 3000);
    TEST_ASSERT_EQUAL_STRING(exact, fake_mcast.title);
    take(&np, P, &(form_t){{"state", "playing", "item_id", "x", "title", "Salt\r\nand\tSea", NULL}}, 4000);
    control_tick(&t, &np, 4000);
    TEST_ASSERT_EQUAL_INT(4, fake_mcast.calls);
    TEST_ASSERT_EQUAL_STRING("Salt  and Sea", fake_mcast.title);
}

/* ------------------------------------------------------------------------- */

static void test_timecode_and_hms(void)
{
    char b[16];
    TEST_ASSERT_EQUAL_STRING("00:00:00:21", hub_api_np_timecode(840, 25000, b, sizeof b)); /* 20.999... frames */
    TEST_ASSERT_EQUAL_STRING("01:00:00:00", hub_api_np_timecode(3600000, 25000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:00:00:23", hub_api_np_timecode(1000, 23976, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:00:01:00", hub_api_np_timecode(1001, 23976, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:59:56:12", hub_api_np_timecode(3600000, 29970, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:00:01:00", hub_api_np_timecode(1000, 24000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:00:00:49", hub_api_np_timecode(999, 50000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("01:32:00:00", hub_api_np_timecode(5520000, 25000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("00:01:05", hub_api_np_timecode(65999, 0, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("24:00:00:00", hub_api_np_timecode(HUB_API_NP_TIME_MAX_MS, 25000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("0:04:46", hub_api_np_hms(286999, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("1:32:00", hub_api_np_hms(5520000, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("24:00:00", hub_api_np_hms(HUB_API_NP_TIME_MAX_MS, b, sizeof b));
}

static void test_guard_names_journal(void)
{
    for (int s = HUB_API_SETUP; s <= HUB_API_SHOW; s++) {
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_guard((hub_api_state_t)s, HUB_API_ACT_NOW_PLAYING, true, false,
                                                    HUB_API_FROM_LAN, NULL));
    }
    hub_api_cmd_t c;
    TEST_ASSERT_TRUE(hub_api_cmd_parse("now_playing", &c));
    TEST_ASSERT_EQUAL(HUB_API_CMD_NOW_PLAYING, c);
    TEST_ASSERT_EQUAL_STRING("blackout", hub_api_np_state_name(HUB_API_NP_BLACKOUT));
    TEST_ASSERT_EQUAL_STRING("off", hub_api_np_state_name(HUB_API_NP_OFF));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_np_state_name(HUB_API_NP_STATES));
    const hub_api_np_report_t r = rep(&(form_t){{"state", "paused", NULL}});
    const hub_api_req_t rq = {.cmd = HUB_API_CMD_NOW_PLAYING, .np = &r, .confirmed = true};
    const hub_api_who_t who = {HUB_API_FROM_CABLE, "hubctl", NULL};
    char buf[160];
    TEST_ASSERT_EQUAL_STRING("cable hubctl now_playing state=paused -> BUSY",
                             hub_api_journal_text(&who, &rq, "BUSY", buf, sizeof buf));
}

void run_np_tests(void)
{
    RUN_TEST(test_parse_full_and_defaults);
    RUN_TEST(test_parse_rules);
    RUN_TEST(test_utf8_cut);
    RUN_TEST(test_rate_per_sender);
    RUN_TEST(test_view_between_reports);
    RUN_TEST(test_as_run_journal);
    RUN_TEST(test_two_senders);
    RUN_TEST(test_phone_title_states);
    RUN_TEST(test_phone_title_stale);
    RUN_TEST(test_phone_title_cut);
    RUN_TEST(test_timecode_and_hms);
    RUN_TEST(test_guard_names_journal);
}
