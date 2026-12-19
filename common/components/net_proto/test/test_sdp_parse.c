/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* np_sdp_parse(): the study example, everything np_sdp_build writes, and SDPs of other senders. */
#include "net_proto.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

/* The study's example (p.35), byte for byte as np_sdp_build writes it (test_net_proto.c). */
static const char *study =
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

static void test_sdp_parse_study_example(void)
{
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(study, strlen(study), &d));
    TEST_ASSERT_EQUAL_UINT64(1002, d.session_id);
    TEST_ASSERT_EQUAL_UINT64(1, d.session_version);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(192, 168, 50, 10), d.origin_ip);
    TEST_ASSERT_EQUAL_STRING("«Χώρος» EL", d.name);
    TEST_ASSERT_EQUAL_STRING("Ελληνική μεταγλώττιση", d.info);
    TEST_ASSERT_EQUAL_STRING("el", d.lang);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 2), d.group);
    TEST_ASSERT_EQUAL_UINT8(1, d.ttl);
    TEST_ASSERT_EQUAL_UINT16(5006, d.port);
    TEST_ASSERT_EQUAL_UINT8(96, d.payload_type);
    TEST_ASSERT_EQUAL_STRING("opus", d.encoding);
    TEST_ASSERT_EQUAL_UINT32(48000, d.clock_hz);
    TEST_ASSERT_EQUAL_UINT8(2, d.channels);
    TEST_ASSERT_EQUAL_UINT16(20, d.ptime_ms);
}

/* Build with np_sdp_build, parse back: every parameter must come back. */
static void roundtrip(const np_sdp_params_t *p)
{
    char sdp[NP_SAP_MAX_LEN];
    np_sdp_desc_t d;
    int n = np_sdp_build(p, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(sdp, (size_t)n, &d), sdp);
    TEST_ASSERT_EQUAL_UINT64(p->session_id, d.session_id);
    TEST_ASSERT_EQUAL_UINT64(p->session_version, d.session_version);
    TEST_ASSERT_EQUAL_HEX32(p->origin_ip, d.origin_ip);
    TEST_ASSERT_EQUAL_STRING(p->name, d.name);
    TEST_ASSERT_EQUAL_STRING(p->info != NULL ? p->info : "", d.info);
    TEST_ASSERT_EQUAL_STRING(p->language != NULL ? np_lang_bcp47(p->language) : "", d.lang);
    TEST_ASSERT_EQUAL_HEX32(p->group, d.group);
    TEST_ASSERT_EQUAL_UINT8(p->ttl, d.ttl);
    TEST_ASSERT_EQUAL_UINT16(p->port, d.port);
    TEST_ASSERT_EQUAL_UINT8(p->payload_type, d.payload_type);
    TEST_ASSERT_EQUAL_STRING("opus", d.encoding);
    TEST_ASSERT_EQUAL_UINT32(48000, d.clock_hz);
    TEST_ASSERT_EQUAL_UINT8(2, d.channels);
    TEST_ASSERT_EQUAL_UINT16(p->ptime_ms, d.ptime_ms);
    TEST_ASSERT_EQUAL_STRING(p->venue_wifi != NULL ? p->venue_wifi : "", d.venue_wifi);
    TEST_ASSERT_EQUAL_STRING(p->venue_name != NULL ? p->venue_name : "", d.venue_name);
    TEST_ASSERT_EQUAL_STRING(p->venue_url != NULL ? p->venue_url : "", d.venue_url);
    TEST_ASSERT_EQUAL_UINT16(p->direct_port, d.direct_port);
    TEST_ASSERT_EQUAL_UINT16(p->presentation_ms, d.presentation_ms);
    TEST_ASSERT_EQUAL_STRING(p->title != NULL ? p->title : "", d.title);
    TEST_ASSERT_EQUAL(p->phone_only, d.phone_only);
    TEST_ASSERT_EQUAL(p->channels == 2, d.sprop_stereo);
    TEST_ASSERT_EQUAL_UINT8(p->role, d.role);
    TEST_ASSERT_EQUAL_STRING(p->orig_lang != NULL ? p->orig_lang : "", d.orig_lang);
}

static void test_sdp_parse_roundtrip_np_sdp_build(void)
{
    static const char *names[4] = {"Cinema INT", "Cinema EL", "Cinema AD", "Cinema KIDS"};
    static const char *langs[4] = {"eng", "ell", "ell", "ell"};
    for (int i = 0; i < NP_DEFAULT_STREAM_COUNT; i++) {
        np_sdp_params_t p = {.session_id = 1001u + (uint32_t)i, .session_version = 1,
                             .origin_ip = NP_IPV4(192, 168, 1, 37), .name = names[i], .info = "Ελληνικά",
                             .group = np_default_streams[i].group, .ttl = 1, .language = langs[i],
                             .port = np_default_streams[i].port, .payload_type = 96, .ptime_ms = 20};
        roundtrip(&p);
    }
    np_sdp_params_t p = {.session_id = 0xFFFFFFFFu, .session_version = 4000000000u,
                         .origin_ip = NP_IPV4(10, 0, 0, 5), .name = "x", .info = NULL, .group = NP_IPV4(239, 255, 0, 1),
                         .ttl = 255, .language = NULL, .port = 65534, .payload_type = 127, .ptime_ms = 0};
    roundtrip(&p);
    p.info = "";
    p.language = "zho";
    p.ttl = 0;
    p.payload_type = 0;
    p.ptime_ms = 60;
    roundtrip(&p);
}

static void test_sdp_parse_other_senders(void)
{
    np_sdp_desc_t d;
    /* LF only, media-level c= and a=lang override the session's, two formats (the first counts),
     * an rtpmap for another format, a 64-bit NTP session id, a trailing NUL. */
    const char lf[] = "v=0\no=user 3908236800123456789 3908236800 IN IP4 10.1.2.3\ns=X\ni=session info\n"
                      "c=IN IP4 239.255.1.1/16\nt=0 0\na=lang:en\na=ptime:40\n"
                      "m=audio 5008/2 RTP/AVP 97 96\ni=media info\nc=IN IP4 239.255.10.3/1/2\na=lang:el\n"
                      "a=rtpmap:96 opus/48000/2\na=rtpmap:97 L16/44100\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(lf, sizeof lf, &d)); /* sizeof: includes the NUL */
    TEST_ASSERT_EQUAL_UINT64(3908236800123456789ull, d.session_id);
    TEST_ASSERT_EQUAL_UINT64(3908236800ull, d.session_version);
    TEST_ASSERT_EQUAL_STRING("session info", d.info);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 3), d.group);
    TEST_ASSERT_EQUAL_UINT8(1, d.ttl);
    TEST_ASSERT_EQUAL_STRING("el", d.lang);
    TEST_ASSERT_EQUAL_UINT16(40, d.ptime_ms); /* session value, the audio section has none */
    TEST_ASSERT_EQUAL_UINT16(5008, d.port);
    TEST_ASSERT_EQUAL_UINT8(97, d.payload_type);
    TEST_ASSERT_EQUAL_STRING("L16", d.encoding);
    TEST_ASSERT_EQUAL_UINT32(44100, d.clock_hz);
    TEST_ASSERT_EQUAL_UINT8(1, d.channels); /* no /channels: 1 */

    /* A video section and an RTP/SAVP audio section first, a second RTP/AVP audio section after:
     * only the first RTP/AVP audio section counts; media i= fills in when the session has none. */
    const char *multi = "v=0\r\no=- 7 8 IN IP4 10.0.0.9\r\ns=Multi\r\nt=0 0\r\n"
                        "m=video 6000 RTP/AVP 98\r\nc=IN IP4 239.255.20.1/1\r\ni=video\r\na=lang:fr\r\n"
                        "a=rtpmap:98 H264/90000\r\n"
                        "m=audio 6002 RTP/SAVP 96\r\nc=IN IP4 239.255.20.2/1\r\na=lang:de\r\n"
                        "m=audio 6004 RTP/AVP 96\r\nc=IN IP4 239.255.20.3/2\r\ni=audio\r\na=rtpmap:96 opus/48000/2\r\n"
                        "a=ptime:20\r\n"
                        "m=audio 6006 RTP/AVP 0\r\nc=IN IP4 239.255.20.4/1\r\na=lang:it\r\na=ptime:10\r\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(multi, strlen(multi), &d));
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 20, 3), d.group);
    TEST_ASSERT_EQUAL_UINT8(2, d.ttl);
    TEST_ASSERT_EQUAL_UINT16(6004, d.port);
    TEST_ASSERT_EQUAL_UINT8(96, d.payload_type);
    TEST_ASSERT_EQUAL_STRING("audio", d.info);
    TEST_ASSERT_EQUAL_STRING("", d.lang);
    TEST_ASSERT_EQUAL_UINT16(20, d.ptime_ms);
    TEST_ASSERT_EQUAL_STRING("opus", d.encoding);

    /* No rtpmap (static payload type), bad rtpmap/ptime values are ignored, not fatal. */
    const char *bare = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 0\r\n"
                       "a=rtpmap:0 PCMU\r\na=rtpmap:0 /8000\r\na=rtpmap:0 PCMU/x\r\na=rtpmap:0 PCMU/8000/0\r\n"
                       "a=ptime:abc\r\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(bare, strlen(bare), &d));
    TEST_ASSERT_EQUAL_STRING("", d.name);
    TEST_ASSERT_EQUAL_UINT8(0, d.ttl);
    TEST_ASSERT_EQUAL_STRING("", d.encoding);
    TEST_ASSERT_EQUAL_UINT32(0, d.clock_hz);
    TEST_ASSERT_EQUAL_UINT8(0, d.channels);
    TEST_ASSERT_EQUAL_UINT16(0, d.ptime_ms);
}

static void test_sdp_parse_cuts_text_at_char_boundary(void)
{
    char sdp[600], name[300];
    np_sdp_desc_t d;
    for (size_t i = 0; i < 150; i++) { /* 150 x "α" = 300 bytes */
        name[2 * i] = (char)0xCE;
        name[2 * i + 1] = (char)0xB1;
    }
    int n = snprintf(sdp, sizeof sdp, "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\ns=%.*s\r\nc=IN IP4 239.255.10.1/1\r\n"
                     "m=audio 5004 RTP/AVP 96\r\na=lang:%s\r\n", 300, name, "abcdefghijklmnopqrstuvwxyz");
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_size_t(NP_SDP_TEXT_MAX - 2, strlen(d.name)); /* 127 bytes do not fit 64 letters: 126 */
    TEST_ASSERT_EQUAL_MEMORY(name, d.name, NP_SDP_TEXT_MAX - 2);
    TEST_ASSERT_EQUAL_STRING("abcdefghijklmno", d.lang);
}

static void test_sdp_parse_rejects_malformed(void)
{
    static const char *bad[] = {
        "",
        "\r\n",
        "o=- 1 1 IN IP4 1.2.3.4\r\nv=0\r\n",                                               /* v= not first */
        "v=1\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n", /* version */
        "v=0\r\nv=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\ns=x\r\nm=audio 5004 RTP/AVP 96\r\n",               /* no c= */
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nm=video 5000 RTP/AVP 96\r\nc=IN IP4 239.255.10.1\r\n"
        "m=audio 5004 RTP/AVP 96\r\n",                                                      /* c= only for video */
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\n",                       /* no m=audio */
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/SAVP 96\r\n",
        "v=0\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",                      /* no o= */
        "v=0\r\no=- 1 1 IN IP6 ::1\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- x 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4 extra\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 99999999999999999999 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/256\r\nm=audio 5004 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 70000 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 0 RTP/AVP 96\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 128\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP\r\n",
        "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\nm=audio 5004 RTP/AVP 96\r\n"
        "c=IN IP4 bad\r\n",                                                                 /* bad media c= */
        "v=0\r\nbogus\r\n",
        "v=0\r\nS=x\r\n",
    };
    np_sdp_desc_t d;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memset(&d, 0x55, sizeof d);
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_MALFORMED, np_sdp_parse(bad[i], strlen(bad[i]), &d), bad[i]);
        TEST_ASSERT_EQUAL_UINT16(0, d.port); /* zeroed on error */
    }
    /* Not NUL-terminated: the parser stops at len. */
    char buf[64];
    memset(buf, 'x', sizeof buf);
    memcpy(buf, study, 5);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(buf, 5, &d));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(NULL, 5, &d));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(study, strlen(study), NULL));
    /* The study SDP cut anywhere before the format of its m= line is malformed ("RTP/AVP 9" would be
     * a valid format 9); cut right after the m= line it parses. */
    size_t m_end = (size_t)(strstr(study, "m=audio") - study) + strlen("m=audio 5006 RTP/AVP 96");
    for (size_t n = 0; n + 1 < m_end; n++) {
        TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(study, n, &d));
    }
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(study, m_end, &d));
    TEST_ASSERT_EQUAL_UINT8(96, d.payload_type);
    TEST_ASSERT_EQUAL_STRING("", d.encoding);
}

/* ---------------- Venue details (ADR-0012) ---------------- */

static bool ok(np_venue_field_t f, const char *s)
{
    return np_venue_ok(f, s, strlen(s));
}

static void test_venue_ok_values(void)
{
    char s[200];
    TEST_ASSERT_TRUE(ok(NP_VENUE_WIFI, NP_VENUE_WIFI_DEFAULT));
    TEST_ASSERT_TRUE(ok(NP_VENUE_NAME, NP_VENUE_NAME_DEFAULT));
    TEST_ASSERT_TRUE(ok(NP_VENUE_URL, NP_VENUE_URL_DEFAULT));
    TEST_ASSERT_TRUE(ok(NP_VENUE_NAME, "Φεστιβάλ EcoFrames, Αθήνα"));
    TEST_ASSERT_TRUE(ok(NP_VENUE_WIFI, " Cinema "));   /* spaces count as they are */
    TEST_ASSERT_TRUE(ok(NP_VENUE_WIFI, "Σινεμά 🎬")); /* 4-byte UTF-8 */
    TEST_ASSERT_FALSE(ok(NP_VENUE_WIFI, ""));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_WIFI, NULL, 3));
    TEST_ASSERT_FALSE(np_venue_ok((np_venue_field_t)7, "x", 1));
    /* Limits are bytes: 32 ASCII letters fit a Wi-Fi name, 16 Greek letters (32 bytes) too, 17 do not. */
    memset(s, 'w', 33);
    TEST_ASSERT_TRUE(np_venue_ok(NP_VENUE_WIFI, s, 32));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_WIFI, s, 33));
    TEST_ASSERT_TRUE(np_venue_ok(NP_VENUE_NAME, s, 33));
    for (int i = 0; i < 17; i++) {
        s[2 * i] = (char)0xCE, s[2 * i + 1] = (char)0xB1; /* α */
    }
    TEST_ASSERT_TRUE(np_venue_ok(NP_VENUE_WIFI, s, 32));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_WIFI, s, 34));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_WIFI, s, 31)); /* cut inside a letter */
    memset(s, 'n', 65);
    TEST_ASSERT_TRUE(np_venue_ok(NP_VENUE_NAME, s, 64));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_NAME, s, 65));
    /* Not UTF-8, or control characters. */
    static const char *bad_text[] = {
        "tab\there", "new\nline", "del\x7f", "\x80", "\xc3", "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80",
        "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xff", "c1 \xc2\x85", "\xce\xb1\xce",
    };
    for (size_t i = 0; i < sizeof bad_text / sizeof bad_text[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(ok(NP_VENUE_NAME, bad_text[i]), bad_text[i]);
        TEST_ASSERT_FALSE_MESSAGE(ok(NP_VENUE_WIFI, bad_text[i]), bad_text[i]);
    }
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_NAME, "a\0b", 3)); /* a NUL inside */
    TEST_ASSERT_TRUE(ok(NP_VENUE_NAME, "\xc2\xa0\xef\xbf\xbd\xf0\x9f\x8e\xac")); /* U+00A0, U+FFFD, U+1F3AC */
    /* The page. */
    static const char *good_url[] = {
        "https://ecoframes.gr", "http://ecoframes.gr/", "https://ecoframes.gr/el/program?day=3#films",
        "http://192.168.1.10:8080/", "https://xn--hxajbheg2az3al.xn--qxam/", "http://a", "https://ecoframes.gr/%CE%B1",
        "http://[fe80::1]/", "http://user@host/~x;a=1,b=2!$&'()*+",
    };
    for (size_t i = 0; i < sizeof good_url / sizeof good_url[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(ok(NP_VENUE_URL, good_url[i]), good_url[i]);
    }
    static const char *bad_url[] = {
        "ecoframes.gr", "HTTP://ecoframes.gr", "Https://ecoframes.gr", "ftp://ecoframes.gr", "javascript:alert(1)",
        "file:///etc/passwd", "intent://x#Intent;end", "tel:+30210", "http://", "https://", "http:///path",
        "http://?q", "http://#x", "http:/ecoframes.gr", "http://eco frames.gr", "http://ecoframes.gr/\xce\xb1",
        "http://ecoframes.gr/<script>", "http://ecoframes.gr/\"", "http://ecoframes.gr/a\\b", "http://x/{}",
        "http://x/|", "http://x/^", "http://x/`", "http://x/\t",
    };
    for (size_t i = 0; i < sizeof bad_url / sizeof bad_url[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(ok(NP_VENUE_URL, bad_url[i]), bad_url[i]);
    }
    int n = snprintf(s, sizeof s, "https://ecoframes.gr/");
    memset(s + n, 'p', sizeof s - (size_t)n);
    TEST_ASSERT_TRUE(np_venue_ok(NP_VENUE_URL, s, NP_VENUE_URL_MAX));
    TEST_ASSERT_FALSE(np_venue_ok(NP_VENUE_URL, s, NP_VENUE_URL_MAX + 1));
    TEST_ASSERT_TRUE(ok(NP_VENUE_NAME, "HTTP://not a page, a name")); /* the checks are per field */
    TEST_ASSERT_FALSE(ok(NP_VENUE_URL, NP_VENUE_WIFI_DEFAULT));
}

static np_sdp_params_t venue_params(void)
{
    np_sdp_params_t p = {.session_id = 1002, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = "«Χώρος» EL", .info = "Ελληνική μεταγλώττιση", .group = NP_IPV4(239, 255, 10, 2),
                         .ttl = 1, .language = "ell", .port = 5006, .payload_type = 96, .ptime_ms = 20,
                         .venue_wifi = NP_VENUE_WIFI_DEFAULT, .venue_name = NP_VENUE_NAME_DEFAULT,
                         .venue_url = NP_VENUE_URL_DEFAULT};
    return p;
}

static void test_venue_build_and_read(void)
{
    char sdp[768];
    np_sdp_params_t p = venue_params();
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_STRING("v=0\r\n"
                             "o=- 1002 1 IN IP4 192.168.50.10\r\n"
                             "s=«Χώρος» EL\r\n"
                             "i=Ελληνική μεταγλώττιση\r\n"
                             "c=IN IP4 239.255.10.2/1\r\n"
                             "t=0 0\r\n"
                             "a=recvonly\r\n"
                             "a=lang:el\r\n"
                             "a=x-venue-wifi:Cinema Wi-Fi\r\n"
                             "a=x-venue-name:EcoFrames\r\n"
                             "a=x-venue-url:http://ecoframes.gr\r\n"
                             "m=audio 5006 RTP/AVP 96\r\n"
                             "a=rtpmap:96 opus/48000/2\r\n"
                             "a=fmtp:96 sprop-stereo=0; cbr=1\r\n"
                             "a=ptime:20\r\n",
                             sdp);
    TEST_ASSERT_EQUAL_INT((int)strlen(study) + 90, n); /* the defaults add 90 bytes */
    roundtrip(&p);

    /* NULL and "" omit the lines: the study example stays byte for byte what it was. */
    p.venue_wifi = NULL;
    p.venue_name = "";
    p.venue_url = NULL;
    n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_STRING(study, sdp);
    roundtrip(&p);

    /* Each one alone, Greek and 4-byte UTF-8, and each at its limit. */
    p = venue_params();
    p.venue_wifi = NULL;
    p.venue_name = "Θερινός Κινηματογράφος «Αίγλη» 🎬";
    p.venue_url = NULL;
    roundtrip(&p);
    char wifi[NP_VENUE_WIFI_MAX + 1], name[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(name, 'N', NP_VENUE_NAME_MAX), name[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    p.venue_wifi = wifi, p.venue_name = name, p.venue_url = url;
    roundtrip(&p);
}

static void test_venue_build_refuses_bad_values(void)
{
    char sdp[768], longer[NP_VENUE_NAME_MAX + 2];
    memset(longer, 'x', sizeof longer - 1), longer[sizeof longer - 1] = '\0';
    for (int k = 0; k < 7; k++) {
        np_sdp_params_t p = venue_params();
        switch (k) {
            case 0: p.venue_wifi = "33 bytes are one too many, sorry!"; break;
            case 1: p.venue_wifi = "Cinema\r\nWi-Fi"; break;
            case 2: p.venue_name = longer; break;
            case 3: p.venue_name = "\xff"; break;
            case 4: p.venue_url = "ecoframes.gr"; break;
            case 5: p.venue_url = "javascript:alert(1)"; break;
            default: p.venue_url = "https://eco frames.gr"; break;
        }
        TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
    }
}

static void test_venue_read_rules(void)
{
    np_sdp_desc_t d;
    /* Session level only; a later valid line replaces an earlier one; empty, too long, not UTF-8, another or an
     * uppercase scheme, a missing colon, another case of the name: ignored, the SDP still reads. */
    const char *s = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\ns=x\r\nc=IN IP4 239.255.10.1/1\r\n"
                    "a=x-venue-wifi:First\r\n"
                    "a=x-venue-wifi:Second\r\n"
                    "a=x-venue-wifi:\r\n"
                    "a=x-venue-wifi:this name is far too long for any Wi-Fi\r\n"
                    "a=x-venue-name:Old\r\n"
                    "a=x-venue-name:\xc3\r\n"
                    "a=X-venue-name:Case\r\n"
                    "a=x-venue-name Colonless\r\n"
                    "a=x-venue-url:HTTP://upper.example\r\n"
                    "a=x-venue-url:javascript:alert(1)\r\n"
                    "m=audio 5004 RTP/AVP 96\r\n"
                    "a=x-venue-name:Media level\r\n"
                    "a=x-venue-url:https://media.example\r\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(s, strlen(s), &d));
    TEST_ASSERT_EQUAL_STRING("Second", d.venue_wifi);
    TEST_ASSERT_EQUAL_STRING("Old", d.venue_name);
    TEST_ASSERT_EQUAL_STRING("", d.venue_url);
    TEST_ASSERT_EQUAL_UINT16(5004, d.port);

    /* Absent: "" (the app keeps what it remembered, or its built-in defaults). */
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(study, strlen(study), &d));
    TEST_ASSERT_EQUAL_STRING("", d.venue_wifi);
    TEST_ASSERT_EQUAL_STRING("", d.venue_name);
    TEST_ASSERT_EQUAL_STRING("", d.venue_url);

    /* LF line ends, a value at its limit, a value ending in a space (kept), a malformed SDP zeroes them. */
    const char *lf = "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=x-venue-wifi:WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW\n"
                     "a=x-venue-name:Cinema \nm=audio 5004 RTP/AVP 96\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(lf, strlen(lf), &d));
    TEST_ASSERT_EQUAL_size_t(NP_VENUE_WIFI_MAX, strlen(d.venue_wifi));
    TEST_ASSERT_EQUAL_STRING("Cinema ", d.venue_name);
    const char *bad = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\na=x-venue-wifi:Cinema Wi-Fi\r\n";
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(bad, strlen(bad), &d));
    TEST_ASSERT_EQUAL_STRING("", d.venue_wifi);
}

/* The largest SDP net_mcast can write (Broadcast Name 32 bytes, Program_Info 63, a 10-digit session version,
 * the three venue limits) fits one SAP packet of at most NP_SAP_MAX_LEN bytes. */
static void test_venue_largest_sap_fits(void)
{
    char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1004, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url};
    char sdp[768];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(589, n); /* docs/multicast.md "Venue details": Size */
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(613, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    roundtrip(&p);
}

/* ---------------- Presentation time (ADR-0015, added 2026-09-30) ---------------- */

static np_sdp_params_t el_params(void)
{
    np_sdp_params_t p = {.session_id = 1002, .session_version = 2, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = "Cinema EL", .group = NP_IPV4(239, 255, 10, 2), .ttl = 1, .language = "ell",
                         .port = 5006, .payload_type = NP_RTP_PT_OPUS, .ptime_ms = 20,
                         .venue_wifi = NP_VENUE_WIFI_DEFAULT, .venue_name = NP_VENUE_NAME_DEFAULT,
                         .venue_url = NP_VENUE_URL_DEFAULT, .direct_port = NP_DIRECT_PORT_DEFAULT};
    return p;
}

/* The line sits after a=x-direct and before m=; 0 writes the SDP exactly as before the addition. */
static void test_presentation_build_and_read(void)
{
    np_sdp_params_t p = el_params();
    char before[768], with[768];
    int n0 = np_sdp_build(&p, before, sizeof before);
    TEST_ASSERT_GREATER_THAN_INT(0, n0);
    TEST_ASSERT_NULL(strstr(before, "x-presentation"));

    p.presentation_ms = 468;
    int n1 = np_sdp_build(&p, with, sizeof with);
    TEST_ASSERT_EQUAL_INT(n0 + (int)strlen("a=x-presentation:468\r\n"), n1);
    const char *line = strstr(with, "a=x-direct:5000\r\na=x-presentation:468\r\nm=audio 5006 RTP/AVP 96\r\n");
    TEST_ASSERT_NOT_NULL(line);
    /* Everything else is unchanged: the SDP without the line is the SDP of presentation_ms 0. */
    size_t head = (size_t)(line - with) + strlen("a=x-direct:5000\r\n");
    TEST_ASSERT_EQUAL_MEMORY(before, with, head);
    TEST_ASSERT_EQUAL_STRING(before + head, with + head + strlen("a=x-presentation:468\r\n"));
    roundtrip(&p);

    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(before, (size_t)n0, &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.presentation_ms); /* absent: behave as before */
    TEST_ASSERT_EQUAL_UINT16(NP_DIRECT_PORT_DEFAULT, d.direct_port);

    p.direct_port = 0; /* without direct copies: after the venue lines */
    TEST_ASSERT_GREATER_THAN_INT(0, np_sdp_build(&p, with, sizeof with));
    TEST_ASSERT_NOT_NULL(strstr(with, "a=x-venue-url:http://ecoframes.gr\r\na=x-presentation:468\r\nm=audio"));
    roundtrip(&p);
}

static void test_presentation_build_limits(void)
{
    np_sdp_params_t p = el_params();
    char sdp[768];
    p.presentation_ms = 1;
    roundtrip(&p);
    p.presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS;
    roundtrip(&p);
    p.presentation_ms = (uint16_t)(NP_PRESENTATION_MAX_MS + 1u);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
    p.presentation_ms = 65535;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
}

static uint16_t read_p(const char *attr_lines, bool media_level)
{
    char sdp[512];
    snprintf(sdp, sizeof sdp, "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n%sm=audio 5004 RTP/AVP 96\r\n%s",
             media_level ? "" : attr_lines, media_level ? attr_lines : "");
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(sdp, strlen(sdp), &d), sdp);
    return d.presentation_ms;
}

static void test_presentation_read_rules(void)
{
    TEST_ASSERT_EQUAL_UINT16(468, read_p("a=x-presentation:468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:468\r\n", true)); /* media level */
    TEST_ASSERT_EQUAL_UINT16(1, read_p("a=x-presentation:1\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(5000, read_p("a=x-presentation:5000\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:0\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:5001\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:99999999999999999999999\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(468, read_p("a=x-presentation:468 reserved tokens\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(480, read_p("a=x-presentation:\t480\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:+468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:-468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:468ms\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:0.5\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentation:\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=X-Presentation:468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(0, read_p("a=x-presentations:468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(468, read_p("a=x-presentation:400\r\na=x-presentation:468\r\n", false));
    TEST_ASSERT_EQUAL_UINT16(468, read_p("a=x-presentation:468\r\na=x-presentation:bad\r\n", false));
    /* The other session attributes still read beside it. */
    np_sdp_desc_t d;
    const char *sdp = "v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.1\na=lang:el\na=x-direct:5000\n"
                      "a=x-presentation:468\na=ptime:20\nm=audio 5004 RTP/AVP 96\n";
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, strlen(sdp), &d));
    TEST_ASSERT_EQUAL_UINT16(468, d.presentation_ms);
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);
    TEST_ASSERT_EQUAL_STRING("el", d.lang);
    TEST_ASSERT_EQUAL_UINT16(20, d.ptime_ms);
    /* A malformed SDP reads nothing. */
    const char *bad = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\na=x-presentation:468\r\n";
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(bad, strlen(bad), &d));
    TEST_ASSERT_EQUAL_UINT16(0, d.presentation_ms);
}

/* The largest SDP net_mcast can write with the venue limits, a=x-direct:65535 and a=x-presentation:5000 still
 * fits one SAP packet of at most NP_SAP_MAX_LEN bytes (docs/multicast.md "Presentation time": Size). */
static void test_presentation_largest_sap_fits(void)
{
    char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1004, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url, .direct_port = 65535,
                         .presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS};
    char sdp[768];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(630, n);
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(654, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    roundtrip(&p);
}

/* ---------------- Film title (added 2026-10-02) ---------------- */

/* np_title_clean of a string literal of n bytes (NULs included). */
static int clean(const char *in, size_t n, char *out)
{
    return np_title_clean(in, n, out, NP_TITLE_MAX + 1);
}

#define CLEAN_IS(want, lit)                                                                                       \
    do {                                                                                                          \
        char out_[NP_TITLE_MAX + 1];                                                                              \
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)strlen(want), clean(lit, sizeof(lit) - 1, out_), lit);                 \
        TEST_ASSERT_EQUAL_STRING_MESSAGE(want, out_, lit);                                                        \
    } while (0)

static void test_title_clean_rules(void)
{
    CLEAN_IS("Hello World", "  Hello\r\n World \t");
    CLEAN_IS("A B", "A\0B");                     /* NUL */
    CLEAN_IS("A B", "A\x7f" "B");                /* DEL */
    CLEAN_IS("A B", "A\xC2\x85" "B");            /* NEL, a C1 control */
    CLEAN_IS("A B", "A\xE2\x80\xA8\xE2\x80\xA9" "B"); /* U+2028, U+2029 */
    CLEAN_IS("A B", "A \x01 \x1f B");            /* controls and spaces: one space */
    CLEAN_IS("A\xC2\xA0\xC2\xA0" "B", "A\xC2\xA0\xC2\xA0" "B"); /* no-break spaces are kept */
    CLEAN_IS("\xCE\xA4\xCE\xBF \xCE\x94\xCE\xAC\xCF\x83\xCE\xBF\xCF\x82", "\xCE\xA4\xCE\xBF \xCE\x94\xCE\xAC\xCF\x83\xCE\xBF\xCF\x82");
    CLEAN_IS("\xF0\x9F\x8E\xAC Film", "\xF0\x9F\x8E\xAC Film"); /* a 4-byte character */
    /* Broken UTF-8: one U+FFFD per maximal subpart. */
    CLEAN_IS("\xEF\xBF\xBD" "A", "\xE2\x82" "A");               /* a cut-off 3-byte sequence */
    CLEAN_IS("\xEF\xBF\xBD\xEF\xBF\xBD", "\xC0\xAF");           /* an overlong form: two */
    CLEAN_IS("\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" "x", "\xED\xA0\x80" "x"); /* a surrogate */
    CLEAN_IS("\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", "\xF4\x90\x80\x80"); /* above U+10FFFF */
    CLEAN_IS("\xEF\xBF\xBD", "\xF0\x9F\x8E");                   /* a cut-off 4-byte sequence at the end */
    CLEAN_IS("\xEF\xBF\xBD" "A\xEF\xBF\xBD", "\x80" "A\xFF");   /* a stray continuation byte, FF */
    CLEAN_IS("\xEF\xBF\xBD", "\xE9");                          /* Latin-1 "e acute" */
    /* Nothing left: no title. */
    CLEAN_IS("", "");
    CLEAN_IS("", " \r\n\t ");
    char out[NP_TITLE_MAX + 1];
    TEST_ASSERT_EQUAL_INT(0, np_title_clean(NULL, 5, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_title_clean("A", 1, out, NP_TITLE_MAX));
}

/* Above 160 bytes: cut after a whole character with room for the ellipsis, never splitting one. */
static void test_title_clean_cut(void)
{
    static const char *const chars[] = {"a", "\xCE\xB1", "\xE2\x82\xAC", "\xF0\x9F\x8E\xAC"}; /* a, alpha, euro, clapper */
    for (size_t c = 0; c < 4; c++) {
        size_t w = c + 1;
        for (size_t total = NP_TITLE_MAX - 8; total <= NP_TITLE_MAX + 8; total++) {
            char in[NP_TITLE_MAX + 16], out[NP_TITLE_MAX + 1];
            size_t n = 0;
            while (n + w <= total) {
                memcpy(in + n, chars[c], w);
                n += w;
            }
            int r = clean(in, n, out);
            if (n <= NP_TITLE_MAX) {
                TEST_ASSERT_EQUAL_INT(n, r); /* fits: unchanged */
                TEST_ASSERT_TRUE(np_title_ok(in, n));
                continue;
            }
            TEST_ASSERT_FALSE(np_title_ok(in, n));
            TEST_ASSERT_LESS_OR_EQUAL_INT(NP_TITLE_MAX, r);
            TEST_ASSERT_GREATER_THAN_INT(NP_TITLE_MAX - 3 - (int)w, r);
            TEST_ASSERT_EQUAL_MEMORY("\xE2\x80\xA6", out + r - 3, 3);
            TEST_ASSERT_EQUAL_INT(0, (r - 3) % (int)w); /* whole characters before the ellipsis */
            TEST_ASSERT_EQUAL_MEMORY(in, out, (size_t)r - 3);
            TEST_ASSERT_TRUE(np_title_ok(out, (size_t)r)); /* a cut title is announced as it is */
        }
    }
    /* A space right before the cut is removed with the cut. */
    char in[200], out[NP_TITLE_MAX + 1];
    memset(in, 'a', sizeof in);
    in[157] = ' ';
    int r = clean(in, sizeof in, out);
    TEST_ASSERT_EQUAL_INT(160, r);
    TEST_ASSERT_EQUAL_MEMORY(in, out, 157);
    in[156] = ' ';
    in[157] = 'b';
    r = clean(in, sizeof in, out);
    TEST_ASSERT_EQUAL_INT(159, r);
    TEST_ASSERT_EQUAL_MEMORY(in, out, 156);
    TEST_ASSERT_EQUAL_MEMORY("\xE2\x80\xA6", out + 156, 3);
}

static void test_title_ok(void)
{
    TEST_ASSERT_TRUE(np_title_ok("Film", 4));
    TEST_ASSERT_TRUE(np_title_ok("A b c", 5));
    TEST_ASSERT_FALSE(np_title_ok("", 0));
    TEST_ASSERT_FALSE(np_title_ok(NULL, 3));
    TEST_ASSERT_FALSE(np_title_ok(" Film", 5));
    TEST_ASSERT_FALSE(np_title_ok("Film ", 5));
    TEST_ASSERT_FALSE(np_title_ok("A  b", 4));
    TEST_ASSERT_FALSE(np_title_ok("A\r\nb", 4));
    TEST_ASSERT_FALSE(np_title_ok("A\tb", 3));
    TEST_ASSERT_FALSE(np_title_ok("A\0b", 3));
    TEST_ASSERT_FALSE(np_title_ok("\xE9t\xE9", 3));
    TEST_ASSERT_TRUE(np_title_ok("\xEF\xBF\xBD", 3)); /* U+FFFD itself is a character */
}

static np_sdp_params_t titled(const char *title)
{
    np_sdp_params_t p = el_params();
    p.presentation_ms = 468;
    p.title = title;
    return p;
}

/* The last line before m=; NULL or "" writes the SDP exactly as before the addition. */
static void test_title_build_and_read(void)
{
    static const char *t = "\xCE\xA4\xCE\xBF \xCE\x9C\xCE\xB5\xCE\xB3\xCE\xAC\xCE\xBB\xCE\xBF \xCE\xA4\xCE\xB5\xCE\xAF\xCF\x87\xCE\xBF\xCF\x82";
    np_sdp_params_t p = titled(NULL);
    char before[NP_SAP_MAX_LEN], with[NP_SAP_MAX_LEN];
    int n0 = np_sdp_build(&p, before, sizeof before);
    TEST_ASSERT_GREATER_THAN_INT(0, n0);
    TEST_ASSERT_NULL(strstr(before, "x-title"));
    p.title = "";
    TEST_ASSERT_EQUAL_INT(n0, np_sdp_build(&p, with, sizeof with));
    TEST_ASSERT_EQUAL_STRING(before, with);

    p.title = t;
    int n1 = np_sdp_build(&p, with, sizeof with);
    char line[256];
    snprintf(line, sizeof line, "a=x-title:%s\r\n", t);
    TEST_ASSERT_EQUAL_INT(n0 + (int)strlen(line), n1);
    char expect[320];
    snprintf(expect, sizeof expect, "a=x-presentation:468\r\n%sm=audio 5006 RTP/AVP 96\r\n", line);
    const char *at = strstr(with, expect);
    TEST_ASSERT_NOT_NULL(at);
    size_t head = (size_t)(at - with) + strlen("a=x-presentation:468\r\n");
    TEST_ASSERT_EQUAL_MEMORY(before, with, head);
    TEST_ASSERT_EQUAL_STRING(before + head, with + head + strlen(line));
    roundtrip(&p);

    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(before, (size_t)n0, &d));
    TEST_ASSERT_EQUAL_STRING("", d.title);
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(with, (size_t)n1, &d));
    TEST_ASSERT_EQUAL_STRING(t, d.title);
    TEST_ASSERT_EQUAL_UINT16(468, d.presentation_ms);

    /* Without the other additions: right after a=lang (study example + a title). */
    np_sdp_params_t q = el_params();
    q.venue_wifi = q.venue_name = q.venue_url = NULL;
    q.direct_port = 0;
    q.title = "Film";
    TEST_ASSERT_GREATER_THAN_INT(0, np_sdp_build(&q, with, sizeof with));
    TEST_ASSERT_NOT_NULL(strstr(with, "a=lang:el\r\na=x-title:Film\r\nm=audio"));
    roundtrip(&q);
}

/* A sender must clean first: np_sdp_build refuses what np_title_ok refuses. */
static void test_title_build_refuses_untidy(void)
{
    static const char *const bad[] = {" Film", "Film ", "A  b", "A\r\nb", "A\rb", "A\nb", "A\tb", "\xE9t\xE9",
                                      "A\xC2\x85" "b"};
    char sdp[NP_SAP_MAX_LEN], big[NP_TITLE_MAX + 2];
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_sdp_params_t p = titled(bad[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp), bad[i]);
    }
    memset(big, 'T', NP_TITLE_MAX), big[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = titled(big);
    roundtrip(&p); /* 160 bytes: the limit */
    big[NP_TITLE_MAX] = 'T', big[NP_TITLE_MAX + 1] = '\0';
    p = titled(big);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
}

static void read_title(const char *attr_lines, bool media_level, char *out)
{
    char sdp[1024];
    snprintf(sdp, sizeof sdp, "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1/1\r\n%sm=audio 5004 RTP/AVP 96\r\n%s",
             media_level ? "" : attr_lines, media_level ? attr_lines : "");
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(sdp, strlen(sdp), &d), sdp);
    strcpy(out, d.title);
}

#define READS(want, lines, media)                                                                                 \
    do {                                                                                                          \
        char t_[NP_TITLE_MAX + 1];                                                                                \
        read_title(lines, media, t_);                                                                             \
        TEST_ASSERT_EQUAL_STRING_MESSAGE(want, t_, lines);                                                        \
    } while (0)

static void test_title_read_rules(void)
{
    READS("Film", "a=x-title:Film\r\n", false);
    READS("", "", false);
    READS("", "a=x-title:Film\r\n", true);                /* media level */
    READS("Film one", "a=x-title:  Film \t one  \r\n", false); /* cleaned */
    READS("\xEF\xBF\xBD" "t\xEF\xBF\xBD", "a=x-title:\xE9t\xE9\r\n", false);
    READS("", "a=x-title:\r\n", false);
    READS("", "a=x-title:   \r\n", false);
    READS("", "a=X-Title:Film\r\n", false);              /* another case */
    READS("", "a=x-titles:Film\r\n", false);
    READS("", "a=x-title Film\r\n", false);              /* no colon */
    READS("a:b", "a=x-title:a:b\r\n", false);            /* after the first colon */
    READS("Two", "a=x-title:One\r\na=x-title:Two\r\n", false);
    READS("One", "a=x-title:One\r\na=x-title: \r\n", false); /* a later empty line does not clear it */
    /* Too long: cut as a hub would. */
    char lines[300], want[NP_TITLE_MAX + 1];
    memcpy(lines, "a=x-title:", 10);
    memset(lines + 10, 'L', 200);
    memcpy(lines + 210, "\r\n", 3);
    memset(want, 'L', 157);
    memcpy(want + 157, "\xE2\x80\xA6", 4);
    READS(want, lines, false);
    /* A NUL inside the value (the parser reads len bytes) becomes a space. */
    static const char sdp[] = "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.1\r\na=x-title:A\0B\r\n"
                              "m=audio 5004 RTP/AVP 96\r\n";
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, sizeof sdp - 1, &d));
    TEST_ASSERT_EQUAL_STRING("A B", d.title);
}

/* A title change is a new version and a new SAP message id hash; the same title again is the same SDP. */
static void test_title_change_version_and_hash(void)
{
    np_sdp_params_t p = titled(NULL);
    char a[NP_SAP_MAX_LEN], b[NP_SAP_MAX_LEN], c[NP_SAP_MAX_LEN];
    p.session_version = 1;
    int na = np_sdp_build(&p, a, sizeof a);
    p.title = "Film one", p.session_version = 2;
    int nb = np_sdp_build(&p, b, sizeof b);
    p.title = "Film two", p.session_version = 3;
    int nc = np_sdp_build(&p, c, sizeof c);
    TEST_ASSERT_TRUE(na > 0 && nb > 0 && nc > 0);
    uint16_t ha = np_sap_msg_id_hash(a, (size_t)na), hb = np_sap_msg_id_hash(b, (size_t)nb),
             hc = np_sap_msg_id_hash(c, (size_t)nc);
    TEST_ASSERT_NOT_EQUAL(ha, hb);
    TEST_ASSERT_NOT_EQUAL(hb, hc);
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(c, (size_t)nc, &d));
    TEST_ASSERT_EQUAL_UINT64(1002, d.session_id); /* the same stream */
    TEST_ASSERT_EQUAL_UINT64(3, d.session_version);
    TEST_ASSERT_EQUAL_STRING("Film two", d.title);
    p.title = NULL, p.session_version = 4; /* cleared: the SDP of before, one version later */
    int nd = np_sdp_build(&p, c, sizeof c);
    TEST_ASSERT_EQUAL_INT(na, nd);
    TEST_ASSERT_NULL(strstr(c, "x-title"));
}

/* The largest SDP net_mcast can write, now with a 160-byte title, still fits one SAP packet of at most
 * NP_SAP_MAX_LEN bytes (docs/multicast.md "Film title": Size). */
static void test_title_largest_sap_fits(void)
{
    char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    char title[NP_TITLE_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    memset(title, 'T', NP_TITLE_MAX), title[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1004, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url, .direct_port = 65535,
                         .presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS, .title = title};
    char sdp[NP_SAP_MAX_LEN];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(802, n);
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(826, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    roundtrip(&p);
}

/* ---------------- Phone-only streams (ADR-0019, added 2026-10-05) ---------------- */

/* a=x-phone-only right after a=lang (before the venue lines); false writes the SDP exactly as before the addition. */
static void test_phone_only_build_and_read(void)
{
    np_sdp_params_t p = el_params();
    p.session_id = 1005;
    p.group = NP_IPV4(239, 255, 10, 5);
    p.port = 5012;
    p.presentation_ms = 468;
    p.title = "Film";
    char before[NP_SAP_MAX_LEN], with[NP_SAP_MAX_LEN];
    int n0 = np_sdp_build(&p, before, sizeof before);
    TEST_ASSERT_GREATER_THAN_INT(0, n0);
    TEST_ASSERT_NULL(strstr(before, "x-phone-only"));

    p.phone_only = true;
    int n1 = np_sdp_build(&p, with, sizeof with);
    TEST_ASSERT_EQUAL_INT(n0 + (int)strlen("a=x-phone-only\r\n"), n1);
    const char *at = strstr(with, "a=recvonly\r\na=lang:el\r\na=x-phone-only\r\na=x-venue-wifi:");
    TEST_ASSERT_NOT_NULL(at);
    size_t head = (size_t)(at - with) + strlen("a=recvonly\r\na=lang:el\r\n");
    TEST_ASSERT_EQUAL_MEMORY(before, with, head);
    TEST_ASSERT_EQUAL_STRING(before + head, with + head + strlen("a=x-phone-only\r\n"));
    roundtrip(&p);

    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(before, (size_t)n0, &d));
    TEST_ASSERT_FALSE(d.phone_only);
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(with, (size_t)n1, &d));
    TEST_ASSERT_TRUE(d.phone_only);
    TEST_ASSERT_EQUAL_STRING("Film", d.title);
    TEST_ASSERT_EQUAL_UINT16(468, d.presentation_ms);
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);

    /* Without a=lang: right after a=recvonly; and a changed SDP is a new hash. */
    p.language = NULL;
    TEST_ASSERT_GREATER_THAN_INT(0, np_sdp_build(&p, with, sizeof with));
    TEST_ASSERT_NOT_NULL(strstr(with, "t=0 0\r\na=recvonly\r\na=x-phone-only\r\na=x-venue-wifi:"));
    roundtrip(&p);
    TEST_ASSERT_NOT_EQUAL(np_sap_msg_id_hash(before, (size_t)n0), np_sap_msg_id_hash(with, strlen(with)));
}

/* Stereo (ADR-0036): channels 2 writes sprop-stereo=1, nothing else changes (the same length, the same rtpmap);
 * 0 and 1 write today's bytes; above 2 is refused. */
static void test_stereo_build_and_read(void)
{
    np_sdp_params_t p = el_params();
    char mono[NP_SAP_MAX_LEN], one[NP_SAP_MAX_LEN], st[NP_SAP_MAX_LEN];
    int n0 = np_sdp_build(&p, mono, sizeof mono);
    TEST_ASSERT_GREATER_THAN_INT(0, n0);
    p.channels = 1;
    TEST_ASSERT_EQUAL_INT(n0, np_sdp_build(&p, one, sizeof one));
    TEST_ASSERT_EQUAL_STRING(mono, one);
    p.channels = 2;
    TEST_ASSERT_EQUAL_INT(n0, np_sdp_build(&p, st, sizeof st));
    const char *at = strstr(st, "a=rtpmap:96 opus/48000/2\r\na=fmtp:96 sprop-stereo=1; cbr=1\r\n");
    TEST_ASSERT_NOT_NULL(at);
    size_t off = (size_t)(at - st) + strlen("a=rtpmap:96 opus/48000/2\r\na=fmtp:96 sprop-stereo=");
    TEST_ASSERT_EQUAL_MEMORY(mono, st, off);
    TEST_ASSERT_EQUAL_STRING(mono + off + 1, st + off + 1);
    roundtrip(&p);
    p.channels = 0;
    roundtrip(&p);
    TEST_ASSERT_NOT_EQUAL(np_sap_msg_id_hash(mono, (size_t)n0), np_sap_msg_id_hash(st, (size_t)n0));

    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(mono, (size_t)n0, &d));
    TEST_ASSERT_FALSE(d.sprop_stereo);
    TEST_ASSERT_EQUAL_UINT8(2, d.channels); /* the rtpmap's 2 is RFC 7587's, not the stream's */
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(st, (size_t)n0, &d));
    TEST_ASSERT_TRUE(d.sprop_stereo);
    TEST_ASSERT_EQUAL_UINT8(2, d.channels);

    p.channels = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, st, sizeof st));
}

static bool stereo_of(const char *fmtp_lines)
{
    char sdp[512];
    snprintf(sdp, sizeof sdp,
             "v=0\r\no=- 1 1 IN IP4 10.0.0.1\r\ns=x\r\nc=IN IP4 239.255.10.2/1\r\nt=0 0\r\nm=audio 5006 RTP/AVP 96 97\r\n"
             "a=rtpmap:96 opus/48000/2\r\n%s",
             fmtp_lines);
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(sdp, strlen(sdp), &d), sdp);
    return d.sprop_stereo;
}

/* What a receiver takes: the audio format's a=fmtp only, parameters split at ';', spaces around them allowed. */
static void test_stereo_read_rules(void)
{
    TEST_ASSERT_TRUE(stereo_of("a=fmtp:96 sprop-stereo=1; cbr=1\r\n"));
    TEST_ASSERT_TRUE(stereo_of("a=fmtp:96 cbr=1;sprop-stereo=1\r\n"));
    TEST_ASSERT_TRUE(stereo_of("a=fmtp:96 minptime=10; useinbandfec=0 ;  sprop-stereo=1  \r\n"));
    TEST_ASSERT_TRUE(stereo_of("a=fmtp:96 sprop-stereo=1\n"));
    TEST_ASSERT_FALSE(stereo_of(""));                                     /* absent: mono (RFC 7587 default) */
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 sprop-stereo=0; cbr=1\r\n"));
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:97 sprop-stereo=1\r\n"));         /* another format */
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 stereo=1\r\n"));               /* the receiver's wish, not the sender's */
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 sprop-stereo=2\r\n"));         /* not valid */
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 sprop-stereo = 1\r\n"));       /* not valid */
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 sprop-stereo=1x\r\n"));
    TEST_ASSERT_FALSE(stereo_of("a=fmtp:96 sprop-stereo=1\r\na=fmtp:96 sprop-stereo=0\r\n")); /* the last says */
    TEST_ASSERT_TRUE(stereo_of("a=fmtp:96 sprop-stereo=1\r\nm=audio 5008 RTP/AVP 96\r\na=fmtp:96 sprop-stereo=0\r\n"));

    /* Session level (before m=) does not count. */
    const char *s = "v=0\r\no=- 1 1 IN IP4 10.0.0.1\r\ns=x\r\na=fmtp:96 sprop-stereo=1\r\nc=IN IP4 239.255.10.2/1\r\n"
                    "t=0 0\r\nm=audio 5006 RTP/AVP 96\r\n";
    np_sdp_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(s, strlen(s), &d));
    TEST_ASSERT_FALSE(d.sprop_stereo);
}

/* What a receiver takes for the flag: session level, the name exactly, a colon and anything after it. */
static void test_phone_only_read_rules(void)
{
#define HEAD  "v=0\r\no=- 1 1 IN IP4 1.2.3.4\r\nc=IN IP4 239.255.10.5/1\r\n"
#define MLINE "m=audio 5012 RTP/AVP 96\r\n"
    static const struct {
        const char *text;
        bool phone_only;
    } c[] = {
        {HEAD "a=x-phone-only\r\n" MLINE, true},
        {HEAD MLINE, false},
        {HEAD "a=x-phone-only:\r\n" MLINE, true},
        {HEAD "a=x-phone-only:later values\r\n" MLINE, true},
        {HEAD MLINE "a=x-phone-only\r\n", false},
        {HEAD "a=X-Phone-Only\r\n" MLINE, false},
        {HEAD "a=x-phone-onlyx\r\n" MLINE, false},
        {HEAD "a=x-phone-only-x\r\n" MLINE, false},
        {HEAD "a=x-phone-only \r\n" MLINE, false},
        {HEAD "a=x-phone\r\n" MLINE, false},
        {"v=0\no=- 1 1 IN IP4 1.2.3.4\nc=IN IP4 239.255.10.5\na=x-phone-only\nm=audio 5012 RTP/AVP 96\n", true},
    };
#undef HEAD
#undef MLINE
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        np_sdp_desc_t d;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(c[i].text, strlen(c[i].text), &d), c[i].text);
        TEST_ASSERT_EQUAL_MESSAGE(c[i].phone_only, d.phone_only, c[i].text);
        TEST_ASSERT_EQUAL_UINT16(5012, d.port); /* the line never breaks the rest */
    }
}

/* The largest SDP net_mcast can write, a phone-only stream with every addition: 818 bytes, its SAP packet 842, under
 * NP_SAP_MAX_LEN (1024) and net_mcast's SDP buffer of 832 (docs/multicast.md "Phone-only streams": Size). */
static void test_phone_only_largest_sap_fits(void)
{
    char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    char title[NP_TITLE_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    memset(title, 'T', NP_TITLE_MAX), title[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1008, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url, .direct_port = 65535,
                         .presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS, .title = title, .phone_only = true};
    char sdp[NP_SAP_MAX_LEN];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(818, n);
    TEST_ASSERT_LESS_THAN_INT(832, n);
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(842, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    roundtrip(&p);
}

/* ---------------- the version's role (added 2026-10-29) ---------------- */

static np_sdp_params_t role_params(void)
{
    np_sdp_params_t p = {.session_id = 1003, .session_version = 1, .origin_ip = NP_IPV4(192, 168, 50, 10),
                         .name = "Cinema AD EL", .group = NP_IPV4(239, 255, 10, 3), .ttl = 1, .language = "ell",
                         .port = 5008, .payload_type = 96, .ptime_ms = 20};
    return p;
}

/* Every role and the original language come back; role 0 and no language write today's bytes; bad values refused. */
static void test_role_build_and_read(void)
{
    np_sdp_params_t p = role_params();
    char base[NP_SAP_MAX_LEN], sdp[NP_SAP_MAX_LEN];
    int nb = np_sdp_build(&p, base, sizeof base);
    TEST_ASSERT_GREATER_THAN_INT(0, nb);
    TEST_ASSERT_NULL(strstr(base, "x-role"));
    TEST_ASSERT_NULL(strstr(base, "x-orig-lang"));
    p.orig_lang = "";
    TEST_ASSERT_EQUAL_INT(nb, np_sdp_build(&p, sdp, sizeof sdp));
    TEST_ASSERT_EQUAL_MEMORY(base, sdp, (size_t)nb);
    for (uint8_t r = NP_ROLE_ORIGINAL; r <= NP_ROLE_MAX; r++) {
        p.role = r;
        p.orig_lang = "eng";
        int n = np_sdp_build(&p, sdp, sizeof sdp);
        TEST_ASSERT_GREATER_THAN_INT(nb, n);
        char line[64];
        snprintf(line, sizeof line, "a=x-role:%s\r\na=x-orig-lang:eng\r\nm=audio", np_role_name(r));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(sdp, line), sdp);
        np_sdp_desc_t d;
        TEST_ASSERT_EQUAL_INT(0, np_sdp_parse(sdp, (size_t)n, &d));
        TEST_ASSERT_EQUAL_UINT8(r, d.role);
        TEST_ASSERT_EQUAL_STRING("eng", d.orig_lang);
        TEST_ASSERT_EQUAL_UINT16(5008, d.port);
    }
    p.role = NP_ROLE_MAX + 1;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
    p.role = NP_ROLE_AD;
    static const char *const bad[] = {"en", "engl", "ENG", "e1g"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        p.orig_lang = bad[i];
        TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_sdp_build(&p, sdp, sizeof sdp));
    }
    TEST_ASSERT_EQUAL_STRING("unknown", np_role_name(NP_ROLE_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("hoh", np_role_name(NP_ROLE_HOH));
    TEST_ASSERT_NULL(np_role_name(NP_ROLE_MAX + 1));
}

/* Reading: session level only; a name it does not know (capitals included) is unknown; the last line says; a bad
 * language is "". The rest of the SDP is read as always. */
static void test_role_read_rules(void)
{
    static const struct {
        const char *session, *media;
        uint8_t role;
        const char *orig;
    } c[] = {
        {"a=x-role:ad\r\na=x-orig-lang:eng\r\n", "", NP_ROLE_AD, "eng"},
        {"a=x-role:AD\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-role:unknown\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-role:forced\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-role:spoken later tokens\r\n", "", NP_ROLE_SPOKEN, ""},
        {"a=x-role:ad\r\na=x-role:forced\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-role:\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-rolex:ad\r\na=x-role-x:ad\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"", "a=x-role:ad\r\na=x-orig-lang:eng\r\n", NP_ROLE_UNKNOWN, ""},
        {"a=x-orig-lang:eng\r\na=x-orig-lang:en\r\n", "", NP_ROLE_UNKNOWN, ""},
        {"a=x-orig-lang:spa extra\r\n", "", NP_ROLE_UNKNOWN, "spa"},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char sdp[512];
        int n = snprintf(sdp, sizeof sdp,
                         "v=0\r\no=- 1003 1 IN IP4 192.168.50.10\r\ns=Cinema AD EL\r\nc=IN IP4 239.255.10.3/1\r\n"
                         "t=0 0\r\n%sm=audio 5008 RTP/AVP 96\r\na=rtpmap:96 opus/48000/2\r\n%sa=ptime:20\r\n",
                         c[i].session, c[i].media);
        np_sdp_desc_t d;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, np_sdp_parse(sdp, (size_t)n, &d), sdp);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(c[i].role, d.role, sdp);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(c[i].orig, d.orig_lang, sdp);
        TEST_ASSERT_EQUAL_UINT16(5008, d.port);
        TEST_ASSERT_EQUAL_UINT16(20, d.ptime_ms);
    }
}

/* The largest audio SDP with every addition (phone-only stereo, venue, copies, reports, P, title, role commentary, the
 * original language): 876 bytes, its SAP packet 900, under NP_SAP_MAX_LEN (docs/multicast.md "The version's role"). */
static void test_role_largest_sap_fits(void)
{
    char name[33], info[64], wifi[NP_VENUE_WIFI_MAX + 1], vname[NP_VENUE_NAME_MAX + 1], url[NP_VENUE_URL_MAX + 1];
    char title[NP_TITLE_MAX + 1];
    memset(name, 'B', 32), name[32] = '\0';
    memset(info, 'P', 63), info[63] = '\0';
    memset(wifi, 'W', NP_VENUE_WIFI_MAX), wifi[NP_VENUE_WIFI_MAX] = '\0';
    memset(vname, 'N', NP_VENUE_NAME_MAX), vname[NP_VENUE_NAME_MAX] = '\0';
    memcpy(url, "https://", 8), memset(url + 8, 'u', NP_VENUE_URL_MAX - 8), url[NP_VENUE_URL_MAX] = '\0';
    memset(title, 'T', NP_TITLE_MAX), title[NP_TITLE_MAX] = '\0';
    np_sdp_params_t p = {.session_id = 1016, .session_version = 4294967295u, .origin_ip = NP_IPV4(255, 255, 255, 255),
                         .name = name, .info = info, .group = NP_IPV4(239, 255, 255, 254), .ttl = 255,
                         .language = "ell", .port = 65534, .payload_type = 127, .ptime_ms = 65535,
                         .venue_wifi = wifi, .venue_name = vname, .venue_url = url, .direct_port = 65535,
                         .presentation_ms = (uint16_t)NP_PRESENTATION_MAX_MS, .title = title, .phone_only = true,
                         .report_port = 65535, .channels = 2, .role = NP_ROLE_COMMENTARY, .orig_lang = "ell"};
    char sdp[NP_SAP_MAX_LEN];
    uint8_t sap[NP_SAP_MAX_LEN];
    int n = np_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(876, n);
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(900, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    roundtrip(&p);
}

void run_net_proto_sdp_parse_tests(void)
{
    RUN_TEST(test_venue_ok_values);
    RUN_TEST(test_venue_build_and_read);
    RUN_TEST(test_venue_build_refuses_bad_values);
    RUN_TEST(test_venue_read_rules);
    RUN_TEST(test_venue_largest_sap_fits);
    RUN_TEST(test_sdp_parse_study_example);
    RUN_TEST(test_sdp_parse_roundtrip_np_sdp_build);
    RUN_TEST(test_sdp_parse_other_senders);
    RUN_TEST(test_sdp_parse_cuts_text_at_char_boundary);
    RUN_TEST(test_sdp_parse_rejects_malformed);
    RUN_TEST(test_presentation_build_and_read);
    RUN_TEST(test_presentation_build_limits);
    RUN_TEST(test_presentation_read_rules);
    RUN_TEST(test_presentation_largest_sap_fits);
    RUN_TEST(test_title_clean_rules);
    RUN_TEST(test_title_clean_cut);
    RUN_TEST(test_title_ok);
    RUN_TEST(test_title_build_and_read);
    RUN_TEST(test_title_build_refuses_untidy);
    RUN_TEST(test_title_read_rules);
    RUN_TEST(test_title_change_version_and_hash);
    RUN_TEST(test_title_largest_sap_fits);
    RUN_TEST(test_phone_only_build_and_read);
    RUN_TEST(test_phone_only_read_rules);
    RUN_TEST(test_phone_only_largest_sap_fits);
    RUN_TEST(test_stereo_build_and_read);
    RUN_TEST(test_stereo_read_rules);
    RUN_TEST(test_role_build_and_read);
    RUN_TEST(test_role_read_rules);
    RUN_TEST(test_role_largest_sap_fits);
}
