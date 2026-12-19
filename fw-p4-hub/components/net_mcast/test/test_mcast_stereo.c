/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast's stereo phone streams (ADR-0036 S2; docs/multicast.md "Stereo streams: the hub's side"): a profile without
 * stereo and roles gives the SDPs of before byte for byte; a stereo version's SDP differs in the one sprop-stereo byte,
 * a role or the original language adds its line; the card's block layout from the stereo stream tap; the cap at the
 * card's stereo_max; which packets are stereo (stereo_sent, as_mono) and each stream's channels; the laptop's codec 2;
 * the card's stereo frames; K; the stats line; the live step and its log lines; the encoder's room in the status and why
 * a stream is sent mono.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mcast_encsrc.h"
#include "mcast_live.h"
#include "mcast_stereo.h"
#include "net_mcast.h"
#include "net_proto.h"
#include "show_profile.h"
#include "unity.h"

/* ---- the SDP: today's bytes without stereo and roles ---- */

/* The SDP of stream i as net_mcast built it before S2 (name, info, language, phone-only only). */
static int sdp_before(const mcast_live_stream_t *v, int i, char *out, size_t cap)
{
    np_sdp_params_t p = {.session_id = 1001u + (uint32_t)i, .session_version = 3, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = v->name, .info = v->program_info, .group = NP_IPV4(239, 255, 10, (uint8_t)(1 + i)),
                         .ttl = 1, .language = v->lang[0] ? v->lang : NULL, .port = (uint16_t)(5004 + 2 * i),
                         .payload_type = NP_RTP_PT_OPUS, .ptime_ms = 20, .phone_only = v->phone_only,
                         .direct_port = 5000, .presentation_ms = 120, .title = "Film", .report_port = 5000};
    int n = np_sdp_build(&p, out, cap);
    if (n == NP_ERR_INVALID && p.language) {
        p.language = NULL;
        n = np_sdp_build(&p, out, cap);
    }
    return n;
}

/* ... and as it builds it now (mcast_live_sdp fills the stream's part). */
static int sdp_now(const mcast_live_stream_t *v, int i, char *out, size_t cap)
{
    np_sdp_params_t p = {.session_id = 1001u + (uint32_t)i, .session_version = 3, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .group = NP_IPV4(239, 255, 10, (uint8_t)(1 + i)), .ttl = 1, .port = (uint16_t)(5004 + 2 * i),
                         .payload_type = NP_RTP_PT_OPUS, .ptime_ms = 20, .direct_port = 5000, .presentation_ms = 120,
                         .title = "Film", .report_port = 5000};
    mcast_live_sdp(v, &p);
    int n = np_sdp_build(&p, out, cap);
    if (n == NP_ERR_INVALID && p.language) {
        p.language = NULL;
        n = np_sdp_build(&p, out, cap);
    }
    if (n == NP_ERR_INVALID && p.orig_lang) {
        p.orig_lang = NULL;
        n = np_sdp_build(&p, out, cap);
    }
    return n;
}

static void phone(show_profile_t *p, int k, const char *name, const char *lang)
{
    p->phone[k].enabled = true;
    snprintf(p->phone[k].name, sizeof p->phone[k].name, "%s", name);
    snprintf(p->phone[k].lang, sizeof p->phone[k].lang, "%s", lang);
}

static show_profile_t prof16(void)
{
    show_profile_t p;
    show_profile_default_mono8(&p, "Cinema");
    p.mcast.enabled = true;
    static const char *const langs[] = {"ell", "fra", "deu", "ita", "spa", "por", "rus", "ukr", "tur", "ara", "zho",
                                        "jpn"};
    for (int k = 0; k < SHOW_MAX_PHONE_STREAMS_ALL; k++) {
        char name[24];
        snprintf(name, sizeof name, "Cinema %d", k + 5);
        phone(&p, k, name, langs[k]);
    }
    return p;
}

static void test_mono_profiles_give_the_sdps_of_before(void)
{
    show_profile_t ps[3];
    show_profile_default(&ps[0], "Cinema");
    show_profile_default_mono8(&ps[1], "Cinema");
    ps[2] = prof16();
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
            mcast_live_stream_t v;
            mcast_live_view(&ps[k], i, &v);
            TEST_ASSERT_FALSE(v.stereo);
            TEST_ASSERT_EQUAL_UINT8(0, v.role);
            TEST_ASSERT_EQUAL_STRING("", v.orig_lang);
            if (!v.name[0]) {
                continue; /* an unnamed phone stream of the default: never set up */
            }
            char a[NP_SAP_MAX_LEN], b[NP_SAP_MAX_LEN];
            const int na = sdp_before(&v, i, a, sizeof a), nb = sdp_now(&v, i, b, sizeof b);
            TEST_ASSERT_GREATER_THAN(0, na);
            TEST_ASSERT_EQUAL_INT(na, nb);
            TEST_ASSERT_EQUAL_MEMORY(a, b, (size_t)na);
            TEST_ASSERT_NOT_NULL(strstr(b, "sprop-stereo=0"));
        }
    }
}

static void test_stereo_version_changes_one_byte(void)
{
    show_profile_t p = prof16();
    p.phone[0].stereo = true; /* stream 5 */
    p.phone[0].usb_channel = 4;
    p.phone[0].mix = true;
    p.phone[0].mix_with = 5;
    p.bcast[1].stereo = true; /* stream 2 */
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_stream_t v;
        mcast_live_view(&p, i, &v);
        TEST_ASSERT_EQUAL(i == 1 || i == 4, v.stereo);
        char a[NP_SAP_MAX_LEN], b[NP_SAP_MAX_LEN];
        const int na = sdp_before(&v, i, a, sizeof a), nb = sdp_now(&v, i, b, sizeof b);
        TEST_ASSERT_EQUAL_INT(na, nb); /* the same length: every SAP size holds */
        size_t diff = 0, at = 0;
        for (int j = 0; j < na; j++) {
            if (a[j] != b[j]) {
                diff++;
                at = (size_t)j;
            }
        }
        if (v.stereo) {
            TEST_ASSERT_EQUAL_size_t(1, diff);
            TEST_ASSERT_EQUAL_CHAR('1', b[at]);
            TEST_ASSERT_EQUAL_INT(0, memcmp(b + at - 13, "sprop-stereo=", 13));
            np_sdp_desc_t d;
            TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(b, (size_t)nb, &d));
            TEST_ASSERT_TRUE(d.sprop_stereo);
            TEST_ASSERT_EQUAL_UINT8(2, d.channels); /* the rtpmap's 2 for both */
        } else {
            TEST_ASSERT_EQUAL_size_t(0, diff);
        }
    }
}

static void test_role_and_original_language_lines(void)
{
    show_profile_t p = prof16();
    snprintf(p.original_lang, sizeof p.original_lang, "eng");
    p.phone[3].role = SHOW_ROLE_AD;          /* stream 8 */
    p.phone[11].role = SHOW_ROLE_COMMENTARY; /* stream 16: the longest name */
    p.phone[11].stereo = true;
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_stream_t v;
        mcast_live_view(&p, i, &v);
        TEST_ASSERT_EQUAL_STRING("eng", v.orig_lang); /* on every version */
        char b[NP_SAP_MAX_LEN];
        const int nb = sdp_now(&v, i, b, sizeof b);
        TEST_ASSERT_GREATER_THAN(0, nb);
        np_sdp_desc_t d;
        TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(b, (size_t)nb, &d));
        TEST_ASSERT_EQUAL_STRING("eng", d.orig_lang);
        TEST_ASSERT_EQUAL_UINT8(i == 7 ? NP_ROLE_AD : i == 15 ? NP_ROLE_COMMENTARY : NP_ROLE_UNKNOWN, d.role);
        TEST_ASSERT_EQUAL(i == 15, d.sprop_stereo);
        TEST_ASSERT_EQUAL(i == 7, strstr(b, "a=x-role:ad\r\n") != NULL);
    }
}

/* The largest SDP net_mcast writes (multicast.md "The version's role": 876 bytes) fits its buffer of 896 (SDP_CAP);
 * 832 refused it. */
static void test_largest_sdp_fits_the_buffer(void)
{
    mcast_live_stream_t v;
    memset(&v, 0, sizeof v);
    memset(v.name, 'N', sizeof v.name - 1);
    memset(v.program_info, 'I', sizeof v.program_info - 1);
    snprintf(v.lang, sizeof v.lang, "ell");
    v.phone_only = true;
    v.stereo = true;
    v.role = NP_ROLE_COMMENTARY;
    snprintf(v.orig_lang, sizeof v.orig_lang, "eng");
    char title[NP_TITLE_MAX + 1];
    memset(title, 'T', NP_TITLE_MAX);
    title[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1016u, .session_version = 4294967295u, .origin_ip = NP_IPV4(192, 168, 250, 250),
                         .group = NP_IPV4(239, 255, 250, 250), .ttl = 1, .port = 65534, .payload_type = NP_RTP_PT_OPUS,
                         .ptime_ms = 20, .direct_port = 65535, .presentation_ms = NP_PRESENTATION_MAX_MS, .title = title,
                         .report_port = 65535};
    char wifi[NP_VENUE_WIFI_MAX + 1], name[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    memset(wifi, 'w', NP_VENUE_WIFI_MAX);
    wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(name, 'v', NP_VENUE_NAME_MAX);
    name[NP_VENUE_NAME_MAX] = '\0';
    snprintf(url, sizeof url, "http://");
    memset(url + 7, 'u', NP_VENUE_URL_MAX - 7);
    url[NP_VENUE_URL_MAX] = '\0';
    p.venue_wifi = wifi;
    p.venue_name = name;
    p.venue_url = url;
    mcast_live_sdp(&v, &p);
    char out[896];
    const int n = np_sdp_build(&p, out, sizeof out);
    TEST_ASSERT_GREATER_THAN(836, n); /* above the 832 of before */
    TEST_ASSERT_LESS_OR_EQUAL(896, n);
    TEST_ASSERT_LESS_OR_EQUAL(NP_SAP_MAX_LEN, NP_SAP_HEADER_LEN + (int)sizeof NP_SAP_MIME_SDP + n);
}

/* ---- the live step: stereo, role and the original language change only that stream's SDP ---- */

static void test_live_step_and_lines(void)
{
    show_profile_t a = prof16(), b = a;
    b.phone[0].stereo = true;
    b.phone[1].role = SHOW_ROLE_DUB;
    mcast_live_stream_t va, vb;
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        mcast_live_view(&a, i, &va);
        mcast_live_view(&b, i, &vb);
        TEST_ASSERT_EQUAL_UINT(i == 4 || i == 5 ? MCAST_LIVE_SDP : 0u, mcast_live_step(&va, false, &vb));
    }
    char line[MCAST_LIVE_LOG_CAP];
    mcast_live_view(&a, 4, &va);
    mcast_live_view(&b, 4, &vb);
    mcast_live_line(4, &va, &vb, MCAST_LIVE_SDP, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 5: \"Cinema 5\", mono -> stereo", line);
    mcast_live_view(&a, 5, &va);
    mcast_live_view(&b, 5, &vb);
    mcast_live_line(5, &va, &vb, MCAST_LIVE_SDP, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 6: \"Cinema 6\", role unknown -> dub", line);
    show_profile_t c = a;
    snprintf(c.original_lang, sizeof c.original_lang, "ell");
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) { /* the film's original language: every version's SDP */
        mcast_live_view(&a, i, &va);
        mcast_live_view(&c, i, &vb);
        TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, mcast_live_step(&va, false, &vb));
    }
    mcast_live_line(0, &va, &vb, MCAST_LIVE_SDP, line, sizeof line);
    TEST_ASSERT_NOT_NULL(strstr(line, "original language (none) -> ell"));
    /* taken: version + 1 once, then nothing */
    mcast_live_view(&a, 4, &va);
    mcast_live_view(&b, 4, &vb);
    bool paused = false;
    uint32_t version = 7;
    TEST_ASSERT_EQUAL_UINT(MCAST_LIVE_SDP, mcast_live_take(4, &va, &paused, &version, &vb, line, sizeof line));
    TEST_ASSERT_EQUAL_UINT32(8, version);
    TEST_ASSERT_TRUE(va.stereo);
    TEST_ASSERT_EQUAL_UINT(0, mcast_live_take(4, &va, &paused, &version, &vb, line, sizeof line));
    TEST_ASSERT_EQUAL_UINT32(8, version);
}

static void test_start_line_says_stereo_and_role(void)
{
    show_profile_t p = prof16();
    p.phone[0].stereo = true;
    p.phone[0].role = SHOW_ROLE_AD;
    mcast_live_stream_t v;
    mcast_live_view(&p, 4, &v);
    char line[160];
    mcast_live_start_line(4, &v, NP_IPV4(239, 255, 10, 5), 5012, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 5 \"Cinema 5\" phone only (feed ch4) -> 239.255.10.5:5012 stereo role ad", line);
    mcast_live_view(&p, 5, &v);
    mcast_live_start_line(5, &v, NP_IPV4(239, 255, 10, 6), 5014, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("stream 6 \"Cinema 6\" phone only (feed ch5) -> 239.255.10.6:5014", line);
}

/* ---- the card: the cap, the block's layout ---- */

static void test_capped_lowest_first(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x0000, mcast_stereo_capped(0x0b0b, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0003, mcast_stereo_capped(0x0b0b, 2));
    TEST_ASSERT_EQUAL_HEX16(0x010b, mcast_stereo_capped(0x0b0b, 4));
    TEST_ASSERT_EQUAL_HEX16(0x0b0b, mcast_stereo_capped(0x0b0b, 16));
    /* the card: only its streams, within stereo_max; an encoder before S2 (0): none */
    TEST_ASSERT_EQUAL_HEX16(0x0000, mcast_stereo_card(0x00f0, 0xffff, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0030, mcast_stereo_card(0x00f0, 0xffff, 2));
    TEST_ASSERT_EQUAL_HEX16(0x00a0, mcast_stereo_card(0x00f0, 0x00a0, 4));
}

static void test_left_as_audio_hub(void)
{
    TEST_ASSERT_EQUAL_INT(-1, mcast_stereo_left(0x0000, 4));
    TEST_ASSERT_EQUAL_INT(16, mcast_stereo_left(0x0050, 4));
    TEST_ASSERT_EQUAL_INT(18, mcast_stereo_left(0x0050, 6));
    TEST_ASSERT_EQUAL_INT(-1, mcast_stereo_left(0x0050, 5));
    TEST_ASSERT_EQUAL_INT(-1, mcast_stereo_left(0xffff, 16));
    TEST_ASSERT_EQUAL_INT(30, mcast_stereo_left(0xffff, 7)); /* the eighth pair */
    TEST_ASSERT_EQUAL_INT(-1, mcast_stereo_left(0xffff, 8)); /* a ninth stays mono in the tap */
}

static void chan_identity(uint8_t chan[MCAST_STEREO_STREAMS])
{
    for (unsigned i = 0; i < MCAST_STEREO_STREAMS; i++) {
        chan[i] = (uint8_t)i;
    }
}

/* runbook p4-audio-stereo 4.1's example: streams 5 and 7 stereo, 20 channels, 5 = 16/17, 7 = 18/19 */
static void test_block_layout_runbook_example(void)
{
    uint8_t chan[16], out[16], r[16];
    chan_identity(chan);
    const uint16_t bits = mcast_stereo_block(chan, 0x0050, 0x0050, 20, out, r);
    TEST_ASSERT_EQUAL_HEX16(0x0050, bits);
    TEST_ASSERT_EQUAL_UINT8(16, out[4]);
    TEST_ASSERT_EQUAL_UINT8(17, r[4]);
    TEST_ASSERT_EQUAL_UINT8(18, out[6]);
    TEST_ASSERT_EQUAL_UINT8(19, r[6]);
    for (unsigned i = 0; i < 16; i++) {
        if (i != 4 && i != 6) {
            TEST_ASSERT_EQUAL_UINT8(i, out[i]);
            TEST_ASSERT_EQUAL_UINT8(0, r[i]);
        }
    }
}

static void test_block_layout_falls_back_to_mono(void)
{
    uint8_t chan[16], out[16], r[16];
    chan_identity(chan);
    /* nothing wanted: the mono block whatever the tap has */
    TEST_ASSERT_EQUAL_HEX16(0, mcast_stereo_block(chan, 0, 0x0050, 20, out, r));
    TEST_ASSERT_EQUAL_MEMORY(chan, out, 16);
    /* wanted, but the block has no pair for it yet (a new map between films): its mono mix */
    TEST_ASSERT_EQUAL_HEX16(0x0010, mcast_stereo_block(chan, 0x0050, 0x0010, 18, out, r));
    TEST_ASSERT_EQUAL_UINT8(6, out[6]);
    /* the pair beyond the block's channels: mono */
    TEST_ASSERT_EQUAL_HEX16(0x0010, mcast_stereo_block(chan, 0x0050, 0x0050, 18, out, r));
    /* a stream without a channel stays without */
    chan[4] = MCAST_STEREO_NO_CHANNEL;
    TEST_ASSERT_EQUAL_HEX16(0x0040, mcast_stereo_block(chan, 0x0050, 0x0050, 20, out, r));
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_NO_CHANNEL, out[4]);
    TEST_ASSERT_EQUAL_UINT8(18, out[6]); /* feed 6's pair is still the second */
}

/* a broadcast stream reads its board/slot's feed channel: stream 2 on board A slot 0 = feed 0 */
static void test_block_layout_follows_the_feed_channel(void)
{
    uint8_t chan[16], out[16], r[16];
    chan_identity(chan);
    chan[0] = 1; /* stream 1: board A slot 1 */
    chan[1] = 0; /* stream 2: board A slot 0, its version stereo */
    TEST_ASSERT_EQUAL_HEX16(0x0002, mcast_stereo_block(chan, 0x0002, 0x0001, 18, out, r));
    TEST_ASSERT_EQUAL_UINT8(16, out[1]);
    TEST_ASSERT_EQUAL_UINT8(17, r[1]);
    TEST_ASSERT_EQUAL_UINT8(1, out[0]);
}

/* ---- which packets are stereo ---- */

static void test_sent_and_as_mono(void)
{
    uint16_t st, mono;
    /* the plan's stereo streams 2, 5, 6, 9; sent all but 9; the card has 5 and 6 and encodes 5 in stereo; the hub 2 */
    mcast_stereo_sent(0x0132, 0x00ff, 0x00f0, 0x0010, 0x0000, false, &st, &mono);
    TEST_ASSERT_EQUAL_HEX16(0x0010, st);
    TEST_ASSERT_EQUAL_HEX16(0x0022, mono);
    /* the laptop sends 9 and said codec 2; then the same laptop with codec 1 */
    mcast_stereo_sent(0x0132, 0x01ff, 0x00f0, 0x0010, 0x0100, true, &st, &mono);
    TEST_ASSERT_EQUAL_HEX16(0x0110, st);
    TEST_ASSERT_EQUAL_HEX16(0x0022, mono);
    mcast_stereo_sent(0x0132, 0x01ff, 0x00f0, 0x0010, 0x0100, false, &st, &mono);
    TEST_ASSERT_EQUAL_HEX16(0x0010, st);
    TEST_ASSERT_EQUAL_HEX16(0x0122, mono);
    /* no stereo in the plan: nothing (the status of before) */
    mcast_stereo_sent(0, 0xffff, 0xffff, 0xffff, 0, true, &st, &mono);
    TEST_ASSERT_EQUAL_HEX16(0, st);
    TEST_ASSERT_EQUAL_HEX16(0, mono);
    /* np_encsrc_rule says the same for the sources it gives */
    np_encsrc_in_t in;
    memset(&in, 0, sizeof in);
    in.moment = NP_ENCSRC_PLAN;
    in.sent = 0x00ff;
    in.hub_feeds = 0x00ff;
    in.enc_feeds = 0x00f0;
    in.encoder = true;
    in.stereo = 0x0032;
    in.enc_stereo = 0x0010;
    np_encsrc_t r;
    TEST_ASSERT_EQUAL_INT(0, np_encsrc_rule(&in, &r));
    mcast_stereo_sent(in.stereo, in.sent, r.encoder, in.enc_stereo, r.laptop, false, &st, &mono);
    TEST_ASSERT_EQUAL_HEX16(r.stereo_sent, st);
    TEST_ASSERT_EQUAL_HEX16(r.as_mono & in.sent, mono);
}

static void test_channels_per_stream(void)
{
    uint8_t ch[16];
    mcast_stereo_channels(0x0013, 0x0010, ch);
    TEST_ASSERT_EQUAL_UINT8(1, ch[0]);
    TEST_ASSERT_EQUAL_UINT8(1, ch[1]);
    TEST_ASSERT_EQUAL_UINT8(0, ch[2]);
    TEST_ASSERT_EQUAL_UINT8(2, ch[4]);
    TEST_ASSERT_EQUAL_UINT8(0, ch[15]);
}

/* ---- the encoder's room and why a stream is sent mono ---- */

static void test_card_told_only_on_the_stereo_tap(void)
{
    TEST_ASSERT_EQUAL_UINT8(90, mcast_stereo_card_told(true, true, 90));
    TEST_ASSERT_EQUAL_UINT8(0, mcast_stereo_card_told(true, false, 90));  /* not adopted */
    TEST_ASSERT_EQUAL_UINT8(0, mcast_stereo_card_told(false, true, 90));  /* the wide tap: every stream mono */
    TEST_ASSERT_EQUAL_UINT8(0, mcast_stereo_card_told(false, false, 90));
}

static void test_mono_reasons(void)
{
    uint8_t r[16];
    /* the plan's 16 streams, all stereo, all on the card: told 0 with a room = full, not "without stereo" */
    mcast_stereo_why_t w = {.as_mono = 0xffff, .card = 0xffff, .stereo_max = 0, .room_x10 = 90};
    mcast_stereo_mono_reasons(&w, r);
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_CARD_FULL, r[i]);
    }
    /* the same without a room: an encoder without stereo (or the stereo tap refused) */
    w.room_x10 = 0;
    mcast_stereo_mono_reasons(&w, r);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_CARD_NO_STEREO, r[0]);
    /* a fixed stereo_max (no room), over it */
    w.stereo_max = 2;
    mcast_stereo_mono_reasons(&w, r);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_CARD_FULL, r[0]);

    /* one of each: s1 stereo; s2 hub; s3 laptop codec 1; s4 hub_enc over the room; s5 no right channel; s6 asked, no
     * pair; s7 over the told cap; s8 not announced stereo */
    mcast_stereo_why_t m = {.as_mono = 0x007e, .card = 0x00f9, .laptop = 0x0004, .asked = 0x0039, .mono_cap = 0x0008,
                            .mono_room = 0x0010, .stereo_max = 4, .room_x10 = 90};
    mcast_stereo_mono_reasons(&m, r);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_NONE, r[0]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_HUB_ENCODER, r[1]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_LAPTOP, r[2]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_CARD_FULL, r[3]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_NO_LINK_CHANNEL, r[4]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_NO_PAIR, r[5]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_CARD_FULL, r[6]);
    TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_NONE, r[7]);

    /* a mono plan: no reasons, whatever the link says */
    mcast_stereo_why_t none = {.card = 0xffff, .mono_cap = 0xffff, .mono_room = 0xffff};
    memset(r, 0x55, sizeof r);
    mcast_stereo_mono_reasons(&none, r);
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_UINT8(MCAST_STEREO_MONO_NONE, r[i]);
    }
}

/* The contract's shape: the additions after the fields of before, the reasons as the pure module's. */
static void test_room_contract_at_the_ends(void)
{
#ifndef NET_MCAST_STEREO_ROOM
    TEST_FAIL_MESSAGE("NET_MCAST_STEREO_ROOM");
#endif
    TEST_ASSERT_TRUE(offsetof(net_mcast_enc_link_t, stereo_room_x10) > offsetof(net_mcast_enc_link_t, enc_stereo));
    TEST_ASSERT_TRUE(offsetof(net_mcast_enc_link_t, enc_mono_cap) > offsetof(net_mcast_enc_link_t, stereo_room_x10));
    TEST_ASSERT_TRUE(offsetof(net_mcast_enc_link_t, enc_mono_room) > offsetof(net_mcast_enc_link_t, enc_mono_cap));
    TEST_ASSERT_TRUE(offsetof(net_mcast_stats_t, encoder_stereo_room_x10) > offsetof(net_mcast_stats_t, stereo_cost_x10));
    TEST_ASSERT_TRUE(offsetof(net_mcast_stats_t, mono_reason_all) > offsetof(net_mcast_stats_t, encoder_stereo_room_x10));
    TEST_ASSERT_EQUAL_size_t(16, sizeof ((net_mcast_stats_t *)0)->mono_reason_all);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_NONE, MCAST_STEREO_MONO_NONE);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_HUB_ENCODER, MCAST_STEREO_MONO_HUB_ENCODER);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_LAPTOP, MCAST_STEREO_MONO_LAPTOP);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_CARD_NO_STEREO, MCAST_STEREO_MONO_CARD_NO_STEREO);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_CARD_FULL, MCAST_STEREO_MONO_CARD_FULL);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_NO_LINK_CHANNEL, MCAST_STEREO_MONO_NO_LINK_CHANNEL);
    TEST_ASSERT_EQUAL_UINT(NET_MCAST_MONO_NO_PAIR, MCAST_STEREO_MONO_NO_PAIR);
}

/* ---- the laptop's codec 2 ---- */

static void test_laptop_codecs(void)
{
    TEST_ASSERT_TRUE(mcast_stereo_hello_ok(NP_LAPTOP_CODEC_OPUS, false));
    TEST_ASSERT_FALSE(mcast_stereo_hello_ok(NP_LAPTOP_CODEC_OPUS_STEREO, false)); /* bad_codec: every stream mono */
    TEST_ASSERT_TRUE(mcast_stereo_hello_ok(NP_LAPTOP_CODEC_OPUS_STEREO, true));
    TEST_ASSERT_FALSE(mcast_stereo_hello_ok(3, true));
    TEST_ASSERT_FALSE(mcast_stereo_hello_ok(0, true));
    TEST_ASSERT_TRUE(mcast_stereo_laptop_frame_ok(NP_LAPTOP_CODEC_OPUS, false, true));
    TEST_ASSERT_TRUE(mcast_stereo_laptop_frame_ok(NP_LAPTOP_CODEC_OPUS, true, true)); /* plays mono */
    TEST_ASSERT_TRUE(mcast_stereo_laptop_frame_ok(NP_LAPTOP_CODEC_OPUS_STEREO, true, true));
    TEST_ASSERT_FALSE(mcast_stereo_laptop_frame_ok(NP_LAPTOP_CODEC_OPUS_STEREO, false, true)); /* a mono stream */
    TEST_ASSERT_FALSE(mcast_stereo_laptop_frame_ok(NP_LAPTOP_CODEC_OPUS_STEREO, true, false)); /* a mono build */
}

/* ---- the card's stereo frames ---- */

static void test_card_stereo_frames(void)
{
    uint8_t mono[320], st[320], two[321];
    memset(mono, 0x55, sizeof mono);
    memset(st, 0x55, sizeof st);
    memset(two, 0x55, sizeof two);
    mono[0] = NP_OPUS_TOC_SILENCE_MONO;
    st[0] = NP_OPUS_TOC_SILENCE_STEREO;
    two[0] = NP_OPUS_TOC_SILENCE_STEREO | 1u; /* two frames (code 1): never */
    TEST_ASSERT_TRUE(mcast_enc_frame_ok_ch(5, mono, sizeof mono, 960, false));
    TEST_ASSERT_TRUE(mcast_enc_frame_ok_ch(5, mono, sizeof mono, 960, true)); /* a stereo stream may be mono */
    TEST_ASSERT_FALSE(mcast_enc_frame_ok_ch(5, st, sizeof st, 960, false));   /* a mono stream: dropped */
    TEST_ASSERT_FALSE(mcast_enc_frame_ok(5, st, sizeof st, 960));            /* (the check of before) */
    TEST_ASSERT_TRUE(mcast_enc_frame_ok_ch(5, st, sizeof st, 960, true));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok_ch(5, two, sizeof two, 960, true));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok_ch(5, st, sizeof st, 961, true));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok_ch(17, st, sizeof st, 960, true));
    TEST_ASSERT_FALSE(mcast_enc_frame_ok_ch(5, st, MCAST_ENC_PAYLOAD_MAX + 1u, 960, true));
    TEST_ASSERT_TRUE(np_opus_silence_ok(st, sizeof st, 128, 2)); /* the vector's shape */
}

/* ---- K and the log line ---- */

static void test_cost_and_line(void)
{
    TEST_ASSERT_EQUAL_UINT8(17, mcast_stereo_cost_x10(17, 20));
    TEST_ASSERT_EQUAL_UINT8(25, mcast_stereo_cost_x10(0, 25));
    TEST_ASSERT_EQUAL_UINT8(25, mcast_stereo_cost_x10(41, 25));
    TEST_ASSERT_EQUAL_UINT8(NP_STEREO_COST_X10_DEFAULT, mcast_stereo_cost_x10(0, 0));
    TEST_ASSERT_EQUAL_UINT8(NP_STEREO_COST_X10_DEFAULT, mcast_stereo_cost_x10(9, 99));
    char line[192];
    mcast_stereo_line(0x0050, 0x0010, 3, 20, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s5 s7 (sent stereo s5; mono s7), card room 3, K 2.0", line);
    mcast_stereo_line(0x0050, 0x0050, 0, 17, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("s5 s7 (sent stereo s5 s7; mono -), card room 0, K 1.7", line);
    mcast_stereo_line(0, 0, 3, 20, line, sizeof line);
    TEST_ASSERT_EQUAL_STRING("", line);
    mcast_stereo_line(0xffff, 0, 8, 40, line, 12); /* cut, terminated */
    TEST_ASSERT_EQUAL_size_t(11, strlen(line));
}

void run_mcast_stereo_tests(void)
{
    RUN_TEST(test_mono_profiles_give_the_sdps_of_before);
    RUN_TEST(test_stereo_version_changes_one_byte);
    RUN_TEST(test_role_and_original_language_lines);
    RUN_TEST(test_largest_sdp_fits_the_buffer);
    RUN_TEST(test_live_step_and_lines);
    RUN_TEST(test_start_line_says_stereo_and_role);
    RUN_TEST(test_capped_lowest_first);
    RUN_TEST(test_left_as_audio_hub);
    RUN_TEST(test_block_layout_runbook_example);
    RUN_TEST(test_block_layout_falls_back_to_mono);
    RUN_TEST(test_block_layout_follows_the_feed_channel);
    RUN_TEST(test_sent_and_as_mono);
    RUN_TEST(test_channels_per_stream);
    RUN_TEST(test_card_told_only_on_the_stereo_tap);
    RUN_TEST(test_mono_reasons);
    RUN_TEST(test_room_contract_at_the_ends);
    RUN_TEST(test_laptop_codecs);
    RUN_TEST(test_card_stereo_frames);
    RUN_TEST(test_cost_and_line);
}
