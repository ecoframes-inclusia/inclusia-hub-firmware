/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Direct copies to each phone (ADR-0014, docs/multicast.md "Direct copies to each phone"): messages, SipHash
 * and the cookie, the source check, Opus frame combining, and the hub's table with hundreds of phones.
 */
#include "net_proto.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- messages ---------------- */

static void test_direct_build_parse_roundtrip(void)
{
    uint8_t buf[64];
    np_direct_msg_t m = {.type = NP_DIRECT_REQUEST, .tag = 0x1234, .group = NP_IPV4(239, 255, 10, 2), .port = 5006,
                         .frames = 3, .cookie = 0x0102030405060708ull};
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_PHONE_LEN, np_direct_build(&m, buf, sizeof buf));
    static const uint8_t want[24] = {0x41, 0x43, 0x44, 1, 1, 0, 0x12, 0x34, 239, 255, 10, 2,
                                     0x13, 0x8e, 3,    0, 1, 2, 3,    4,    5,   6,   7,  8};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
    for (int i = 24; i < NP_DIRECT_PHONE_LEN; i++) {
        TEST_ASSERT_EQUAL_HEX8(0, buf[i]);
    }
    np_direct_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, NP_DIRECT_PHONE_LEN, &r));
    TEST_ASSERT_EQUAL_UINT8(1, r.version);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REQUEST, r.type);
    TEST_ASSERT_EQUAL_UINT16(0x1234, r.tag);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 2), r.group);
    TEST_ASSERT_EQUAL_UINT16(5006, r.port);
    TEST_ASSERT_EQUAL_UINT8(3, r.frames);
    TEST_ASSERT_TRUE(r.cookie == 0x0102030405060708ull);

    np_direct_msg_t a = {.type = NP_DIRECT_ACCEPTED, .tag = 7, .group = NP_IPV4(239, 255, 10, 1), .port = 5004,
                         .frames = 1, .cookie = 42, .ssrc = 0xDEADBEEF, .renew_ms = 2000, .expiry_ms = 8000};
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_HUB_LEN, np_direct_build(&a, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, NP_DIRECT_HUB_LEN, &r));
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, r.ssrc);
    TEST_ASSERT_EQUAL_UINT16(2000, r.renew_ms);
    TEST_ASSERT_EQUAL_UINT16(8000, r.expiry_ms);
    TEST_ASSERT_EQUAL_UINT16(0, r.retry_ms);
    TEST_ASSERT_TRUE(r.cookie == 42);
}

static void test_direct_parse_errors(void)
{
    uint8_t buf[64];
    np_direct_msg_t m = {.type = NP_DIRECT_RENEW}, r;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_build(&(np_direct_msg_t){.type = 4}, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_build(&(np_direct_msg_t){.type = 0}, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_direct_build(&m, buf, NP_DIRECT_PHONE_LEN - 1));
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_PHONE_LEN, np_direct_build(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(buf, NP_DIRECT_PHONE_LEN - 1, &r)); /* padding missing */
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, sizeof buf, &r));                           /* extra bytes: fine */
    buf[3] = 2;
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, NP_DIRECT_PHONE_LEN, &r));
    TEST_ASSERT_EQUAL_UINT8(2, r.version);
    buf[0] = 'X';
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(buf, NP_DIRECT_PHONE_LEN, &r));
    TEST_ASSERT_EQUAL_UINT8(0, r.type); /* zeroed */
    buf[0] = 0x41;
    buf[4] = 20;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(buf, NP_DIRECT_PHONE_LEN, &r));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(buf, 4, &r));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(NULL, 48, &r));
    /* An RTP packet (V=2 -> first byte 0x80..0xBF) is never a direct message, and the reverse. */
    np_rtp_header_t h;
    size_t off;
    np_direct_build(&m, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_rtp_parse(buf, NP_DIRECT_PHONE_LEN, &h, &off));
    TEST_ASSERT_EQUAL_STRING("stopped", np_direct_type_name(NP_DIRECT_STOPPED));
    TEST_ASSERT_EQUAL_STRING("report", np_direct_type_name(NP_DIRECT_REPORT)); /* (2026-10-18) NULL before */
    TEST_ASSERT_NULL(np_direct_type_name(5));
    TEST_ASSERT_EQUAL_STRING("replaced", np_direct_code_name(NP_DIRECT_REPLACED));
    TEST_ASSERT_EQUAL_STRING("version", np_direct_code_name(NP_DIRECT_BAD_VERSION));
    TEST_ASSERT_NULL(np_direct_code_name(9));
}

/* ---------------- SipHash, cookie, source ---------------- */

static const uint8_t key16[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static void test_siphash_reference(void)
{
    uint8_t m[64];
    for (int i = 0; i < 64; i++) {
        m[i] = (uint8_t)i;
    }
    /* The SipHash paper (Appendix A) and the reference vectors.h: key 00..0f, message 00..(n-1). */
    TEST_ASSERT_TRUE(np_siphash24(key16, m, 0) == 0x726fdb47dd0e0e31ull);
    TEST_ASSERT_TRUE(np_siphash24(key16, m, 1) == 0x74f839c593dc67fdull);
    TEST_ASSERT_TRUE(np_siphash24(key16, m, 15) == 0xa129ca6149be45e5ull);
    TEST_ASSERT_TRUE(np_siphash24(key16, m, 63) == 0x958a324ceb064572ull);
}

static void test_direct_cookie(void)
{
    uint64_t c = np_direct_cookie(key16, NP_IPV4(192, 168, 1, 50), 5006, 7);
    TEST_ASSERT_TRUE(c != 0);
    TEST_ASSERT_TRUE(c == np_direct_cookie(key16, NP_IPV4(192, 168, 1, 50), 5006, 7));
    TEST_ASSERT_TRUE(c != np_direct_cookie(key16, NP_IPV4(192, 168, 1, 51), 5006, 7));
    TEST_ASSERT_TRUE(c != np_direct_cookie(key16, NP_IPV4(192, 168, 1, 50), 5008, 7));
    TEST_ASSERT_TRUE(c != np_direct_cookie(key16, NP_IPV4(192, 168, 1, 50), 5006, 8));
    uint8_t k2[16] = {1};
    TEST_ASSERT_TRUE(c != np_direct_cookie(k2, NP_IPV4(192, 168, 1, 50), 5006, 7));
}

static void test_direct_source_ok(void)
{
    const uint32_t hub = NP_IPV4(192, 168, 1, 10), mask = NP_IPV4(255, 255, 255, 0);
    TEST_ASSERT_TRUE(np_direct_source_ok(NP_IPV4(192, 168, 1, 50), 5006, hub, mask));
    TEST_ASSERT_TRUE(np_direct_source_ok(NP_IPV4(192, 168, 1, 1), 40000, hub, mask));
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(192, 168, 2, 50), 5006, hub, mask));  /* another subnet */
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(192, 168, 1, 0), 5006, hub, mask));   /* network address */
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(192, 168, 1, 255), 5006, hub, mask)); /* broadcast */
    TEST_ASSERT_FALSE(np_direct_source_ok(hub, 5006, hub, mask));
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(192, 168, 1, 50), 0, hub, mask));
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(127, 0, 0, 1), 5006, NP_IPV4(127, 0, 0, 2), NP_IPV4(255, 0, 0, 0)));
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(239, 255, 10, 1), 5006, hub, 0));
    TEST_ASSERT_FALSE(np_direct_source_ok(NP_IPV4(192, 168, 1, 50), 5006, hub, 0)); /* no address yet */
    TEST_ASSERT_FALSE(np_direct_source_ok(0, 5006, hub, mask));
    TEST_ASSERT_FALSE(np_direct_source_ok(0xFFFFFFFFu, 5006, hub, mask));
    TEST_ASSERT_TRUE(np_direct_source_ok(NP_IPV4(10, 0, 3, 7), 5004, NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 0, 0)));
    /* /31: both addresses are hosts */
    TEST_ASSERT_TRUE(np_direct_source_ok(NP_IPV4(10, 0, 0, 0), 5004, NP_IPV4(10, 0, 0, 1), 0xFFFFFFFEu));
}

/* ---------------- Opus ---------------- */

static void test_opus_combine(void)
{
    /* CELT FB 20 ms mono (config 31 -> TOC 0xF8), code 0 */
    uint8_t a[5] = {0xF8, 1, 2, 3, 4}, b[5] = {0xF8, 5, 6, 7, 8}, c[3] = {0xF8, 9, 10};
    uint8_t out[1400];
    const uint8_t *f[3] = {a, b, c};
    uint16_t l[3] = {5, 5, 5};
    TEST_ASSERT_EQUAL_INT(5, np_opus_combine(f, l, 1, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(a, out, 5);
    static const uint8_t two[] = {0xF9, 1, 2, 3, 4, 5, 6, 7, 8};
    TEST_ASSERT_EQUAL_INT(sizeof two, np_opus_combine(f, l, 2, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(two, out, sizeof two);
    const uint8_t *f3[3] = {a, b, a};
    static const uint8_t three_cbr[] = {0xFB, 0x03, 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4};
    TEST_ASSERT_EQUAL_INT(sizeof three_cbr, np_opus_combine(f3, l, 3, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(three_cbr, out, sizeof three_cbr);
    uint16_t lv[3] = {5, 5, 3};
    static const uint8_t three_vbr[] = {0xFB, 0x83, 4, 4, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    TEST_ASSERT_EQUAL_INT(sizeof three_vbr, np_opus_combine(f, lv, 3, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(three_vbr, out, sizeof three_vbr);
    /* two frames of different size: code 3 VBR with one length */
    uint16_t l2[2] = {5, 3};
    const uint8_t *fac[2] = {a, c};
    static const uint8_t two_vbr[] = {0xFB, 0x82, 4, 1, 2, 3, 4, 9, 10};
    TEST_ASSERT_EQUAL_INT(sizeof two_vbr, np_opus_combine(fac, l2, 2, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(two_vbr, out, sizeof two_vbr);
    /* a long first frame: two-byte length 300 -> 252 + 0, (300 - 252) / 4 = 12 */
    static uint8_t big[301];
    big[0] = 0xF8;
    const uint8_t *fb[2] = {big, c};
    uint16_t lb[2] = {301, 3};
    TEST_ASSERT_EQUAL_INT(2 + 2 + 300 + 2, np_opus_combine(fb, lb, 2, out, sizeof out));
    TEST_ASSERT_EQUAL_HEX8(0xFB, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x82, out[1]);
    TEST_ASSERT_EQUAL_HEX8(252, out[2]);
    TEST_ASSERT_EQUAL_HEX8(12, out[3]);
    /* refused: another configuration, stereo bit, a code other than 0, too long in all, no space */
    uint8_t other[3] = {0xF0, 1, 2}, stereo[3] = {0xFC, 1, 2}, code1[3] = {0xF9, 1, 2};
    const uint8_t *fo[2] = {a, other}, *fs[2] = {a, stereo}, *fc[2] = {code1, code1};
    uint16_t l23[2] = {5, 3}, l33[2] = {3, 3};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(fo, l23, 2, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(fs, l23, 2, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(fc, l33, 2, out, sizeof out));
    uint8_t silk60[3] = {(uint8_t)(3u << 3), 1, 2}; /* SILK NB 60 ms: 3 x 60 = 180 ms > 120 */
    const uint8_t *fl[3] = {silk60, silk60, silk60};
    uint16_t l3[3] = {3, 3, 3};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(fl, l3, 3, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(4 + 1, np_opus_combine(fl, l3, 2, out, sizeof out)); /* 120 ms: allowed */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(f, l, 4, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_opus_combine(f, l, 0, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_opus_combine(f, l, 2, out, 8));
}

/* ---------------- the hub ---------------- */

#define HUB_IP   NP_IPV4(10, 0, 0, 1)
#define HUB_MASK NP_IPV4(255, 255, 0, 0)
#define PHONE(n) NP_IPV4(10, 0, (n) / 250 + 1, (n) % 250 + 1)

typedef struct {
    uint32_t ip;
    uint16_t port;
    np_direct_msg_t m;
} sent_t;

static sent_t s_sent[1024];
static size_t s_n_sent;

static void capture(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    (void)ctx;
    TEST_ASSERT_EQUAL_size_t(NP_DIRECT_HUB_LEN, len);
    sent_t *s = &s_sent[s_n_sent % (sizeof s_sent / sizeof s_sent[0])];
    s->ip = ip;
    s->port = port;
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(msg, len, &s->m));
    s_n_sent++;
}

/* The i-th message the hub sent (the last 1024 are kept). */
static const sent_t *sent_at(size_t i)
{
    return &s_sent[i % (sizeof s_sent / sizeof s_sent[0])];
}

static void hub_setup(np_direct_hub_t *h, np_direct_sub_t *subs, uint16_t cap)
{
    np_direct_hub_init(h, subs, cap, key16, capture, NULL);
    np_direct_hub_set_net(h, HUB_IP, HUB_MASK);
    np_direct_stream_t st[NP_DEFAULT_STREAM_COUNT];
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        st[i] = (np_direct_stream_t){.group = np_default_streams[i].group, .port = np_default_streams[i].port,
                                     .ssrc = {0x1000u + (uint32_t)i, 0x2000u + (uint32_t)i, 0x3000u + (uint32_t)i}};
    }
    np_direct_hub_set_streams(h, st, NP_DEFAULT_STREAM_COUNT);
    s_n_sent = 0;
}

/* Send one phone message; returns the one answer (or NULL when none). */
static const np_direct_msg_t *phone(np_direct_hub_t *h, uint32_t ip, uint16_t port, uint8_t type, int stream,
                                    uint64_t cookie, uint32_t now)
{
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = type, .tag = (uint16_t)(now | 1u), .group = np_default_streams[stream].group,
                         .port = np_default_streams[stream].port, .frames = 1, .cookie = cookie};
    np_direct_build(&m, buf, sizeof buf);
    size_t before = s_n_sent;
    np_direct_hub_rx(h, buf, sizeof buf, ip, port, now);
    if (s_n_sent == before) {
        return NULL;
    }
    const sent_t *s = sent_at(s_n_sent - 1);
    TEST_ASSERT_EQUAL_HEX32(ip, s->ip);
    TEST_ASSERT_EQUAL_UINT16(port, s->port);
    TEST_ASSERT_EQUAL_UINT16(m.tag, s->m.tag);
    return &s->m;
}

/* REQUEST, COOKIE, REQUEST with the cookie, ACCEPTED: returns the cookie. */
static uint64_t join(np_direct_hub_t *h, uint32_t ip, uint16_t port, int stream, uint32_t now)
{
    const np_direct_msg_t *a = phone(h, ip, port, NP_DIRECT_REQUEST, stream, 0, now);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_COOKIE, a->type);
    uint64_t c = a->cookie;
    a = phone(h, ip, port, NP_DIRECT_REQUEST, stream, c, now + 5);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, a->type);
    return c;
}

static void test_hub_handshake_renew_switch_stop(void)
{
    static np_direct_sub_t subs[8];
    np_direct_hub_t h;
    hub_setup(&h, subs, 8);
    const uint32_t p = PHONE(0);
    const np_direct_msg_t *a = phone(&h, p, 5006, NP_DIRECT_REQUEST, 1, 0, 1000);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_COOKIE, a->type);
    TEST_ASSERT_TRUE(a->cookie == np_direct_cookie(key16, p, 5006, 1000 / NP_DIRECT_EPOCH_MS));
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    uint64_t c = a->cookie;
    TEST_ASSERT_NULL(phone(&h, p, 5006, NP_DIRECT_STOP, 1, c + 1, 1001)); /* STOP, wrong cookie: nothing */
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.bad_cookie);
    a = phone(&h, p, 5006, NP_DIRECT_REQUEST, 1, c, 1010);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, a->type);
    TEST_ASSERT_EQUAL_UINT8(1, a->frames);
    TEST_ASSERT_EQUAL_HEX32(0x1001, a->ssrc);
    TEST_ASSERT_EQUAL_UINT16(NP_DIRECT_RENEW_MS, a->renew_ms);
    TEST_ASSERT_EQUAL_UINT16(NP_DIRECT_EXPIRY_MS, a->expiry_ms);
    TEST_ASSERT_TRUE(a->cookie == c);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.per_stream[1]);
    /* renewals for a whole film: the stored cookie stays valid long after its epoch */
    for (uint32_t t = 3000; t < 3000 + 2 * 3600 * 1000; t += 2000) {
        a = phone(&h, p, 5006, NP_DIRECT_RENEW, 1, c, t);
        TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, a->type);
        np_direct_hub_tick(&h, t + 500);
    }
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.expired);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.rate_limited);
    uint32_t t = 3000 + 2 * 3600 * 1000;
    /* language switch from the same socket, 60 ms packets asked: the hub allows 1 until frames_max changes */
    a = phone(&h, p, 5006, NP_DIRECT_REQUEST, 3, c, t);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, a->type);
    TEST_ASSERT_EQUAL_UINT16(5010, a->port);
    TEST_ASSERT_EQUAL_HEX32(0x1003, a->ssrc);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.per_stream[1]);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.per_stream[3]);
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.switched);
    h.frames_max = 3;
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = NP_DIRECT_RENEW, .tag = 9, .group = np_default_streams[3].group, .port = 5010,
                         .frames = 9, .cookie = c};
    np_direct_build(&m, buf, sizeof buf);
    np_direct_hub_rx(&h, buf, sizeof buf, p, 5006, t + 2000);
    TEST_ASSERT_EQUAL_UINT8(3, sent_at(s_n_sent - 1)->m.frames); /* 9 read as 3 */
    TEST_ASSERT_EQUAL_HEX32(0x3003, sent_at(s_n_sent - 1)->m.ssrc);
    TEST_ASSERT_EQUAL_UINT8(3, subs[0].frames);
    a = phone(&h, p, 5006, NP_DIRECT_STOP, 3, c, t + 3000);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_STOPPED, a->type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ON_REQUEST, a->code);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.per_stream[3]);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.peak);
}

static void test_hub_refusals(void)
{
    static np_direct_sub_t subs[2];
    np_direct_hub_t h;
    hub_setup(&h, subs, 2);
    const np_direct_msg_t *a = phone(&h, NP_IPV4(192, 168, 1, 5), 5004, NP_DIRECT_REQUEST, 0, 0, 100);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REFUSED, a->type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_NOT_LOCAL, a->code);
    /* an unknown stream, even with a cookie */
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = NP_DIRECT_REQUEST, .tag = 3, .group = NP_IPV4(239, 255, 10, 9), .port = 5020};
    np_direct_build(&m, buf, sizeof buf);
    np_direct_hub_rx(&h, buf, sizeof buf, PHONE(1), 5020, 200);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_UNKNOWN_STREAM, sent_at(s_n_sent - 1)->m.code);
    /* version 2 */
    buf[3] = 2;
    np_direct_hub_rx(&h, buf, sizeof buf, PHONE(1), 5020, 300);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REFUSED, sent_at(s_n_sent - 1)->m.type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_BAD_VERSION, sent_at(s_n_sent - 1)->m.code);
    TEST_ASSERT_EQUAL_UINT8(1, sent_at(s_n_sent - 1)->m.version);
    /* malformed: short, a hub message, garbage: no answer */
    size_t n = s_n_sent;
    np_direct_hub_rx(&h, buf, 40, PHONE(1), 5020, 400);
    np_direct_msg_t hub_msg = {.type = NP_DIRECT_ACCEPTED};
    np_direct_build(&hub_msg, buf, sizeof buf);
    np_direct_hub_rx(&h, buf, sizeof buf, PHONE(1), 5020, 500);
    TEST_ASSERT_EQUAL_size_t(n, s_n_sent);
    TEST_ASSERT_EQUAL_UINT32(2, h.cnt.malformed);
    /* full: two copies, the third phone is refused with retry_ms */
    join(&h, PHONE(2), 5004, 0, 1000);
    join(&h, PHONE(3), 5004, 0, 1100);
    a = phone(&h, PHONE(4), 5004, NP_DIRECT_REQUEST, 0, 0, 1200);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_COOKIE, a->type);
    a = phone(&h, PHONE(4), 5004, NP_DIRECT_REQUEST, 0, a->cookie, 1210);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REFUSED, a->type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_FULL, a->code);
    TEST_ASSERT_EQUAL_UINT16(NP_DIRECT_RETRY_FULL_MS, a->retry_ms);
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.refused_full);
    /* the cookie is valid in its epoch and the next one only */
    a = phone(&h, PHONE(5), 5004, NP_DIRECT_REQUEST, 0, 0, 2000);
    uint64_t old = a->cookie;
    a = phone(&h, PHONE(5), 5004, NP_DIRECT_REQUEST, 0, old, 2000 + 2 * NP_DIRECT_EPOCH_MS);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_COOKIE, a->type);
    TEST_ASSERT_TRUE(a->cookie != old);
    /* off: every copy stops, every message is refused */
    n = s_n_sent;
    np_direct_hub_set_on(&h, false);
    TEST_ASSERT_EQUAL_size_t(n + 2, s_n_sent);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_STOPPED, sent_at(n)->m.type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_OFF, sent_at(n)->m.code);
    TEST_ASSERT_EQUAL_UINT16(0, sent_at(n)->m.tag);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT32(2, h.cnt.turned_off);
    a = phone(&h, PHONE(2), 5004, NP_DIRECT_RENEW, 0, 0, 40000);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_OFF, a->code);
}

static void test_hub_replace_expire_streams(void)
{
    static np_direct_sub_t subs[4];
    np_direct_hub_t h;
    hub_setup(&h, subs, 4);
    uint64_t c = join(&h, PHONE(7), 5004, 0, 1000);
    /* the same phone from another socket: the old copy is replaced */
    join(&h, PHONE(7), 5006, 1, 2000);
    const sent_t *r = sent_at(s_n_sent - 2); /* STOPPED replaced to the old port, then ACCEPTED */
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_STOPPED, r->m.type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REPLACED, r->m.code);
    TEST_ASSERT_EQUAL_UINT16(5004, r->port);
    TEST_ASSERT_TRUE(r->m.cookie == c);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.replaced);
    /* expiry: 8 s after the last request */
    np_direct_hub_tick(&h, 2005 + NP_DIRECT_EXPIRY_MS - 1);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.copies);
    np_direct_hub_tick(&h, 2005 + NP_DIRECT_EXPIRY_MS);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_EXPIRED, sent_at(s_n_sent - 1)->m.code);
    TEST_ASSERT_EQUAL_UINT16(5006, sent_at(s_n_sent - 1)->port);
    /* after an expiry a RENEW with the stored cookie (still in its epoch window) starts a new copy */
    const np_direct_msg_t *a = phone(&h, PHONE(8), 5008, NP_DIRECT_REQUEST, 2, 0, 20000);
    uint64_t c8 = a->cookie;
    phone(&h, PHONE(8), 5008, NP_DIRECT_REQUEST, 2, c8, 20001);
    np_direct_hub_tick(&h, 20001 + NP_DIRECT_EXPIRY_MS);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    a = phone(&h, PHONE(8), 5008, NP_DIRECT_RENEW, 2, c8, 29000);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, a->type);
    /* the stream list changes: EL and KIDS gone, AD moves to index 0 */
    join(&h, PHONE(9), 5006, 1, 29100);
    np_direct_stream_t only_ad = {.group = np_default_streams[2].group, .port = 5008, .ssrc = {0xAD}};
    size_t n = s_n_sent;
    np_direct_hub_set_streams(&h, &only_ad, 1);
    TEST_ASSERT_EQUAL_size_t(n + 1, s_n_sent);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_UNKNOWN_STREAM, sent_at(n)->m.code);
    TEST_ASSERT_EQUAL_UINT16(5006, sent_at(n)->m.port);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT16(1, h.cnt.per_stream[0]);
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.stream_gone);
    a = phone(&h, PHONE(8), 5008, NP_DIRECT_RENEW, 2, c8, 30000);
    TEST_ASSERT_EQUAL_HEX32(0xAD, a->ssrc);
}

static void test_hub_rate_limits(void)
{
    static np_direct_sub_t subs[4];
    np_direct_hub_t h;
    hub_setup(&h, subs, 4);
    /* one address: a burst of 10, then 5 per second */
    unsigned answered = 0;
    for (int i = 0; i < 100; i++) {
        answered += phone(&h, PHONE(1), 5004, NP_DIRECT_REQUEST, 0, 0, 1000) != NULL;
    }
    TEST_ASSERT_EQUAL_UINT(NP_DIRECT_BURST_SOURCE, answered);
    TEST_ASSERT_EQUAL_UINT32(100 - NP_DIRECT_BURST_SOURCE, h.cnt.rate_limited);
    answered = 0;
    for (uint32_t t = 1000; t < 11000; t += 10) { /* 100 messages/s for 10 s */
        answered += phone(&h, PHONE(1), 5004, NP_DIRECT_REQUEST, 0, 0, t) != NULL;
    }
    TEST_ASSERT_UINT_WITHIN(1, 10 * NP_DIRECT_RATE_SOURCE, answered);
    /* the flood did not use up the other phones' rate */
    TEST_ASSERT_NOT_NULL(phone(&h, PHONE(2), 5004, NP_DIRECT_REQUEST, 0, 0, 11000));
    /* all phones: 2000 addresses at once, bursts of 500 */
    answered = 0;
    for (unsigned i = 0; i < 2000; i++) {
        answered += phone(&h, NP_IPV4(10, 0, 100 + i / 200, i % 200 + 1), 5004, NP_DIRECT_REQUEST, 0, 0, 20000) != NULL;
    }
    TEST_ASSERT_EQUAL_UINT(NP_DIRECT_BURST_ALL, answered);
}

/* Hundreds of phones for a whole film: every phone gets its copy, renewals never hit the rate limits, the
 * cap refuses the rest, and phones that leave without STOP expire. */
static void test_hub_hundreds_of_phones(void)
{
    enum { CAP = 400, PHONES = 450, CAPPED = 300 };
    static np_direct_sub_t subs[CAP];
    static uint64_t cookie[PHONES];
    static uint32_t next[PHONES];
    static bool on[PHONES];
    np_direct_hub_t h;
    hub_setup(&h, subs, CAP);
    h.max_copies = CAPPED;
    /* phones arrive over the first 60 s, each at its own time; 10 % leave after 30 min without STOP */
    for (unsigned i = 0; i < PHONES; i++) {
        next[i] = 1000 + (uint32_t)((i * 7919u) % 6000u) * 10u; /* the loop steps 10 ms */
    }
    unsigned accepted = 0, full = 0, left = 0, accepted_30 = 0;
    unsigned msgs = 0;
    for (uint32_t t = 0; t <= 45u * 60u * 1000u; t += 10) {
        for (unsigned i = 0; i < PHONES; i++) {
            if (next[i] != t) {
                continue;
            }
            if (on[i] && i % 10 == 0 && t > 30u * 60u * 1000u) {
                next[i] = 0; /* gone */
                left++;
                continue;
            }
            const np_direct_msg_t *a =
                phone(&h, PHONE(i), (uint16_t)(5004 + 2 * (i % 4)), cookie[i] ? NP_DIRECT_RENEW : NP_DIRECT_REQUEST,
                      (int)(i % 4), cookie[i], t);
            msgs++;
            TEST_ASSERT_NOT_NULL_MESSAGE(a, "a phone got no answer (rate limit)");
            if (a->type == NP_DIRECT_COOKIE) {
                cookie[i] = a->cookie;
                next[i] = t + 10;
            } else if (a->type == NP_DIRECT_ACCEPTED) {
                accepted += !on[i];
                on[i] = true;
                next[i] = t + NP_DIRECT_RENEW_MS;
            } else {
                TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REFUSED, a->type);
                TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_FULL, a->code);
                full++;
                next[i] = t + a->retry_ms;
            }
            s_n_sent = 0;
        }
        if (t % 500 == 0) {
            np_direct_hub_tick(&h, t);
        }
        if (t == 30u * 60u * 1000u) {
            accepted_30 = accepted;
            TEST_ASSERT_EQUAL_UINT16(CAPPED, h.cnt.copies);
        }
    }
    /* the first 300 got copies, the rest were refused and asked again every 15 s; the phones that left
     * without STOP expired, and waiting phones took their places */
    TEST_ASSERT_EQUAL_UINT(CAPPED, accepted_30);
    TEST_ASSERT_TRUE(left > 0);
    TEST_ASSERT_EQUAL_UINT32(left, h.cnt.expired);
    TEST_ASSERT_EQUAL_UINT(CAPPED + left, accepted);
    TEST_ASSERT_EQUAL_UINT16(CAPPED, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT16(CAPPED, h.cnt.peak);
    TEST_ASSERT_TRUE(full > 0);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.rate_limited);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.replaced);
    unsigned per = 0;
    for (int s = 0; s < NP_DEFAULT_STREAM_COUNT; s++) {
        per += h.cnt.per_stream[s];
    }
    TEST_ASSERT_EQUAL_UINT(h.cnt.copies, per);
    printf("direct hub: %u phones, cap %u: %u messages in 45 min, %u copies refused (full), %u expired\n",
           (unsigned)PHONES, (unsigned)CAPPED, msgs, full, (unsigned)h.cnt.expired);
}

/* The bench load test: one laptop address with n sockets, each asking like sap_listen --direct (REQUEST, the
 * COOKIE echoed at once, RENEW 2 s after its last message, no answer while asking: again after 1 s, STOPPED
 * expired: REQUEST again), the sockets starting spacing_ms apart. The kit's side as in net_mcast: of the messages
 * that arrive within 20 ms only `queue` reach the hub (its direct socket's receive queue while the sender is
 * busy). Runs run_ms; returns the copies at the end. *low_after / *expired_after / *limited_after: the fewest
 * copies, and the copies expired and the messages rate-limited, after settle_ms. */
static unsigned one_address_load(np_direct_hub_t *h, unsigned n, uint32_t spacing_ms, unsigned queue, uint32_t run_ms,
                                 uint32_t settle_ms, unsigned *low_after, uint32_t *expired_after,
                                 uint32_t *limited_after)
{
    enum { MAXN = 255, PORT0 = 20000 };
    static uint64_t cookie[MAXN];
    static uint32_t next[MAXN];
    static bool accepted[MAXN];
    const uint32_t laptop = NP_IPV4(10, 0, 9, 4);
    TEST_ASSERT_TRUE(n <= MAXN);
    memset(cookie, 0, sizeof cookie);
    memset(accepted, 0, sizeof accepted);
    for (unsigned i = 0; i < n; i++) {
        next[i] = 1000 + i * spacing_ms;
    }
    uint32_t expired0 = 0, limited0 = 0;
    unsigned in_window = 0, low = n;
    for (uint32_t t = 1000; t <= 1000 + run_ms; t += 10) {
        if (t % 20 == 0) {
            in_window = 0;
        }
        for (unsigned i = 0; i < n; i++) {
            while (next[i] <= t) {
                const np_direct_msg_t *a = NULL;
                if (in_window++ < queue) { /* else lost before the hub reads it */
                    a = phone(h, laptop, (uint16_t)(PORT0 + i), accepted[i] ? NP_DIRECT_RENEW : NP_DIRECT_REQUEST, 0,
                              cookie[i], t);
                }
                s_n_sent = 0;
                if (a != NULL && a->type == NP_DIRECT_COOKIE) {
                    cookie[i] = a->cookie; /* echoed at once: next[i] stays */
                    continue;
                }
                if (a != NULL && a->type == NP_DIRECT_ACCEPTED) {
                    accepted[i] = true;
                } else {
                    TEST_ASSERT_NULL_MESSAGE(a, "neither COOKIE nor ACCEPTED");
                }
                next[i] = t + (accepted[i] ? NP_DIRECT_RENEW_MS : 1000u);
            }
        }
        if (t % 500 == 0) {
            np_direct_hub_tick(h, t);
            for (size_t k = 0; k < s_n_sent; k++) { /* STOPPED expired: that socket asks again */
                const sent_t *s = sent_at(k);
                TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_STOPPED, s->m.type);
                TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_EXPIRED, s->m.code);
                unsigned i = (unsigned)(s->port - PORT0);
                accepted[i] = false;
                next[i] = t + 10;
            }
            s_n_sent = 0;
        }
        if (t == 1000 + settle_ms) {
            expired0 = h->cnt.expired;
            limited0 = h->cnt.rate_limited;
        }
        if (t >= 1000 + settle_ms && h->cnt.copies < low) {
            low = h->cnt.copies;
        }
    }
    *low_after = low;
    *expired_after = h->cnt.expired - expired0;
    *limited_after = h->cnt.rate_limited - limited0;
    return h->cnt.copies;
}

static void load_hub(np_direct_hub_t *h, np_direct_sub_t *subs, uint16_t cap, uint16_t rate, uint16_t burst)
{
    hub_setup(h, subs, cap);
    h->per_address = 255;
    h->rate_source = rate;
    h->burst_source = burst;
}

/* Addition 2026-09-30 (rate_source / burst_source). With the show's 5 messages/s per address one laptop keeps
 * only a few of 250 copies alive, as on the kit (12-18, measurements/direct-2026-09-30.md); with the bench load
 * build's rate it holds all 250 (and 255), none expires and no message is rate-limited. */
static void test_hub_one_address_load(void)
{
    enum { CAP = 400, MIN = 60000 };
    static np_direct_sub_t subs[CAP];
    np_direct_hub_t h;
    unsigned low;
    uint32_t expired, limited;

    /* the kit test of 2026-09-30: every socket asks at once, the show's rate */
    load_hub(&h, subs, CAP, 0, 0);
    unsigned copies = one_address_load(&h, 250, 0, 64, 90000, 10000, &low, &expired, &limited);
    printf("direct hub, 250 sockets at one address, 5 messages/s: %u copies after 90 s (peak %u), %u expired, %u "
           "messages rate-limited\n", copies, (unsigned)h.cnt.peak, (unsigned)h.cnt.expired, (unsigned)h.cnt.rate_limited);
    /* 5 messages/s renew 10 copies; here the sockets send in a fixed order, so the same 10 keep theirs (on the
     * kit the order varies: copies expire and others take their places) */
    TEST_ASSERT_TRUE(h.cnt.peak >= 5 && h.cnt.peak <= 30);
    TEST_ASSERT_TRUE(copies <= 30);
    TEST_ASSERT_TRUE(h.cnt.rate_limited > 1000);
    /* ... and the other phones are not affected by that address */
    (void)join(&h, PHONE(7), 5004, 0, 95000);

    /* the load build's rate (500/s, bursts of 1000), sockets starting 20 ms apart, the kit's default receive
     * queue of 6 messages per 20 ms: all 250 within 10 s, then 10 minutes without a loss */
    load_hub(&h, subs, CAP, 500, 1000);
    copies = one_address_load(&h, 250, 20, 6, 10 * MIN, 10000, &low, &expired, &limited);
    printf("direct hub, 250 sockets at one address, 500 messages/s, 20 ms apart, queue 6: %u copies for 10 min "
           "(lowest %u), %u expired, %u rate-limited, %u messages\n", copies, low, (unsigned)expired, (unsigned)limited,
           (unsigned)h.cnt.rx);
    TEST_ASSERT_EQUAL_UINT(250, copies);
    TEST_ASSERT_EQUAL_UINT(250, low);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.expired);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.rate_limited);
    TEST_ASSERT_EQUAL_UINT32(0, h.cnt.replaced);

    /* 255, the most per address, the same way */
    load_hub(&h, subs, CAP, 500, 1000);
    copies = one_address_load(&h, 255, 20, 6, 5 * MIN, 15000, &low, &expired, &limited);
    TEST_ASSERT_EQUAL_UINT(255, copies);
    TEST_ASSERT_EQUAL_UINT(255, low);
    TEST_ASSERT_EQUAL_UINT32(0, expired);
    TEST_ASSERT_EQUAL_UINT32(0, limited);

    /* Sockets that all ask in the same instant keep renewing in the same instant: whatever the rate, only as
     * many hold as the receive queue lets through in two bursts (the load build's queue of 64: 2 x 64). This is
     * why sap_listen starts its sockets 20 ms apart. */
    load_hub(&h, subs, CAP, 500, 1000);
    copies = one_address_load(&h, 255, 0, 64, 2 * MIN, 15000, &low, &expired, &limited);
    TEST_ASSERT_EQUAL_UINT(128, copies);
    TEST_ASSERT_EQUAL_UINT32(0, limited);

    /* a raised rate is still a limit: 500/s from one address, no more */
    load_hub(&h, subs, CAP, 500, 1000);
    unsigned answered = 0;
    for (int i = 0; i < 3000; i++) {
        answered += phone(&h, PHONE(1), 5004, NP_DIRECT_REQUEST, 0, 0, 1000) != NULL;
        s_n_sent = 0;
    }
    TEST_ASSERT_EQUAL_UINT(NP_DIRECT_BURST_ALL, answered); /* the all-phones bucket (500) is the smaller one */
    load_hub(&h, subs, CAP, 20, 40);
    answered = 0;
    for (int i = 0; i < 3000; i++) {
        answered += phone(&h, PHONE(1), 5004, NP_DIRECT_REQUEST, 0, 0, 1000) != NULL;
        s_n_sent = 0;
    }
    TEST_ASSERT_EQUAL_UINT(40, answered);
    answered = 0;
    for (uint32_t t = 1000; t < 11000; t += 10) {
        answered += phone(&h, PHONE(1), 5004, NP_DIRECT_REQUEST, 0, 0, t) != NULL;
        s_n_sent = 0;
    }
    TEST_ASSERT_UINT_WITHIN(1, 10 * 20, answered);
}

/* The table's own cost on this PC (the P4 is slower, and its sendto() costs far more: measured on the bench):
 * a RENEW with 400 copies running, and one pass over the table as the sender makes per stream and frame. */
static void test_hub_cost(void)
{
    enum { CAP = 400, N = 200000 };
    static np_direct_sub_t subs[CAP];
    static uint8_t buf[CAP][NP_DIRECT_PHONE_LEN];
    np_direct_hub_t h;
    hub_setup(&h, subs, CAP);
    for (unsigned i = 0; i < CAP; i++) {
        subs[i] = (np_direct_sub_t){.ip = PHONE(i), .port = 5004, .stream = (uint8_t)(i % 4), .frames = 1,
                                    .cookie = 1000u + i};
        h.cnt.per_stream[i % 4]++;
        np_direct_msg_t m = {.type = NP_DIRECT_RENEW, .tag = 1, .group = np_default_streams[i % 4].group,
                             .port = np_default_streams[i % 4].port, .frames = 1, .cookie = 1000u + i};
        np_direct_build(&m, buf[i], sizeof buf[i]);
    }
    h.cnt.copies = CAP;
    clock_t c0 = clock();
    for (unsigned k = 0; k < N; k++) {
        unsigned i = (k * 7919u) % CAP;
        np_direct_hub_rx(&h, buf[i], NP_DIRECT_PHONE_LEN, PHONE(i), 5004, 1000u + k * 5u); /* 200 messages/s */
        s_n_sent = 0;
    }
    double rx_us = (double)(clock() - c0) * 1e6 / CLOCKS_PER_SEC / N;
    TEST_ASSERT_EQUAL_UINT32(N, h.cnt.renewed);
    volatile unsigned found = 0;
    c0 = clock();
    for (unsigned k = 0; k < N / 10; k++) {
        for (uint16_t i = 0; i < h.cap; i++) {
            if (h.subs[i].ip != 0 && h.subs[i].stream == k % 4 && h.subs[i].frames == 1) {
                found = found + 1;
            }
        }
    }
    double scan_us = (double)(clock() - c0) * 1e6 / CLOCKS_PER_SEC / (N / 10);
    TEST_ASSERT_EQUAL_UINT(N / 10 * (CAP / 4), found);
    printf("direct hub on this PC, 400 copies: %.2f us per RENEW, %.2f us per pass over the table\n", rx_us, scan_us);
}

static void test_sdp_direct_port(void)
{
    np_sdp_params_t p = {.session_id = 1002, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = "Cinema EL", .group = NP_IPV4(239, 255, 10, 2), .ttl = 1, .language = "ell",
                         .port = 5006, .payload_type = 96, .ptime_ms = 20, .venue_wifi = "Cinema Wi-Fi"};
    char without[768], with[768];
    int n0 = np_sdp_build(&p, without, sizeof without);
    TEST_ASSERT_TRUE(n0 > 0);
    TEST_ASSERT_NULL(strstr(without, "x-direct"));
    p.direct_port = 5000;
    int n1 = np_sdp_build(&p, with, sizeof with);
    TEST_ASSERT_EQUAL_INT(n0 + (int)strlen("a=x-direct:5000\r\n"), n1);
    TEST_ASSERT_NOT_NULL(strstr(with, "a=x-venue-wifi:Cinema Wi-Fi\r\na=x-direct:5000\r\nm=audio 5006"));
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(with, (size_t)n1, &d));
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);
    TEST_ASSERT_EQUAL_UINT16(5006, d.port);
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(without, (size_t)n0, &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.direct_port);

    static const struct {
        const char *text;
        uint16_t port;
    } c[] = {
        {"a=x-direct:5000 v2 more\r\n", 5000},                /* later tokens reserved */
        {"a=x-direct: 5002\r\n", 5002},                       /* a space after the colon */
        {"a=x-direct:0\r\n", 0},                              /* bad port: ignored */
        {"a=x-direct:65536\r\n", 0},
        {"a=x-direct:50a0\r\n", 0},
        {"a=x-direct:\r\n", 0},
        {"a=X-Direct:5000\r\n", 0},                           /* names are case-sensitive */
        {"a=x-direct:5000\r\na=x-direct:6000\r\n", 6000},     /* a later valid line replaces */
        {"a=x-direct:5000\r\na=x-direct:bad\r\n", 5000},      /* an invalid one does not */
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char sdp[256];
        snprintf(sdp, sizeof sdp, "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n%sm=audio 5004 RTP/AVP 96\r\n",
                 c[i].text);
        TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, strlen(sdp), &d));
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(c[i].port, d.direct_port, c[i].text);
    }
    const char *media = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\nm=audio 5004 RTP/AVP 96\r\n"
                        "a=x-direct:5000\r\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(media, strlen(media), &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.direct_port); /* media level: ignored */
}

/* ---------------- Announcements on the copy (added 2026-10-02, "Film title") ---------------- */

/* Byte 15 carries the flags; 0 writes the bytes of before. */
static void test_direct_flags_byte(void)
{
    uint8_t a[NP_DIRECT_PHONE_LEN], b[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = NP_DIRECT_RENEW, .tag = 3, .group = NP_IPV4(239, 255, 10, 2), .port = 5006,
                         .frames = 1, .cookie = 42};
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_PHONE_LEN, np_direct_build(&m, a, sizeof a));
    TEST_ASSERT_EQUAL_HEX8(0, a[15]);
    m.flags = NP_DIRECT_FLAG_ANNOUNCE;
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_PHONE_LEN, np_direct_build(&m, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(1, b[15]);
    b[15] = 0;
    TEST_ASSERT_EQUAL_HEX8_ARRAY(a, b, sizeof a); /* nothing else moves */
    b[15] = 0x81;
    np_direct_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(b, sizeof b, &r));
    TEST_ASSERT_EQUAL_HEX8(0x81, r.flags); /* read as sent; the hub looks at bit 0 only */
    np_direct_msg_t acc = {.type = NP_DIRECT_ACCEPTED, .frames = 1, .flags = NP_DIRECT_FLAG_ANNOUNCE};
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_HUB_LEN, np_direct_build(&acc, a, sizeof a));
    TEST_ASSERT_EQUAL_HEX8(1, a[15]);
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(a, NP_DIRECT_HUB_LEN, &r));
    TEST_ASSERT_EQUAL_HEX8(1, r.flags);
}

/* REQUEST / RENEW with or without the flag, to a hub with or without announce: what ACCEPTED says. */
static uint8_t accepted_flags(np_direct_hub_t *h, uint32_t ip, uint16_t port, uint8_t type, uint64_t cookie,
                              uint8_t flags, uint32_t now)
{
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = type, .tag = 5, .group = np_default_streams[1].group, .port = 5006, .frames = 1,
                         .cookie = cookie, .flags = flags};
    np_direct_build(&m, buf, sizeof buf);
    size_t before = s_n_sent;
    np_direct_hub_rx(h, buf, sizeof buf, ip, port, now);
    TEST_ASSERT_EQUAL_size_t(before + 1, s_n_sent);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, sent_at(s_n_sent - 1)->m.type);
    return sent_at(s_n_sent - 1)->m.flags;
}

static void test_hub_announce_flag(void)
{
    static np_direct_sub_t subs[8];
    np_direct_hub_t h;
    hub_setup(&h, subs, 8);
    TEST_ASSERT_FALSE(h.announce); /* np_direct_hub_init: the hub of before */
    const uint32_t p = PHONE(1);
    uint64_t c = join(&h, p, 5006, 1, 1000);
    TEST_ASSERT_EQUAL_HEX8(0, accepted_flags(&h, p, 5006, NP_DIRECT_RENEW, c, NP_DIRECT_FLAG_ANNOUNCE, 3000));
    TEST_ASSERT_EQUAL_HEX8(1, subs[0].flags); /* kept as asked */
    h.announce = true;
    TEST_ASSERT_EQUAL_HEX8(1, accepted_flags(&h, p, 5006, NP_DIRECT_RENEW, c, NP_DIRECT_FLAG_ANNOUNCE, 5000));
    TEST_ASSERT_EQUAL_HEX8(1, accepted_flags(&h, p, 5006, NP_DIRECT_RENEW, c, 0xFF, 7000)); /* bit 0 only */
    TEST_ASSERT_EQUAL_HEX8(1, subs[0].flags);
    TEST_ASSERT_EQUAL_HEX8(0, accepted_flags(&h, p, 5006, NP_DIRECT_RENEW, c, 0, 9000)); /* the latest message counts */
    TEST_ASSERT_EQUAL_HEX8(0, subs[0].flags);
    TEST_ASSERT_EQUAL_HEX8(0, accepted_flags(&h, p, 5006, NP_DIRECT_RENEW, c, 0xFE, 11000));
    TEST_ASSERT_EQUAL_HEX8(1, accepted_flags(&h, p, 5006, NP_DIRECT_REQUEST, c, NP_DIRECT_FLAG_ANNOUNCE, 13000));
    TEST_ASSERT_EQUAL_UINT32(6, h.cnt.renewed); /* the 6 messages after join: all renewals */
}

typedef struct {
    uint32_t ip[64];
    uint16_t port[64];
    uint8_t stream[64];
    unsigned n;
} ann_log_t;

static void ann_capture(void *ctx, uint32_t ip, uint16_t port, uint8_t stream)
{
    ann_log_t *l = ctx;
    TEST_ASSERT_LESS_THAN_UINT(64, l->n);
    l->ip[l->n] = ip, l->port[l->n] = port, l->stream[l->n] = stream;
    l->n++;
}

/* Every copy that asked gets one announcement per period, spread over the period; none while off or without
 * announce, none for copies that did not ask. */
static void test_hub_announce_schedule(void)
{
    static np_direct_sub_t subs[250];
    np_direct_hub_t h;
    hub_setup(&h, subs, 250);
    h.max_copies = 250;
    h.announce = true;
    unsigned asked = 0;
    for (unsigned i = 0; i < 250; i++) {
        uint32_t ip = PHONE(i), t = 1000 + i * 4;
        const np_direct_msg_t *a = phone(&h, ip, 5000, NP_DIRECT_REQUEST, (int)(i % 4), 0, t);
        uint8_t f = i % 3 == 0 ? 0 : NP_DIRECT_FLAG_ANNOUNCE; /* a third are older apps */
        asked += f;
        accepted_flags(&h, ip, 5000, NP_DIRECT_REQUEST, a->cookie, f, t + 1); /* stream 1 for all */
        (void)i;
    }
    TEST_ASSERT_EQUAL_UINT16(250, h.cnt.copies);
    unsigned per_copy[250] = {0}, most = 0;
    ann_log_t log;
    for (uint32_t cycle = 7; cycle < 7 + 100; cycle++) { /* one period of 100 cycles (2 s of 20 ms) */
        memset(&log, 0, sizeof log);
        unsigned n = np_direct_hub_announce(&h, cycle, 100, ann_capture, &log);
        TEST_ASSERT_EQUAL_UINT(log.n, n);
        most = n > most ? n : most;
        for (unsigned k = 0; k < n; k++) {
            unsigned slot = 250;
            for (unsigned s = 0; s < 250; s++) {
                if (subs[s].ip == log.ip[k] && subs[s].port == log.port[k]) {
                    slot = s;
                }
            }
            TEST_ASSERT_LESS_THAN_UINT(250, slot);
            TEST_ASSERT_EQUAL_UINT(cycle % 100, slot % 100);
            TEST_ASSERT_EQUAL_UINT8(subs[slot].stream, log.stream[k]);
            TEST_ASSERT_EQUAL_HEX8(1, subs[slot].flags);
            per_copy[slot]++;
        }
    }
    unsigned total = 0;
    for (unsigned s = 0; s < 250; s++) {
        TEST_ASSERT_EQUAL_UINT(subs[s].flags & 1u, per_copy[s]); /* once each if asked, else never */
        total += per_copy[s];
    }
    TEST_ASSERT_EQUAL_UINT(asked, total);
    TEST_ASSERT_LESS_OR_EQUAL_UINT(3, most); /* at most 3 per 20 ms cycle at 250 copies */

    memset(&log, 0, sizeof log);
    h.announce = false;
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_announce(&h, 1, 100, ann_capture, &log));
    h.announce = true;
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_announce(&h, 1, 0, ann_capture, &log));
    np_direct_hub_set_on(&h, false);
    h.on = true; /* the table is empty after off */
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_announce(&h, 1, 100, ann_capture, &log));
    TEST_ASSERT_EQUAL_UINT(0, log.n);
}

/* ---------------- Reports from the phones (ADR-0034, added 2026-10-18) ---------------- */

static np_direct_report_t sample_report(int stream)
{
    np_direct_report_t r = {.tag = 7,
                            .group = np_default_streams[stream].group,
                            .port = np_default_streams[stream].port,
                            .frames = 1,
                            .path = NP_DIRECT_PATH_DIRECT,
                            .reason = 0,
                            .timing = NP_DIRECT_TIMING_ON_TIME,
                            .clock = NP_DIRECT_CLOCK_OK,
                            .flags = NP_DIRECT_REPORT_F_CAPTIONS | NP_DIRECT_REPORT_F_SCREEN_OFF,
                            .window_ms = 10000,
                            .show_id = 0x5EC0A11Du,
                            .sdp_id = 1000u + (uint32_t)stream + 1u,
                            .received = 500,
                            .lost = 2,
                            .concealed = 3,
                            .late = 1,
                            .behind_ms = -12,
                            .output_ms = -1,
                            .delay_ms = 468,
                            .clock_ppm10 = -153,
                            .app = "1.14.0+52"};
    return r;
}

static void test_report_bytes(void)
{
    uint8_t buf[80];
    np_direct_report_t r = sample_report(1), p;
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(&r, buf, sizeof buf));
    static const uint8_t want[NP_DIRECT_REPORT_LEN] = {
        0x41, 0x43, 0x44, 1,    4,    0,    0,    7,    239,  255,  10,   2,    0x13, 0x8e, 1,    0,
        1,    2,    0,    1,    1,    0x09, 0x27, 0x10, 0x5e, 0xc0, 0xa1, 0x1d, 0x00, 0x00, 0x03, 0xea,
        0x01, 0xf4, 0x00, 0x02, 0x00, 0x03, 0x00, 0x01, 0xff, 0xf4, 0xff, 0xff, 0x01, 0xd4, 0xff, 0x67,
        '1',  '.',  '1',  '4',  '.',  '0',  '+',  '5',  '2',  0,    0,    0,    0,    0,    0,    0};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof want);
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(buf, NP_DIRECT_REPORT_LEN, &p));
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_VERSION, p.version);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REPORT_VERSION, p.report_version);
    TEST_ASSERT_EQUAL_UINT16(r.tag, p.tag);
    TEST_ASSERT_EQUAL_HEX32(r.group, p.group);
    TEST_ASSERT_EQUAL_UINT16(r.port, p.port);
    TEST_ASSERT_EQUAL_UINT8(r.frames, p.frames);
    TEST_ASSERT_EQUAL_UINT8(r.path, p.path);
    TEST_ASSERT_EQUAL_UINT8(r.reason, p.reason);
    TEST_ASSERT_EQUAL_UINT8(r.timing, p.timing);
    TEST_ASSERT_EQUAL_UINT8(r.clock, p.clock);
    TEST_ASSERT_EQUAL_UINT8(r.flags, p.flags);
    TEST_ASSERT_EQUAL_UINT16(r.window_ms, p.window_ms);
    TEST_ASSERT_EQUAL_HEX32(r.show_id, p.show_id);
    TEST_ASSERT_EQUAL_UINT32(r.sdp_id, p.sdp_id);
    TEST_ASSERT_EQUAL_UINT16(r.received, p.received);
    TEST_ASSERT_EQUAL_UINT16(r.lost, p.lost);
    TEST_ASSERT_EQUAL_UINT16(r.concealed, p.concealed);
    TEST_ASSERT_EQUAL_UINT16(r.late, p.late);
    TEST_ASSERT_EQUAL_INT16(r.behind_ms, p.behind_ms);
    TEST_ASSERT_EQUAL_INT16(r.output_ms, p.output_ms);
    TEST_ASSERT_EQUAL_UINT16(r.delay_ms, p.delay_ms);
    TEST_ASSERT_EQUAL_INT16(r.clock_ppm10, p.clock_ppm10);
    TEST_ASSERT_EQUAL_STRING(r.app, p.app);

    /* A later version's fields at the end are ignored; a later report_version is read with this layout. */
    memset(buf + NP_DIRECT_REPORT_LEN, 0xA5, sizeof buf - NP_DIRECT_REPORT_LEN);
    buf[16] = 2;
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(buf, sizeof buf, &p));
    TEST_ASSERT_EQUAL_UINT8(2, p.report_version);
    TEST_ASSERT_EQUAL_UINT16(500, p.received);
    TEST_ASSERT_EQUAL_STRING("1.14.0+52", p.app);

    /* The app version: 15 bytes at most, a 16th byte without a NUL is cut, a non-ASCII byte reads as '?'. */
    memcpy(buf + 48, "0123456789abcdefg", 16);
    buf[50] = 0xCE;
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(buf, NP_DIRECT_REPORT_LEN, &p));
    TEST_ASSERT_EQUAL_STRING("01?3456789abcde", p.app);

    /* A REPORT is never a REQUEST / RENEW / STOP to np_direct_parse (an older hub drops it as malformed). */
    np_direct_msg_t m;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_parse(buf, NP_DIRECT_REPORT_LEN, &m));
}

static void test_report_errors(void)
{
    uint8_t buf[NP_DIRECT_REPORT_LEN];
    np_direct_report_t r = sample_report(0), p;
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_direct_report_build(&r, buf, NP_DIRECT_REPORT_LEN - 1));
    np_direct_report_t bad = r;
    bad.show_id = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&bad, buf, sizeof buf));
    bad = r;
    bad.path = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&bad, buf, sizeof buf));
    bad = r;
    memcpy(bad.app, "0123456789abcdef", 16); /* 16 bytes, no NUL */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&bad, buf, sizeof buf));
    bad = r;
    bad.app[0] = '\n';
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&bad, buf, sizeof buf));
    bad = r;
    bad.app[0] = '\0'; /* no version: allowed */
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(&bad, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(NULL, buf, sizeof buf));

    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(&r, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(buf, NP_DIRECT_REPORT_LEN - 1, &p));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(buf, NP_DIRECT_PHONE_LEN, &p));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(NULL, NP_DIRECT_REPORT_LEN, &p));
    uint8_t t[NP_DIRECT_REPORT_LEN];
    memcpy(t, buf, sizeof t);
    t[4] = NP_DIRECT_RENEW;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(t, sizeof t, &p));
    memcpy(t, buf, sizeof t);
    t[2] = 'E';
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(t, sizeof t, &p));
    memcpy(t, buf, sizeof t);
    t[16] = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(t, sizeof t, &p));
    memcpy(t, buf, sizeof t);
    memset(t + 24, 0, 4);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_direct_report_parse(t, sizeof t, &p));
    TEST_ASSERT_EQUAL_UINT32(0, p.show_id); /* zeroed */
    memcpy(t, buf, sizeof t);
    t[3] = 2;
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(t, sizeof t, &p));
    TEST_ASSERT_EQUAL_UINT8(2, p.version);
}

/* Report version 2 (ADR-0036 + the band REQUEST): two bytes after the 64; version 1 stays byte for byte. */
static void test_report_version2(void)
{
    uint8_t v1[80], v2[80];
    np_direct_report_t r = sample_report(1), p;
    r.channels = 2; /* not sent in version 1 */
    r.wifi_band = NP_WIFI_BAND_5G;
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(&r, v1, sizeof v1));
    r.report_version = 1;
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(&r, v2, sizeof v2));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(v1, v2, NP_DIRECT_REPORT_LEN);
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v1, NP_DIRECT_REPORT_LEN, &p));
    TEST_ASSERT_EQUAL_UINT8(0, p.channels);
    TEST_ASSERT_EQUAL_UINT8(0, p.wifi_band);

    r.report_version = NP_DIRECT_REPORT_VERSION_2;
    r.flags |= NP_DIRECT_REPORT_F_MONO;
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN_V2, np_direct_report_build(&r, v2, sizeof v2));
    TEST_ASSERT_EQUAL_HEX8(2, v2[16]);
    TEST_ASSERT_EQUAL_HEX8(0x19, v2[21]); /* captions, screen off, mono */
    TEST_ASSERT_EQUAL_HEX8(2, v2[64]);
    TEST_ASSERT_EQUAL_HEX8(NP_WIFI_BAND_5G, v2[65]);
    v1[16] = 2; /* apart from report_version and the flag, the first 64 bytes are version 1's */
    v1[21] = 0x19;
    TEST_ASSERT_EQUAL_HEX8_ARRAY(v1, v2, NP_DIRECT_REPORT_LEN);
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v2, NP_DIRECT_REPORT_LEN_V2, &p));
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_REPORT_VERSION_2, p.report_version);
    TEST_ASSERT_EQUAL_UINT8(2, p.channels);
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_5G, p.wifi_band);
    TEST_ASSERT_EQUAL_UINT16(r.received, p.received);
    TEST_ASSERT_EQUAL_STRING(r.app, p.app);

    /* a hub reading 64 bytes (today's buffer) gets the version-1 fields; later fields beyond 66 are ignored */
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v2, NP_DIRECT_REPORT_LEN, &p));
    TEST_ASSERT_EQUAL_UINT8(0, p.channels);
    TEST_ASSERT_EQUAL_UINT8(0, p.wifi_band);
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v2, NP_DIRECT_REPORT_LEN_V2 - 1, &p));
    TEST_ASSERT_EQUAL_UINT8(0, p.wifi_band);
    memset(v2 + NP_DIRECT_REPORT_LEN_V2, 0xA5, sizeof v2 - NP_DIRECT_REPORT_LEN_V2);
    v2[16] = 3;
    v2[65] = 9; /* unknown values are read as they are */
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v2, sizeof v2, &p));
    TEST_ASSERT_EQUAL_UINT8(2, p.channels);
    TEST_ASSERT_EQUAL_UINT8(9, p.wifi_band);
    /* report_version 1 with bytes after the 64: not read */
    v2[16] = 1;
    TEST_ASSERT_EQUAL_INT(0, np_direct_report_parse(v2, sizeof v2, &p));
    TEST_ASSERT_EQUAL_UINT8(0, p.channels);

    /* the builder refuses what it cannot write */
    r.channels = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&r, v2, sizeof v2));
    r.channels = 1;
    r.wifi_band = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&r, v2, sizeof v2));
    r.wifi_band = NP_WIFI_BAND_6G;
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_direct_report_build(&r, v2, NP_DIRECT_REPORT_LEN));
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN_V2, np_direct_report_build(&r, v2, NP_DIRECT_REPORT_LEN_V2));
    r.report_version = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_direct_report_build(&r, v2, sizeof v2));

    /* the band of a frequency (Android WifiInfo.getFrequency) */
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_UNKNOWN, np_wifi_band_of_mhz(0));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_UNKNOWN, np_wifi_band_of_mhz(2400));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_2G4, np_wifi_band_of_mhz(2412));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_2G4, np_wifi_band_of_mhz(2484));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_5G, np_wifi_band_of_mhz(5180));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_5G, np_wifi_band_of_mhz(5885));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_UNKNOWN, np_wifi_band_of_mhz(5910));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_6G, np_wifi_band_of_mhz(5935));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_6G, np_wifi_band_of_mhz(5955));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_6G, np_wifi_band_of_mhz(7115));
    TEST_ASSERT_EQUAL_UINT8(NP_WIFI_BAND_UNKNOWN, np_wifi_band_of_mhz(58320)); /* 60 GHz */
    TEST_ASSERT_EQUAL_STRING("unknown", np_wifi_band_name(NP_WIFI_BAND_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("2.4ghz", np_wifi_band_name(NP_WIFI_BAND_2G4));
    TEST_ASSERT_EQUAL_STRING("5ghz", np_wifi_band_name(NP_WIFI_BAND_5G));
    TEST_ASSERT_EQUAL_STRING("6ghz", np_wifi_band_name(NP_WIFI_BAND_6G));
    TEST_ASSERT_NULL(np_wifi_band_name(4));
}

static void test_report_names(void)
{
    TEST_ASSERT_EQUAL_STRING("none", np_direct_reason_name(0));
    TEST_ASSERT_EQUAL_STRING("full", np_direct_reason_name(NP_DIRECT_FULL));
    TEST_ASSERT_EQUAL_STRING("replaced", np_direct_reason_name(NP_DIRECT_REPLACED));
    TEST_ASSERT_NULL(np_direct_reason_name(9));
    TEST_ASSERT_NULL(np_direct_reason_name(15));
    TEST_ASSERT_EQUAL_STRING("no_offer", np_direct_reason_name(NP_DIRECT_REASON_NO_OFFER));
    TEST_ASSERT_EQUAL_STRING("app_off", np_direct_reason_name(NP_DIRECT_REASON_APP_OFF));
    TEST_ASSERT_EQUAL_STRING("asking", np_direct_reason_name(NP_DIRECT_REASON_ASKING));
    TEST_ASSERT_EQUAL_STRING("not_arriving", np_direct_reason_name(NP_DIRECT_REASON_NOT_ARRIVING));
    TEST_ASSERT_EQUAL_STRING("no_answer", np_direct_reason_name(NP_DIRECT_REASON_NO_ANSWER));
    TEST_ASSERT_NULL(np_direct_reason_name(21));
    TEST_ASSERT_EQUAL_STRING("direct", np_direct_path_name(NP_DIRECT_PATH_DIRECT));
    TEST_ASSERT_NULL(np_direct_path_name(3));
    TEST_ASSERT_EQUAL_STRING("measuring", np_direct_timing_name(NP_DIRECT_TIMING_MEASURING));
    TEST_ASSERT_EQUAL_STRING("early", np_direct_timing_name(NP_DIRECT_TIMING_EARLY));
    TEST_ASSERT_NULL(np_direct_timing_name(6));
    TEST_ASSERT_EQUAL_STRING("off", np_direct_clock_name(NP_DIRECT_CLOCK_OFF));
    TEST_ASSERT_NULL(np_direct_clock_name(3));
}

static struct {
    unsigned n;
    np_direct_report_t last;
    int stream;
    bool has_copy;
    uint32_t now;
} s_rep;

static void rep_capture(void *ctx, const np_direct_report_t *r, int stream, bool has_copy, uint32_t now_ms)
{
    TEST_ASSERT_EQUAL_PTR(&s_rep, ctx);
    s_rep.n++;
    s_rep.last = *r;
    s_rep.stream = stream;
    s_rep.has_copy = has_copy;
    s_rep.now = now_ms;
}

/* One REPORT (len bytes of it) from ip:port; the hub must not answer. Returns how many it handed on. */
static unsigned report_rx(np_direct_hub_t *h, uint32_t ip, uint16_t port, const np_direct_report_t *r, size_t len,
                          uint32_t now)
{
    uint8_t buf[NP_DIRECT_REPORT_LEN];
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_REPORT_LEN, np_direct_report_build(r, buf, sizeof buf));
    size_t sent = s_n_sent;
    unsigned before = s_rep.n;
    np_direct_hub_rx(h, buf, len, ip, port, now);
    TEST_ASSERT_EQUAL_size_t(sent, s_n_sent); /* never an answer */
    return s_rep.n - before;
}

static void test_hub_reports(void)
{
    static np_direct_sub_t subs[8];
    np_direct_hub_t h;
    hub_setup(&h, subs, 8);
    memset(&s_rep, 0, sizeof s_rep);
    np_direct_report_t r = sample_report(1);

    /* A hub without the callback (as before 2026-10-18): malformed, no answer. */
    TEST_ASSERT_EQUAL_UINT(0, report_rx(&h, PHONE(1), 5006, &r, NP_DIRECT_REPORT_LEN, 1000));
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.malformed);

    h.report = rep_capture;
    h.report_ctx = &s_rep;
    TEST_ASSERT_EQUAL_UINT(1, report_rx(&h, PHONE(1), 5006, &r, NP_DIRECT_REPORT_LEN, 2000));
    TEST_ASSERT_EQUAL_INT(1, s_rep.stream);
    TEST_ASSERT_FALSE(s_rep.has_copy);
    TEST_ASSERT_EQUAL_UINT32(2000, s_rep.now);
    TEST_ASSERT_EQUAL_HEX32(0x5EC0A11Du, s_rep.last.show_id);
    TEST_ASSERT_EQUAL_INT16(-12, s_rep.last.behind_ms);
    TEST_ASSERT_EQUAL_UINT32(1, h.cnt.reports);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies); /* a REPORT starts no copy */

    /* A phone with a copy: has_copy for its socket only. */
    join(&h, PHONE(2), 5006, 1, 3000);
    size_t answers = s_n_sent;
    TEST_ASSERT_EQUAL_UINT(1, report_rx(&h, PHONE(2), 5006, &r, NP_DIRECT_REPORT_LEN, 3100));
    TEST_ASSERT_TRUE(s_rep.has_copy);
    TEST_ASSERT_EQUAL_UINT(1, report_rx(&h, PHONE(2), 5008, &r, NP_DIRECT_REPORT_LEN, 3200));
    TEST_ASSERT_FALSE(s_rep.has_copy);
    TEST_ASSERT_EQUAL_size_t(answers, s_n_sent);

    /* Dropped without an answer: another network, the hub itself, version 2 in byte 3. */
    TEST_ASSERT_EQUAL_UINT(0, report_rx(&h, NP_IPV4(192, 168, 1, 5), 5006, &r, NP_DIRECT_REPORT_LEN, 4000));
    TEST_ASSERT_EQUAL_UINT(0, report_rx(&h, HUB_IP, 5006, &r, NP_DIRECT_REPORT_LEN, 4100));
    {
        uint8_t v2[NP_DIRECT_REPORT_LEN];
        np_direct_report_build(&r, v2, sizeof v2);
        v2[3] = 2;
        np_direct_hub_rx(&h, v2, sizeof v2, PHONE(1), 5006, 4200);
    }
    TEST_ASSERT_EQUAL_UINT32(3, h.cnt.reports_dropped);
    TEST_ASSERT_EQUAL_UINT(3, s_rep.n);
    TEST_ASSERT_EQUAL_size_t(answers, s_n_sent);

    /* Short: malformed. A stream the hub does not send: handed on as -1. */
    TEST_ASSERT_EQUAL_UINT(0, report_rx(&h, PHONE(1), 5006, &r, NP_DIRECT_REPORT_LEN - 1, 5000));
    TEST_ASSERT_EQUAL_UINT32(2, h.cnt.malformed);
    np_direct_report_t gone = r;
    gone.group = NP_IPV4(239, 255, 10, 9);
    gone.port = 5020;
    gone.flags = NP_DIRECT_REPORT_F_LAST;
    TEST_ASSERT_EQUAL_UINT(1, report_rx(&h, PHONE(1), 5006, &gone, NP_DIRECT_REPORT_LEN, 5100));
    TEST_ASSERT_EQUAL_INT(-1, s_rep.stream);

    /* A REPORT renews no copy: PHONE(2)'s copy expires 8 s after its last REQUEST although it reports. */
    for (uint32_t t = 4000; t <= 11000; t += 1000) {
        report_rx(&h, PHONE(2), 5006, &r, NP_DIRECT_REPORT_LEN, t + 500);
    }
    np_direct_hub_tick(&h, 3005 + NP_DIRECT_EXPIRY_MS);
    TEST_ASSERT_EQUAL_UINT16(0, h.cnt.copies);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_STOPPED, sent_at(s_n_sent - 1)->m.type);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_EXPIRED, sent_at(s_n_sent - 1)->m.code);

    /* Direct copies off: REPORTs are still taken (and answered with nothing). */
    np_direct_hub_set_on(&h, false);
    TEST_ASSERT_EQUAL_UINT(1, report_rx(&h, PHONE(3), 5006, &r, NP_DIRECT_REPORT_LEN, 20000));

    /* The same rate limit as every message: 12 in the same ms from one address, 10 taken. */
    unsigned taken = 0;
    for (int i = 0; i < 12; i++) {
        taken += report_rx(&h, PHONE(4), 5006, &r, NP_DIRECT_REPORT_LEN, 30000);
    }
    TEST_ASSERT_EQUAL_UINT(NP_DIRECT_BURST_SOURCE, taken);
}

static void test_sdp_report_port(void)
{
    np_sdp_params_t p = {.session_id = 1002, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = "EL", .group = NP_IPV4(239, 255, 10, 2), .ttl = 1, .port = 5006,
                         .payload_type = 96, .ptime_ms = 20, .direct_port = 5000, .report_port = 5000};
    char sdp[512];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_NOT_NULL(strstr(sdp, "a=x-direct:5000\r\na=x-report:5000\r\nm=audio"));
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_UINT16(5000, d.report_port);
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);
    p.report_port = 0;
    n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_NULL(strstr(sdp, "x-report"));
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.report_port);
    static const char media[] = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\nm=audio 5004 RTP/AVP 96\r\n"
                                "a=x-report:5000\r\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(media, sizeof media - 1, &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.report_port); /* media level: ignored */
}

void run_net_proto_direct_tests(void)
{
    RUN_TEST(test_sdp_direct_port);
    RUN_TEST(test_direct_build_parse_roundtrip);
    RUN_TEST(test_direct_parse_errors);
    RUN_TEST(test_siphash_reference);
    RUN_TEST(test_direct_cookie);
    RUN_TEST(test_direct_source_ok);
    RUN_TEST(test_opus_combine);
    RUN_TEST(test_hub_handshake_renew_switch_stop);
    RUN_TEST(test_hub_refusals);
    RUN_TEST(test_hub_replace_expire_streams);
    RUN_TEST(test_hub_rate_limits);
    RUN_TEST(test_hub_hundreds_of_phones);
    RUN_TEST(test_hub_one_address_load);
    RUN_TEST(test_hub_cost);
    RUN_TEST(test_direct_flags_byte);
    RUN_TEST(test_hub_announce_flag);
    RUN_TEST(test_hub_announce_schedule);
    RUN_TEST(test_report_bytes);
    RUN_TEST(test_report_errors);
    RUN_TEST(test_report_names);
    RUN_TEST(test_report_version2);
    RUN_TEST(test_hub_reports);
    RUN_TEST(test_sdp_report_port);
}
