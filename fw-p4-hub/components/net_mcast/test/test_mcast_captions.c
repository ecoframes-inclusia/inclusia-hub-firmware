/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's caption sessions (ADR-0026, docs/multicast.md "The hub's side: captions"): lists set, replaced and ended
 * with their SAP announcements and deletions, the carousel's pace and order, a direct copy's own round and the push
 * budget, live cues and live sessions, the timeline from the player's reports (events, repeats, the periodic send,
 * stale) placed on the RTP timestamps of the streams sent.
 */
#include <stdio.h>
#include <string.h>

#include "mcast_captions.h"
#include "net_proto.h"
#include "unity.h"

static np_caption_cue_t cue(uint32_t start, uint32_t end, const char *l1)
{
    np_caption_cue_t c = {.start_ms = start, .end_ms = end, .line1 = l1, .line1_len = (uint8_t)strlen(l1)};
    return c;
}

/* A list of n cues for film 7 in lang/kind into buf; its length. */
static size_t make_list(uint8_t *buf, size_t cap, unsigned n, const char *lang, uint8_t kind, const char *text)
{
    static np_caption_cue_t c[400];
    TEST_ASSERT_TRUE(n <= 400);
    for (unsigned i = 0; i < n; i++) {
        c[i] = cue(i * 1000u, i * 1000u + 800u, text);
    }
    np_caption_list_t h = {.kind = kind, .film = 7};
    memcpy(h.lang, lang, 4);
    int len = np_caption_list_build(&h, c, n, buf, cap);
    TEST_ASSERT_GREATER_THAN_INT(0, len);
    return (size_t)len;
}

static void test_label(void)
{
    char out[NP_CAPTION_LABEL_MAX + 1];
    mcast_cc_label("  Ελληνικά\r\n ", NP_CAPTION_KIND_SUBTITLES, "ell", out);
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", out);
    mcast_cc_label(NULL, NP_CAPTION_KIND_SUBTITLES, "ell", out);
    TEST_ASSERT_EQUAL_STRING("EL subtitles", out);
    mcast_cc_label("", NP_CAPTION_KIND_SDH, "eng", out);
    TEST_ASSERT_EQUAL_STRING("EN SDH", out);
    mcast_cc_label(" \t", NP_CAPTION_KIND_LIVE, "por", out);
    TEST_ASSERT_EQUAL_STRING("POR live", out); /* not in np_lang_bcp47's map: the ISO 639-3 code */
    mcast_cc_label(NULL, NP_CAPTION_KIND_AD, "ell", out); /* added 2026-10-29 */
    TEST_ASSERT_EQUAL_STRING("EL AD", out);
    mcast_cc_label("", NP_CAPTION_KIND_AD, "por", out);
    TEST_ASSERT_EQUAL_STRING("POR AD", out);
    /* 40 Greek letters are 80 bytes: cut to 64 at a character, never split */
    char greek[81] = "";
    for (int i = 0; i < 40; i++) {
        strcat(greek, "α");
    }
    mcast_cc_label(greek, NP_CAPTION_KIND_SUBTITLES, "ell", out);
    TEST_ASSERT_EQUAL_size_t(64, strlen(out));
    TEST_ASSERT_TRUE(np_title_ok(out, strlen(out)));
    char spaced[80];
    memset(spaced, 'a', 63);
    strcpy(spaced + 63, " bcdef"); /* the cut at 64 falls after the space */
    mcast_cc_label(spaced, 1, "eng", out);
    TEST_ASSERT_EQUAL_size_t(63, strlen(out)); /* no trailing space */
}

/* An AD list (added 2026-10-29): taken like any list, announced a=x-cc:ad with the default label "EL AD"; a
 * description in a subtitles list is refused with the rule's name. */
static void test_ad_session(void)
{
    static uint8_t a[1024], s[1024];
    np_caption_cue_t c[2] = {cue(2000, 5500, "Αυγή. Ένα ψαροκάικο βγαίνει από το λιμάνι."),
                             cue(9000, 12000, "Ο Νίκος μαζεύει τα δίχτυα.")};
    c[0].kind = c[1].kind = NP_CAPTION_CUE_DESCRIPTION;
    np_caption_list_t h = {.lang = "ell", .kind = NP_CAPTION_KIND_AD, .film = 7};
    int la = np_caption_list_build(&h, c, 2, a, sizeof a);
    TEST_ASSERT_GREATER_THAN_INT(0, la);
    memcpy(s, a, (size_t)la);
    s[7] = NP_CAPTION_KIND_SUBTITLES;
    mcast_cc_t cc;
    mcast_cc_init(&cc, 100);
    np_caption_list_t info;
    const uint8_t *old;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, mcast_cc_set(&cc, 3, NULL, s, (size_t)la, &info, &old));
    TEST_ASSERT_EQUAL_STRING("kind", np_caption_error_name(info.error));
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&cc, 3, NULL, a, (size_t)la, &info, &old));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_AD, info.kind);
    TEST_ASSERT_EQUAL_HEX8(0x04, mcast_cc_mask(&cc));
    char sdp[512];
    int n = mcast_cc_sdp(&cc, 3, NP_IPV4(192, 168, 50, 10), 0, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    np_caption_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_caption_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_AD, d.kind);
    TEST_ASSERT_EQUAL_STRING("EL AD", d.label);
    TEST_ASSERT_EQUAL_STRING("ell", d.lang);
    TEST_ASSERT_TRUE(d.hash == np_caption_list_hash(a, (size_t)la));
}

static void test_set_replace_end_and_sap(void)
{
    static uint8_t a[8192], b[8192], a2[8192];
    size_t la = make_list(a, sizeof a, 100, "ell", NP_CAPTION_KIND_SUBTITLES, "Καλημέρα");
    size_t lb = make_list(b, sizeof b, 50, "ell", NP_CAPTION_KIND_SUBTITLES, "Καλησπέρα");
    memcpy(a2, a, la);
    mcast_cc_t c;
    mcast_cc_init(&c, 100);
    np_caption_list_t info;
    const uint8_t *old;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, mcast_cc_set(&c, 0, NULL, a, la, &info, &old));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, mcast_cc_set(&c, 9, NULL, a, la, &info, &old));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, mcast_cc_set(&c, 1, NULL, a, la - 1, &info, &old));
    TEST_ASSERT_EQUAL_STRING("truncated", np_caption_error_name(info.error));
    TEST_ASSERT_EQUAL_HEX8(0, mcast_cc_mask(&c));

    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 2, "Ελληνικά", a, la, &info, &old));
    TEST_ASSERT_NULL(old);
    TEST_ASSERT_EQUAL_HEX8(0x02, mcast_cc_mask(&c));
    TEST_ASSERT_EQUAL_UINT32(1, c.s[1].version);
    bool del;
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, false, &del)); /* new: at once */
    TEST_ASSERT_FALSE(del);
    TEST_ASSERT_FALSE(mcast_cc_sap(&c, 2, false, &del));
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, true, &del));  /* then at every tick */
    TEST_ASSERT_FALSE(mcast_cc_sap(&c, 1, true, &del)); /* nothing in session 1 */

    /* the same list in a new buffer: the newer buffer kept, the older handed back, no new version */
    c.s[1].next = 5;
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 2, "Ελληνικά", a2, la, &info, &old));
    TEST_ASSERT_EQUAL_PTR(a, old);
    TEST_ASSERT_EQUAL_PTR(a2, c.s[1].list);
    TEST_ASSERT_EQUAL_UINT32(1, c.s[1].version);
    TEST_ASSERT_EQUAL_UINT16(5, c.s[1].next);
    TEST_ASSERT_FALSE(mcast_cc_sap(&c, 2, false, &del));
    /* ... the very same buffer: nothing handed back */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 2, "Ελληνικά", a2, la, &info, &old));
    TEST_ASSERT_NULL(old);
    /* only the label: version + 1, announced at once */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 2, "Greek", a2, la, &info, &old));
    TEST_ASSERT_EQUAL_UINT32(2, c.s[1].version);
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, false, &del));
    /* another list: the carousel from piece 0, version + 1 */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 2, "Greek", b, lb, &info, &old));
    TEST_ASSERT_EQUAL_PTR(a2, old);
    TEST_ASSERT_EQUAL_UINT32(3, c.s[1].version);
    TEST_ASSERT_EQUAL_UINT16(0, c.s[1].next);
    TEST_ASSERT_EQUAL_UINT16(np_caption_pieces((uint32_t)lb), c.s[1].pieces);

    /* the SDP of the session, as a phone reads it */
    char sdp[512];
    int n = mcast_cc_sdp(&c, 2, NP_IPV4(192, 168, 50, 10), 5000, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    np_caption_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_caption_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_TRUE(d.session_id == 1102 && d.session_version == 3);
    TEST_ASSERT_EQUAL_STRING("Greek", d.label);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 18), d.group);
    TEST_ASSERT_EQUAL_UINT16(5038, d.port);
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);
    TEST_ASSERT_TRUE(d.hash == np_caption_list_hash(b, lb));
    TEST_ASSERT_EQUAL_UINT32(lb, d.size);
    TEST_ASSERT_EQUAL_UINT32(7, d.film);

    /* ended: three deletions (at once, then at the next two ticks) of the last SDP, then nothing */
    mcast_cc_end(&c, 2, &old);
    TEST_ASSERT_EQUAL_PTR(b, old);
    TEST_ASSERT_EQUAL_HEX8(0, mcast_cc_mask(&c));
    char sdp2[512];
    TEST_ASSERT_EQUAL_INT(n, mcast_cc_sdp(&c, 2, NP_IPV4(192, 168, 50, 10), 5000, sdp2, sizeof sdp2));
    TEST_ASSERT_EQUAL_STRING(sdp, sdp2); /* the deletion names the SDP last announced */
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, false, &del));
    TEST_ASSERT_TRUE(del);
    TEST_ASSERT_FALSE(mcast_cc_sap(&c, 2, false, &del));
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, true, &del));
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 2, true, &del));
    TEST_ASSERT_FALSE(mcast_cc_sap(&c, 2, true, &del));
    mcast_cc_end(&c, 2, &old); /* again: nothing */
    TEST_ASSERT_NULL(old);
    np_caption_msg_t m;
    TEST_ASSERT_FALSE(mcast_cc_next_piece(&c, &m));
}

/* 25 pieces a second in all; the sessions with a list in turn, each in order and looping; the pieces assemble. */
static void test_carousel(void)
{
    static uint8_t a[4096], b[2048], out_a[4096], out_b[2048];
    size_t la = make_list(a, sizeof a, 60, "ell", NP_CAPTION_KIND_SUBTITLES, "Line of text for the film."); /* 3 pieces */
    size_t lb = make_list(b, sizeof b, 30, "eng", NP_CAPTION_KIND_SDH, "[music]");                       /* 1 piece */
    TEST_ASSERT_EQUAL_UINT16(3, np_caption_pieces((uint32_t)la));
    TEST_ASSERT_EQUAL_UINT16(1, np_caption_pieces((uint32_t)lb));
    mcast_cc_t c;
    mcast_cc_init(&c, 0);
    np_caption_list_t info;
    const uint8_t *old;
    TEST_ASSERT_EQUAL_UINT(0, mcast_cc_pieces_due(&c, 20000, 25)); /* half a piece */
    TEST_ASSERT_EQUAL_UINT(1, mcast_cc_pieces_due(&c, 20000, 25));
    np_caption_msg_t m;
    TEST_ASSERT_FALSE(mcast_cc_next_piece(&c, &m)); /* no list */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 3, NULL, a, la, &info, &old));
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 6, NULL, b, lb, &info, &old));
    unsigned total = 0;
    char order[64] = "";
    np_caption_asm_t asm_a, asm_b;
    np_caption_asm_init(&asm_a, out_a, sizeof out_a);
    np_caption_asm_init(&asm_b, out_b, sizeof out_b);
    for (int cycle = 0; cycle < 50; cycle++) { /* one second of 20 ms cycles */
        unsigned n = mcast_cc_pieces_due(&c, 20000, NP_CAPTION_PIECES_PER_S);
        for (unsigned k = 0; k < n; k++) {
            TEST_ASSERT_TRUE(mcast_cc_next_piece(&c, &m));
            uint8_t pkt[NP_CAPTION_PIECE_MAX_LEN];
            int len = np_caption_msg_build(&m, pkt, sizeof pkt);
            TEST_ASSERT_GREATER_THAN_INT(0, len);
            np_caption_msg_t r;
            TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(pkt, (size_t)len, &r));
            np_caption_asm_piece(m.session == 3 ? &asm_a : &asm_b, &r);
            if (strlen(order) < 20) {
                char t[16];
                snprintf(t, sizeof t, "%u.%u ", m.session, m.index);
                strcat(order, t);
            }
            total++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(25, total);
    TEST_ASSERT_EQUAL_STRING("3.0 6.0 3.1 6.0 3.2 ", order);
    TEST_ASSERT_TRUE(asm_a.complete && asm_b.complete);
    TEST_ASSERT_EQUAL_MEMORY(a, out_a, la);
    TEST_ASSERT_EQUAL_MEMORY(b, out_b, lb);
    /* a stall: at most MCAST_CC_BURST pieces at once */
    TEST_ASSERT_EQUAL_UINT(MCAST_CC_BURST, mcast_cc_pieces_due(&c, 5000000, NP_CAPTION_PIECES_PER_S));
    /* a copy's own round */
    TEST_ASSERT_TRUE(mcast_cc_piece(&c, 3, 4, &m)); /* 4 mod 3 */
    TEST_ASSERT_EQUAL_UINT16(1, m.index);
    TEST_ASSERT_EQUAL_PTR(a + NP_CAPTION_PIECE_DATA, m.data);
    TEST_ASSERT_EQUAL_UINT16(la - 2 * NP_CAPTION_PIECE_DATA, (mcast_cc_piece(&c, 3, 2, &m), m.data_len));
    TEST_ASSERT_FALSE(mcast_cc_piece(&c, 4, 0, &m));
    TEST_ASSERT_FALSE(mcast_cc_piece(&c, 9, 0, &m));
}

/* 250 copies all asking for pieces: at most 4 a cycle (200/s), each copy in its turn (none starved), each at most
 * once in 5 cycles (10/s) when few ask. */
static void test_push_budget(void)
{
    static uint32_t last[250];
    static unsigned got[250];
    static uint32_t prev[250];
    memset(last, 0, sizeof last);
    memset(got, 0, sizeof got);
    TEST_ASSERT_EQUAL_UINT32(5, mcast_cc_push_interval(1, NP_CAPTION_PUSH_PER_S, NP_CAPTION_PUSH_ALL_PER_S));
    TEST_ASSERT_EQUAL_UINT32(5, mcast_cc_push_interval(20, NP_CAPTION_PUSH_PER_S, NP_CAPTION_PUSH_ALL_PER_S));
    TEST_ASSERT_EQUAL_UINT32(63, mcast_cc_push_interval(250, NP_CAPTION_PUSH_PER_S, NP_CAPTION_PUSH_ALL_PER_S));
    const uint32_t interval = mcast_cc_push_interval(250, NP_CAPTION_PUSH_PER_S, NP_CAPTION_PUSH_ALL_PER_S);
    unsigned total = 0;
    for (uint32_t cycle = 0; cycle < 500; cycle++) {
        unsigned budget = NP_CAPTION_PUSH_ALL_PER_S / 50, in_cycle = 0;
        for (int i = 0; i < 250; i++) {
            if (mcast_cc_push_ok(&last[i], cycle, interval, &budget)) {
                TEST_ASSERT_TRUE(got[i] == 0 || cycle - prev[i] >= interval);
                prev[i] = cycle;
                got[i]++;
                total++;
                in_cycle++;
            }
        }
        TEST_ASSERT_TRUE(in_cycle <= 4);
    }
    unsigned lo = 1000, hi = 0;
    for (int i = 0; i < 250; i++) {
        lo = got[i] < lo ? got[i] : lo;
        hi = got[i] > hi ? got[i] : hi;
    }
    TEST_ASSERT_TRUE(total > 1900 && total <= 2000);
    TEST_ASSERT_TRUE(lo >= 7 && hi <= 8); /* 500 cycles / 63: everyone 7 or 8 times */
    /* one copy alone: 10 a second */
    uint32_t one = 0;
    unsigned n = 0;
    for (uint32_t cycle = 0; cycle < 50; cycle++) {
        unsigned budget = 4;
        n += mcast_cc_push_ok(&one, cycle, 5, &budget);
    }
    TEST_ASSERT_EQUAL_UINT(10, n);
}

static void test_live_cues_and_sessions(void)
{
    static uint8_t a[4096], b[4096];
    size_t la = make_list(a, sizeof a, 20, "ell", NP_CAPTION_KIND_SUBTITLES, "x");
    size_t lb = make_list(b, sizeof b, 20, "ell", NP_CAPTION_KIND_SDH, "y");
    mcast_cc_t c;
    mcast_cc_init(&c, 0);
    np_caption_list_t info;
    const uint8_t *old;
    np_caption_cue_t q = {.speaker = "Host", .speaker_len = 4, .line1 = "Welcome!", .line1_len = 8};
    /* no session in that language: a live session in the first free slot */
    TEST_ASSERT_EQUAL_INT(1, mcast_cc_live(&c, "eng", NULL, &q, 8000, false, 1000));
    TEST_ASSERT_EQUAL_HEX8(0x01, mcast_cc_mask(&c));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_LIVE, c.s[0].kind);
    TEST_ASSERT_EQUAL_STRING("EN live", c.s[0].label);
    bool del;
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 1, false, &del));
    char sdp[512];
    int n = mcast_cc_sdp(&c, 1, NP_IPV4(192, 168, 50, 10), 0, sdp, sizeof sdp);
    TEST_ASSERT_NOT_NULL(strstr(sdp, "a=x-cc:live eng 0 0000000000000000 0 0\r\n"));
    (void)n;
    /* sent three times, 100 ms apart, the same bytes */
    const uint8_t *msg;
    size_t len;
    uint8_t first[NP_CAPTION_LIVE_MAX_LEN];
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cc_live_due(&c, 1000, &msg, &len));
    memcpy(first, msg, len);
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cc_live_due(&c, 1000, &msg, &len));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cc_live_due(&c, 1099, &msg, &len));
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cc_live_due(&c, 1100, &msg, &len));
    TEST_ASSERT_EQUAL_MEMORY(first, msg, len);
    TEST_ASSERT_EQUAL_UINT8(1, mcast_cc_live_due(&c, 1250, &msg, &len));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_cc_live_due(&c, 5000, &msg, &len));
    np_caption_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(first, len, &r));
    TEST_ASSERT_EQUAL_UINT32(1, r.id);
    TEST_ASSERT_EQUAL_UINT32(8000, r.show_ms);
    TEST_ASSERT_EQUAL_MEMORY("Welcome!", r.cue.line1, 8);

    /* Greek subtitles and Greek SDH: a Greek live cue goes to both, with the next id */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 4, NULL, a, la, &info, &old));
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_set(&c, 5, NULL, b, lb, &info, &old));
    q.speaker_len = 0;
    q.line1 = "Καλώς ήρθατε";
    q.line1_len = (uint8_t)strlen(q.line1);
    TEST_ASSERT_EQUAL_INT(4, mcast_cc_live(&c, "ell", NULL, &q, 0, false, 2000));
    uint8_t got = 0;
    uint8_t s;
    while ((s = mcast_cc_live_due(&c, 2000, &msg, &len)) != 0) {
        got |= (uint8_t)(1u << (s - 1));
        TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(msg, len, &r));
        TEST_ASSERT_EQUAL_UINT32(2, r.id);
        TEST_ASSERT_EQUAL_UINT8(s, r.session);
    }
    TEST_ASSERT_EQUAL_HEX8(0x18, got);
    /* clear; text the rules refuse; a language code that is not one */
    TEST_ASSERT_EQUAL_INT(4, mcast_cc_live(&c, "ell", NULL, &q, 0, true, 3000));
    TEST_ASSERT_EQUAL_UINT8(4, mcast_cc_live_due(&c, 3000, &msg, &len));
    TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(msg, len, &r));
    TEST_ASSERT_EQUAL_HEX8(NP_CAPTION_FLAG_CLEAR, r.flags);
    TEST_ASSERT_EQUAL_UINT8(0, r.cue.line1_len);
    np_caption_cue_t bad = {.line1 = "a\nb", .line1_len = 3};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, mcast_cc_live(&c, "fra", NULL, &bad, 0, false, 3000));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, mcast_cc_live(&c, "FR", NULL, &q, 0, false, 3000));
    TEST_ASSERT_EQUAL_HEX8(0x19, mcast_cc_mask(&c)); /* no session made for them */
    TEST_ASSERT_EQUAL_UINT32(3, c.live_id);          /* ... and no id used */
    /* every slot taken: none for another language */
    static const char *langs[] = {"fra", "deu", "ita", "spa", "tur"};
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_GREATER_THAN_INT(0, mcast_cc_live(&c, langs[i], NULL, &q, 0, false, 4000));
    }
    TEST_ASSERT_EQUAL_HEX8(0xFF, mcast_cc_mask(&c));
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_live(&c, "rus", NULL, &q, 0, false, 4000));
    /* ten minutes without a live cue: live sessions end, the lists stay */
    TEST_ASSERT_EQUAL_HEX8(0, mcast_cc_tick(&c, 1000 + NP_CAPTION_LIVE_SHOW_MAX_MS));
    TEST_ASSERT_EQUAL_HEX8(0x01, mcast_cc_tick(&c, 1001 + NP_CAPTION_LIVE_SHOW_MAX_MS));
    TEST_ASSERT_EQUAL_HEX8(0, mcast_cc_tick(&c, 4000 + NP_CAPTION_LIVE_SHOW_MAX_MS));
    TEST_ASSERT_EQUAL_HEX8(0xE6, mcast_cc_tick(&c, 4001 + NP_CAPTION_LIVE_SHOW_MAX_MS));
    TEST_ASSERT_EQUAL_HEX8(0x18, mcast_cc_mask(&c));
    /* a slot is free again only once its deletions went out */
    TEST_ASSERT_EQUAL_INT(0, mcast_cc_live(&c, "rus", NULL, &q, 0, false, 5000));
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 1, false, &del) && del);
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 1, true, &del) && del);
    TEST_ASSERT_TRUE(mcast_cc_sap(&c, 1, true, &del) && del);
    TEST_ASSERT_EQUAL_INT(1, mcast_cc_live(&c, "rus", NULL, &q, 0, false, 5000));
}

static const uint32_t off16[NP_MAX_STREAMS] = {0x10000000u, 0x20000000u, 0x30000000u, 0x40000000u, 0x50000000u,
                                               0x60000000u, 0x70000000u, 0x80000000u, 0x90000000u, 0xA0000000u,
                                               0xB0000000u, 0xC0000000u, 0xD0000000u, 0xE0000000u, 0xF0000000u, 1};

static np_caption_msg_t tl_of(const mcast_cc_t *c, uint8_t session, uint16_t sent)
{
    uint8_t buf[NP_CAPTION_TIMELINE_MAX_LEN];
    int n = mcast_cc_timeline(c, session, sent, off16, 312, buf, sizeof buf);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    static uint8_t keep[NP_CAPTION_TIMELINE_MAX_LEN];
    memcpy(keep, buf, (size_t)n);
    np_caption_msg_t m;
    TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(keep, (size_t)n, &m));
    return m;
}

static void test_timeline(void)
{
    mcast_cc_t c;
    mcast_cc_init(&c, 0xFFFFFFF0u);
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 0)); /* no report: no timeline */
    /* the player's first report, which it calls a tick: a film event, sent at once and twice more */
    mcast_cc_report_t r = {.film = 7, .position_ms = 754321, .state = NP_CAPTION_PLAYING,
                           .reason = NP_CAPTION_REASON_TICK, .epoch = 0x5EED0001, .usb_pos = 4800000};
    const uint32_t idx = 123456789u;
    mcast_cc_report(&c, &r, idx, false, 10000);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_FILM, c.rep.reason);
    TEST_ASSERT_EQUAL_UINT32(65536, c.rep.rate); /* 0 = normal speed */
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 10000));
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 10050));
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 10100));
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 10200));
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 10900));
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 11200)); /* then once a second */
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 11300));
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 12200));

    /* the streams sent: 1, 2, 5 and 16; R = idx + offset + lookahead; the sound of X at R, X + 20 ms a frame later */
    const uint16_t sent = 0x8013;
    np_caption_msg_t t = tl_of(&c, 3, sent);
    TEST_ASSERT_EQUAL_UINT8(3, t.session);
    TEST_ASSERT_EQUAL_UINT8(4, t.n);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(((uint8_t[]){1, 2, 5, 16}), t.stream, 4);
    TEST_ASSERT_EQUAL_HEX32(idx + 0x10000000u + 312u, t.rtp_ts[0]);
    TEST_ASSERT_EQUAL_HEX32(idx + 1u + 312u, t.rtp_ts[3]);
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFF1u, t.seq);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_FILM, t.reason);
    TEST_ASSERT_EQUAL_HEX8(0, t.flags);
    int64_t ms;
    /* stream 5's frame whose first input sample is tap index idx has RTP timestamp idx + off; its decoded sound starts
     * L = 312 samples (6.5 ms) earlier, so position X is heard at that timestamp + 312 */
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 5, idx + off16[4] + 312u, &ms));
    TEST_ASSERT_EQUAL_INT64(754321, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 5, idx + off16[4] + 312u + 960u, &ms));
    TEST_ASSERT_EQUAL_INT64(754341, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 16, idx + 1u + 312u + 48000u, &ms));
    TEST_ASSERT_EQUAL_INT64(755321, ms);

    /* the next tick report: a new seq, no event */
    r.position_ms = 755321;
    mcast_cc_report(&c, &r, idx + 48000u, false, 12500);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_TICK, c.rep.reason);
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFF2u, tl_of(&c, 1, sent).seq);
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 12500)); /* the periodic one comes at 13200 */
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 13200));
    /* a seek the player names; a pause it calls a tick; a stop: no streams, film 0 */
    r.reason = NP_CAPTION_REASON_SEEK;
    r.position_ms = 100000;
    mcast_cc_report(&c, &r, idx + 60000u, false, 13300);
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 13300));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_SEEK, tl_of(&c, 1, sent).reason);
    r.reason = NP_CAPTION_REASON_TICK;
    r.state = NP_CAPTION_PAUSED;
    mcast_cc_report(&c, &r, idx + 70000u, true, 13400);
    t = tl_of(&c, 1, sent);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_PAUSE, t.reason);
    TEST_ASSERT_EQUAL_HEX8(NP_CAPTION_FLAG_APPROX, t.flags);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, 12345u, &ms));
    TEST_ASSERT_EQUAL_INT64(100000, ms);
    r.state = NP_CAPTION_STOPPED;
    mcast_cc_report(&c, &r, idx, false, 13500);
    t = tl_of(&c, 1, sent);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_STOP, t.reason);
    TEST_ASSERT_EQUAL_UINT8(0, t.n);
    TEST_ASSERT_EQUAL_UINT32(0, t.film);
    /* playing again, at 1.5x: the rate kept; above 8.0: 8.0 */
    r.state = NP_CAPTION_PLAYING;
    r.rate = 98304;
    mcast_cc_report(&c, &r, idx, false, 13600);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_FILM, c.rep.reason); /* after a stop (film 0): a film starts */
    TEST_ASSERT_EQUAL_UINT32(98304, tl_of(&c, 1, sent).rate);
    r.rate = 0xFFFFFFFFu;
    mcast_cc_report(&c, &r, idx, false, 13700);
    TEST_ASSERT_EQUAL_UINT32(NP_CAPTION_RATE_MAX, c.rep.rate);

    /* no report for more than 5 s: stale, a new seq, sent at once, then once a second */
    while (mcast_cc_timeline_due(&c, 13800)) {
    }
    const uint32_t seq = c.seq;
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 13700 + NP_CAPTION_STALE_MS) && c.stale);
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 13701 + NP_CAPTION_STALE_MS));
    TEST_ASSERT_TRUE(c.stale);
    TEST_ASSERT_EQUAL_UINT32(seq + 1, c.seq);
    TEST_ASSERT_EQUAL_HEX8(NP_CAPTION_FLAG_STALE, tl_of(&c, 1, sent).flags);
    TEST_ASSERT_FALSE(mcast_cc_timeline_due(&c, 13702 + NP_CAPTION_STALE_MS));
    TEST_ASSERT_TRUE(mcast_cc_timeline_due(&c, 14701 + NP_CAPTION_STALE_MS));
    TEST_ASSERT_EQUAL_UINT32(seq + 1, c.seq);
    char line[128];
    mcast_cc_line(&c, 13701 + NP_CAPTION_STALE_MS, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("film 7 at 100.0 s playing (usb), seq 4294967288, report 5001 ms ago, STALE", line);
    mcast_cc_t fresh;
    mcast_cc_init(&fresh, 0);
    mcast_cc_line(&fresh, 0, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("no position report yet", line);
}

void run_mcast_captions_tests(void)
{
    RUN_TEST(test_label);
    RUN_TEST(test_ad_session);
    RUN_TEST(test_set_replace_end_and_sap);
    RUN_TEST(test_carousel);
    RUN_TEST(test_push_budget);
    RUN_TEST(test_live_cues_and_sessions);
    RUN_TEST(test_timeline);
}
