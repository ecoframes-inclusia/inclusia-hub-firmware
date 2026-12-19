/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "net_proto.h"
#include "unity.h"

#include <string.h>

/* ---------------- IPv4 ---------------- */

static void test_ipv4_parse_format(void)
{
    uint32_t ip;
    char buf[16];
    TEST_ASSERT_TRUE(np_ipv4_parse("192.168.50.10", &ip));
    TEST_ASSERT_EQUAL_HEX32(0xC0A8320A, ip);
    TEST_ASSERT_EQUAL_INT(13, np_ipv4_format(ip, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("192.168.50.10", buf);
    TEST_ASSERT_TRUE(np_ipv4_parse("255.255.255.255", &ip));
    TEST_ASSERT_EQUAL_INT(15, np_ipv4_format(ip, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_ipv4_format(ip, buf, 15));
    TEST_ASSERT_FALSE(np_ipv4_parse("256.1.1.1", &ip));
    TEST_ASSERT_FALSE(np_ipv4_parse("1.2.3", &ip));
    TEST_ASSERT_FALSE(np_ipv4_parse("1.2.3.4 ", &ip));
    TEST_ASSERT_FALSE(np_ipv4_parse("1..3.4", &ip));
    TEST_ASSERT_FALSE(np_ipv4_parse("1234.1.1.1", &ip));
}

/* ---------------- RTP ---------------- */

static void test_rtp_pack_parse(void)
{
    np_rtp_header_t h = {.marker = true, .payload_type = 96, .seq = 0xABCD, .timestamp = 0x01020304,
                         .ssrc = 0xDEADBEEF}, back;
    static const uint8_t expect[12] = {0x80, 0xE0, 0xAB, 0xCD, 0x01, 0x02, 0x03, 0x04, 0xDE, 0xAD, 0xBE, 0xEF};
    uint8_t buf[16];
    size_t off;
    TEST_ASSERT_EQUAL_INT(12, np_rtp_pack(&h, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, 12);
    TEST_ASSERT_EQUAL_INT(0, np_rtp_parse(buf, 12, &back, &off));
    TEST_ASSERT_TRUE(back.marker);
    TEST_ASSERT_EQUAL_UINT8(96, back.payload_type);
    TEST_ASSERT_EQUAL_HEX16(0xABCD, back.seq);
    TEST_ASSERT_EQUAL_HEX32(0x01020304, back.timestamp);
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, back.ssrc);
    TEST_ASSERT_EQUAL_size_t(12, off);

    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_rtp_pack(&h, buf, 11));
    h.payload_type = 128;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_rtp_pack(&h, buf, sizeof buf));
    buf[0] = 0x40; /* version 1 */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_rtp_parse(buf, 12, &back, &off));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_rtp_parse(expect, 11, &back, &off));
}

static void test_rtp_parse_skips_csrc_and_extension(void)
{
    uint8_t pkt[32] = {0x91, 0x60, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, /* V2, X=1, CC=1 */
                       0xAA, 0xAA, 0xAA, 0xAA,                    /* CSRC */
                       0xBE, 0xDE, 0x00, 0x01, 1, 2, 3, 4,        /* extension, 1 word */
                       0x55};
    np_rtp_header_t h;
    size_t off;
    TEST_ASSERT_EQUAL_INT(0, np_rtp_parse(pkt, 25, &h, &off));
    TEST_ASSERT_EQUAL_size_t(24, off);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_rtp_parse(pkt, 20, &h, &off));
}

static uint32_t fake_rng(void *ctx)
{
    uint32_t *state = ctx;
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static void test_rtp_stream_sequence(void)
{
    uint32_t seed = 42, seed2 = 43;
    np_rtp_stream_t s, s2;
    np_rtp_header_t h;
    uint8_t buf[12];
    np_rtp_stream_init(&s, NP_RTP_PT_OPUS, NP_OPUS_TS_STEP_20MS, fake_rng, &seed);
    np_rtp_stream_init(&s2, NP_RTP_PT_OPUS, NP_OPUS_TS_STEP_20MS, fake_rng, &seed2);
    TEST_ASSERT_NOT_EQUAL(s.ssrc, s2.ssrc); /* a restart gets a new SSRC */

    uint16_t seq0 = s.next_seq;
    uint32_t ts0 = s.next_ts;
    for (uint32_t i = 0; i < 70000; i++) { /* crosses the 16-bit sequence wrap */
        TEST_ASSERT_EQUAL_INT(12, np_rtp_stream_next(&s, buf, sizeof buf));
        np_rtp_parse(buf, sizeof buf, &h, NULL);
        TEST_ASSERT_EQUAL(i == 0, h.marker);
        TEST_ASSERT_EQUAL_HEX16((uint16_t)(seq0 + i), h.seq);
        TEST_ASSERT_EQUAL_HEX32(ts0 + i * 960u, h.timestamp);
        TEST_ASSERT_EQUAL_HEX32(s.ssrc, h.ssrc);
    }
    uint32_t ts_before = s.next_ts;
    np_rtp_stream_skip(&s, 3);
    TEST_ASSERT_EQUAL_HEX32(ts_before + 3u * 960u, s.next_ts);
}

static void test_rtp_seq_newer(void)
{
    TEST_ASSERT_TRUE(np_rtp_seq_newer(2, 1));
    TEST_ASSERT_FALSE(np_rtp_seq_newer(1, 2));
    TEST_ASSERT_FALSE(np_rtp_seq_newer(5, 5)); /* duplicate */
    TEST_ASSERT_TRUE(np_rtp_seq_newer(0, 0xFFFF)); /* wrap */
    TEST_ASSERT_FALSE(np_rtp_seq_newer(0xFFFF, 0));
}

/* ---------------- SDP ---------------- */

static const char *study_sdp_el =
    "v=0\r\n"
    "o=- 1002 1 IN IP4 192.168.50.10\r\n"
    "s=«Χώρος» EL\r\n"
    "i=Ελληνική μεταγλώττιση\r\n"
    "c=IN IP4 239.255.10.2/1\r\n"
    "t=0 0\r\n"
    "a=recvonly\r\n"
    "a=lang:el\r\n"
    "m=audio 5006 RTP/AVP 96\r\n"
    "a=rtpmap:96 opus/48000/2\r\n"
    "a=fmtp:96 sprop-stereo=0; cbr=1\r\n"
    "a=ptime:20\r\n";

static np_sdp_params_t el_params(void)
{
    np_sdp_params_t p = {
        .session_id = 1002,
        .session_version = 1,
        .origin_ip = NP_IPV4(192, 168, 50, 10),
        .name = "«Χώρος» EL",
        .info = "Ελληνική μεταγλώττιση",
        .group = NP_IPV4(239, 255, 10, 2),
        .ttl = 1,
        .language = "ell",
        .port = 5006,
        .payload_type = 96,
        .ptime_ms = 20,
    };
    return p;
}

static void test_sdp_matches_study_example(void)
{
    char buf[512];
    np_sdp_params_t p = el_params();
    int n = np_sdp_build(&p, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(strlen(study_sdp_el), n);
    TEST_ASSERT_EQUAL_STRING(study_sdp_el, buf);
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_sdp_build(&p, buf, (size_t)n));
}

static void test_sdp_options_and_errors(void)
{
    char buf[512];
    np_sdp_params_t p = el_params();
    p.info = NULL;
    p.language = NULL;
    p.ptime_ms = 0;
    TEST_ASSERT_GREATER_THAN_INT(0, np_sdp_build(&p, buf, sizeof buf));
    TEST_ASSERT_NULL(strstr(buf, "i="));
    TEST_ASSERT_NULL(strstr(buf, "a=lang"));
    TEST_ASSERT_NULL(strstr(buf, "a=ptime"));
    p = el_params();
    p.language = "xxx";
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, buf, sizeof buf));
    p = el_params();
    p.name = "bad\r\nname";
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("en", np_lang_bcp47("eng"));
    TEST_ASSERT_EQUAL_STRING("el", np_lang_bcp47("ell"));
    TEST_ASSERT_EQUAL_STRING("zh", np_lang_bcp47("zho"));
    TEST_ASSERT_NULL(np_lang_bcp47("gre"));
}

/* ---------------- SAP ---------------- */

static void test_sap_roundtrip(void)
{
    uint8_t pkt[600];
    size_t sdp_len = strlen(study_sdp_el);
    np_sap_header_t h = {.is_delete = false, .msg_id_hash = np_sap_msg_id_hash(study_sdp_el, sdp_len),
                         .origin_ip = NP_IPV4(192, 168, 50, 10)}, back;
    const char *sdp;
    size_t got_len;
    int n = np_sap_build(&h, study_sdp_el, sdp_len, pkt, sizeof pkt);
    TEST_ASSERT_EQUAL_INT(8 + 16 + (int)sdp_len, n);
    TEST_ASSERT_EQUAL_HEX8(0x20, pkt[0]); /* V=1, IPv4, announce */
    TEST_ASSERT_EQUAL_HEX8(0x00, pkt[1]);
    TEST_ASSERT_EQUAL_HEX8(0xC0, pkt[4]);
    TEST_ASSERT_EQUAL_HEX8(0x0A, pkt[7]);
    TEST_ASSERT_EQUAL_MEMORY("application/sdp\0", &pkt[8], 16);

    TEST_ASSERT_EQUAL_INT(0, np_sap_parse(pkt, (size_t)n, &back, &sdp, &got_len));
    TEST_ASSERT_FALSE(back.is_delete);
    TEST_ASSERT_EQUAL_HEX16(h.msg_id_hash, back.msg_id_hash);
    TEST_ASSERT_EQUAL_HEX32(h.origin_ip, back.origin_ip);
    TEST_ASSERT_EQUAL_size_t(sdp_len, got_len);
    TEST_ASSERT_EQUAL_MEMORY(study_sdp_el, sdp, sdp_len);

    h.is_delete = true;
    n = np_sap_build(&h, study_sdp_el, sdp_len, pkt, sizeof pkt);
    TEST_ASSERT_EQUAL_HEX8(0x24, pkt[0]);
    TEST_ASSERT_EQUAL_INT(0, np_sap_parse(pkt, (size_t)n, &back, &sdp, &got_len));
    TEST_ASSERT_TRUE(back.is_delete);
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_sap_build(&h, study_sdp_el, sdp_len, pkt, 50));
}

static void test_sap_parse_variants_and_errors(void)
{
    /* No payload-type field, 1 word of authentication data. */
    uint8_t pkt[] = {0x20, 0x01, 0x12, 0x34, 10, 0, 0, 1, 0xA, 0xB, 0xC, 0xD, 'v', '=', '0', '\r', '\n'};
    np_sap_header_t h;
    const char *sdp;
    size_t len;
    TEST_ASSERT_EQUAL_INT(0, np_sap_parse(pkt, sizeof pkt, &h, &sdp, &len));
    TEST_ASSERT_EQUAL_size_t(5, len);
    TEST_ASSERT_EQUAL_MEMORY("v=0\r\n", sdp, 5);

    pkt[0] = 0x30; /* IPv6 */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sap_parse(pkt, sizeof pkt, &h, &sdp, &len));
    pkt[0] = 0x22; /* encrypted */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sap_parse(pkt, sizeof pkt, &h, &sdp, &len));
    pkt[0] = 0x40; /* version 2 */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sap_parse(pkt, sizeof pkt, &h, &sdp, &len));
    uint8_t wrong_type[] = {0x20, 0, 0, 1, 1, 2, 3, 4, 't', 'e', 'x', 't', 0, 'v', '=', '0'};
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sap_parse(wrong_type, sizeof wrong_type, &h, &sdp, &len));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sap_parse(wrong_type, 7, &h, &sdp, &len));
}

static void test_sap_hash_changes_with_sdp(void)
{
    char a[512], b[512];
    np_sdp_params_t p = el_params();
    int na = np_sdp_build(&p, a, sizeof a);
    p.session_version = 2;
    int nb = np_sdp_build(&p, b, sizeof b);
    uint16_t ha = np_sap_msg_id_hash(a, (size_t)na), hb = np_sap_msg_id_hash(b, (size_t)nb);
    TEST_ASSERT_NOT_EQUAL(0, ha);
    TEST_ASSERT_NOT_EQUAL(ha, hb);
    TEST_ASSERT_EQUAL_HEX16(ha, np_sap_msg_id_hash(a, (size_t)na)); /* deterministic */
    TEST_ASSERT_EQUAL_HEX16(0x29B1, np_sap_msg_id_hash("123456789", 9)); /* CRC-16/CCITT-FALSE check value */
}

/* ---------------- multicast plan ---------------- */

static void test_default_plan_is_valid(void)
{
    TEST_ASSERT_EQUAL(NP_MCAST_OK, np_mcast_check_plan(np_default_streams, NP_DEFAULT_STREAM_COUNT));
    TEST_ASSERT_EQUAL_STRING("EL", np_default_streams[1].tag);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 2), np_default_streams[1].group);
    TEST_ASSERT_EQUAL_UINT16(5006, np_default_streams[1].port);
    TEST_ASSERT_EQUAL_UINT16(5010, np_default_streams[3].port);
    TEST_ASSERT_EQUAL(NP_MCAST_OK, np_mcast_check_group(NP_SAP_GROUP));
    TEST_ASSERT_EQUAL(NP_MCAST_RESERVED_SAP, np_mcast_check_stream(NP_SAP_GROUP, 5004));

    /* The phone-only streams 5..8 (ADR-0019): with the four broadcasts one valid plan of eight. */
    np_mcast_stream_t eight[NP_DEFAULT_STREAM_COUNT + NP_DEFAULT_PHONE_STREAM_COUNT];
    memcpy(eight, np_default_streams, sizeof np_default_streams);
    memcpy(eight + NP_DEFAULT_STREAM_COUNT, np_default_phone_streams, sizeof np_default_phone_streams);
    TEST_ASSERT_EQUAL(NP_MCAST_OK, np_mcast_check_plan(eight, 8));
    TEST_ASSERT_EQUAL_STRING("P1", np_default_phone_streams[0].tag);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 5), np_default_phone_streams[0].group);
    TEST_ASSERT_EQUAL_UINT16(5012, np_default_phone_streams[0].port);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 8), np_default_phone_streams[3].group);
    TEST_ASSERT_EQUAL_UINT16(5018, np_default_phone_streams[3].port);
    eight[4].group = np_default_streams[0].group;
    TEST_ASSERT_EQUAL(NP_MCAST_DUPLICATE, np_mcast_check_plan(eight, 8));
}

static void test_group_checks(void)
{
    TEST_ASSERT_EQUAL(NP_MCAST_NOT_MULTICAST, np_mcast_check_group(NP_IPV4(192, 168, 1, 1)));
    TEST_ASSERT_EQUAL(NP_MCAST_NOT_MULTICAST, np_mcast_check_group(NP_IPV4(240, 0, 0, 1)));
    TEST_ASSERT_EQUAL(NP_MCAST_MAC_COLLISION, np_mcast_check_group(NP_IPV4(224, 0, 0, 251)));
    TEST_ASSERT_EQUAL(NP_MCAST_MAC_COLLISION, np_mcast_check_group(NP_IPV4(239, 0, 0, 5)));
    TEST_ASSERT_EQUAL(NP_MCAST_MAC_COLLISION, np_mcast_check_group(NP_IPV4(239, 128, 0, 9)));
    TEST_ASSERT_EQUAL(NP_MCAST_MAC_COLLISION, np_mcast_check_group(NP_IPV4(225, 128, 0, 1)));
    TEST_ASSERT_EQUAL(NP_MCAST_NOT_LOCAL_SCOPE, np_mcast_check_group(NP_IPV4(239, 1, 2, 3)));
    TEST_ASSERT_EQUAL(NP_MCAST_NOT_LOCAL_SCOPE, np_mcast_check_group(NP_IPV4(233, 255, 0, 1)));
    TEST_ASSERT_EQUAL(NP_MCAST_OK, np_mcast_check_group(NP_IPV4(239, 255, 0, 1)));
    TEST_ASSERT_EQUAL(NP_MCAST_ODD_PORT, np_mcast_check_stream(NP_IPV4(239, 255, 10, 1), 5005));
    TEST_ASSERT_EQUAL(NP_MCAST_ODD_PORT, np_mcast_check_stream(NP_IPV4(239, 255, 10, 1), 0));

    np_mcast_stream_t dup_port[2] = {{"A", NP_IPV4(239, 255, 10, 1), 5004}, {"B", NP_IPV4(239, 255, 10, 2), 5004}};
    TEST_ASSERT_EQUAL(NP_MCAST_DUPLICATE, np_mcast_check_plan(dup_port, 2));
    np_mcast_stream_t dup_group[2] = {{"A", NP_IPV4(239, 255, 10, 1), 5004}, {"B", NP_IPV4(239, 255, 10, 1), 5006}};
    TEST_ASSERT_EQUAL(NP_MCAST_DUPLICATE, np_mcast_check_plan(dup_group, 2));

    uint8_t mac[6];
    static const uint8_t expect[6] = {0x01, 0x00, 0x5E, 0x7F, 0x0A, 0x02};
    np_mcast_mac(NP_IPV4(239, 255, 10, 2), mac);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, mac, 6);
    TEST_ASSERT_EQUAL_STRING("ok", np_mcast_status_str(NP_MCAST_OK));
}

/* The hub's address (2026-10-26): hub_storage's test_hub_addr_rules case for case (the same rule for control.ini). */
static uint32_t ip_text(const char *s)
{
    uint32_t v = 0;
    TEST_ASSERT_TRUE_MESSAGE(np_ipv4_parse(s, &v), s);
    return v;
}

static void test_hub_addr_rule(void)
{
    const uint32_t m24 = NP_IPV4(255, 255, 255, 0);
    const char *good_ip[] = {"192.168.50.10", "10.0.0.1", "1.0.0.1", "126.255.255.254", "128.0.0.1", "169.253.1.1",
                             "169.255.1.1", "172.16.0.5", "223.255.255.254", "192.168.1.254"};
    for (size_t i = 0; i < sizeof good_ip / sizeof good_ip[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(np_hub_addr_ok(ip_text(good_ip[i]), m24, 0), good_ip[i]);
    }
    const char *bad_ip[] = {"0.0.0.0",     "0.1.2.3",   "127.0.0.1",       "127.255.255.254", "169.254.0.1",
                            "169.254.9.9", "224.0.0.1", "239.255.255.250", "240.0.0.1",       "255.255.255.254",
                            "192.168.1.0", "192.168.1.255"};
    for (size_t i = 0; i < sizeof bad_ip / sizeof bad_ip[0]; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_HUB_ADDR_BAD_IP, np_hub_addr_fault(ip_text(bad_ip[i]), m24, 0), bad_ip[i]);
    }
    for (int prefix = 0; prefix <= 32; prefix++) {
        const uint32_t m = prefix == 0 ? 0u : 0xFFFFFFFFu << (32 - prefix);
        const bool want = prefix >= 8 && prefix <= 30;
        TEST_ASSERT_EQUAL_INT_MESSAGE(want ? NP_HUB_ADDR_OK : NP_HUB_ADDR_BAD_NETMASK,
                                      np_hub_addr_fault(NP_IPV4(10, 0, 0, 1), m, 0), "prefix");
    }
    const char *bad_mask[] = {"255.0.255.0", "255.255.255.253", "0.255.255.255", "255.255.0.255", "128.0.0.0"};
    for (size_t i = 0; i < sizeof bad_mask / sizeof bad_mask[0]; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_HUB_ADDR_BAD_NETMASK,
                                      np_hub_addr_fault(NP_IPV4(10, 0, 0, 1), ip_text(bad_mask[i]), 0), bad_mask[i]);
    }
    TEST_ASSERT_TRUE(np_hub_addr_ok(NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 252), NP_IPV4(10, 0, 0, 2)));
    TEST_ASSERT_FALSE(np_hub_addr_ok(NP_IPV4(10, 0, 0, 3), NP_IPV4(255, 255, 255, 252), 0));
    TEST_ASSERT_FALSE(np_hub_addr_ok(NP_IPV4(10, 0, 0, 0), NP_IPV4(255, 0, 0, 0), 0));
    TEST_ASSERT_TRUE(np_hub_addr_ok(NP_IPV4(10, 0, 1, 0), NP_IPV4(255, 255, 0, 0), 0)); /* .0 can be a host */

    const uint32_t hub = NP_IPV4(192, 168, 50, 10);
    TEST_ASSERT_TRUE(np_hub_addr_ok(hub, m24, 0));
    TEST_ASSERT_TRUE(np_hub_addr_ok(hub, m24, NP_IPV4(192, 168, 50, 1)));
    TEST_ASSERT_TRUE(np_hub_addr_ok(hub, m24, NP_IPV4(192, 168, 50, 254)));
    const uint32_t bad_gw[] = {hub, NP_IPV4(192, 168, 50, 0), NP_IPV4(192, 168, 50, 255), NP_IPV4(192, 168, 51, 1),
                               NP_IPV4(10, 0, 0, 1), NP_IPV4(255, 255, 255, 255)};
    for (size_t i = 0; i < sizeof bad_gw / sizeof bad_gw[0]; i++) {
        TEST_ASSERT_EQUAL_INT(NP_HUB_ADDR_BAD_GATEWAY, np_hub_addr_fault(hub, m24, bad_gw[i]));
    }
    TEST_ASSERT_EQUAL_INT(NP_HUB_ADDR_BAD_GATEWAY,
                          np_hub_addr_fault(NP_IPV4(169, 1, 1, 1), NP_IPV4(255, 0, 0, 0), NP_IPV4(169, 254, 0, 1)));

    /* The order: the address's range, the mask, the address in the subnet, the gateway. */
    TEST_ASSERT_EQUAL_INT(NP_HUB_ADDR_BAD_IP, np_hub_addr_fault(NP_IPV4(127, 0, 0, 1), NP_IPV4(255, 0, 255, 0), 1));
    TEST_ASSERT_EQUAL_INT(NP_HUB_ADDR_BAD_NETMASK, np_hub_addr_fault(NP_IPV4(10, 0, 0, 255), NP_IPV4(255, 0, 255, 0), 1));
    TEST_ASSERT_EQUAL_INT(NP_HUB_ADDR_BAD_IP, np_hub_addr_fault(NP_IPV4(10, 0, 0, 255), m24, NP_IPV4(1, 2, 3, 4)));

    TEST_ASSERT_EQUAL_STRING("ok", np_hub_addr_fault_name(NP_HUB_ADDR_OK));
    TEST_ASSERT_EQUAL_STRING("ip", np_hub_addr_fault_name(NP_HUB_ADDR_BAD_IP));
    TEST_ASSERT_EQUAL_STRING("netmask", np_hub_addr_fault_name(NP_HUB_ADDR_BAD_NETMASK));
    TEST_ASSERT_EQUAL_STRING("gateway", np_hub_addr_fault_name(NP_HUB_ADDR_BAD_GATEWAY));
    TEST_ASSERT_NULL(np_hub_addr_fault_name(4));
}

void run_net_proto_vector_tests(void);    /* test_vectors.c */
void run_net_proto_sdp_parse_tests(void); /* test_sdp_parse.c */
void run_net_proto_direct_tests(void);    /* test_direct.c */
void run_net_proto_laptop_tests(void);    /* test_laptop.c */
void run_net_proto_quality_tests(void);   /* test_quality.c */
void run_net_proto_caption_tests(void);   /* test_captions.c */
void run_net_proto_encsrc_tests(void);    /* test_encsrc.c */

void run_net_proto_tests(void)
{
    RUN_TEST(test_ipv4_parse_format);
    RUN_TEST(test_rtp_pack_parse);
    RUN_TEST(test_rtp_parse_skips_csrc_and_extension);
    RUN_TEST(test_rtp_stream_sequence);
    RUN_TEST(test_rtp_seq_newer);
    RUN_TEST(test_sdp_matches_study_example);
    RUN_TEST(test_sdp_options_and_errors);
    RUN_TEST(test_sap_roundtrip);
    RUN_TEST(test_sap_parse_variants_and_errors);
    RUN_TEST(test_sap_hash_changes_with_sdp);
    RUN_TEST(test_default_plan_is_valid);
    RUN_TEST(test_group_checks);
    RUN_TEST(test_hub_addr_rule);
    run_net_proto_sdp_parse_tests();
    run_net_proto_direct_tests();
    run_net_proto_laptop_tests();
    run_net_proto_quality_tests();
    run_net_proto_caption_tests();
    run_net_proto_encsrc_tests();
    run_net_proto_vector_tests();
}
