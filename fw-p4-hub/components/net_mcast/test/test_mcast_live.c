/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's live profile changes (docs/multicast.md "Live profile changes", "Phone-only streams: the hub's side"):
 * what applies on air and what waits for a restart, the step per stream (only a changed SDP gets a new version), the
 * log lines, and the SDPs and SAP packets a names-only change gives (the other streams' bytes stay the same), for the
 * four broadcasts and the four phone-only streams (ADR-0019).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mcast_live.h"
#include "net_proto.h"
#include "show_profile.h"
#include "unity.h"

static show_profile_t prof(void)
{
    show_profile_t p;
    show_profile_default(&p, "Cinema");
    p.mcast.enabled = true;
    return p;
}

/* The mono8 default with phone stream k named and enabled (k = 0..3). */
static void phone_on(show_profile_t *p, int k, const char *name, const char *lang)
{
    show_phone_stream_t *ph = &p->phone[k];
    ph->enabled = true;
    snprintf(ph->name, sizeof ph->name, "%s", name);
    snprintf(ph->lang, sizeof ph->lang, "%s", lang);
}

static show_profile_t prof8(void)
{
    show_profile_t p;
    show_profile_default_mono8(&p, "Cinema");
    p.mcast.enabled = true;
    phone_on(&p, 0, "Cinema CLEAR", "ell");
    snprintf(p.phone[0].program_info, sizeof p.phone[0].program_info, "Clear dialogue");
    phone_on(&p, 1, "Cinema FRA", "fra");
    return p;
}

/* The plan net_mcast_start() makes of p: every enabled stream with an output whose group fits. */
static mcast_live_plan_t plan_of(const show_profile_t *p)
{
    mcast_live_plan_t pl;
    memset(&pl, 0, sizeof pl);
    pl.enabled = p->mcast.enabled;
    pl.running = p->mcast.enabled;
    for (int i = 0; pl.running && i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_stream_t v;
        mcast_live_view(p, i, &v);
        uint32_t g;
        uint16_t port;
        mcast_live_group(p, i, &g, &port);
        if (v.enabled && v.feed >= 0 && mcast_live_fits(&pl, i, g, port) == NP_MCAST_OK) {
            pl.streamed[i] = true;
            pl.group[i] = g;
            pl.port[i] = port;
        }
    }
    return pl;
}

/* A broadcast seen as a stream (stream 1). */
static mcast_live_stream_t bv(const show_broadcast_t *b)
{
    show_profile_t p;
    memset(&p, 0, sizeof p);
    p.bcast[0] = *b;
    mcast_live_stream_t v;
    mcast_live_view(&p, 0, &v);
    return v;
}

static unsigned step(const show_broadcast_t *cur, bool paused, const show_broadcast_t *next)
{
    mcast_live_stream_t c = bv(cur), n = bv(next);
    return mcast_live_step(&c, paused, &n);
}

static void line_of(int i, const show_broadcast_t *cur, const show_broadcast_t *next, unsigned what, char *out,
                    size_t cap)
{
    mcast_live_stream_t c = bv(cur), n = bv(next);
    mcast_live_line(i, &c, &n, what, out, cap);
}

static void test_feed_and_group(void)
{
    TEST_ASSERT_EQUAL_INT(0, mcast_live_feed_ch('A', 0));
    TEST_ASSERT_EQUAL_INT(1, mcast_live_feed_ch('A', 1));
    TEST_ASSERT_EQUAL_INT(2, mcast_live_feed_ch('B', 0));
    TEST_ASSERT_EQUAL_INT(3, mcast_live_feed_ch('B', 1));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('C', 0));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('A', 2));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch(0, 0));

    show_profile_t p = prof();
    uint32_t g;
    uint16_t port;
    memset(p.mcast.group, 0, sizeof p.mcast.group); /* zeroed: the default plan */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        mcast_live_group(&p, i, &g, &port);
        TEST_ASSERT_EQUAL_HEX32(np_default_streams[i].group, g);
        TEST_ASSERT_EQUAL_UINT16(np_default_streams[i].port, port);
    }
    p.mcast.group[2] = (show_mcast_group_t){{239, 255, 20, 3}, 6008};
    mcast_live_group(&p, 2, &g, &port);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 20, 3), g);
    TEST_ASSERT_EQUAL_UINT16(6008, port);
}

/* Streams 5..8 are the profile's phone[0..3]: phone only, feed 4 + k, group.pN or the phone default. */
static void test_phone_view_and_group(void)
{
    show_profile_t p = prof8();
    mcast_live_stream_t v;
    mcast_live_view(&p, 4, &v);
    TEST_ASSERT_TRUE(v.enabled);
    TEST_ASSERT_TRUE(v.phone_only);
    TEST_ASSERT_EQUAL_INT(4, v.feed);
    TEST_ASSERT_EQUAL_STRING("Cinema CLEAR", v.name);
    TEST_ASSERT_EQUAL_STRING("ell", v.lang);
    TEST_ASSERT_EQUAL_STRING("Clear dialogue", v.program_info);
    mcast_live_view(&p, 7, &v);
    TEST_ASSERT_FALSE(v.enabled); /* phone.4: disabled until named (mono8 default) */
    TEST_ASSERT_EQUAL_INT(7, v.feed);
    mcast_live_view(&p, 1, &v);
    TEST_ASSERT_FALSE(v.phone_only);
    TEST_ASSERT_EQUAL_INT(mcast_live_feed_ch(p.bcast[1].board, p.bcast[1].slot), v.feed);

    uint32_t g;
    uint16_t port;
    for (int k = 0; k < SHOW_MAX_PHONE_STREAMS; k++) {
        p.phone[k].group = (show_mcast_group_t){{0, 0, 0, 0}, 0}; /* zeroed: the phone default */
        mcast_live_group(&p, MCAST_LIVE_PHONE0 + k, &g, &port);
        TEST_ASSERT_EQUAL_HEX32(np_default_phone_streams[k].group, g);
        TEST_ASSERT_EQUAL_UINT16(np_default_phone_streams[k].port, port);
    }
    p.phone[2].group = (show_mcast_group_t){{239, 255, 30, 7}, 7016};
    mcast_live_group(&p, 6, &g, &port);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 30, 7), g);
    TEST_ASSERT_EQUAL_UINT16(7016, port);

    /* The plan at the start: four broadcasts and the two enabled phone streams. */
    mcast_live_plan_t pl = plan_of(&p);
    const bool want[MCAST_LIVE_STREAMS] = {true, true, true, true, true, true, false, false};
    TEST_ASSERT_EQUAL_MEMORY(want, pl.streamed, sizeof want);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 6), pl.group[5]);
    TEST_ASSERT_EQUAL_UINT16(5014, pl.port[5]);
}

static void test_restart_keys(void)
{
    show_profile_t p = prof();
    mcast_live_plan_t pl = plan_of(&p);
    mcast_live_restart_t r;
    char line[200];

    /* The same profile, and every key that applies live: nothing waits for a restart. */
    TEST_ASSERT_FALSE(mcast_live_restart(&pl, true, &p, &r));
    show_profile_t n = p;
    strcpy(n.bcast[3].name, "Cinema HI");
    strcpy(n.bcast[3].program_info, "Hard of hearing");
    strcpy(n.bcast[3].lang, "eng");
    n.bcast[1].enabled = false;
    n.mcast.double_send = !p.mcast.double_send;
    n.mcast.sap = !p.mcast.sap;
    strcpy(n.bcast[0].preset, "48_2_2");
    TEST_ASSERT_FALSE(mcast_live_restart(&pl, true, &n, &r));

    /* A group, then a port. */
    n = p;
    n.mcast.group[1] = (show_mcast_group_t){{239, 255, 30, 2}, 5006};
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, true, &n, &r));
    TEST_ASSERT_EQUAL_HEX8(0x02, r.groups);
    TEST_ASSERT_FALSE(r.enabled);
    TEST_ASSERT_EQUAL_HEX8(0, r.added);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("group of stream 2", line);
    n = p;
    uint32_t g;
    uint16_t port;
    mcast_live_group(&p, 3, &g, &port);
    n.mcast.group[3] = (show_mcast_group_t){{(uint8_t)(g >> 24), (uint8_t)(g >> 16), (uint8_t)(g >> 8), (uint8_t)g},
                                            (uint16_t)(port + 100)};
    n.mcast.group[0] = n.mcast.group[3];
    n.mcast.group[0].port = (uint16_t)(port + 102);
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, true, &n, &r));
    TEST_ASSERT_EQUAL_HEX8(0x09, r.groups);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("group of stream 1, 4", line);

    /* A broadcast disabled at the start and enabled now starts on air (its group fits): no restart. */
    show_profile_t s3 = p;
    s3.bcast[2].enabled = false;
    mcast_live_plan_t pl3 = plan_of(&s3);
    TEST_ASSERT_FALSE(pl3.streamed[2]);
    TEST_ASSERT_FALSE(mcast_live_restart(&pl3, true, &s3, &r));
    TEST_ASSERT_FALSE(mcast_live_restart(&pl3, true, &p, &r));
    /* Its group may change meanwhile: it is not streamed, so any group that fits will do... */
    show_profile_t s3g = p;
    s3g.mcast.group[2] = (show_mcast_group_t){{239, 255, 40, 3}, 7008};
    TEST_ASSERT_FALSE(mcast_live_restart(&pl3, true, &s3g, &r));
    /* ... but one that collides with a stream sent now waits for a restart. */
    s3g.mcast.group[2] = p.mcast.group[1];
    s3g.mcast.group[2].port = 7008;
    TEST_ASSERT_TRUE(mcast_live_restart(&pl3, true, &s3g, &r));
    TEST_ASSERT_EQUAL_HEX8(0x04, r.added);
    TEST_ASSERT_EQUAL_HEX8(0, r.groups);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 3 (group or port collides with a stream sent now)", line);
    /* A broadcast without an output (board 'Z') is not a stream to start. */
    s3g = p;
    s3g.bcast[2].board = 'Z';
    TEST_ASSERT_FALSE(mcast_live_restart(&pl3, true, &s3g, &r));

    /* [multicast] enabled: either way only at a restart; nothing else is compared while it is off. */
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, false, &p, &r));
    TEST_ASSERT_TRUE(r.enabled);
    TEST_ASSERT_EQUAL_HEX8(0, r.groups | r.added);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("[multicast] enabled", line);
    show_profile_t off = p;
    off.mcast.enabled = false;
    mcast_live_plan_t pl_off = plan_of(&off);
    TEST_ASSERT_FALSE(mcast_live_restart(&pl_off, false, &n, &r));
    TEST_ASSERT_TRUE(mcast_live_restart(&pl_off, true, &n, &r));
    TEST_ASSERT_TRUE(r.enabled);
    TEST_ASSERT_EQUAL_HEX8(0, r.groups | r.added);

    /* A plan that was rejected at the start (enabled, nothing running): no restart flagged for the same profile. */
    mcast_live_plan_t rejected = {.enabled = true};
    TEST_ASSERT_FALSE(mcast_live_restart(&rejected, true, &p, &r));

    /* All of it in one line, and a short buffer is cut, never overrun. */
    r = (mcast_live_restart_t){.enabled = true, .groups = 0x05, .added = 0x48};
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("[multicast] enabled; group of stream 1, 3; stream 4, 7 (group or port collides with a "
                             "stream sent now)",
                             line);
    char small[12];
    memset(small, 'z', sizeof small);
    mcast_live_restart_line(&r, small, sizeof small);
    TEST_ASSERT_EQUAL_size_t(sizeof small - 1, strlen(small));
}

/* Phone-only streams (ADR-0019): enabled on air they start (no restart) when their groups fit, one by one in stream
 * order; a streamed one keeps its group until a restart. */
static void test_phone_restart_keys(void)
{
    show_profile_t p;
    show_profile_default_mono8(&p, "Cinema");
    p.mcast.enabled = true;
    mcast_live_plan_t pl = plan_of(&p); /* the four broadcasts only */
    for (int i = MCAST_LIVE_PHONE0; i < MCAST_LIVE_STREAMS; i++) {
        TEST_ASSERT_FALSE(pl.streamed[i]);
    }
    mcast_live_restart_t r;
    char line[200];

    /* Two phone streams enabled for the next film: they start on air. */
    show_profile_t n = p;
    phone_on(&n, 0, "Cinema CLEAR", "ell");
    phone_on(&n, 3, "Cinema COMM", "eng");
    TEST_ASSERT_FALSE(mcast_live_restart(&pl, true, &n, &r));

    /* One on a broadcast's group cannot: stream 5 waits for a restart, stream 8 still starts. */
    n.phone[0].group = p.mcast.group[1];
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, true, &n, &r));
    TEST_ASSERT_EQUAL_HEX8(0x10, r.added);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 5 (group or port collides with a stream sent now)", line);

    /* Two phone streams on one group: the first in stream order starts, the second waits. */
    n = p;
    phone_on(&n, 1, "Cinema FRA", "fra");
    phone_on(&n, 2, "Cinema DEU", "deu");
    n.phone[2].group = (show_mcast_group_t){{239, 255, 10, 6}, 5016}; /* stream 6's default group */
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, true, &n, &r));
    TEST_ASSERT_EQUAL_HEX8(0x40, r.added);
    /* A disabled phone stream is not checked, whatever its group. */
    n.phone[2].enabled = false;
    TEST_ASSERT_FALSE(mcast_live_restart(&pl, true, &n, &r));

    /* A phone stream streamed since the start keeps its group: another one is a restart (group.pN is `mcast`). */
    show_profile_t s = prof8();
    mcast_live_plan_t pl8 = plan_of(&s);
    TEST_ASSERT_TRUE(pl8.streamed[4] && pl8.streamed[5]);
    TEST_ASSERT_FALSE(mcast_live_restart(&pl8, true, &s, &r));
    n = s;
    n.phone[1].group = (show_mcast_group_t){{239, 255, 30, 6}, 5014};
    TEST_ASSERT_TRUE(mcast_live_restart(&pl8, true, &n, &r));
    TEST_ASSERT_EQUAL_HEX8(0x20, r.groups);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("group of stream 6", line);
    /* Names, language, program info, disabled: all live. */
    n = s;
    strcpy(n.phone[0].name, "Cinema HI");
    strcpy(n.phone[0].lang, "eng");
    n.phone[1].enabled = false;
    TEST_ASSERT_FALSE(mcast_live_restart(&pl8, true, &n, &r));

    /* A stream started on air is in the plan from then on (the sender task adds it): its group is then fixed. */
    mcast_live_plan_t after = pl;
    uint32_t g;
    uint16_t port;
    mcast_live_group(&s, 4, &g, &port);
    TEST_ASSERT_EQUAL(NP_MCAST_OK, mcast_live_fits(&after, 4, g, port));
    after.streamed[4] = true, after.group[4] = g, after.port[4] = port;
    TEST_ASSERT_EQUAL(NP_MCAST_DUPLICATE, mcast_live_fits(&after, 5, g, (uint16_t)(port + 2)));
    TEST_ASSERT_EQUAL(NP_MCAST_OK, mcast_live_fits(&after, 4, g, port)); /* itself left out */
    TEST_ASSERT_EQUAL(NP_MCAST_ODD_PORT, mcast_live_fits(&after, 6, NP_IPV4(239, 255, 10, 7), 5017));
}

static void test_step(void)
{
    show_profile_t p = prof();
    show_broadcast_t cur = p.bcast[3], next = cur;
    TEST_ASSERT_EQUAL_UINT(0, step(&cur, false, &next));
    /* Keys the phones do not see. */
    strcpy(next.preset, "48_2_2");
    next.rtn = 4;
    next.usb_channel = 2;
    next.encrypted = true;
    TEST_ASSERT_EQUAL_UINT(0, step(&cur, false, &next));
    /* Each SDP field alone. */
    next = cur;
    strcpy(next.name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, step(&cur, false, &next));
    next = cur;
    strcpy(next.program_info, "Hard of hearing");
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, step(&cur, false, &next));
    next = cur;
    strcpy(next.lang, "eng");
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, step(&cur, false, &next));
    next = cur;
    next.lang[0] = '\0';
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, step(&cur, false, &next));
    /* The output. */
    next = cur;
    next.board = cur.board == 'A' ? 'B' : 'A';
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_FEED, step(&cur, false, &next));
    strcpy(next.name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_FEED | MCAST_LIVE_SDP, step(&cur, false, &next));
    /* Disabled, or no output: a pause; a paused stream that stays off changes nothing, whatever its names. */
    next = cur;
    next.enabled = false;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, step(&cur, false, &next));
    strcpy(next.name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(0, step(&cur, true, &next));
    next = cur;
    next.board = 'Z';
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, step(&cur, false, &next));
    /* Enabled again. */
    next = cur;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_RESUME, step(&cur, true, &next));
    strcpy(next.name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_RESUME | MCAST_LIVE_SDP, step(&cur, true, &next));

    /* A phone-only stream: the same rules; its feed never moves, its route (usb_channel, mix) is the router's. */
    show_profile_t q = prof8();
    show_profile_t r = q;
    mcast_live_stream_t a, b;
    mcast_live_view(&q, 4, &a);
    r.phone[0].usb_channel = 6;
    r.phone[0].mix = true;
    r.phone[0].mix_with = 7;
    r.phone[0].group = (show_mcast_group_t){{239, 255, 30, 5}, 5012}; /* a restart key, not a step */
    mcast_live_view(&r, 4, &b);
    TEST_ASSERT_EQUAL_UINT(0, mcast_live_step(&a, false, &b));
    strcpy(r.phone[0].program_info, "");
    mcast_live_view(&r, 4, &b);
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, mcast_live_step(&a, false, &b));
    r.phone[0].enabled = false;
    mcast_live_view(&r, 4, &b);
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, mcast_live_step(&a, false, &b));
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_RESUME, mcast_live_step(&a, true, &a));
}

static void test_lines(void)
{
    show_profile_t p = prof();
    show_broadcast_t cur = p.bcast[3], next = cur;
    char log[MCAST_LIVE_LOG_CAP];
    strcpy(next.name, "Cinema HI");
    strcpy(next.program_info, "Hard of hearing");
    strcpy(next.lang, "eng");
    line_of(3, &cur, &next, MCAST_LIVE_SDP, log, sizeof log);
    char want[MCAST_LIVE_LOG_CAP];
    snprintf(want, sizeof want, "stream 4: name \"Cinema KIDS\" -> \"Cinema HI\", program info \"%s\" -> \"Hard of "
                                "hearing\", lang ell -> eng", cur.program_info);
    TEST_ASSERT_EQUAL_STRING(want, log);

    next = cur;
    strcpy(next.program_info, "");
    line_of(3, &cur, &next, MCAST_LIVE_SDP, log, sizeof log);
    snprintf(want, sizeof want, "stream 4: \"Cinema KIDS\", program info \"%s\" -> \"\"", cur.program_info);
    TEST_ASSERT_EQUAL_STRING(want, log);

    next = cur;
    next.lang[0] = '\0';
    line_of(3, &cur, &next, MCAST_LIVE_SDP, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: \"Cinema KIDS\", lang ell -> (none)", log);

    next = cur;
    next.enabled = false;
    strcpy(next.name, "Cinema X");
    line_of(3, &cur, &next, MCAST_LIVE_PAUSE, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: \"Cinema KIDS\" paused (disabled in the profile; SAP deletion sent)", log);
    next = cur;
    next.board = 'Z';
    line_of(3, &cur, &next, MCAST_LIVE_PAUSE, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: \"Cinema KIDS\" paused (board/slot is not an output; SAP deletion sent)", log);

    next = cur;
    line_of(3, &cur, &next, MCAST_LIVE_RESUME, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: resumed, \"Cinema KIDS\"", log);
    strcpy(next.name, "Cinema HI");
    line_of(3, &cur, &next, MCAST_LIVE_RESUME | MCAST_LIVE_SDP, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: resumed, name \"Cinema KIDS\" -> \"Cinema HI\"", log);

    next = cur;
    cur.board = 'B', cur.slot = 1;
    next.board = 'A', next.slot = 0;
    line_of(3, &cur, &next, MCAST_LIVE_FEED, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 4: board/slot B1 -> A0 (feed ch0)", log);

    /* The longest line fits: two 32-byte names, two 63-byte program infos, the languages and the output. */
    show_broadcast_t a = cur, b = cur;
    memset(a.name, 'a', 32), a.name[32] = '\0';
    memset(b.name, 'b', 32), b.name[32] = '\0';
    memset(a.program_info, 'c', 63), a.program_info[63] = '\0';
    memset(b.program_info, 'd', 63), b.program_info[63] = '\0';
    strcpy(a.lang, "ell"), strcpy(b.lang, "eng");
    a.board = 'A', a.slot = 0, b.board = 'B', b.slot = 1;
    line_of(3, &a, &b, MCAST_LIVE_RESUME | MCAST_LIVE_SDP | MCAST_LIVE_FEED, log, sizeof log);
    TEST_ASSERT_NOT_NULL(strstr(log, "(feed ch3)"));
    TEST_ASSERT_LESS_THAN_size_t(MCAST_LIVE_LOG_CAP - 1, strlen(log));
    /* A short buffer is cut, never overrun. */
    char small[20];
    memset(small, 'z', sizeof small);
    line_of(3, &a, &b, MCAST_LIVE_SDP, small, sizeof small);
    TEST_ASSERT_EQUAL_size_t(sizeof small - 1, strlen(small));

    /* A phone-only stream's lines carry its stream number 5..8. */
    show_profile_t q = prof8();
    show_profile_t r = q;
    mcast_live_stream_t pa, pb;
    mcast_live_view(&q, 5, &pa);
    strcpy(r.phone[1].name, "Cinema ITA");
    strcpy(r.phone[1].lang, "ita");
    mcast_live_view(&r, 5, &pb);
    mcast_live_line(5, &pa, &pb, MCAST_LIVE_SDP, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 6: name \"Cinema FRA\" -> \"Cinema ITA\", lang fra -> ita", log);
    r.phone[1].enabled = false;
    mcast_live_view(&r, 5, &pb);
    mcast_live_line(5, &pa, &pb, MCAST_LIVE_PAUSE, log, sizeof log);
    TEST_ASSERT_EQUAL_STRING("stream 6: \"Cinema FRA\" paused (disabled in the profile; SAP deletion sent)", log);
}

/* The line of a stream set up, at the start or on air. */
static void test_start_lines(void)
{
    show_profile_t p = prof8();
    mcast_live_stream_t v;
    char line[160];
    uint32_t g;
    uint16_t port;
    mcast_live_view(&p, 1, &v);
    mcast_live_group(&p, 1, &g, &port);
    mcast_live_start_line(1, &v, g, port, line, sizeof line);
    char want[160];
    snprintf(want, sizeof want, "stream 2 \"%s\" board %c slot %u (feed ch%d) -> 239.255.10.2:5006", p.bcast[1].name,
             p.bcast[1].board, (unsigned)p.bcast[1].slot, mcast_live_feed_ch(p.bcast[1].board, p.bcast[1].slot));
    TEST_ASSERT_EQUAL_STRING(want, line);
    mcast_live_view(&p, 4, &v);
    mcast_live_group(&p, 4, &g, &port);
    mcast_live_start_line(4, &v, g, port, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 5 \"Cinema CLEAR\" phone only (feed ch4) -> 239.255.10.5:5012", line);
    char small[10];
    memset(small, 'z', sizeof small);
    mcast_live_start_line(4, &v, g, port, small, sizeof small);
    TEST_ASSERT_EQUAL_size_t(sizeof small - 1, strlen(small));
}

/* The stream's SDP as net_mcast builds it (build_sdp), with the venue and title lines left out. */
static int sdp_of(const mcast_live_stream_t *v, int i, uint32_t version, char *out, size_t cap)
{
    const np_mcast_stream_t *d = i < MCAST_LIVE_PHONE0 ? &np_default_streams[i]
                                                       : &np_default_phone_streams[i - MCAST_LIVE_PHONE0];
    np_sdp_params_t p = {.session_id = 1000u + (uint32_t)i + 1u, .session_version = version,
                         .origin_ip = NP_IPV4(192, 168, 50, 10), .name = v->name, .info = v->program_info,
                         .group = d->group, .ttl = 1, .language = v->lang[0] ? v->lang : NULL, .port = d->port,
                         .payload_type = NP_RTP_PT_OPUS, .ptime_ms = 20, .phone_only = v->phone_only};
    int n = np_sdp_build(&p, out, cap);
    if (n == NP_ERR_INVALID && p.language) {
        p.language = NULL; /* as net_mcast: no BCP-47 tag for the code, no a=lang */
        n = np_sdp_build(&p, out, cap);
    }
    return n;
}

/* A sequence of profiles (films) over n streams: what each take returns and each version; only the stream concerned
 * gets a new version and new bytes, the others' SDPs stay byte for byte. */
static void run_films(const show_profile_t *films, int n_films, int n, const unsigned want[][MCAST_LIVE_STREAMS],
                      const uint32_t want_version[][MCAST_LIVE_STREAMS], mcast_live_stream_t *cur, bool *paused,
                      uint32_t *version, char sdp[][NP_SAP_MAX_LEN], int *len)
{
    for (int i = 0; i < n; i++) {
        mcast_live_view(&films[0], i, &cur[i]);
        paused[i] = false;
        version[i] = 1;
        len[i] = sdp_of(&cur[i], i, version[i], sdp[i], NP_SAP_MAX_LEN);
        TEST_ASSERT_GREATER_THAN_INT(0, len[i]);
    }
    for (int f = 0; f < n_films; f++) {
        for (int i = 0; i < n; i++) {
            char log[MCAST_LIVE_LOG_CAP] = "";
            char before[NP_SAP_MAX_LEN];
            memcpy(before, sdp[i], sizeof before);
            const int before_len = len[i];
            mcast_live_stream_t next;
            mcast_live_view(&films[f], i, &next);
            unsigned what = mcast_live_take(i, &cur[i], &paused[i], &version[i], &next, log, sizeof log);
            char msg[MCAST_LIVE_LOG_CAP + 48];
            snprintf(msg, sizeof msg, "film %d stream %d: %s", f, i + 1, log);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(want[f][i], what, msg);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(want_version[f][i], version[i], msg);
            TEST_ASSERT_EQUAL(what != 0, log[0] != '\0');
            if (what & (MCAST_LIVE_SDP | MCAST_LIVE_RESUME)) {
                len[i] = sdp_of(&cur[i], i, version[i], sdp[i], NP_SAP_MAX_LEN); /* build_sdp(i) */
            }
            const bool same = len[i] == before_len && memcmp(before, sdp[i], (size_t)len[i]) == 0;
            TEST_ASSERT_EQUAL((what & (MCAST_LIVE_SDP | MCAST_LIVE_RESUME)) == 0, same);
        }
    }
}

/* A sequence of profiles (the next film's names, the same again, a pause, names while paused, a resume): only the
 * stream concerned gets a new version and new bytes; the others' SDPs and SAP packets stay byte for byte. */
static void test_sequence_touches_only_the_changed_stream(void)
{
    show_profile_t p = prof();
    show_profile_t films[6];
    films[0] = p;                                    /* film 1: the defaults */
    films[1] = p;                                    /* film 2: HI instead of KIDS, in English */
    strcpy(films[1].bcast[3].name, "Cinema HI");
    strcpy(films[1].bcast[3].program_info, "Hard of hearing");
    strcpy(films[1].bcast[3].lang, "eng");
    strcpy(films[1].bcast[0].preset, "48_2_2");      /* and a key phones do not see */
    films[2] = films[1];                             /* film 2 loaded again */
    films[3] = films[1];                             /* film 3: three versions only */
    films[3].bcast[2].enabled = false;
    films[4] = films[3];                             /* its AD renamed while it is off */
    strcpy(films[4].bcast[2].name, "Cinema AD2");
    films[5] = films[4];                             /* film 4: AD back */
    films[5].bcast[2].enabled = true;
    static const unsigned want[6][MCAST_LIVE_STREAMS] = {
        {0, 0, 0, 0},
        {0, 0, 0, MCAST_LIVE_SDP},
        {0, 0, 0, 0},
        {0, 0, MCAST_LIVE_PAUSE, 0},
        {0, 0, 0, 0},
        {0, 0, MCAST_LIVE_RESUME | MCAST_LIVE_SDP, 0},
    };
    static const uint32_t want_version[6][MCAST_LIVE_STREAMS] = {
        {1, 1, 1, 1}, {1, 1, 1, 2}, {1, 1, 1, 2}, {1, 1, 1, 2}, {1, 1, 1, 2}, {1, 1, 2, 2},
    };
    mcast_live_stream_t cur[MCAST_LIVE_STREAMS];
    bool paused[MCAST_LIVE_STREAMS];
    uint32_t version[MCAST_LIVE_STREAMS];
    char sdp[MCAST_LIVE_STREAMS][NP_SAP_MAX_LEN];
    int len[MCAST_LIVE_STREAMS];
    run_films(films, 6, SHOW_MAX_BROADCASTS, want, want_version, cur, paused, version, sdp, len);
    TEST_ASSERT_FALSE(paused[2]);
    TEST_ASSERT_EQUAL_STRING("Cinema AD2", cur[2].name);

    /* What a phone reads from stream 4 now: the new name, info and language (a=lang:en), a new version. */
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp[3], (size_t)len[3], &d));
    TEST_ASSERT_EQUAL_STRING("Cinema HI", d.name);
    TEST_ASSERT_EQUAL_STRING("Hard of hearing", d.info);
    TEST_ASSERT_EQUAL_STRING("en", d.lang);
    TEST_ASSERT_EQUAL_UINT64(2, d.session_version);
    TEST_ASSERT_EQUAL_UINT64(1004, d.session_id);
    TEST_ASSERT_FALSE(d.phone_only);
    TEST_ASSERT_EQUAL_HEX32(np_default_streams[3].group, d.group); /* the same stream: playing goes on */
    TEST_ASSERT_EQUAL_UINT16(np_default_streams[3].port, d.port);

    /* Its SAP announcement: a new hash (receivers take it as an update); a deletion of the old SDP parses too. */
    char old[NP_SAP_MAX_LEN];
    mcast_live_stream_t old_v;
    mcast_live_view(&p, 3, &old_v);
    int old_len = sdp_of(&old_v, 3, 1, old, sizeof old);
    TEST_ASSERT_NOT_EQUAL(np_sap_msg_id_hash(old, (size_t)old_len), np_sap_msg_id_hash(sdp[3], (size_t)len[3]));
    uint8_t pkt[NP_SAP_MAX_LEN];
    np_sap_header_t h = {.is_delete = true, .msg_id_hash = np_sap_msg_id_hash(old, (size_t)old_len),
                         .origin_ip = NP_IPV4(192, 168, 50, 10)};
    int n = np_sap_build(&h, old, (size_t)old_len, pkt, sizeof pkt);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_HEX8(0x24, pkt[0]); /* RFC 2974: T = 1, a deletion */
}

/* Eight streams through a sequence of films (U16 with ADR-0019): phone-only streams renamed, paused, resumed, while
 * the broadcasts and the other phone streams keep their bytes; every phone-only SDP carries a=x-phone-only. */
static void test_sequence_with_phone_streams(void)
{
    show_profile_t p = prof8(); /* broadcasts 1..4, phone streams 5 (CLEAR) and 6 (FRA); 7 and 8 off */
    show_profile_t films[5];
    films[0] = p;
    films[1] = p;                                    /* film 2: stream 5 is the HI version, in English */
    strcpy(films[1].phone[0].name, "Cinema HI");
    strcpy(films[1].phone[0].program_info, "Hard of hearing");
    strcpy(films[1].phone[0].lang, "eng");
    films[1].phone[0].usb_channel = 6;               /* and another USB channel: the router's, not a phone change */
    films[2] = films[1];                             /* film 3: no French version */
    films[2].phone[1].enabled = false;
    films[3] = films[2];                             /* film 4: French again, now Italian */
    films[3].phone[1].enabled = true;
    strcpy(films[3].phone[1].name, "Cinema ITA");
    strcpy(films[3].phone[1].lang, "ita");
    films[4] = films[3];                             /* film 5: a broadcast renamed, the phone streams as they were */
    strcpy(films[4].bcast[1].name, "Cinema GR");
    static const unsigned want[5][MCAST_LIVE_STREAMS] = {
        {0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, MCAST_LIVE_SDP, 0},
        {0, 0, 0, 0, 0, MCAST_LIVE_PAUSE},
        {0, 0, 0, 0, 0, MCAST_LIVE_RESUME | MCAST_LIVE_SDP},
        {0, MCAST_LIVE_SDP, 0, 0, 0, 0},
    };
    static const uint32_t want_version[5][MCAST_LIVE_STREAMS] = {
        {1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 2, 1}, {1, 1, 1, 1, 2, 1}, {1, 1, 1, 1, 2, 2}, {1, 2, 1, 1, 2, 2},
    };
    mcast_live_stream_t cur[MCAST_LIVE_STREAMS];
    bool paused[MCAST_LIVE_STREAMS];
    uint32_t version[MCAST_LIVE_STREAMS];
    char sdp[MCAST_LIVE_STREAMS][NP_SAP_MAX_LEN];
    int len[MCAST_LIVE_STREAMS];
    run_films(films, 5, 6, want, want_version, cur, paused, version, sdp, len);

    np_sdp_desc_t d;
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp[i], (size_t)len[i], &d));
        TEST_ASSERT_EQUAL(i >= MCAST_LIVE_PHONE0, d.phone_only);
        TEST_ASSERT_EQUAL_UINT64(1001u + (unsigned)i, d.session_id);
    }
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp[4], (size_t)len[4], &d));
    TEST_ASSERT_EQUAL_STRING("Cinema HI", d.name);
    TEST_ASSERT_EQUAL_STRING("en", d.lang);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 5), d.group);
    TEST_ASSERT_EQUAL_UINT16(5012, d.port);
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp[5], (size_t)len[5], &d));
    TEST_ASSERT_EQUAL_STRING("Cinema ITA", d.name);
    TEST_ASSERT_EQUAL_STRING("it", d.lang);
    TEST_ASSERT_EQUAL_UINT64(2, d.session_version);
    TEST_ASSERT_NOT_NULL(strstr(sdp[5], "a=lang:it\r\na=x-phone-only\r\nm=audio 5014 RTP/AVP 96"));
}

/* An unknown language code: net_mcast leaves a=lang out (as at boot); the name still changes. */
static void test_unmapped_language(void)
{
    show_profile_t p = prof();
    show_broadcast_t nb = p.bcast[0];
    mcast_live_stream_t cur = bv(&p.bcast[0]);
    bool paused = false;
    uint32_t version = 1;
    char log[MCAST_LIVE_LOG_CAP];
    strcpy(nb.lang, "xyz");
    strcpy(nb.name, "Cinema XYZ");
    mcast_live_stream_t next = bv(&nb);
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, mcast_live_take(0, &cur, &paused, &version, &next, log, sizeof log));
    char sdp[NP_SAP_MAX_LEN];
    int n = sdp_of(&cur, 0, version, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_NULL(strstr(sdp, "a=lang"));
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_STRING("Cinema XYZ", d.name);
    TEST_ASSERT_EQUAL_UINT64(2, d.session_version);
}

/* Sixteen streams (ADR-0025): phone-only streams 9..16 = [phone.5..12] have no hub feed but are streams like 5..8 (the
 * laptop sends them): their default groups, their start on air, their start line, and they never pause for lack of a
 * feed (a broadcast does). */
static void test_sixteen_streams(void)
{
    TEST_ASSERT_EQUAL_INT(16, MCAST_LIVE_STREAMS);
    show_profile_t p = prof8();
    mcast_live_stream_t v;
    mcast_live_view(&p, 7, &v);
    TEST_ASSERT_EQUAL_INT8(7, v.feed); /* stream 8: the last phone feed */
    phone_on(&p, 4, "Cinema ITA", "ita");
    phone_on(&p, 11, "Cinema UKR", "ukr");
    mcast_live_view(&p, 8, &v);
    TEST_ASSERT_TRUE(v.enabled && v.phone_only);
    TEST_ASSERT_EQUAL_INT8(-1, v.feed);
    TEST_ASSERT_EQUAL_STRING("Cinema ITA", v.name);
    uint32_t g;
    uint16_t port;
    mcast_live_group(&p, 8, &g, &port);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 9), g);
    TEST_ASSERT_EQUAL_UINT16(5020, port);
    mcast_live_group(&p, 15, &g, &port);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 16), g);
    TEST_ASSERT_EQUAL_UINT16(5034, port);
    char line[200];
    mcast_live_start_line(15, &v, g, port, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 16 \"Cinema ITA\" phone only (laptop only) -> 239.255.10.16:5034", line);

    /* Enabled for the next film: they may start on air (their groups fit); a collision waits for a restart. */
    show_profile_t s = prof8();
    mcast_live_plan_t pl = plan_of(&s);
    mcast_live_restart_t r;
    TEST_ASSERT_FALSE(mcast_live_restart(&pl, true, &p, &r));
    p.phone[11].group = (show_mcast_group_t){{239, 255, 10, 9}, 5036}; /* stream 9's group */
    TEST_ASSERT_TRUE(mcast_live_restart(&pl, true, &p, &r));
    TEST_ASSERT_EQUAL_HEX16(0x8000, r.added);
    mcast_live_restart_line(&r, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 16 (group or port collides with a stream sent now)", line);

    /* No feed is no reason to pause a phone-only stream; a broadcast without an output pauses. */
    mcast_live_stream_t cur = v;
    TEST_ASSERT_EQUAL_UINT(0, mcast_live_step(&cur, false, &v));
    mcast_live_stream_t off = v;
    off.enabled = false;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, mcast_live_step(&cur, false, &off));
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_RESUME, mcast_live_step(&cur, true, &v));
    mcast_live_view(&s, 1, &cur);
    mcast_live_stream_t nb = cur;
    nb.feed = -1;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, mcast_live_step(&cur, false, &nb));
}

/* A repo file (tools/ui_sim/profiles) parsed as the hub reads it. */
static show_profile_t prof_file(const char *rel)
{
    static char text[16384];
    char path[512];
    snprintf(path, sizeof path, "%s/%s", SHOW_PROFILE_REPO_DIR, rel);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    TEST_ASSERT_TRUE_MESSAGE(n < sizeof text - 1, path);
    show_profile_t p;
    show_parse_result_t res;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(text, n, &p, &res), path);
    return p;
}

/* kit_one_s31_16.ini (profile's example for the one-S31 kit, 2026-10-25): festival_mono16.ini's show with broadcasts
 * 3 and 4 on board A slots 2 and 3. */
static show_profile_t prof_kit16(void)
{
    show_profile_t p = prof_file("tools/ui_sim/profiles/festival_mono16.ini");
    p.bcast[2].board = 'A';
    p.bcast[2].slot = 2;
    p.bcast[3].board = 'A';
    p.bcast[3].slot = 3;
    return p;
}

/* The streams of p that start (enabled, with a feed or phone only, their group in one plan with the others). */
static int streams_on(const show_profile_t *p, uint16_t *mask)
{
    mcast_live_plan_t pl;
    memset(&pl, 0, sizeof pl);
    pl.enabled = pl.running = true;
    int n = 0;
    *mask = 0;
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_stream_t v;
        mcast_live_view(p, i, &v);
        uint32_t g;
        uint16_t port;
        mcast_live_group(p, i, &g, &port);
        if (v.enabled && (v.feed >= 0 || v.phone_only) && mcast_live_fits(&pl, i, g, port) == NP_MCAST_OK) {
            pl.streamed[i] = true;
            pl.group[i] = g;
            pl.port[i] = port;
            *mask |= (uint16_t)(1u << i);
            n++;
        }
    }
    return n;
}

/* 4-slot buses (p4-audio's s31tdm): board A slots 2 and 3 are feed channels 2 and 3 (audio_hub folds bus 0 slots 2-3
 * onto them), board B slots 2 and 3 have no phone feed; a stereo build keeps the four outputs. */
static void test_bus_slots(void)
{
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_BUS_SLOTS, mcast_live_bus_slots());
    mcast_live_set_bus_slots(MCAST_LIVE_TDM_SLOTS);
    TEST_ASSERT_EQUAL_UINT(4, mcast_live_bus_slots());
    TEST_ASSERT_EQUAL_INT(0, mcast_live_feed_ch('A', 0));
    TEST_ASSERT_EQUAL_INT(1, mcast_live_feed_ch('A', 1));
    TEST_ASSERT_EQUAL_INT(2, mcast_live_feed_ch('B', 0));
    TEST_ASSERT_EQUAL_INT(3, mcast_live_feed_ch('B', 1));
    TEST_ASSERT_EQUAL_INT(2, mcast_live_feed_ch('A', 2));
    TEST_ASSERT_EQUAL_INT(3, mcast_live_feed_ch('A', 3));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('B', 2));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('B', 3));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('A', 4));
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('C', 2));
    TEST_ASSERT_EQUAL_STRING("board B slots 2-3 have no phone feed", mcast_live_no_feed_why('B', 3));
    TEST_ASSERT_EQUAL_STRING("board/slot is not an output", mcast_live_no_feed_why('A', 4));
    mcast_live_set_bus_slots(3); /* not a layout: stereo */
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_BUS_SLOTS, mcast_live_bus_slots());
    TEST_ASSERT_EQUAL_INT(-1, mcast_live_feed_ch('A', 2));
    TEST_ASSERT_EQUAL_STRING("board/slot is not an output", mcast_live_no_feed_why('B', 3));
}

/* The one-S31 kit with 4-slot buses (the bench 2026-10-25 saw streams 3 and 4 paused as "not an output"): all 16
 * streams on, broadcasts 3 and 4 read feed channels 2 and 3; switching from festival_mono16 (B0, B1: the same
 * channels) changes nothing the phones see and pauses nothing. Board B slots 2-3 pause with their own reason. */
static void test_kit_one_s31_16(void)
{
    mcast_live_set_bus_slots(MCAST_LIVE_TDM_SLOTS);
    const show_profile_t kit = prof_kit16();
    uint16_t mask;
    TEST_ASSERT_EQUAL_INT(16, streams_on(&kit, &mask));
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, mask);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        mcast_live_stream_t v;
        mcast_live_view(&kit, i, &v);
        TEST_ASSERT_EQUAL_INT('A', v.board);
        TEST_ASSERT_EQUAL_INT(i, v.feed);
    }
    const show_profile_t mono16 = prof_file("tools/ui_sim/profiles/festival_mono16.ini");
    char log[MCAST_LIVE_LOG_CAP];
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_stream_t cur, next;
        mcast_live_view(&mono16, i, &cur);
        mcast_live_view(&kit, i, &next);
        bool paused = false;
        uint32_t version = 1;
        log[0] = '\0';
        unsigned what = mcast_live_take(i, &cur, &paused, &version, &next, log, sizeof log);
        TEST_ASSERT_FALSE_MESSAGE(paused, log);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0, what, log); /* B0 -> A2 and B1 -> A3 read the same feed channels 2, 3 */
        TEST_ASSERT_EQUAL_INT(next.board, cur.board);   /* taken quietly */
        TEST_ASSERT_EQUAL_UINT(next.slot, cur.slot);
    }
    show_profile_t moved = kit; /* broadcast 1 from A0 to A3 (broadcast 4 off): the feed follows */
    moved.bcast[3].enabled = false;
    moved.bcast[0].slot = 3;
    mcast_live_stream_t a0, a2;
    mcast_live_view(&kit, 0, &a0);
    mcast_live_view(&moved, 0, &a2);
    bool moved_paused = false;
    uint32_t moved_version = 1;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_FEED, mcast_live_take(0, &a0, &moved_paused, &moved_version, &a2, log, sizeof log));
    TEST_ASSERT_EQUAL_STRING("stream 1: board/slot A0 -> A3 (feed ch3)", log);
    char line[MCAST_LIVE_LOG_CAP];
    mcast_live_stream_t v;
    mcast_live_view(&kit, 3, &v);
    uint32_t g;
    uint16_t port;
    mcast_live_group(&kit, 3, &g, &port);
    mcast_live_start_line(3, &v, g, port, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 4 \"EcoFrames KIDS\" board A slot 3 (feed ch3) -> 239.255.10.4:5010", line);

    show_profile_t b23 = kit; /* two S31s with 4 slots each: board B slots 2-3 are on the TDM bus only */
    b23.bcast[3].board = 'B';
    mcast_live_stream_t nb;
    mcast_live_view(&b23, 3, &nb);
    TEST_ASSERT_EQUAL_INT(-1, nb.feed);
    bool paused = false;
    uint32_t version = 1;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, mcast_live_take(3, &v, &paused, &version, &nb, line, sizeof line));
    TEST_ASSERT_EQUAL_STRING(
        "stream 4: \"EcoFrames KIDS\" paused (board B slots 2-3 have no phone feed; SAP deletion sent)", line);
    mcast_live_set_bus_slots(MCAST_LIVE_BUS_SLOTS);
}

/* festival_mono16 (boards A and B, slots 0-1) is the same with stereo and 4-slot buses: 16 streams, feeds 0..7. */
static void test_festival_mono16_any_bus(void)
{
    const show_profile_t p = prof_file("tools/ui_sim/profiles/festival_mono16.ini");
    for (int k = 0; k < 2; k++) {
        mcast_live_set_bus_slots(k ? MCAST_LIVE_TDM_SLOTS : MCAST_LIVE_BUS_SLOTS);
        uint16_t mask;
        TEST_ASSERT_EQUAL_INT(16, streams_on(&p, &mask));
        for (int i = 0; i < MCAST_LIVE_FEEDS; i++) {
            mcast_live_stream_t v;
            mcast_live_view(&p, i, &v);
            TEST_ASSERT_EQUAL_INT(i, v.feed);
        }
    }
    mcast_live_set_bus_slots(MCAST_LIVE_BUS_SLOTS);
}

/* A stereo build (2 slots a bus) still refuses slot 2 with the old message: kit_one_s31_16 gives 14 streams, 3 and 4
 * paused as "not an output" (the card is asked fff3). */
static void test_kit_one_s31_16_stereo(void)
{
    mcast_live_set_bus_slots(MCAST_LIVE_BUS_SLOTS);
    const show_profile_t kit = prof_kit16();
    uint16_t mask;
    TEST_ASSERT_EQUAL_INT(14, streams_on(&kit, &mask));
    TEST_ASSERT_EQUAL_HEX16(0xFFF3, mask);
    const show_profile_t mono16 = prof_file("tools/ui_sim/profiles/festival_mono16.ini");
    mcast_live_stream_t cur, next;
    mcast_live_view(&mono16, 2, &cur);
    mcast_live_view(&kit, 2, &next);
    TEST_ASSERT_EQUAL_INT(-1, next.feed);
    char log[MCAST_LIVE_LOG_CAP];
    bool paused = false;
    uint32_t version = 1;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_PAUSE, mcast_live_take(2, &cur, &paused, &version, &next, log, sizeof log));
    TEST_ASSERT_EQUAL_STRING("stream 3: \"EcoFrames AD\" paused (board/slot is not an output; SAP deletion sent)", log);
}

void run_mcast_live_tests(void)
{
    RUN_TEST(test_bus_slots);
    RUN_TEST(test_kit_one_s31_16);
    RUN_TEST(test_festival_mono16_any_bus);
    RUN_TEST(test_kit_one_s31_16_stereo);
    RUN_TEST(test_sixteen_streams);
    RUN_TEST(test_feed_and_group);
    RUN_TEST(test_phone_view_and_group);
    RUN_TEST(test_restart_keys);
    RUN_TEST(test_phone_restart_keys);
    RUN_TEST(test_step);
    RUN_TEST(test_lines);
    RUN_TEST(test_start_lines);
    RUN_TEST(test_sequence_touches_only_the_changed_stream);
    RUN_TEST(test_sequence_with_phone_streams);
    RUN_TEST(test_unmapped_language);
}
