/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "show_profile.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

#define GR_ELLINIKA "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC" /* Ελληνικά */

static char text[8192]; /* 4096 until 2026-10-06: twelve phone streams make a larger profile */
static char out_text[8192];
static show_profile_t prof, prof2;
static show_parse_result_t res;

static const char *EXAMPLE =
    "; Festival night 1\n"
    "[show]\n"
    "name = Festival Night 1\n"
    "extra_delay_ms = 20\n"
    "tx_power_dbm = -6\n"
    "mode = show\n"
    "input_channels = 4\n"
    "\n"
    "[broadcast.1]\n"
    "name = Cinema INT\n"
    "lang = eng\n"
    "program_info = International\n"
    "preset = 24_2_1\n"
    "board = A\n"
    "slot = 0\n"
    "usb_channel = 0\n"
    "enabled = true\n"
    "\n"
    "[broadcast.2]\n"
    "name = Cinema EL\n"
    "lang = ELL\n"
    "program_info = " GR_ELLINIKA "\n"
    "preset = 24_2_2\n"
    "rtn = 4\n"
    "board = a\n"
    "slot = 1\n"
    "usb_channel = 1\n"
    "\n"
    "[multicast]\n"
    "enabled = true\n"
    "group.1 = 239.255.10.1:5004\n"
    "group.2 = 239.255.10.2:5006\n"
    "sap = yes\n"
    "double_send = off\n";

static bool parse_str(const char *s)
{
    return show_profile_parse(s, strlen(s), &prof, &res);
}

static void assert_equal_profiles(const show_profile_t *a, const show_profile_t *b)
{
    TEST_ASSERT_EQUAL_STRING(a->name, b->name);
    TEST_ASSERT_EQUAL_UINT16(a->extra_delay_ms, b->extra_delay_ms);
    TEST_ASSERT_EQUAL_INT8(a->tx_power_dbm, b->tx_power_dbm);
    TEST_ASSERT_EQUAL_INT(a->mode, b->mode);
    TEST_ASSERT_EQUAL_UINT8(a->input_channels, b->input_channels);
    TEST_ASSERT_EQUAL_UINT16(a->presentation_ms, b->presentation_ms);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *x = &a->bcast[i], *y = &b->bcast[i];
        TEST_ASSERT_EQUAL(x->enabled, y->enabled);
        TEST_ASSERT_EQUAL_STRING(x->name, y->name);
        TEST_ASSERT_EQUAL_STRING(x->lang, y->lang);
        TEST_ASSERT_EQUAL_STRING(x->program_info, y->program_info);
        TEST_ASSERT_EQUAL_STRING(x->preset, y->preset);
        TEST_ASSERT_EQUAL_UINT8(x->rtn, y->rtn);
        TEST_ASSERT_EQUAL_CHAR(x->board, y->board);
        TEST_ASSERT_EQUAL_UINT8(x->slot, y->slot);
        TEST_ASSERT_EQUAL_UINT8(x->usb_channel, y->usb_channel);
        TEST_ASSERT_EQUAL(x->encrypted, y->encrypted);
        TEST_ASSERT_EQUAL_STRING(x->broadcast_code, y->broadcast_code);
        TEST_ASSERT_EQUAL_HEX32(x->broadcast_id, y->broadcast_id);
        TEST_ASSERT_EQUAL(x->mix, y->mix);
        if (x->mix) {
            TEST_ASSERT_EQUAL_UINT8(x->mix_with, y->mix_with); /* ignored (and not written) without mix */
        }
        TEST_ASSERT_EQUAL(x->stereo, y->stereo);
        TEST_ASSERT_EQUAL_UINT8(x->role, y->role);
    }
    TEST_ASSERT_EQUAL_UINT8(a->auracast_layout, b->auracast_layout);
    TEST_ASSERT_EQUAL_STRING(a->original_lang, b->original_lang);
    TEST_ASSERT_EQUAL(a->mcast.enabled, b->mcast.enabled);
    TEST_ASSERT_EQUAL(a->mcast.sap, b->mcast.sap);
    TEST_ASSERT_EQUAL(a->mcast.double_send, b->mcast.double_send);
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        TEST_ASSERT_EQUAL_UINT8_ARRAY(a->mcast.group[g].ip, b->mcast.group[g].ip, 4);
        TEST_ASSERT_EQUAL_UINT16(a->mcast.group[g].port, b->mcast.group[g].port);
    }
    TEST_ASSERT_EQUAL_UINT8(a->other.input_channels, b->other.input_channels);
    if (a->other.input_channels != 0) {
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            const show_route_t *x = &a->other.route[i], *y = &b->other.route[i];
            TEST_ASSERT_EQUAL_UINT8(x->usb_channel, y->usb_channel);
            TEST_ASSERT_EQUAL(x->mix, y->mix);
            if (x->mix) {
                TEST_ASSERT_EQUAL_UINT8(x->mix_with, y->mix_with);
            }
        }
    }
    /* Phone-only streams (2026-10-05): those in use; the others are not written and read back blank. */
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL(show_profile_phone_in_use(a, i), show_profile_phone_in_use(b, i));
        if (!show_profile_phone_in_use(a, i)) {
            continue;
        }
        const show_phone_stream_t *x = &a->phone[i], *y = &b->phone[i];
        TEST_ASSERT_EQUAL(x->enabled, y->enabled);
        TEST_ASSERT_EQUAL_STRING(x->name, y->name);
        TEST_ASSERT_EQUAL_STRING(x->lang, y->lang);
        TEST_ASSERT_EQUAL_STRING(x->program_info, y->program_info);
        TEST_ASSERT_EQUAL_UINT8(x->usb_channel, y->usb_channel);
        TEST_ASSERT_EQUAL(x->mix, y->mix);
        if (x->mix) {
            TEST_ASSERT_EQUAL_UINT8(x->mix_with, y->mix_with);
        }
        TEST_ASSERT_EQUAL(x->stereo, y->stereo);
        TEST_ASSERT_EQUAL_UINT8(x->role, y->role);
        static const uint8_t zero[4] = {0, 0, 0, 0};
        if (x->group.port != 0 || memcmp(x->group.ip, zero, 4) != 0) { /* zero-filled reads back as the default */
            TEST_ASSERT_EQUAL_UINT8_ARRAY(x->group.ip, y->group.ip, 4);
            TEST_ASSERT_EQUAL_UINT16(x->group.port, y->group.port);
        }
        if (a->other.input_channels != 0) {
            const show_route_t *u = &a->other_phone[i], *v = &b->other_phone[i];
            TEST_ASSERT_EQUAL_UINT8(u->usb_channel, v->usb_channel);
            TEST_ASSERT_EQUAL(u->mix, v->mix);
            if (u->mix) {
                TEST_ASSERT_EQUAL_UINT8(u->mix_with, v->mix_with);
            }
        }
    }
    /* The film plan's keys and the touchscreen's language (2026-10-06). */
    TEST_ASSERT_EQUAL_UINT8(a->mcast_hub_encode_max, b->mcast_hub_encode_max);
    TEST_ASSERT_EQUAL_UINT8(a->mcast_quality_kbps, b->mcast_quality_kbps);
    TEST_ASSERT_EQUAL_STRING(a->ui_lang, b->ui_lang);
    /* The line out (2026-11-04): what its source uses (the writer writes only that). */
    const show_line_out_t *la = &a->line_out, *lb = &b->line_out;
    TEST_ASSERT_EQUAL_UINT8(la->source, lb->source);
    TEST_ASSERT_EQUAL(la->level_set, lb->level_set);
    if (la->level_set) {
        TEST_ASSERT_EQUAL_INT8(la->level_db, lb->level_db);
    }
    if (la->source == SHOW_LINE_SRC_STREAM) {
        TEST_ASSERT_EQUAL_UINT8(la->stream ? la->stream : 1, lb->stream); /* 0 (zero-filled) reads back as 1 */
    }
    if (la->source == SHOW_LINE_SRC_USB) {
        TEST_ASSERT_EQUAL_INT8(la->usb_channel, lb->usb_channel);
        TEST_ASSERT_EQUAL_INT8(la->usb_channel_r, lb->usb_channel_r);
        TEST_ASSERT_EQUAL(la->mono, lb->mono);
        if (a->other.input_channels != 0) {
            TEST_ASSERT_EQUAL_INT8(la->other_usb_channel, lb->other_usb_channel);
            TEST_ASSERT_EQUAL_INT8(la->other_usb_channel_r, lb->other_usb_channel_r);
        }
    }
}

static void roundtrip(const show_profile_t *p)
{
    int n = show_profile_serialize(p, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_size_t((size_t)n, strlen(out_text));
    bool ok = show_profile_parse(out_text, (size_t)n, &prof2, &res);
    TEST_ASSERT_TRUE_MESSAGE(ok, res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    assert_equal_profiles(p, &prof2);
}

/* ---------------------------------------------------------------------------------------- */

static void test_parse_example(void)
{
    TEST_ASSERT_TRUE_MESSAGE(parse_str(EXAMPLE), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_STRING("Festival Night 1", prof.name);
    TEST_ASSERT_EQUAL_UINT16(20, prof.extra_delay_ms);
    TEST_ASSERT_EQUAL_INT8(-6, prof.tx_power_dbm);
    TEST_ASSERT_EQUAL_INT(SHOW_MODE_SHOW, prof.mode);
    TEST_ASSERT_TRUE(prof.bcast[0].enabled);
    TEST_ASSERT_EQUAL_STRING("Cinema INT", prof.bcast[0].name);
    TEST_ASSERT_EQUAL_STRING("ell", prof.bcast[1].lang); /* normalised to lowercase */
    TEST_ASSERT_EQUAL_STRING(GR_ELLINIKA, prof.bcast[1].program_info);
    TEST_ASSERT_EQUAL_STRING("24_2_2", prof.bcast[1].preset);
    TEST_ASSERT_EQUAL_UINT8(4, prof.bcast[1].rtn);
    TEST_ASSERT_EQUAL_CHAR('A', prof.bcast[1].board);
    TEST_ASSERT_TRUE(prof.bcast[1].enabled); /* present section defaults to enabled */
    TEST_ASSERT_FALSE(prof.bcast[2].enabled);
    TEST_ASSERT_FALSE(prof.bcast[3].enabled);
    TEST_ASSERT_TRUE(prof.mcast.enabled);
    TEST_ASSERT_TRUE(prof.mcast.sap);
    TEST_ASSERT_FALSE(prof.mcast.double_send);
    const uint8_t ip2[4] = {239, 255, 10, 2};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(ip2, prof.mcast.group[1].ip, 4);
    TEST_ASSERT_EQUAL_UINT16(5006, prof.mcast.group[1].port);
    TEST_ASSERT_EQUAL_UINT16(5010, prof.mcast.group[3].port); /* default kept */

    /* Blank disabled broadcasts serialise with empty name/lang and must parse back. */
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_default_profile_matches_study(void)
{
    show_profile_default(&prof, "Cinema");
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_STRING("Cinema INT", prof.bcast[0].name);
    TEST_ASSERT_EQUAL_STRING("Cinema EL", prof.bcast[1].name);
    TEST_ASSERT_EQUAL_STRING("Cinema AD", prof.bcast[2].name);
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS", prof.bcast[3].name);
    TEST_ASSERT_EQUAL_STRING("eng", prof.bcast[0].lang);
    TEST_ASSERT_EQUAL_STRING("ell", prof.bcast[3].lang);
    TEST_ASSERT_EQUAL_STRING(GR_ELLINIKA, prof.bcast[1].program_info);
    TEST_ASSERT_EQUAL_CHAR('A', prof.bcast[1].board);
    TEST_ASSERT_EQUAL_UINT8(1, prof.bcast[1].slot);
    TEST_ASSERT_EQUAL_CHAR('B', prof.bcast[2].board);
    TEST_ASSERT_EQUAL_UINT8(0, prof.bcast[2].slot);
    TEST_ASSERT_EQUAL_UINT8(3, prof.bcast[3].usb_channel);
    TEST_ASSERT_EQUAL_STRING("24_2_1", prof.bcast[2].preset);
    TEST_ASSERT_FALSE(prof.mcast.enabled);
    TEST_ASSERT_EQUAL_UINT16(5008, prof.mcast.group[2].port);

    show_profile_default(&prof, NULL);
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS", prof.bcast[3].name);
}

static void test_default_long_greek_venue_is_cut_on_utf8_boundary(void)
{
    /* 20 x "Ω" = 40 bytes: longer than the 27 bytes left for the venue. */
    char venue[64] = "";
    for (int i = 0; i < 20; i++) {
        strcat(venue, "\xCE\xA9");
    }
    show_profile_default(&prof, venue);
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        size_t n = strlen(prof.bcast[i].name);
        TEST_ASSERT_TRUE(n <= 32);
        TEST_ASSERT_TRUE(show_utf8_valid(prof.bcast[i].name, n));
    }
    TEST_ASSERT_EQUAL_size_t(26 + 5, strlen(prof.bcast[3].name)); /* 13 Omegas + " KIDS" */
}

static void test_roundtrip_default_and_custom(void)
{
    show_profile_default(&prof, "Cinema");
    roundtrip(&prof);

    show_profile_default(&prof, "Odeon");
    prof.mode = SHOW_MODE_SHOW;
    prof.extra_delay_ms = 500;
    prof.tx_power_dbm = -30;
    prof.input_channels = 8;
    strcpy(prof.bcast[0].name, " spaced name ");
    strcpy(prof.bcast[1].program_info, "\"quoted\"");
    prof.bcast[2].encrypted = true;
    strcpy(prof.bcast[2].broadcast_code, "cinema-code-16by");
    prof.bcast[2].broadcast_id = 0xABC123;
    prof.bcast[3].enabled = false;
    prof.bcast[3].usb_channel = 7;
    prof.bcast[0].rtn = 15;
    strcpy(prof.bcast[1].preset, "48_4_1");
    prof.mcast.enabled = true;
    prof.mcast.double_send = false;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    roundtrip(&prof);
    TEST_ASSERT_EQUAL_STRING(" spaced name ", prof2.bcast[0].name);
    TEST_ASSERT_EQUAL_STRING("\"quoted\"", prof2.bcast[1].program_info);
}

static void test_greek_utf8_roundtrip_and_invalid_utf8(void)
{
    show_profile_default(&prof, "\xCE\xA7\xCF\x8E\xCF\x81\xCE\xBF\xCF\x82"); /* Χώρος */
    roundtrip(&prof);
    TEST_ASSERT_EQUAL_STRING("\xCE\xA7\xCF\x8E\xCF\x81\xCE\xBF\xCF\x82 AD", prof2.bcast[2].name);

    TEST_ASSERT_FALSE(show_utf8_valid("\xC3\x28", 2));         /* bad continuation */
    TEST_ASSERT_FALSE(show_utf8_valid("\xC0\xAF", 2));         /* overlong */
    TEST_ASSERT_FALSE(show_utf8_valid("\xED\xA0\x80", 3));     /* surrogate */
    TEST_ASSERT_FALSE(show_utf8_valid("\xF4\x90\x80\x80", 4)); /* > U+10FFFF */
    TEST_ASSERT_FALSE(show_utf8_valid("\xE2\x82", 2));         /* truncated */
    TEST_ASSERT_TRUE(show_utf8_valid("\xF0\x9F\x8E\xAC", 4));  /* clapper board emoji */

    TEST_ASSERT_FALSE(parse_str("[broadcast.1]\nname = Bad \xC3\x28 name\n"));
    TEST_ASSERT_EQUAL_INT(2, res.line);
}

static void test_bom_crlf_comments_quotes_and_warnings(void)
{
    const char *t = "\xEF\xBB\xBF# comment\r\n"
                    "; another\r\n"
                    "[show]\r\n"
                    "  name   =   \"  Padded  \"  \r\n"
                    "colour = blue\r\n"
                    "[lights]\r\n"
                    "dim = 3\r\n"
                    "[broadcast.4]\r\n"
                    "name = Cinema KIDS\r\n"
                    "lang = ell\r\n"
                    "usb_channel = 3\r\n"
                    "broadcast_id = 0x00BEEF\r\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_EQUAL_STRING("  Padded  ", prof.name);
    TEST_ASSERT_EQUAL_UINT(2, res.warnings); /* unknown key 'colour' + unknown section [lights] */
    TEST_ASSERT_TRUE(prof.bcast[3].enabled);
    TEST_ASSERT_EQUAL_HEX32(0xBEEF, prof.bcast[3].broadcast_id);
}

typedef struct {
    const char *text;
    int line; /* expected error line; 0 = validation (cross-field) error */
    const char *needle;
} bad_case_t;

static void test_errors_report_line_and_message(void)
{
    static const bad_case_t cases[] = {
        {"name = x\n", 1, "outside"},
        {"[show\n", 1, "section"},
        {"[show]\nname\n", 2, "key = value"},
        {"[show]\nextra_delay_ms = 501\n", 2, "extra_delay_ms"},
        {"[show]\ntx_power_dbm = 21\n", 2, "tx_power_dbm"},
        {"[show]\nmode = loud\n", 2, "mode"},
        {"[show]\ninput_channels = 17\n", 2, "input_channels"},
        {"[broadcast.1]\nname = abc\n", 2, "name"},
        {"[broadcast.1]\nname = 0123456789012345678901234567890123\n", 2, "name"},
        {"[broadcast.1]\nlang = xx\n", 2, "lang"}, /* "en" until 2026-10-24, when ISO 639-1 became valid */
        {"[broadcast.1]\nlang = e1l\n", 2, "lang"},
        {"[broadcast.1]\npreset = 24_3_1\n", 2, "preset"},
        {"[broadcast.1]\nrtn = 16\n", 2, "rtn"},
        {"[broadcast.1]\nboard = C\n", 2, "board"},
        {"[broadcast.1]\nslot = 4\n", 2, "broadcast.1.slot: integer 0..3"}, /* slot 2 until 2026-10-24 */
        {"[broadcast.1]\nbroadcast_id = 0x1000000\n", 2, "broadcast_id"},
        {"[broadcast.1]\nenabled = maybe\n", 2, "enabled"},
        {"[multicast]\ngroup.1 = 192.168.1.10:5004\n", 2, "multicast"},
        {"[multicast]\ngroup.2 = 239.255.10.2:70000\n", 2, "group.2"},
        {"[multicast]\ngroup.3 = 239.255.10:5004\n", 2, "group.3"},
        /* Cross-field validation (line 0). */
        {"", 0, "no broadcast"},
        {"[broadcast.1]\nname = One1\nlang = eng\n[broadcast.2]\nname = Two2\nlang = eng\nboard = A\nslot = 0\n", 0,
         "board A slot 0"},
        {"[broadcast.1]\nname = One1\nlang = eng\n[broadcast.3]\nname = Two2\nlang = eng\nusb_channel = 0\n", 0,
         "usb_channel 0"},
        {"[show]\ninput_channels = 2\n[broadcast.3]\nname = Two2\nlang = eng\n", 0, "input_channels"},
        {"[broadcast.1]\nname = Same\nlang = eng\n[broadcast.2]\nname = Same\nlang = eng\n", 0, "same name"},
        {"[broadcast.1]\nname = One1\nlang = eng\nencrypted = true\n", 0, "broadcast_code"},
        {"[broadcast.1]\nname = One1\nlang = eng\nencrypted = true\nbroadcast_code = abc\n", 0, "broadcast_code"},
        {"[broadcast.1]\nname = One1\n", 0, "lang"},
        {"[broadcast.1]\nname = One1\nlang = eng\nbroadcast_id = 7\n[broadcast.2]\nname = Two2\nlang = eng\n"
         "broadcast_id = 7\n",
         0, "broadcast_id"},
        {"[broadcast.1]\nname = One1\nlang = eng\n[multicast]\nenabled = true\ngroup.2 = 239.255.10.1:5004\n", 0,
         "identical"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[160];
        snprintf(label, sizeof label, "case %u: '%s' -> line %d '%s'", (unsigned)i, cases[i].text, res.line,
                 res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(res.message, cases[i].needle), label);
    }
}

static void test_disabled_broadcasts_are_not_cross_checked(void)
{
    /* broadcast.2 duplicates board/slot/channel/name of .1 but is disabled: accepted. */
    const char *t = "[broadcast.1]\nname = Same\nlang = eng\n"
                    "[broadcast.2]\nenabled = false\nname = Same\nboard = A\nslot = 0\nusb_channel = 0\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_FALSE(prof.bcast[1].enabled);
}

static void test_serializer_buffer_too_small(void)
{
    show_profile_default(&prof, "Cinema");
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_INT(-1, show_profile_serialize(&prof, text, (size_t)n)); /* no room for NUL */
    TEST_ASSERT_EQUAL_STRING("", text);
    TEST_ASSERT_EQUAL_INT(n, show_profile_serialize(&prof, text, (size_t)n + 1));
    TEST_ASSERT_EQUAL_INT(-1, show_profile_serialize(&prof, text, 10));
    TEST_ASSERT_EQUAL_INT(-1, show_profile_serialize(&prof, text, 0));
}

static void test_preset_validation(void)
{
    const char *good[] = {"8_1_1", "8_2_2", "16_2_1", "24_2_1", "24_1_2", "32_2_2", "441_1_1", "441_2_2", "48_1_1",
                          "48_4_1", "48_6_2"};
    const char *bad[] = {"", "24", "24_2", "24_2_", "24_3_1", "48_7_1", "12_1_1", "24_2_3", "24_2_1x", "4_1_1",
                         "441_3_1", "_2_1", "24__1"};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(show_preset_valid(good[i]), good[i]);
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(show_preset_valid(bad[i]), bad[i]);
    }
    TEST_ASSERT_FALSE(show_preset_valid(NULL));
}

static void test_parse_does_not_need_nul_termination(void)
{
    /* Copy the example without its NUL and follow it with junk that must not be read. */
    size_t n = strlen(EXAMPLE);
    memcpy(text, EXAMPLE, n);
    memcpy(text + n, "[broadcast.3]\nname = X\n", 23);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(text, n, &prof, &res), res.message);
    TEST_ASSERT_FALSE(prof.bcast[2].enabled);
    TEST_ASSERT_TRUE(show_profile_parse(text, n, &prof, NULL));
}

/* ---------------------------------------------------------------------------------------- */
/* Routing: mono mixes of two USB channels (mix_with), 8 input channels (2026-09-26)        */
/* ---------------------------------------------------------------------------------------- */

static void test_mix_with_parse_serialize_roundtrip(void)
{
    const char *t = "[show]\ninput_channels = 8\n"
                    "[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
                    "[broadcast.2]\nname = Hall EL\nlang = ell\nusb_channel = 3\nmix_with = 2\n" /* any order */
                    "[broadcast.3]\nname = Hall AD\nlang = ell\nusb_channel = 4\nmix_with =\n"    /* blank: mono */
                    "[broadcast.4]\nname = Hall KIDS\nlang = ell\nmix_with = 7\nusb_channel = 6\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    TEST_ASSERT_TRUE(prof.bcast[0].mix);
    TEST_ASSERT_EQUAL_UINT8(1, prof.bcast[0].mix_with);
    TEST_ASSERT_TRUE(prof.bcast[1].mix);
    TEST_ASSERT_EQUAL_UINT8(3, prof.bcast[1].usb_channel);
    TEST_ASSERT_EQUAL_UINT8(2, prof.bcast[1].mix_with);
    TEST_ASSERT_FALSE(prof.bcast[2].mix);
    TEST_ASSERT_EQUAL_UINT8(0, prof.bcast[2].mix_with);
    TEST_ASSERT_TRUE(prof.bcast[3].mix);
    TEST_ASSERT_EQUAL_UINT8(7, prof.bcast[3].mix_with);

    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 3\nmix_with = 2\n")); /* right after usb_channel */
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 4\nencrypted")); /* mono: no mix_with line */

    /* A later "mix_with =" in the same section turns a mix back into mono. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[broadcast.1]\nname = One1\nlang = eng\nmix_with = 1\nmix_with =\n"),
                             res.message);
    TEST_ASSERT_FALSE(prof.bcast[0].mix);
}

static void test_mono_profiles_serialize_as_before(void)
{
    /* The 4-channel default is the first example in docs/show-profile.md, byte for byte (op-app's port
     * checks the same text), and nothing in a mono profile mentions mix_with. */
    show_profile_default(&prof, "Cinema");
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1152, n);
    TEST_ASSERT_NULL(strstr(out_text, "mix_with"));

    /* mix_with left over from an edit is ignored while mix is false: not written, not validated. */
    prof.bcast[1].mix_with = 1;
    prof.bcast[2].mix_with = 200;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, text, sizeof text));
    TEST_ASSERT_EQUAL_STRING(out_text, text);
}

static void test_zero_filled_broadcast_means_no_mix(void)
{
    /* How a caller written before routing builds a profile: memset, then the old fields. */
    memset(&prof, 0, sizeof prof);
    prof.input_channels = 4;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        strcpy(prof.bcast[i].preset, "24_2_1");
    }
    show_broadcast_t *b = &prof.bcast[0];
    b->enabled = true;
    strcpy(b->name, "Hall INT");
    strcpy(b->lang, "eng");
    b->board = 'A';
    b->usb_channel = 0; /* == the zero mix_with, which must not count */
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_FALSE(prof.bcast[0].mix);
}

static void test_default_ch_layouts(void)
{
    char err[96];

    /* 8 channels: one stereo pair per version, mixed to mono. */
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_TRUE(prof.bcast[i].mix);
        TEST_ASSERT_EQUAL_UINT8(2 * i, prof.bcast[i].usb_channel);
        TEST_ASSERT_EQUAL_UINT8(2 * i + 1, prof.bcast[i].mix_with);
    }
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS", prof.bcast[3].name); /* names, boards, slots as the default */
    TEST_ASSERT_EQUAL_CHAR('B', prof.bcast[3].board);
    TEST_ASSERT_EQUAL_UINT8(1, prof.bcast[3].slot);
    roundtrip(&prof);

    /* 4 channels: exactly show_profile_default(). */
    show_profile_default_ch(&prof, "Odeon", 4);
    show_profile_default(&prof2, "Odeon");
    TEST_ASSERT_EQUAL_MEMORY(&prof2, &prof, sizeof prof);

    /* 5..7 channels: mono 0..3 with input_channels kept. */
    for (uint8_t ch = 5; ch <= 7; ch++) {
        show_profile_default_ch(&prof, "Cinema", ch);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
        TEST_ASSERT_EQUAL_UINT8(ch, prof.input_channels);
        TEST_ASSERT_FALSE(prof.bcast[3].mix);
        TEST_ASSERT_EQUAL_UINT8(3, prof.bcast[3].usb_channel);
    }

    /* 2..3 channels: the broadcasts without a channel are disabled, so the profile still validates. */
    show_profile_default_ch(&prof, "Cinema", 3);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(prof.bcast[2].enabled);
    TEST_ASSERT_FALSE(prof.bcast[3].enabled);
    show_profile_default_ch(&prof, "Cinema", 2);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(prof.bcast[1].enabled);
    TEST_ASSERT_FALSE(prof.bcast[2].enabled);
    TEST_ASSERT_FALSE(prof.bcast[3].enabled);
    roundtrip(&prof);

    /* Out of range: clamped to 2..16 (2..8 until 2026-10-06). */
    show_profile_default_ch(&prof, "Cinema", 0);
    TEST_ASSERT_EQUAL_UINT8(SHOW_INPUT_CH_MIN, prof.input_channels);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    show_profile_default_ch(&prof, "Cinema", 200);
    TEST_ASSERT_EQUAL_UINT8(SHOW_INPUT_CH_MAX, prof.input_channels);
    TEST_ASSERT_FALSE(prof.bcast[0].mix); /* 16 channels: the mono layout */
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
}

static void test_mix_errors(void)
{
#define ONE "[broadcast.1]\nname = One1\nlang = eng\n"
#define TWO "[broadcast.2]\nname = Two2\nlang = eng\n"
    static const bad_case_t cases[] = {
        /* Syntax (the line of the key). */
        {"[broadcast.1]\nmix_with = 16\n", 2, "mix_with"},
        {"[broadcast.1]\nmix_with = -1\n", 2, "mix_with"},
        {"[broadcast.1]\nmix_with = left\n", 2, "mix_with"},
        /* Range and sense (line 0). */
        {ONE "mix_with = 4\n", 0, "mix_with 4: must be below input_channels (4)"},
        {"[show]\ninput_channels = 8\n" ONE "usb_channel = 5\nmix_with = 5\n", 0, "must differ from usb_channel"},
        /* A channel read by two enabled broadcasts, through a mix. */
        {ONE "usb_channel = 0\nmix_with = 1\n" TWO "usb_channel = 1\n", 0, "both use USB channel 1 (mix_with)"},
        {ONE "usb_channel = 1\n" TWO "usb_channel = 2\nmix_with = 1\n", 0, "both use USB channel 1 (mix_with)"},
        {ONE "usb_channel = 0\nmix_with = 3\n" TWO "usb_channel = 2\nmix_with = 3\n", 0,
         "broadcast.1 and broadcast.2 both use USB channel 3"},
        {ONE "usb_channel = 2\nmix_with = 3\n" TWO "usb_channel = 2\nmix_with = 1\n", 0,
         "both use usb_channel 2"}, /* the old wording when usb_channel itself is shared */
    };
#undef ONE
#undef TWO
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u: '%s' -> line %d '%s'", (unsigned)i, cases[i].text, res.line,
                 res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(res.message, cases[i].needle), label);
    }

    /* A disabled broadcast's mix is not cross-checked; the same pair on an enabled one is fine alone. */
    const char *t = "[broadcast.1]\nname = Same\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
                    "[broadcast.2]\nenabled = false\nname = Same\nusb_channel = 1\nmix_with = 0\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_TRUE(prof.bcast[1].mix);
}

/* ---------------------------------------------------------------------------------------- */
/* The doc's examples and the example profiles agree with the code                          */
/* ---------------------------------------------------------------------------------------- */

static char file_buf[131072]; /* 65536 until 2026-10-29: docs/show-profile.md grew past it with stereo */

/* Reads a repo file into file_buf with CRs removed; returns its length. */
static size_t read_repo_file(const char *rel)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", SHOW_PROFILE_REPO_DIR, rel);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(file_buf, 1, sizeof file_buf - 1, f);
    fclose(f);
    TEST_ASSERT_TRUE_MESSAGE(n < sizeof file_buf - 1, path);
    size_t w = 0;
    for (size_t r = 0; r < n; r++) {
        if (file_buf[r] != '\r') {
            file_buf[w++] = file_buf[r];
        }
    }
    file_buf[w] = '\0';
    return w;
}

/* The nth (0-based) ```ini block of file_buf, copied into out. */
static void ini_block(int nth, char *out, size_t cap)
{
    const char *p = file_buf;
    for (int i = 0;; i++) {
        p = strstr(p, "```ini\n");
        TEST_ASSERT_NOT_NULL_MESSAGE(p, "docs/show-profile.md: an ```ini block is missing");
        p += 7;
        const char *end = strstr(p, "```");
        TEST_ASSERT_NOT_NULL(end);
        if (i == nth) {
            size_t n = (size_t)(end - p);
            TEST_ASSERT_TRUE(n < cap);
            memcpy(out, p, n);
            out[n] = '\0';
            return;
        }
        p = end + 3;
    }
}

static void test_doc_examples_are_what_the_code_writes(void)
{
    read_repo_file("docs/show-profile.md");

    /* Block 0 (op-app's test reads it too): show_profile_default(p, "Cinema"). */
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    ini_block(0, text, sizeof text);
    TEST_ASSERT_EQUAL_STRING(out_text, text);

    /* Block 1: show_profile_default_ch(p, "Cinema", 8). */
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_EQUAL_INT(1204, show_profile_serialize(&prof, out_text, sizeof out_text)); /* as the doc says */
    ini_block(1, text, sizeof text);
    TEST_ASSERT_EQUAL_STRING(out_text, text);
}

static void test_example_profiles_parse(void)
{
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_el.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(4, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_FALSE(prof.bcast[i].mix);
    }

    n = read_repo_file("tools/ui_sim/profiles/festival_8ch.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    TEST_ASSERT_EQUAL_STRING("EcoFrames KIDS", prof.bcast[3].name);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_TRUE(prof.bcast[i].mix); /* the ADR-0009 layout: USB 1+2, 3+4, 5+6, 7+8 */
        TEST_ASSERT_EQUAL_UINT8(2 * i, prof.bcast[i].usb_channel);
        TEST_ASSERT_EQUAL_UINT8(2 * i + 1, prof.bcast[i].mix_with);
    }
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* Each example is for its own card only. */
    char err[96];
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 8-channel USB card; this Inclusia has the 4-channel card", err);
    n = read_repo_file("tools/ui_sim/profiles/festival_el.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 8, err, sizeof err));
}

/* ---------------------------------------------------------------------------------------- */
/* The USB card check                                                                       */
/* ---------------------------------------------------------------------------------------- */

static void test_card_check(void)
{
    char err[96];

    /* A file without input_channels is a 4-channel profile: fine on the 4-channel card only. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[broadcast.1]\nname = Hall INT\nlang = eng\n"), res.message);
    TEST_ASSERT_EQUAL_UINT8(4, prof.input_channels);
    strcpy(err, "untouched");
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("untouched", err); /* as show_profile_validate(): err only on failure */
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 4-channel USB card; this Inclusia has the 8-channel card", err);

    /* The 8-channel default on both cards. */
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 8-channel USB card; this Inclusia has the 4-channel card", err);

    /* The rule is equality, as hub_api_card_check(): a 6-channel profile is refused on the
     * 8-channel card although every channel it reads exists there. */
    show_profile_default_ch(&prof, "Cinema", 6);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 6-channel USB card; this Inclusia has the 8-channel card", err);
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 4, err, sizeof err));

    /* err may be NULL; a short buffer gets the start of the message, NUL-terminated. The longest
     * message fits show_parse_result_t.message, so callers can pass res.message. */
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 4, NULL, 0));
    char tiny[8] = "xxxxxxx";
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 4, tiny, sizeof tiny));
    TEST_ASSERT_EQUAL_STRING("profile", tiny);
    prof.input_channels = 200;
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 255, res.message, sizeof res.message));
    TEST_ASSERT_EQUAL_size_t(76, strlen(res.message));

    /* docs/show-profile.md quotes the message the code writes. */
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 8, err, sizeof err));
    read_repo_file("docs/show-profile.md");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, err), err);
}

/* ---------------------------------------------------------------------------------------- */
/* Both cards: [routes.<n>ch] and show_profile_for_card() (2026-09-29, ADR-0011)            */
/* ---------------------------------------------------------------------------------------- */

static void assert_route(const show_broadcast_t *b, uint8_t usb_channel, int mix_with /* -1 = mono */)
{
    TEST_ASSERT_EQUAL_UINT8(usb_channel, b->usb_channel);
    TEST_ASSERT_EQUAL(mix_with >= 0, b->mix);
    if (mix_with >= 0) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)mix_with, b->mix_with);
    }
}

static void test_both_cards_example_file(void)
{
    char err[96];
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_usbauto.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    TEST_ASSERT_EQUAL_UINT8(4, prof.other.input_channels);
    const show_profile_t as_read = prof;

    /* The 8-channel card (laptop on USB-A port 1): the file as it is. */
    strcpy(err, "untouched");
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("untouched", err);
    assert_equal_profiles(&as_read, &prof);

    /* The 4-channel card (laptop on H2): the [routes.4ch] routes, everything else shared. */
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT8(4, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        assert_route(&prof.bcast[i], (uint8_t)i, -1);
        TEST_ASSERT_EQUAL_STRING(as_read.bcast[i].name, prof.bcast[i].name);
        TEST_ASSERT_EQUAL_STRING(as_read.bcast[i].program_info, prof.bcast[i].program_info);
    }
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 4, err, sizeof err)); /* for this card now */

    /* It keeps the 8-channel routes: a saved copy still works on both cards. */
    TEST_ASSERT_EQUAL_UINT8(8, prof.other.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_UINT8(2 * i, prof.other.route[i].usb_channel);
        TEST_ASSERT_TRUE(prof.other.route[i].mix);
        TEST_ASSERT_EQUAL_UINT8(2 * i + 1, prof.other.route[i].mix_with);
    }
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* Swapping back gives the file as read. */
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    assert_equal_profiles(&as_read, &prof);

    /* A third card: refused with show_profile_check_card()'s message, p unchanged. */
    TEST_ASSERT_FALSE(show_profile_for_card(&prof, 6, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 8-channel USB card; this Inclusia has the 6-channel card", err);
    assert_equal_profiles(&as_read, &prof);

    /* A file without the section keeps today's rule: refused on the other card. */
    n = read_repo_file("tools/ui_sim/profiles/festival_8ch.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);
    TEST_ASSERT_FALSE(show_profile_for_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 8-channel USB card; this Inclusia has the 4-channel card", err);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
}

static void test_routes_section_defaults_and_mono(void)
{
    char err[96];
    const char *head = "[show]\ninput_channels = 4\n"
                       "[broadcast.1]\nname = Hall INT\nlang = eng\n"
                       "[broadcast.2]\nname = Hall EL\nlang = ell\n"
                       "[broadcast.3]\nname = Hall AD\nlang = ell\n"
                       "[broadcast.4]\nname = Hall KIDS\nlang = ell\n";

    /* An empty section: that card's default layout (8: USB 1+2 ... 7+8). Case-insensitive name. */
    snprintf(text, sizeof text, "%s[Routes.8CH]\n", head);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.other.input_channels);
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        assert_route(&prof.bcast[i], (uint8_t)(2 * i), 2 * i + 1);
    }

    /* usb_channel.N alone is mono, also where the default mixes, and in either key order;
     * mix_with.N alone keeps the default usb_channel; "mix_with.N =" is mono. */
    snprintf(text, sizeof text,
             "%s[routes.8ch]\nusb_channel.3 = 4\nmix_with.2 = 5\nusb_channel.2 = 2\nmix_with.1 = 7\n"
             "mix_with.4 =\n",
             head);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    assert_route(&prof.bcast[0], 0, 7);
    assert_route(&prof.bcast[1], 2, 5);
    assert_route(&prof.bcast[2], 4, -1);
    assert_route(&prof.bcast[3], 6, -1);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* A repeated section adds to the first; unknown keys in it only warn. */
    snprintf(text, sizeof text, "%s[routes.8ch]\nusb_channel.1 = 1\n[broadcast.1]\nrtn = 2\n[routes.8ch]\n"
             "mix_with.1 = 0\nlevel.1 = 3\n", head);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT(1, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(1, prof.other.route[0].usb_channel);
    TEST_ASSERT_TRUE(prof.other.route[0].mix);
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.route[0].mix_with);

    /* Section names outside the pattern stay unknown sections (a warning, as before). */
    snprintf(text, sizeof text, "%s[routes.17ch]\nusb_channel.1 = 1\n[routes.4]\n[routes.1ch]\n", head);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT(3, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);

    /* A disabled broadcast's route for the other card is not checked, as in [broadcast.N]. */
    snprintf(text, sizeof text, "%s[broadcast.4]\nenabled = false\n[routes.8ch]\nusb_channel.4 = 0\n", head);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
}

static void test_routes_section_errors(void)
{
    const char *head = "[show]\ninput_channels = 8\n"
                       "[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
                       "[broadcast.2]\nname = Hall EL\nlang = ell\nusb_channel = 2\nmix_with = 3\n";
    static const struct {
        const char *tail;
        int line; /* after the 12 lines of head; 0 = a cross-field error */
        const char *message;
    } cases[] = {
        {"[routes.8ch]\n", 0, "routes.8ch: the [broadcast.N] routes are for 8 channels already (input_channels)"},
        {"[routes.4ch]\n[routes.6ch]\n", 14, "routes.6ch: one [routes.<n>ch] section per file (routes.4ch is there already)"},
        {"[routes.4ch]\nusb_channel.1 = 16\n", 14, "routes.4ch.usb_channel.1: integer 0..15"},
        {"[routes.4ch]\nmix_with.2 = x\n", 14, "routes.4ch.mix_with.2: empty (mono) or an integer 0..15"},
        {"[routes.4ch]\nusb_channel.2 = 5\n", 0, "routes.4ch.usb_channel.2 5: must be below 4"},
        {"[routes.4ch]\nmix_with.1 = 4\n", 0, "routes.4ch.mix_with.1 4: must be below 4"},
        {"[routes.4ch]\nmix_with.1 = 0\n", 0, "routes.4ch.mix_with.1 0: must differ from usb_channel.1"},
        {"[routes.4ch]\nusb_channel.2 = 0\n", 0, "routes.4ch: broadcast.1 and broadcast.2 both use USB channel 0"},
        {"[routes.4ch]\nmix_with.1 = 1\n", 0, "routes.4ch: broadcast.1 and broadcast.2 both use USB channel 1"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        snprintf(text, sizeof text, "%s%s", head, cases[i].tail);
        TEST_ASSERT_FALSE_MESSAGE(parse_str(text), cases[i].tail);
        TEST_ASSERT_EQUAL_STRING(cases[i].message, res.message);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, cases[i].tail);
        TEST_ASSERT_TRUE(strlen(res.message) < sizeof res.message - 1); /* never cut */
    }

    /* validate() checks a hand-built p->other too. */
    char err[96];
    show_profile_default_ch(&prof, "Cinema", 8);
    prof.other.input_channels = 17;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("routes.17ch: a card of 2..16 channels", err);
}

static void test_set_other_card(void)
{
    char err[96];
    show_profile_default(&prof, "Cinema"); /* 4 channels, no other card */
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);
    TEST_ASSERT_FALSE(show_profile_set_other_card(&prof, 4)); /* its own card */
    TEST_ASSERT_FALSE(show_profile_set_other_card(&prof, 17));
    TEST_ASSERT_FALSE(show_profile_set_other_card(&prof, 1));
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);

    int one_card = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 8));
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    /* Every route mixed: the largest section, 146 bytes as the doc says. */
    TEST_ASSERT_EQUAL_INT(one_card + 146, show_profile_serialize(&prof, out_text, sizeof out_text));
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* On the 8-channel card it is exactly the 8-channel default with the 4-channel routes kept. */
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    show_profile_default_ch(&prof2, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof2, 4));
    assert_equal_profiles(&prof2, &prof);

    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 0));
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);
    show_profile_default_ch(&prof2, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof2, text, sizeof text) > 0);
    TEST_ASSERT_EQUAL_STRING(text, out_text); /* removed: written as a one-card profile again */
}

static void test_doc_both_cards_snippet(void)
{
    /* Block 2 of docs/show-profile.md is the section show_profile_serialize() writes for
     * show_profile_default_ch(p, venue, 8) + show_profile_set_other_card(p, 4). */
    read_repo_file("docs/show-profile.md");
    ini_block(2, text, sizeof text);
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 4));
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1204 + 1 + (int)strlen(text), n); /* the 8-channel example, a blank line, the snippet */
    TEST_ASSERT_EQUAL_INT(1290, n);                          /* as the doc says */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out_text, text), text);
}

/* ---------------------------------------------------------------------------------------- */
/* Presentation time: [show] presentation_ms (2026-09-30, ADR-0015)                         */
/* ---------------------------------------------------------------------------------------- */

#define ONE_BCAST "[broadcast.1]\nname = Hall INT\nlang = eng\n"

static void test_presentation_time_parse_and_serialize(void)
{
    char err[96];

    /* No key: off, and every default is off. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(ONE_BCAST), res.message);
    TEST_ASSERT_EQUAL_UINT16(0, prof.presentation_ms);
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_EQUAL_UINT16(0, prof.presentation_ms);
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_EQUAL_UINT16(0, prof.presentation_ms);

    /* On: parsed, written right after input_channels, read back. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\nPresentation_MS = 500\n" ONE_BCAST), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT16(500, prof.presentation_ms);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "input_channels = 4\npresentation_ms = 500\n\n[broadcast.1]\n"));

    /* The limits, hexadecimal as every integer, and the values that mean off. */
    static const struct {
        const char *value;
        uint16_t ms;
    } good[] = {{"100", 100}, {"2000", 2000}, {"0x1F4", 500}, {"0", 0}, {"", 0}, {"\"\"", 0}};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        snprintf(text, sizeof text, "[show]\npresentation_ms = 700\npresentation_ms = %s\n" ONE_BCAST, good[i].value);
        TEST_ASSERT_TRUE_MESSAGE(parse_str(text), good[i].value);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(good[i].ms, prof.presentation_ms, good[i].value);
    }

    /* Off is never written: a profile without T is byte for byte what it was before the key. */
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, out_text, sizeof out_text));
    TEST_ASSERT_NULL(strstr(out_text, "presentation"));
    prof.presentation_ms = SHOW_PRESENTATION_MAX_MS;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT(1152 + 23, show_profile_serialize(&prof, out_text, sizeof out_text)); /* at most 23 */

    /* It is shared by both cards: the card swap keeps it, and it survives a both-cards file. */
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 4));
    prof.presentation_ms = 450;
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT16(450, prof.presentation_ms);
    copy = prof;
    roundtrip(&copy);

    /* extra_delay_ms keeps its meaning while T is off. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\nextra_delay_ms = 500\npresentation_ms = 0\n" ONE_BCAST), res.message);
    TEST_ASSERT_EQUAL_UINT16(500, prof.extra_delay_ms);
}

static void test_presentation_time_errors(void)
{
    static const bad_case_t cases[] = {
        /* Syntax and range (the line of the key). */
        {"[show]\npresentation_ms = 99\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = 1\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = 2001\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = -500\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = 0.5\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = 500 ms\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        {"[show]\npresentation_ms = 65536\n" ONE_BCAST, 2, "show.presentation_ms: 0 (off) or an integer 100..2000"},
        /* extra_delay_ms with T on, in either order (line 0). */
        {"[show]\nextra_delay_ms = 40\npresentation_ms = 500\n" ONE_BCAST, 0,
         "show.extra_delay_ms 40: must be 0 when presentation_ms is set"},
        {"[show]\npresentation_ms = 500\nextra_delay_ms = 1\n" ONE_BCAST, 0,
         "show.extra_delay_ms 1: must be 0 when presentation_ms is set"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u: '%s' -> line %d '%s'", (unsigned)i, cases[i].text, res.line,
                 res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }

    /* validate() checks a hand-built profile the same way. */
    char err[96];
    show_profile_default(&prof, "Cinema");
    prof.presentation_ms = 99;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("show.presentation_ms: 0 (off) or 100..2000", err);
    prof.presentation_ms = 2001;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("show.presentation_ms: 0 (off) or 100..2000", err);
    prof.presentation_ms = 500;
    prof.extra_delay_ms = 40;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("show.extra_delay_ms 40: must be 0 when presentation_ms is set", err);

    /* docs/show-profile.md quotes the three messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, err), err);
    TEST_ASSERT_NOT_NULL(strstr(file_buf, "`show.presentation_ms: 0 (off) or an integer 100..2000`"));
    TEST_ASSERT_NOT_NULL(strstr(file_buf, "`show.presentation_ms: 0 (off) or 100..2000`"));
}

static void test_doc_presentation_time_snippet(void)
{
    /* Block 3 of docs/show-profile.md is the [show] section show_profile_serialize() writes for
     * show_profile_default(p, "Cinema") with presentation_ms = 500, 1174 bytes in all. */
    char snippet[512];
    read_repo_file("docs/show-profile.md");
    ini_block(3, snippet, sizeof snippet);
    show_profile_default(&prof, "Cinema");
    prof.presentation_ms = 500;
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1174, n); /* as the doc says */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out_text, snippet), snippet);

    /* The snippet parses on its own (with a broadcast) to the same value. */
    snprintf(text, sizeof text, "%s" ONE_BCAST, snippet);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT16(500, prof.presentation_ms);
}

#undef ONE_BCAST

/* ---------------------------------------------------------------------------------------- */
/* Phone-only streams: [phone.1..4] (2026-10-05, ADR-0019)                                  */
/* ---------------------------------------------------------------------------------------- */

#define GR_CLEAR "\xCE\x9A\xCE\xB1\xCE\xB8\xCE\xB1\xCF\x81\xCE\xBF\xCE\xAF " \
                 "\xCE\xB4\xCE\xB9\xCE\xAC\xCE\xBB\xCE\xBF\xCE\xB3\xCE\xBF\xCE\xB9" /* Καθαροί διάλογοι */

/* Four mono broadcasts on USB 1..4 of the 8-channel card (14 lines). */
#define MONO8_HEAD                                                                                    \
    "[show]\ninput_channels = 8\n"                                                                    \
    "[broadcast.1]\nname = Hall INT\nlang = eng\n[broadcast.2]\nname = Hall EL\nlang = ell\n"         \
    "[broadcast.3]\nname = Hall AD\nlang = ell\n[broadcast.4]\nname = Hall KIDS\nlang = ell\n"

static void test_phone_streams_parse_and_roundtrip(void)
{
    const char *t = MONO8_HEAD
        "[Phone.1]\nname = Hall CLEAR\nlang = ELL\nprogram_info = " GR_CLEAR "\n"
        "[phone.3]\nname = Hall FR\nlang = fra\nusb_channel = 7\nmix_with = 6\npreset = 24_2_1\nboard = A\n"
        "[multicast]\nenabled = true\nGroup.P3 = 239.255.20.3:6000\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_EQUAL_UINT(2, res.warnings); /* preset and board: a phone stream has none */

    const show_phone_stream_t *p1 = &prof.phone[0], *p3 = &prof.phone[2];
    TEST_ASSERT_TRUE(p1->enabled); /* a present section is enabled, as [broadcast.N] */
    TEST_ASSERT_EQUAL_STRING("Hall CLEAR", p1->name);
    TEST_ASSERT_EQUAL_STRING("ell", p1->lang);
    TEST_ASSERT_EQUAL_STRING(GR_CLEAR, p1->program_info);
    TEST_ASSERT_EQUAL_UINT8(4, p1->usb_channel); /* blank: USB 5 */
    TEST_ASSERT_FALSE(p1->mix);
    const uint8_t g1[4] = {239, 255, 10, 5};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(g1, p1->group.ip, 4);
    TEST_ASSERT_EQUAL_UINT16(5012, p1->group.port);
    TEST_ASSERT_FALSE(prof.phone[1].enabled);
    TEST_ASSERT_EQUAL_UINT8(5, prof.phone[1].usb_channel);
    TEST_ASSERT_TRUE(p3->enabled);
    TEST_ASSERT_EQUAL_UINT8(7, p3->usb_channel);
    TEST_ASSERT_TRUE(p3->mix);
    TEST_ASSERT_EQUAL_UINT8(6, p3->mix_with);
    const uint8_t g3[4] = {239, 255, 20, 3};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(g3, p3->group.ip, 4);
    TEST_ASSERT_EQUAL_UINT16(6000, p3->group.port);
    TEST_ASSERT_FALSE(prof.phone[3].enabled);
    TEST_ASSERT_EQUAL_UINT16(5018, prof.phone[3].group.port);

    show_profile_t copy = prof;
    roundtrip(&copy);
    /* Only the streams in use are written: after [broadcast.4], with their group.pN after group.4. */
    TEST_ASSERT_NOT_NULL(strstr(out_text, "broadcast_id = 0\n\n[phone.1]\nenabled = true\nname = Hall CLEAR\n"
                                          "lang = ell\nprogram_info = " GR_CLEAR "\nusb_channel = 4\n\n[phone.3]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 7\nmix_with = 6\n\n[multicast]\n"));
    TEST_ASSERT_NULL(strstr(out_text, "[phone.2]"));
    TEST_ASSERT_NULL(strstr(out_text, "[phone.4]"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "group.4 = 239.255.10.4:5010\ngroup.p1 = 239.255.10.5:5012\n"
                                          "group.p3 = 239.255.20.3:6000\nsap = true\n"));

    /* A disabled stream with a name is in use (kept in the file); "enabled = false" sticks. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO8_HEAD "[phone.2]\nenabled = false\nname = Hall LATER\n"), res.message);
    TEST_ASSERT_FALSE(prof.phone[1].enabled);
    TEST_ASSERT_TRUE(show_profile_phone_in_use(&prof, 1));
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, 0));
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, -1));
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, SHOW_MAX_PHONE_STREAMS_ALL));
    copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[phone.2]\nenabled = false\nname = Hall LATER\nlang =\nprogram_info =\n"));

    /* Outside the pattern: unknown sections and keys, a warning each (as older firmware reads them all). */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO8_HEAD "[phone.13]\nname = Hall FIVE\n[phone.0]\n[phone]\n"
                                                  "[multicast]\ngroup.p13 = 239.255.10.9:5020\ngroup.p = x\ngroup.5 = x\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(6, res.warnings);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, i));
    }
}

static void test_no_phone_streams_serialize_as_before(void)
{
    char err[96];

    /* Every default has no phone stream in use, and writes nothing about them. */
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, out_text, sizeof out_text));
    TEST_ASSERT_NULL(strstr(out_text, "phone"));
    TEST_ASSERT_NULL(strstr(out_text, ".p"));
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 4));
    TEST_ASSERT_EQUAL_INT(1290, show_profile_serialize(&prof, out_text, sizeof out_text));
    TEST_ASSERT_NULL(strstr(out_text, ".p"));

    /* Leftovers of a stream that is neither enabled nor named are ignored: not written, not validated. */
    show_profile_default(&prof, "Cinema");
    prof.phone[0].usb_channel = 200;
    prof.phone[0].mix = true;
    prof.phone[1].group.port = 0;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, out_text, sizeof out_text));

    /* How a caller written before phone streams builds a profile: memset, then the old fields. */
    memset(&prof, 0, sizeof prof);
    prof.input_channels = 4;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        strcpy(prof.bcast[i].preset, "24_2_1");
        prof.bcast[i].board = 'A';
    }
    prof.bcast[0].enabled = true;
    strcpy(prof.bcast[0].name, "Hall INT");
    strcpy(prof.bcast[0].lang, "eng");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NULL(strstr(out_text, "phone"));

    /* A zero-filled group means the default group.pN (validated and written as such). */
    prof.input_channels = 8;
    prof.phone[1].enabled = true;
    strcpy(prof.phone[1].name, "Hall CLEAR");
    strcpy(prof.phone[1].lang, "ell");
    prof.phone[1].usb_channel = 5;
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        prof.mcast.group[g].ip[0] = 239;
        prof.mcast.group[g].ip[3] = (uint8_t)(g + 1);
        prof.mcast.group[g].port = 5004;
    }
    prof.mcast.enabled = true;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "group.p2 = 239.255.10.6:5014\n"));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_default_mono8(void)
{
    char err[96];
    show_profile_default_mono8(&prof, "Cinema");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        assert_route(&prof.bcast[i], (uint8_t)i, -1); /* USB 1..4 mono */
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        TEST_ASSERT_FALSE(prof.phone[i].enabled); /* default: no phone-only streams */
        TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, i));
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.phone[i].usb_channel); /* USB 5..8 */
        TEST_ASSERT_FALSE(prof.phone[i].mix);
    }
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 8, err, sizeof err));

    /* It is the 4-channel default with input_channels = 8, as the doc says. */
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, out_text, sizeof out_text));
    show_profile_default(&prof2, "Cinema");
    prof2.input_channels = 8;
    TEST_ASSERT_EQUAL_MEMORY(&prof2, &prof, sizeof prof);

    /* Naming and enabling the four phone streams is all the eight versions need. */
    static const char *names[SHOW_MAX_PHONE_STREAMS] = {"Cinema CLEAR", "Cinema EASY", "Cinema FR", "Cinema COMM"};
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        prof.phone[i].enabled = true;
        strcpy(prof.phone[i].name, names[i]);
        strcpy(prof.phone[i].lang, "ell");
    }
    prof.mcast.enabled = true;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* The stereo-pair 8-channel default leaves no channel for them. */
    show_profile_default_ch(&prof2, "Cinema", 8);
    memcpy(prof2.phone, prof.phone, sizeof prof2.phone);
    TEST_ASSERT_FALSE(show_profile_validate(&prof2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.3 and phone.1 both use USB channel 4", err);
}

static void test_phone_stream_errors(void)
{
    static const bad_case_t cases[] = {
        /* Syntax (the line of the key, after the 14 lines of MONO8_HEAD). */
        {MONO8_HEAD "[phone.1]\nenabled = maybe\n", 16, "phone.1.enabled: true or false"},
        {MONO8_HEAD "[phone.1]\nname = abc\n", 16, "phone.1.name: 4..32 bytes of UTF-8 text"},
        {MONO8_HEAD "[phone.2]\nname = 0123456789012345678901234567890123\n", 16,
         "phone.2.name: 4..32 bytes of UTF-8 text"},
        {MONO8_HEAD "[phone.1]\nname = Bad \xC3\x28 name\n", 16, "phone.1.name: 4..32 bytes of UTF-8 text"},
        {MONO8_HEAD "[phone.3]\nlang = xx\n", 16, "phone.3.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {MONO8_HEAD "[phone.3]\nlang = e1l\n", 16, "phone.3.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {MONO8_HEAD "[phone.4]\nprogram_info = 0123456789012345678901234567890123456789012345678901234567890123\n",
         16, "phone.4.program_info: up to 63 bytes of UTF-8 text"},
        {MONO8_HEAD "[phone.1]\nusb_channel = 16\n", 16, "phone.1.usb_channel: integer 0..15"},
        {MONO8_HEAD "[phone.1]\nmix_with = left\n", 16, "phone.1.mix_with: empty (mono) or an integer 0..15"},
        {MONO8_HEAD "[multicast]\ngroup.p2 = 192.168.1.10:5004\n", 16,
         "multicast.group.p2: expected a multicast address a.b.c.d:port (224.0.0.0/4)"},
        /* Cross-field (line 0). */
        {MONO8_HEAD "[phone.1]\nlang = ell\n", 0, "phone.1.name: 4..32 bytes of UTF-8 text"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\n", 0, "phone.1.lang: 3 lowercase letters (ISO 639-3)"},
        {"[broadcast.1]\nname = Hall INT\nlang = eng\n[phone.1]\nname = Hall CLEAR\nlang = ell\n", 0,
         "phone.1.usb_channel 4: must be below input_channels (4)"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\nusb_channel = 6\nmix_with = 6\n", 0,
         "phone.1.mix_with 6: must differ from usb_channel"},
        {"[broadcast.1]\nname = Hall INT\nlang = eng\n[phone.1]\nname = Hall CLEAR\nlang = ell\nusb_channel = 1\n"
         "mix_with = 4\n",
         0, "phone.1.mix_with 4: must be below input_channels (4)"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\nusb_channel = 3\n", 0,
         "broadcast.4 and phone.1 both use USB channel 3"},
        {MONO8_HEAD "[phone.2]\nname = Hall CLEAR\nlang = ell\nmix_with = 0\n", 0,
         "broadcast.1 and phone.2 both use USB channel 0"},
        {MONO8_HEAD "[phone.1]\nname = Hall EL\nlang = ell\n", 0, "broadcast.2 and phone.1 have the same name"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\nmix_with = 6\n[phone.3]\nname = Hall FR\nlang = fra\n",
         0, "phone.1 and phone.3 both use USB channel 6"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\n[phone.2]\nname = Hall CLEAR\nlang = ell\n", 0,
         "phone.1 and phone.2 have the same name"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\n[multicast]\nenabled = true\n"
                    "group.p1 = 239.255.10.2:5006\n",
         0, "multicast.group.2 and group.p1 are identical"},
        {MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\n[phone.4]\nname = Hall COMM\nlang = eng\n"
                    "[multicast]\nenabled = true\ngroup.p4 = 239.255.10.5:5012\n",
         0, "multicast.group.p1 and group.p4 are identical"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u -> line %d '%s'", (unsigned)i, res.line, res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }

    /* Disabled phone streams are not cross-checked; the multicast groups only while it is enabled. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO8_HEAD "[phone.1]\nenabled = false\nname = Hall EL\nusb_channel = 0\n"
                                                  "[phone.2]\nname = Hall CLEAR\nlang = ell\n"
                                                  "[multicast]\ngroup.p2 = 239.255.10.1:5004\n"),
                             res.message);
    char err[96];
    show_profile_default_mono8(&prof, "Cinema");
    prof.phone[0].enabled = true;
    strcpy(prof.phone[0].name, "Cinema CLEAR");
    strcpy(prof.phone[0].lang, "ell");
    prof.mcast.enabled = true;
    prof.phone[0].group.ip[0] = 10;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("multicast.group.p1: not a multicast address/port", err);

    /* An enabled phone stream does not count as a broadcast. */
    TEST_ASSERT_FALSE(parse_str("[show]\ninput_channels = 8\n[phone.1]\nname = Hall CLEAR\nlang = ell\n"));
    TEST_ASSERT_EQUAL_STRING("no broadcast is enabled", res.message);

    /* docs/show-profile.md quotes some of these messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {"broadcast.2 and phone.1 have the same name", "phone.1 and phone.3 have the same name",
                                   "broadcast.4 and phone.1 both use USB channel 3",
                                   "phone.1.usb_channel 4: must be below input_channels (4)",
                                   "multicast.group.2 and group.p1 are identical", "no broadcast is enabled"};
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

static void test_phone_streams_on_the_other_card(void)
{
    char err[96];
    /* An 8-channel mono profile with two phone streams, and its routes for the 4-channel card: there
     * the laptop sends INT, EL, CLEAR, FR, so AD and KIDS are off and the phone streams move. */
    const char *t = MONO8_HEAD
        "[phone.1]\nname = Hall CLEAR\nlang = ell\n"
        "[phone.2]\nname = Hall FR\nlang = fra\nusb_channel = 7\nmix_with = 6\n"
        "[routes.4ch]\nusb_channel.p1 = 3\nmix_with.p2 = 1\nusb_channel.p2 = 2\nmix_with.p1 =\n";
    TEST_ASSERT_FALSE(parse_str(t)); /* the other card's routes are checked with the enabled broadcasts */
    TEST_ASSERT_EQUAL_STRING("routes.4ch: broadcast.4 and phone.1 both use USB channel 3", res.message);
    TEST_ASSERT_EQUAL_INT(0, res.line);

    /* With AD and KIDS off the file is valid, and the 4-channel card gets the phone routes. */
    snprintf(text, sizeof text, "%s[broadcast.3]\nenabled = false\n[broadcast.4]\nenabled = false\n", t);
    TEST_ASSERT_FALSE(parse_str(text)); /* phone.2 mixes channel 1 with 2: broadcast.2 reads 1 */
    TEST_ASSERT_EQUAL_STRING("routes.4ch: broadcast.2 and phone.2 both use USB channel 1", res.message);
    snprintf(text, sizeof text, "%s[broadcast.3]\nenabled = false\n[broadcast.4]\nenabled = false\n"
             "[routes.4ch]\nmix_with.p2 =\n", t);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    const show_profile_t as_read = prof;
    TEST_ASSERT_EQUAL_UINT8(3, prof.other_phone[0].usb_channel);
    TEST_ASSERT_FALSE(prof.other_phone[0].mix);
    TEST_ASSERT_EQUAL_UINT8(2, prof.other_phone[1].usb_channel);
    TEST_ASSERT_FALSE(prof.other_phone[1].mix);
    TEST_ASSERT_EQUAL_UINT8(6, prof.other_phone[2].usb_channel); /* unused: the blank route */
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT8(3, prof.phone[0].usb_channel);
    TEST_ASSERT_EQUAL_UINT8(2, prof.phone[1].usb_channel);
    TEST_ASSERT_FALSE(prof.phone[1].mix);
    TEST_ASSERT_EQUAL_UINT8(7, prof.other_phone[1].usb_channel); /* the 8-channel routes kept */
    TEST_ASSERT_TRUE(prof.other_phone[1].mix);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[routes.8ch]\nusb_channel.1 = 0\nusb_channel.2 = 1\nusb_channel.3 = 2\n"
                                          "usb_channel.4 = 3\nusb_channel.p1 = 4\nusb_channel.p2 = 7\nmix_with.p2 = 6\n"));
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    assert_equal_profiles(&as_read, &prof);

    /* Errors in the section, as for the broadcasts' keys. */
    static const struct {
        const char *tail;
        const char *message;
    } cases[] = {
        {"[routes.4ch]\nusb_channel.p1 = 16\n", "routes.4ch.usb_channel.p1: integer 0..15"},
        {"[routes.4ch]\nmix_with.p2 = x\n", "routes.4ch.mix_with.p2: empty (mono) or an integer 0..15"},
        {"[routes.4ch]\nusb_channel.1 = 0\n", "routes.4ch.usb_channel.p1 4: must be below 4"}, /* the blank route */
        {"[routes.4ch]\nusb_channel.p1 = 2\nmix_with.p1 = 4\n", "routes.4ch.mix_with.p1 4: must be below 4"},
        {"[routes.4ch]\nusb_channel.p1 = 2\nmix_with.p1 = 2\n", "routes.4ch.mix_with.p1 2: must differ from usb_channel.p1"},
        {"[routes.4ch]\nusb_channel.p1 = 1\n", "routes.4ch: broadcast.2 and phone.1 both use USB channel 1"},
    };
    const char *head = "[show]\ninput_channels = 8\n"
                       "[broadcast.1]\nname = Hall INT\nlang = eng\n[broadcast.2]\nname = Hall EL\nlang = ell\n"
                       "[phone.1]\nname = Hall CLEAR\nlang = ell\n";
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        snprintf(text, sizeof text, "%s%s", head, cases[i].tail);
        TEST_ASSERT_FALSE_MESSAGE(parse_str(text), cases[i].tail);
        TEST_ASSERT_EQUAL_STRING(cases[i].message, res.message);
    }
    snprintf(text, sizeof text, "%s[phone.2]\nname = Hall FR\nlang = fra\n[routes.4ch]\nusb_channel.p1 = 2\n"
             "usb_channel.p2 = 2\n", head);
    TEST_ASSERT_FALSE(parse_str(text));
    TEST_ASSERT_EQUAL_STRING("routes.4ch: phone.1 and phone.2 both use USB channel 2", res.message);

    /* set_other_card gives the phone streams the blank routes, and 0 removes them. */
    show_profile_default_mono8(&prof, "Cinema");
    prof.other_phone[0].usb_channel = 77;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 4));
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.other_phone[i].usb_channel);
    }
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err); /* none enabled */
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 0));
    TEST_ASSERT_EQUAL_UINT8(0, prof.other_phone[0].usb_channel);
}

static void test_example_profile_with_phone_streams(void)
{
    char err[96];
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_mono8.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    TEST_ASSERT_TRUE(prof.mcast.enabled);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        assert_route(&prof.bcast[i], (uint8_t)i, -1);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        TEST_ASSERT_TRUE(prof.phone[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.phone[i].usb_channel);
        TEST_ASSERT_FALSE(prof.phone[i].mix);
    }
    TEST_ASSERT_EQUAL_STRING("EcoFrames CLEAR", prof.phone[0].name);
    TEST_ASSERT_EQUAL_STRING("fra", prof.phone[2].lang);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_for_card(&prof, 4, err, sizeof err));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_doc_phone_streams_snippet(void)
{
    /* Block 4 of docs/show-profile.md: the end of what show_profile_serialize() writes for
     * show_profile_default_mono8(p, "Cinema") with phone stream 1 named and multicast on. */
    char snippet[1024];
    read_repo_file("docs/show-profile.md");
    ini_block(4, snippet, sizeof snippet);
    show_profile_default_mono8(&prof, "Cinema");
    prof.phone[0].enabled = true;
    strcpy(prof.phone[0].name, "Cinema CLEAR");
    strcpy(prof.phone[0].lang, "ell");
    strcpy(prof.phone[0].program_info, GR_CLEAR);
    prof.mcast.enabled = true;
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1300, n); /* as the doc says */
    size_t sn = strlen(snippet);
    TEST_ASSERT_TRUE((size_t)n > sn);
    TEST_ASSERT_EQUAL_STRING(snippet, out_text + n - sn); /* at its end */

    /* The snippet's [phone.1] lines with a broadcast parse to the same stream. */
    snprintf(text, sizeof text, "[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n%s", snippet);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_TRUE(prof.phone[0].enabled);
    TEST_ASSERT_EQUAL_STRING(GR_CLEAR, prof.phone[0].program_info);
}

static void test_largest_profile_fits(void)
{
    /* Every text at its longest, both cards, T on, four phone streams in use, encrypted broadcasts:
     * the size the doc gives for a large profile. */
    char err[96];
    show_profile_default_mono8(&prof, "Cinema");
    memset(prof.name, 'n', SHOW_NAME_MAX - 1);
    prof.name[SHOW_NAME_MAX - 1] = '\0';
    prof.extra_delay_ms = 0;
    prof.presentation_ms = SHOW_PRESENTATION_MAX_MS;
    prof.tx_power_dbm = -30;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &prof.bcast[i];
        memset(b->name, 'a' + i, SHOW_BCAST_NAME_MAX - 1);
        b->name[SHOW_BCAST_NAME_MAX - 1] = '\0';
        memset(b->program_info, 'p', SHOW_PROGRAM_INFO_MAX - 1);
        b->program_info[SHOW_PROGRAM_INFO_MAX - 1] = '\0';
        strcpy(b->preset, "441_2_2");
        b->rtn = 15;
        b->encrypted = true;
        memset(b->broadcast_code, 'c', SHOW_BCAST_CODE_MAX - 1);
        b->broadcast_code[SHOW_BCAST_CODE_MAX - 1] = '\0';
        b->broadcast_id = 0xFFFFF0u + (uint32_t)i;
        b->usb_channel = (uint8_t)i;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        show_phone_stream_t *ph = &prof.phone[i];
        ph->enabled = true;
        memset(ph->name, 'e' + i, SHOW_BCAST_NAME_MAX - 1);
        ph->name[SHOW_BCAST_NAME_MAX - 1] = '\0';
        strcpy(ph->lang, "ell");
        memset(ph->program_info, 'q', SHOW_PROGRAM_INFO_MAX - 1);
        ph->program_info[SHOW_PROGRAM_INFO_MAX - 1] = '\0';
        ph->usb_channel = (uint8_t)(4 + i);
        ph->group = (show_mcast_group_t){{239, 255, 100, (uint8_t)(100 + i)}, (uint16_t)(60000 + 2 * i)};
    }
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        prof.mcast.group[g] = (show_mcast_group_t){{239, 255, 200, (uint8_t)(200 + g)}, (uint16_t)(60010 + 2 * g)};
    }
    prof.mcast.enabled = true;
    prof.mcast.double_send = false;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 6));
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        prof.other.route[i] = (show_route_t){.usb_channel = (uint8_t)i, .mix = false};
    }
    prof.bcast[0].mix = true; /* a mix needs two channels: one broadcast mixes on each card */
    prof.bcast[0].mix_with = 4;
    prof.phone[0].usb_channel = 5;
    prof.phone[1].usb_channel = 6;
    prof.phone[2].usb_channel = 7;
    prof.phone[3].enabled = false; /* still written: it has a name */
    prof.other.route[0] = (show_route_t){.usb_channel = 0, .mix = true, .mix_with = 4};
    prof.other_phone[0] = (show_route_t){.usb_channel = 5};
    prof.other_phone[1] = (show_route_t){.usb_channel = 1};
    prof.other_phone[2] = (show_route_t){.usb_channel = 2};
    prof.other.route[1].usb_channel = 3;
    prof.bcast[2].enabled = false;
    prof.bcast[3].enabled = false;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_INT(2611, n); /* as the doc says */
    show_profile_t copy = prof;
    roundtrip(&copy);
}

/* ---------------------------------------------------------------------------------------- */
/* Sixteen versions, the film plan's keys, ui_lang (2026-10-06, ADR-0025 / ADR-0020 / ADR-0022)  */
/* ---------------------------------------------------------------------------------------- */

/* Four mono broadcasts on USB 1..4 of the 16-channel card (14 lines). */
#define MONO16_HEAD                                                                                   \
    "[show]\ninput_channels = 16\n"                                                                   \
    "[broadcast.1]\nname = Hall INT\nlang = eng\n[broadcast.2]\nname = Hall EL\nlang = ell\n"         \
    "[broadcast.3]\nname = Hall AD\nlang = ell\n[broadcast.4]\nname = Hall KIDS\nlang = ell\n"

static void test_default_mono16(void)
{
    char err[96];
    TEST_ASSERT_EQUAL_INT(4, SHOW_MAX_PHONE_STREAMS); /* what the consumers written before loop to */
    TEST_ASSERT_EQUAL_INT(12, SHOW_MAX_PHONE_STREAMS_ALL);
    TEST_ASSERT_EQUAL_INT(16, SHOW_MAX_STREAMS);

    show_profile_default_mono16(&prof, "Cinema");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_UINT8(16, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        assert_route(&prof.bcast[i], (uint8_t)i, -1); /* USB 1..4 mono */
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *ph = &prof.phone[i];
        TEST_ASSERT_FALSE(ph->enabled); /* default: no phone-only streams */
        TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, i));
        TEST_ASSERT_EQUAL_UINT8(4 + i, ph->usb_channel); /* USB 5..16 */
        TEST_ASSERT_FALSE(ph->mix);
        const uint8_t ip[4] = {239, 255, 10, (uint8_t)(5 + i)}; /* streams 5..16 */
        TEST_ASSERT_EQUAL_UINT8_ARRAY(ip, ph->group.ip, 4);
        TEST_ASSERT_EQUAL_UINT16(5012 + 2 * i, ph->group.port);
    }
    TEST_ASSERT_EQUAL_UINT16(5034, prof.phone[11].group.port);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("profile for the 16-channel USB card; this Inclusia has the 8-channel card", err);

    /* It is the 4-channel default with input_channels = 16, and show_profile_default_ch(.., 16). */
    TEST_ASSERT_EQUAL_INT(1153, show_profile_serialize(&prof, out_text, sizeof out_text));
    show_profile_default(&prof2, "Cinema");
    prof2.input_channels = 16;
    TEST_ASSERT_EQUAL_MEMORY(&prof2, &prof, sizeof prof);
    show_profile_default_ch(&prof2, "Cinema", 16);
    TEST_ASSERT_EQUAL_MEMORY(&prof2, &prof, sizeof prof);
    show_profile_default_ch(&prof2, "Cinema", 12); /* any count above 8 but the 8-channel card: mono */
    TEST_ASSERT_EQUAL_UINT8(12, prof2.input_channels);
    TEST_ASSERT_FALSE(prof2.bcast[3].mix);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof2, err, sizeof err), err);

    /* Naming and enabling the twelve phone streams is all sixteen versions need. */
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        prof.phone[i].enabled = true;
        snprintf(prof.phone[i].name, sizeof prof.phone[i].name, "Cinema V%02d", i + 5);
        strcpy(prof.phone[i].lang, "ell");
    }
    prof.mcast.enabled = true;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 12\n\n[phone.10]\nenabled = true\nname = Cinema V14\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[phone.12]\nenabled = true\nname = Cinema V16\nlang = ell\nprogram_info =\n"
                                          "usb_channel = 15\n\n[multicast]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "group.p9 = 239.255.10.13:5028\ngroup.p10 = 239.255.10.14:5030\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "group.p12 = 239.255.10.16:5034\nsap = true\n"));

    /* Two of them with one name, or one USB channel, are refused as for streams 1..4. */
    strcpy(prof.phone[11].name, "Cinema V05");
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("phone.1 and phone.12 have the same name", err);
    strcpy(prof.phone[11].name, "Cinema V16");
    prof.phone[10].usb_channel = 15;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("phone.11 and phone.12 both use USB channel 15", err);
    prof.phone[10].usb_channel = 14;
    prof.phone[11].group = prof.phone[10].group;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("multicast.group.p11 and group.p12 are identical", err);

    /* On the 8-channel card phone streams 5..12 have no channel of their own (blank: USB 9..16). */
    show_profile_default_mono8(&prof2, "Cinema");
    prof2.phone[4] = prof.phone[4];
    TEST_ASSERT_FALSE(show_profile_validate(&prof2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("phone.5.usb_channel 8: must be below input_channels (8)", err);
}

static void test_phone_streams_5_to_12(void)
{
    char err[96];
    const char *t = MONO16_HEAD
        "[phone.10]\nname = Hall TEN\nlang = deu\nusb_channel = 13\nmix_with = 12\n"
        "[PHONE.12]\nname = Hall TWELVE\nlang = ita\n"
        "[multicast]\nenabled = true\nGroup.P10 = 239.255.20.10:6010\n"
        "[routes.8ch]\nusb_channel.1 = 0\nusb_channel.2 = 1\nusb_channel.3 = 2\nusb_channel.4 = 3\n"
        "usb_channel.p10 = 7\nUSB_CHANNEL.P12 = 6\nmix_with.p12 = 5\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(t), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    const show_phone_stream_t *p10 = &prof.phone[9], *p12 = &prof.phone[11];
    TEST_ASSERT_TRUE(p10->enabled);
    TEST_ASSERT_EQUAL_STRING("deu", p10->lang);
    TEST_ASSERT_EQUAL_UINT8(13, p10->usb_channel);
    TEST_ASSERT_TRUE(p10->mix);
    TEST_ASSERT_EQUAL_UINT8(12, p10->mix_with);
    TEST_ASSERT_EQUAL_UINT16(6010, p10->group.port);
    TEST_ASSERT_TRUE(p12->enabled);
    TEST_ASSERT_EQUAL_UINT8(15, p12->usb_channel); /* blank: USB 16 */
    TEST_ASSERT_EQUAL_UINT16(5034, p12->group.port);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, i)); /* what a consumer written before sees */
    }
    TEST_ASSERT_EQUAL_UINT8(7, prof.other_phone[9].usb_channel);
    TEST_ASSERT_FALSE(prof.other_phone[9].mix);
    TEST_ASSERT_EQUAL_UINT8(6, prof.other_phone[11].usb_channel);
    TEST_ASSERT_TRUE(prof.other_phone[11].mix);
    TEST_ASSERT_EQUAL_UINT8(5, prof.other_phone[11].mix_with);

    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "broadcast_id = 0\n\n[phone.10]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 13\nmix_with = 12\n\n[phone.12]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[routes.8ch]\nusb_channel.1 = 0\nusb_channel.2 = 1\nusb_channel.3 = 2\n"
                                          "usb_channel.4 = 3\nusb_channel.p10 = 7\nusb_channel.p12 = 6\n"
                                          "mix_with.p12 = 5\n\n[multicast]\n"));

    /* The hub with the 8-channel card takes those routes, and swaps back. */
    const show_profile_t as_read = prof;
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    TEST_ASSERT_EQUAL_UINT8(7, prof.phone[9].usb_channel);
    TEST_ASSERT_EQUAL_UINT8(6, prof.phone[11].usb_channel);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 16, err, sizeof err));
    assert_equal_profiles(&as_read, &prof);

    /* An 8-channel file with routes for the 16-channel card: an empty [routes.16ch] is its mono layout. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO8_HEAD "[phone.1]\nname = Hall CLEAR\nlang = ell\n"
                                                  "[phone.9]\nenabled = false\nname = Hall NINE\nusb_channel = 5\n"
                                                  "[routes.16ch]\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT8(16, prof.other.input_channels);
    TEST_ASSERT_FALSE(prof.other.route[0].mix);
    TEST_ASSERT_EQUAL_UINT8(12, prof.other_phone[8].usb_channel);
    copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[routes.16ch]\nusb_channel.1 = 0\nusb_channel.2 = 1\nusb_channel.3 = 2\n"
                                          "usb_channel.4 = 3\nusb_channel.p1 = 4\nusb_channel.p9 = 12\n"));
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT8(16, prof.input_channels);

    /* Errors name the stream with two digits as with one. */
    static const bad_case_t cases[] = {
        {MONO16_HEAD "[phone.11]\nusb_channel = 16\n", 16, "phone.11.usb_channel: integer 0..15"},
        {MONO16_HEAD "[phone.12]\nlang = italian\n", 16,
         "phone.12.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {MONO16_HEAD "[multicast]\ngroup.p12 = 10.0.0.1:5004\n", 16,
         "multicast.group.p12: expected a multicast address a.b.c.d:port (224.0.0.0/4)"},
        {MONO16_HEAD "[phone.10]\nname = Hall TEN\nlang = deu\nusb_channel = 2\n", 0,
         "broadcast.3 and phone.10 both use USB channel 2"},
        {MONO16_HEAD "[routes.8ch]\nusb_channel.p11 = x\n", 16, "routes.8ch.usb_channel.p11: integer 0..15"},
        {MONO8_HEAD "[routes.16ch]\nmix_with.p9 = 16\n", 16, "routes.16ch.mix_with.p9: empty (mono) or an integer 0..15"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u -> line %d '%s'", (unsigned)i, res.line, res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }

    /* Outside the pattern: unknown sections and keys, a warning each (as older firmware reads them all). */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO16_HEAD "[phone.13]\nname = Hall 13\n[phone.012]\n[phone.1a]\n"
                                                   "[multicast]\ngroup.p13 = 239.255.10.17:5036\ngroup.p01 = x\n"
                                                   "group.p100 = x\n[routes.017ch]\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(7, res.warnings);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, i));
    }
    TEST_ASSERT_EQUAL_UINT8(0, prof.other.input_channels);
}

static void test_film_plan_keys(void)
{
    char err[96];
    /* Absent: 0 (the build default) and auto, and nothing is written: every profile stays as before. */
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_EQUAL_UINT8(0, prof.mcast_hub_encode_max);
    TEST_ASSERT_EQUAL_UINT8(SHOW_MCAST_QUALITY_AUTO, prof.mcast_quality_kbps);
    TEST_ASSERT_EQUAL_INT(1152, show_profile_serialize(&prof, out_text, sizeof out_text));
    TEST_ASSERT_NULL(strstr(out_text, "hub_encode_max"));
    TEST_ASSERT_NULL(strstr(out_text, "quality"));

    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO8_HEAD "[multicast]\nHub_Encode_Max = 6\nquality = 96\n"), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(6, prof.mcast_hub_encode_max);
    TEST_ASSERT_EQUAL_UINT8(96, prof.mcast_quality_kbps);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "sap = true\ndouble_send = true\nhub_encode_max = 6\nquality = 96\n"));
    int with_keys = (int)strlen(out_text);
    copy.mcast_hub_encode_max = 0;
    copy.mcast_quality_kbps = SHOW_MCAST_QUALITY_AUTO;
    TEST_ASSERT_EQUAL_INT(with_keys - 19 - 13, show_profile_serialize(&copy, out_text, sizeof out_text)); /* two lines */

    static const struct {
        const char *line;
        uint8_t max, kbps;
    } good[] = {
        {"hub_encode_max = 0\n", 0, 0}, {"hub_encode_max =\n", 0, 0},   {"hub_encode_max = 8\n", 8, 0},
        {"quality = auto\n", 0, 0},     {"quality = AUTO\n", 0, 0},     {"quality =\n", 0, 0},
        {"quality = 64\n", 0, 64},      {"quality = 128\n", 0, 128},    {"hub_encode_max = 1\nquality = 64\n", 1, 64},
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        snprintf(text, sizeof text, MONO8_HEAD "[multicast]\n%s", good[i].line);
        TEST_ASSERT_TRUE_MESSAGE(parse_str(text), good[i].line);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(good[i].max, prof.mcast_hub_encode_max, good[i].line);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(good[i].kbps, prof.mcast_quality_kbps, good[i].line);
    }
    static const bad_case_t bad[] = {
        {MONO8_HEAD "[multicast]\nhub_encode_max = 9\n", 16, "multicast.hub_encode_max: integer 0..8 (0 = the build default)"},
        {MONO8_HEAD "[multicast]\nhub_encode_max = -1\n", 16, "multicast.hub_encode_max: integer 0..8 (0 = the build default)"},
        {MONO8_HEAD "[multicast]\nhub_encode_max = all\n", 16, "multicast.hub_encode_max: integer 0..8 (0 = the build default)"},
        {MONO8_HEAD "[multicast]\nquality = 100\n", 16, "multicast.quality: auto, 64, 96 or 128 (kbit/s)"},
        {MONO8_HEAD "[multicast]\nquality = 32\n", 16, "multicast.quality: auto, 64, 96 or 128 (kbit/s)"},
        {MONO8_HEAD "[multicast]\nquality = 256\n", 16, "multicast.quality: auto, 64, 96 or 128 (kbit/s)"},
        {MONO8_HEAD "[multicast]\nquality = high\n", 16, "multicast.quality: auto, 64, 96 or 128 (kbit/s)"},
        {MONO8_HEAD "[multicast]\nquality = 128k\n", 16, "multicast.quality: auto, 64, 96 or 128 (kbit/s)"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(parse_str(bad[i].text), bad[i].text);
        TEST_ASSERT_EQUAL_INT_MESSAGE(bad[i].line, res.line, bad[i].text);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(bad[i].needle, res.message, bad[i].text);
    }

    /* validate() checks a hand-built profile, multicast on or off. */
    show_profile_default(&prof, "Cinema");
    prof.mcast_hub_encode_max = 9;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("multicast.hub_encode_max: 0..8", err);
    prof.mcast_hub_encode_max = 8;
    prof.mcast_quality_kbps = 100;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("multicast.quality: auto, 64, 96 or 128 (kbit/s)", err);
    prof.mcast_quality_kbps = 128;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* ADR-0025's table by the number of hub-encoded phone streams, and the laptop's 128. */
    static const uint8_t table[17] = {128, 128, 128, 128, 128, 96, 96, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64};
    for (unsigned n = 0; n <= 16; n++) {
        TEST_ASSERT_EQUAL_UINT8(table[n], show_profile_auto_kbps(n));
    }
    prof.mcast_quality_kbps = SHOW_MCAST_QUALITY_AUTO;
    TEST_ASSERT_EQUAL_UINT8(128, show_profile_mcast_kbps(&prof, 4, false));
    TEST_ASSERT_EQUAL_UINT8(96, show_profile_mcast_kbps(&prof, 6, false));
    TEST_ASSERT_EQUAL_UINT8(64, show_profile_mcast_kbps(&prof, 8, false));
    TEST_ASSERT_EQUAL_UINT8(128, show_profile_mcast_kbps(&prof, 8, true));
    prof.mcast_quality_kbps = 64; /* forced: every stream, the laptop's too */
    TEST_ASSERT_EQUAL_UINT8(64, show_profile_mcast_kbps(&prof, 2, false));
    TEST_ASSERT_EQUAL_UINT8(64, show_profile_mcast_kbps(&prof, 8, true));

    /* docs/show-profile.md quotes the messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {"multicast.hub_encode_max: integer 0..8 (0 = the build default)",
                                   "multicast.quality: auto, 64, 96 or 128 (kbit/s)",
                                   "show.ui_lang: a language code such as ell, el or pt-BR (up to 11 characters)",
                                   "phone.5.usb_channel 8: must be below input_channels (8)"};
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

static void test_ui_lang(void)
{
    char err[96];
    static const struct {
        const char *value, *stored;
    } good[] = {
        {"ell", "ell"},       {"EL", "el"},           {"pt-BR", "pt-BR"},         {"PT-br", "pt-br"},
        {"es-419", "es-419"}, {"zh_Hant", "zh_Hant"}, {"Ell-GR-x1", "ell-GR-x1"}, {"\"fra\"", "fra"},
        {"", ""},             {"sr-Latn-RS", "sr-Latn-RS"},
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        snprintf(text, sizeof text, "[show]\nui_lang = %s\n[broadcast.1]\nname = Hall INT\nlang = eng\n", good[i].value);
        TEST_ASSERT_TRUE_MESSAGE(parse_str(text), good[i].value);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(good[i].stored, prof.ui_lang, good[i].value);
        show_profile_t copy = prof;
        roundtrip(&copy);
    }
    static const char *bad[] = {"e",   "ellx",     "el-",   "el--gr", "el-123456789", "pt-BRA-ZILIAN", "el gr",
                                "1el", "-el",      "el-g!", "e\xCE\xBB", "\xCE\xB5\xCE\xBB", "ell_"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        snprintf(text, sizeof text, "[show]\nui_lang = %s\n[broadcast.1]\nname = Hall INT\nlang = eng\n", bad[i]);
        TEST_ASSERT_FALSE_MESSAGE(parse_str(text), bad[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, res.line, bad[i]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("show.ui_lang: a language code such as ell, el or pt-BR (up to 11 characters)",
                                         res.message, bad[i]);
    }

    /* Written after input_channels (and presentation_ms), only when set. */
    show_profile_default(&prof, "Cinema");
    strcpy(prof.ui_lang, "ell");
    TEST_ASSERT_EQUAL_INT(1152 + 14, show_profile_serialize(&prof, out_text, sizeof out_text));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "input_channels = 4\nui_lang = ell\n\n[broadcast.1]\n"));
    prof.presentation_ms = 800;
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "input_channels = 4\npresentation_ms = 800\nui_lang = ell\n\n"));

    /* validate() checks a hand-built field, also one without its NUL. */
    strcpy(prof.ui_lang, "e");
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("show.ui_lang: a language code such as ell, el or pt-BR (up to 11 characters)", err);
    memset(prof.ui_lang, 'a', sizeof prof.ui_lang);
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    strcpy(prof.ui_lang, "pt-BR");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
}

static void test_example_profile_sixteen_versions(void)
{
    char err[96];
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_mono16.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(16, prof.input_channels);
    TEST_ASSERT_TRUE(prof.mcast.enabled);
    TEST_ASSERT_EQUAL_STRING("ell", prof.ui_lang);
    TEST_ASSERT_EQUAL_UINT8(8, prof.mcast_hub_encode_max);
    TEST_ASSERT_EQUAL_UINT8(SHOW_MCAST_QUALITY_AUTO, prof.mcast_quality_kbps);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        assert_route(&prof.bcast[i], (uint8_t)i, -1);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        TEST_ASSERT_TRUE(prof.phone[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.phone[i].usb_channel);
        TEST_ASSERT_FALSE(prof.phone[i].mix);
    }
    TEST_ASSERT_EQUAL_STRING("EcoFrames PT-BR", prof.phone[11].name);
    TEST_ASSERT_EQUAL_STRING("por", prof.phone[11].lang);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_for_card(&prof, 8, err, sizeof err));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_doc_film_plan_snippet(void)
{
    /* Block 5 of docs/show-profile.md: the end of what show_profile_serialize() writes for
     * show_profile_default_mono16(p, "Cinema") with ui_lang "ell", phone stream 12 named, multicast on
     * and hub_encode_max 8. */
    char snippet[1024];
    read_repo_file("docs/show-profile.md");
    ini_block(5, snippet, sizeof snippet);
    show_profile_default_mono16(&prof, "Cinema");
    strcpy(prof.ui_lang, "ell");
    prof.phone[11].enabled = true;
    strcpy(prof.phone[11].name, "Cinema PT-BR");
    strcpy(prof.phone[11].lang, "por");
    strcpy(prof.phone[11].program_info, "Portugu\xC3\xAAs do Brasil"); /* Português do Brasil */
    prof.mcast.enabled = true;
    prof.mcast_hub_encode_max = 8;
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1327, n); /* as the doc says */
    size_t sn = strlen(snippet);
    TEST_ASSERT_TRUE((size_t)n > sn);
    TEST_ASSERT_EQUAL_STRING(snippet, out_text + n - sn); /* at its end */
    TEST_ASSERT_NOT_NULL(strstr(out_text, "\ninput_channels = 16\nui_lang = ell\n\n[broadcast.1]\n"));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_largest_sixteen_version_profile_fits(void)
{
    /* Every text at its longest, twelve phone streams in use (mixes, two-digit channels), both cards,
     * T on, ui_lang and the film plan's keys, encrypted broadcasts: the size the doc gives. */
    char err[96];
    show_profile_default_mono16(&prof, "Cinema");
    memset(prof.name, 'n', SHOW_NAME_MAX - 1);
    prof.name[SHOW_NAME_MAX - 1] = '\0';
    prof.presentation_ms = SHOW_PRESENTATION_MAX_MS;
    prof.tx_power_dbm = -30;
    strcpy(prof.ui_lang, "sr-Latn-RS1");
    prof.mcast_hub_encode_max = 8;
    prof.mcast_quality_kbps = 128;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        show_broadcast_t *b = &prof.bcast[i];
        memset(b->name, 'a' + i, SHOW_BCAST_NAME_MAX - 1);
        b->name[SHOW_BCAST_NAME_MAX - 1] = '\0';
        memset(b->program_info, 'p', SHOW_PROGRAM_INFO_MAX - 1);
        b->program_info[SHOW_PROGRAM_INFO_MAX - 1] = '\0';
        strcpy(b->preset, "441_2_2");
        b->rtn = 15;
        b->encrypted = true;
        memset(b->broadcast_code, 'c', SHOW_BCAST_CODE_MAX - 1);
        b->broadcast_code[SHOW_BCAST_CODE_MAX - 1] = '\0';
        b->broadcast_id = 0xFFFFF0u + (uint32_t)i;
    }
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 8));
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        prof.other.route[i] = (show_route_t){.usb_channel = (uint8_t)i, .mix = false};
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        show_phone_stream_t *ph = &prof.phone[i];
        ph->enabled = i < 6; /* six fit with a mix each on 16 channels; the others are written for their names */
        memset(ph->name, 'A' + i, SHOW_BCAST_NAME_MAX - 1);
        ph->name[SHOW_BCAST_NAME_MAX - 1] = '\0';
        strcpy(ph->lang, "ell");
        memset(ph->program_info, 'q', SHOW_PROGRAM_INFO_MAX - 1);
        ph->program_info[SHOW_PROGRAM_INFO_MAX - 1] = '\0';
        ph->usb_channel = (uint8_t)(4 + 2 * (i % 6));
        ph->mix = true;
        ph->mix_with = (uint8_t)(5 + 2 * (i % 6));
        ph->group = (show_mcast_group_t){{239, 255, 100, (uint8_t)(100 + i)}, (uint16_t)(60000 + 2 * i)};
        prof.other_phone[i] = (show_route_t){.usb_channel = (uint8_t)(10 + i % 6), .mix = true, .mix_with = 15};
    }
    for (int i = 0; i < 4; i++) { /* on the 8-channel card four of them, mono on USB 5..8 */
        prof.other_phone[i] = (show_route_t){.usb_channel = (uint8_t)(4 + i)};
    }
    prof.phone[4].enabled = prof.phone[5].enabled = false;
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        prof.mcast.group[g] = (show_mcast_group_t){{239, 255, 200, (uint8_t)(200 + g)}, (uint16_t)(60010 + 2 * g)};
    }
    prof.mcast.enabled = true;
    prof.mcast.double_send = false;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(4760, n); /* as the doc says */
    TEST_ASSERT_TRUE(n < 8192);     /* hub_storage's file limit (HUB_STORAGE_PROFILE_MAX_BYTES) */
    show_profile_t copy = prof;
    roundtrip(&copy);
    char small[4096];
    TEST_ASSERT_EQUAL_INT(-1, show_profile_serialize(&prof, small, sizeof small)); /* 4 KB is not enough */

    /* 2026-10-30: the longest role on all sixteen versions and the film's original language. */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        prof.bcast[i].role = SHOW_ROLE_COMMENTARY;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        prof.phone[i].role = SHOW_ROLE_COMMENTARY;
    }
    strcpy(prof.original_lang, "eng");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(4760 + 16 * 18 + 20, n); /* 5068, as the doc says */
    copy = prof;
    roundtrip(&copy);

    /* 2026-11-04: the longest [line_out] (source usb: two-digit channels, the mono mix, -60 dB) and both
     * [routes.8ch] line_out keys. */
    prof.line_out = (show_line_out_t){.source = SHOW_LINE_SRC_USB, .stream = 1, .usb_channel = 15,
                                      .usb_channel_r = 14, .mono = true, .level_set = true, .level_db = -60,
                                      .other_usb_channel = 7, .other_usb_channel_r = 6};
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(5068 + 85 + 52, n); /* 5205, as the doc says */
    TEST_ASSERT_TRUE(n < 8192);
    copy = prof;
    roundtrip(&copy);
}

/* Option A (2026-10-24): four slots per board, unique (board, slot); 4..5 reserved. */
static void test_four_slots_per_board(void)
{
    char err[96];
    static const char *ONE_BOARD = "[broadcast.1]\nname = Hall INT\nlang = eng\nboard = A\nslot = 0\n"
                                   "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = A\nslot = 1\n"
                                   "[broadcast.3]\nname = Hall AD\nlang = ell\nboard = A\nslot = 2\n"
                                   "[broadcast.4]\nname = Hall KIDS\nlang = ell\nboard = A\nslot = 3\n";
    TEST_ASSERT_TRUE_MESSAGE(parse_str(ONE_BOARD), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_CHAR('A', prof.bcast[i].board);
        TEST_ASSERT_EQUAL_UINT8(i, prof.bcast[i].slot);
        TEST_ASSERT_EQUAL_UINT8(i, prof.bcast[i].usb_channel);
    }
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* The hub's build: two slots per bus (stereo I2S; 0 counts as 2) or four (TDM). */
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 4, err, sizeof err));
    strcpy(err, "untouched");
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board", err);
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 0, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board", err);
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 3, NULL, 0));
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 3, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.4: board A slot 3, but this Inclusia sends slots 0..2 per board", err);
    prof.bcast[2].enabled = prof.bcast[3].enabled = false; /* disabled broadcasts are not checked */
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 2, err, sizeof err));
    show_profile_default(&prof, "Cinema");
    strcpy(err, "untouched");
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 2, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 0, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("untouched", err);
    /* The longest message fits show_parse_result_t.message. */
    prof.bcast[3].slot = 3;
    prof.bcast[3].board = 'B';
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 1, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.2: board A slot 1, but this Inclusia sends slots 0..0 per board", err);
    TEST_ASSERT_TRUE(strlen(err) <= 80);

    /* Slots 4..5 (Option B) and above are refused at their line; validate() refuses a hand-built one. */
    static const bad_case_t cases[] = {
        {"[broadcast.1]\nslot = 4\n", 2, "broadcast.1.slot: integer 0..3"},
        {"[broadcast.2]\nslot = 5\n", 2, "broadcast.2.slot: integer 0..3"},
        {"[broadcast.3]\nslot = -1\n", 2, "broadcast.3.slot: integer 0..3"},
        {"[broadcast.1]\nname = Hall INT\nlang = eng\nboard = A\nslot = 2\n"
         "[broadcast.4]\nname = Hall KIDS\nlang = ell\nboard = A\nslot = 2\n",
         0, "broadcast.1 and broadcast.4 both use board A slot 2"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u -> line %d '%s'", (unsigned)i, res.line, res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }
    /* the same slot on the other board, or on a disabled broadcast: accepted */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[broadcast.1]\nname = Hall INT\nlang = eng\nboard = A\nslot = 3\n"
                                       "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = B\nslot = 3\n"
                                       "[broadcast.3]\nenabled = false\nboard = A\nslot = 3\n"),
                             res.message);
    show_profile_default(&prof, "Cinema");
    prof.bcast[1].slot = SHOW_SLOT_MAX;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.2: board must be A or B and slot 0..3", err);
    prof.bcast[1].slot = 3;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* onto_one_board(): broadcast i on slot i, nothing else; a bad board leaves p unchanged. */
    show_profile_default(&prof, "Cinema");
    copy = prof;
    TEST_ASSERT_FALSE(show_profile_onto_one_board(&prof, 'C'));
    TEST_ASSERT_EQUAL_MEMORY(&copy, &prof, sizeof prof);
    prof.bcast[3].enabled = false;
    TEST_ASSERT_TRUE(show_profile_onto_one_board(&prof, 'B'));
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_CHAR('B', prof.bcast[i].board);
        TEST_ASSERT_EQUAL_UINT8(i, prof.bcast[i].slot);
        TEST_ASSERT_EQUAL_STRING(copy.bcast[i].name, prof.bcast[i].name);
        TEST_ASSERT_EQUAL_UINT8(copy.bcast[i].usb_channel, prof.bcast[i].usb_channel);
    }
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 4, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 3, err, sizeof err)); /* broadcast 4 (slot 3) is off */
}

static void test_doc_one_board_snippet(void)
{
    /* Block 6 of docs/show-profile.md: broadcasts 3 and 4 of show_profile_default(p, "Cinema") after
     * show_profile_onto_one_board(p, 'A'). */
    char snippet[1024];
    read_repo_file("docs/show-profile.md");
    ini_block(6, snippet, sizeof snippet);
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_TRUE(show_profile_onto_one_board(&prof, 'A'));
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1152, n); /* as the doc says */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out_text, snippet), snippet);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[broadcast.2]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "\nboard = A\nslot = 1\nusb_channel = 1\n"));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_example_profile_one_board(void)
{
    char err[96];
    size_t n = read_repo_file("tools/ui_sim/profiles/kit_one_s31.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT(0, res.lang_normalised);
    TEST_ASSERT_EQUAL_STRING("", res.notes);
    TEST_ASSERT_EQUAL_UINT8(16, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_EQUAL_CHAR('A', prof.bcast[i].board);
        TEST_ASSERT_EQUAL_UINT8(i, prof.bcast[i].slot);
        assert_route(&prof.bcast[i], (uint8_t)i, -1);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        TEST_ASSERT_TRUE(prof.phone[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.phone[i].usb_channel);
    }
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, SHOW_MAX_PHONE_STREAMS));
    TEST_ASSERT_EQUAL_STRING("deu", prof.phone[1].lang);
    TEST_ASSERT_TRUE(prof.mcast.enabled);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 4, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.3: board A slot 2, but this Inclusia sends slots 0..1 per board", err);
    show_profile_t copy = prof;
    roundtrip(&copy);
}

/* The kit with one S31 and the encoder P4: four Auracast broadcasts on board A, sixteen phone streams. */
static void test_example_profile_kit_one_s31_16(void)
{
    char err[96];
    size_t n = read_repo_file("tools/ui_sim/profiles/kit_one_s31_16.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT(0, res.lang_normalised);
    TEST_ASSERT_EQUAL_UINT8(16, prof.input_channels);
    TEST_ASSERT_EQUAL_STRING("ell", prof.ui_lang);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_EQUAL_CHAR('A', prof.bcast[i].board);
        TEST_ASSERT_EQUAL_UINT8(i, prof.bcast[i].slot);
        assert_route(&prof.bcast[i], (uint8_t)i, -1);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        TEST_ASSERT_TRUE(prof.phone[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(4 + i, prof.phone[i].usb_channel);
    }
    TEST_ASSERT_EQUAL_STRING("EcoFrames PT-BR", prof.phone[11].name);
    TEST_ASSERT_TRUE(prof.mcast.enabled);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 4, err, sizeof err));
    show_profile_t copy = prof;
    roundtrip(&copy);
}

/* The S31 refuses a SET_BROADCAST whose Program_Info is over 40 bytes (BCAST_PROGRAM_INFO_MAX in
 * fw-s31-tx), so no example profile may carry a longer broadcast program_info. */
static void test_example_profiles_broadcast_program_info_fits_s31(void)
{
    static const char *const files[] = {
        "festival_8ch", "festival_el", "festival_mono16", "festival_mono8", "festival_usbauto",
        "kit_one_s31", "kit_one_s31_16", "festival_stereo", "festival_roles", "festival_hall_pair",
    };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[96];
        snprintf(path, sizeof path, "tools/ui_sim/profiles/%s.ini", files[f]);
        size_t n = read_repo_file(path);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), path);
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            TEST_ASSERT_LESS_OR_EQUAL_size_t_MESSAGE(40, strlen(prof.bcast[i].program_info), path);
        }
    }
}
/* Every example profile is a show with phones or Auracast, so each carries presentation_ms: without it
 * the hub boots with "presentation time off" (phones fall back to a fixed 150 ms, no Auracast delay),
 * which switches ADR-0015 sync and the 20 ms Auracast-to-phones rule off. */
static void test_example_profiles_carry_presentation_ms(void)
{
    static const char *const files[] = {
        "festival_8ch", "festival_el", "festival_mono16", "festival_mono8", "festival_usbauto",
        "kit_one_s31", "kit_one_s31_16", "festival_stereo", "festival_roles", "festival_hall_pair",
    };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[96];
        snprintf(path, sizeof path, "tools/ui_sim/profiles/%s.ini", files[f]);
        size_t n = read_repo_file(path);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), path);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(500, prof.presentation_ms, path);
    }
}
/* Language codes (2026-10-24): ISO 639-2/B, ISO 639-1 and BCP 47 tags become ISO 639-3. */
static void test_lang_codes(void)
{
    char out[SHOW_LANG_MAX];
    static const struct {
        const char *in, *out;
        show_lang_result_t r;
    } good[] = {
        {"ell", "ell", SHOW_LANG_KEPT},
        {"ELL", "ell", SHOW_LANG_KEPT},
        {"und", "und", SHOW_LANG_KEPT},
        {"xyz", "xyz", SHOW_LANG_KEPT}, /* no full ISO 639-3 table: three letters are kept */
        /* our list (2026-10-24): 639-2/B and 639-1 */
        {"gre", "ell", SHOW_LANG_NORMALISED},
        {"el", "ell", SHOW_LANG_NORMALISED},
        {"ger", "deu", SHOW_LANG_NORMALISED},
        {"de", "deu", SHOW_LANG_NORMALISED},
        {"fre", "fra", SHOW_LANG_NORMALISED},
        {"fr", "fra", SHOW_LANG_NORMALISED},
        {"dut", "nld", SHOW_LANG_NORMALISED},
        {"nl", "nld", SHOW_LANG_NORMALISED},
        {"chi", "zho", SHOW_LANG_NORMALISED},
        {"zh", "zho", SHOW_LANG_NORMALISED},
        {"cze", "ces", SHOW_LANG_NORMALISED},
        {"cs", "ces", SHOW_LANG_NORMALISED},
        {"rum", "ron", SHOW_LANG_NORMALISED},
        {"ro", "ron", SHOW_LANG_NORMALISED},
        {"slo", "slk", SHOW_LANG_NORMALISED},
        {"sk", "slk", SHOW_LANG_NORMALISED},
        {"per", "fas", SHOW_LANG_NORMALISED},
        {"fa", "fas", SHOW_LANG_NORMALISED},
        {"arm", "hye", SHOW_LANG_NORMALISED},
        {"hy", "hye", SHOW_LANG_NORMALISED},
        {"geo", "kat", SHOW_LANG_NORMALISED},
        {"ka", "kat", SHOW_LANG_NORMALISED},
        {"alb", "sqi", SHOW_LANG_NORMALISED},
        {"sq", "sqi", SHOW_LANG_NORMALISED},
        {"baq", "eus", SHOW_LANG_NORMALISED},
        {"eu", "eus", SHOW_LANG_NORMALISED},
        {"ice", "isl", SHOW_LANG_NORMALISED},
        {"is", "isl", SHOW_LANG_NORMALISED},
        {"mac", "mkd", SHOW_LANG_NORMALISED},
        {"mk", "mkd", SHOW_LANG_NORMALISED},
        {"may", "msa", SHOW_LANG_NORMALISED},
        {"ms", "msa", SHOW_LANG_NORMALISED},
        {"bur", "mya", SHOW_LANG_NORMALISED},
        {"my", "mya", SHOW_LANG_NORMALISED},
        {"wel", "cym", SHOW_LANG_NORMALISED},
        {"cy", "cym", SHOW_LANG_NORMALISED},
        {"tib", "bod", SHOW_LANG_NORMALISED},
        {"bo", "bod", SHOW_LANG_NORMALISED},
        {"mao", "mri", SHOW_LANG_NORMALISED},
        {"mi", "mri", SHOW_LANG_NORMALISED},
        {"en", "eng", SHOW_LANG_NORMALISED},
        /* other common 2-letter codes, the table's ends and the withdrawn ones */
        {"es", "spa", SHOW_LANG_NORMALISED},
        {"it", "ita", SHOW_LANG_NORMALISED},
        {"pt", "por", SHOW_LANG_NORMALISED},
        {"ru", "rus", SHOW_LANG_NORMALISED},
        {"uk", "ukr", SHOW_LANG_NORMALISED},
        {"ar", "ara", SHOW_LANG_NORMALISED},
        {"tr", "tur", SHOW_LANG_NORMALISED},
        {"he", "heb", SHOW_LANG_NORMALISED},
        {"ur", "urd", SHOW_LANG_NORMALISED},
        {"ja", "jpn", SHOW_LANG_NORMALISED},
        {"aa", "aar", SHOW_LANG_NORMALISED},
        {"zu", "zul", SHOW_LANG_NORMALISED},
        {"iw", "heb", SHOW_LANG_NORMALISED},
        {"in", "ind", SHOW_LANG_NORMALISED},
        {"ji", "yid", SHOW_LANG_NORMALISED},
        {"mo", "ron", SHOW_LANG_NORMALISED},
        {"sh", "hbs", SHOW_LANG_NORMALISED},
        {"EL", "ell", SHOW_LANG_NORMALISED},
        /* BCP 47: subtags dropped */
        {"pt-BR", "por", SHOW_LANG_NORMALISED},
        {"pt_br", "por", SHOW_LANG_NORMALISED},
        {"zh-Hant", "zho", SHOW_LANG_NORMALISED},
        {"es-419", "spa", SHOW_LANG_NORMALISED},
        {"sr-Latn-RS", "srp", SHOW_LANG_NORMALISED},
        {"eng-US", "eng", SHOW_LANG_NORMALISED},
        {"gre-GR", "ell", SHOW_LANG_NORMALISED},
        {"sr-Latn-RS-123", "srp", SHOW_LANG_NORMALISED}, /* 14 characters */
        {"ell-a-b-c-d-e-f", "ell", SHOW_LANG_NORMALISED}, /* 15, the most */
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        memset(out, 'x', sizeof out);
        TEST_ASSERT_EQUAL_INT_MESSAGE(good[i].r, show_lang_to_639_3(good[i].in, strlen(good[i].in), out), good[i].in);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(good[i].out, out, good[i].in);
    }
    static const char *bad[] = {"",       "e",      "xx",       "qq",          "ellx",    "e1l",
                                "el-",    "el--gr", "el-123456789", "1el",     "-el",     "el gr",
                                "el.gr",  "e\xCE\xBB", "\xCE\xB5\xCE\xBB", "ell_", "bh",    "sr-Latn-RS-12345"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memset(out, 'x', sizeof out);
        TEST_ASSERT_EQUAL_INT_MESSAGE(SHOW_LANG_BAD, show_lang_to_639_3(bad[i], strlen(bad[i]), out), bad[i]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("", out, bad[i]);
    }
    TEST_ASSERT_EQUAL_INT(SHOW_LANG_BAD, show_lang_to_639_3(NULL, 3, out));
    TEST_ASSERT_EQUAL_INT(SHOW_LANG_NORMALISED, show_lang_to_639_3("elxx", 2, out)); /* no NUL needed */
    TEST_ASSERT_EQUAL_STRING("ell", out);

    /* The parser rewrites [broadcast.N] and [phone.N] lang and reports it; a case change is not reported. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = EN\n"
                                       "[broadcast.2]\nname = Hall EL\nlang = gre\n"
                                       "[broadcast.3]\nname = Hall AD\nlang = ELL\n"
                                       "[phone.1]\nname = Hall PT-BR\nlang = pt-BR\n"
                                       "[phone.2]\nenabled = false\nlang = de\n"),
                             res.message);
    TEST_ASSERT_EQUAL_STRING("", res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT(4, res.lang_normalised);
    TEST_ASSERT_EQUAL_STRING("broadcast.1.lang EN -> eng; broadcast.2.lang gre -> ell; phone.1.lang pt-BR -> por; "
                             "phone.2.lang de -> deu",
                             res.notes);
    TEST_ASSERT_EQUAL_STRING("eng", prof.bcast[0].lang);
    TEST_ASSERT_EQUAL_STRING("ell", prof.bcast[1].lang);
    TEST_ASSERT_EQUAL_STRING("ell", prof.bcast[2].lang);
    TEST_ASSERT_EQUAL_STRING("por", prof.phone[0].lang);
    TEST_ASSERT_EQUAL_STRING("deu", prof.phone[1].lang);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "name = Hall EL\nlang = ell\n")); /* written back as ISO 639-3 */
    TEST_ASSERT_NOT_NULL(strstr(out_text, "name = Hall PT-BR\nlang = por\n"));
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_TRUE(parse_str(out_text)); /* the file the hub writes back reports nothing */
    TEST_ASSERT_EQUAL_UINT(0, res.lang_normalised);
    TEST_ASSERT_EQUAL_STRING("", res.notes);

    /* More rewrites than fit: the notes end in "...", the count has them all. */
    char *w = text;
    w += sprintf(w, "%s", MONO16_HEAD);
    for (int i = 1; i <= SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        w += sprintf(w, "[phone.%d]\nenabled = false\nlang = sr-Latn-RS\n", i);
    }
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT(SHOW_MAX_PHONE_STREAMS_ALL, res.lang_normalised);
    size_t nl = strlen(res.notes);
    TEST_ASSERT_TRUE(nl < sizeof res.notes);
    TEST_ASSERT_EQUAL_STRING("; ...", res.notes + nl - 5);
    TEST_ASSERT_EQUAL_STRING_LEN("phone.1.lang sr-Latn-RS -> srp; phone.2.lang sr-Latn-RS -> srp; ", res.notes, 64);
    TEST_ASSERT_NULL(strstr(res.notes, "phone.12"));

    /* Refused at the line. */
    static const bad_case_t cases[] = {
        {"[broadcast.2]\nlang = xx\n", 2, "broadcast.2.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {"[broadcast.1]\nlang = english\n", 2, "broadcast.1.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {MONO16_HEAD "[phone.12]\nlang = pt-\n", 16,
         "phone.12.lang: 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u -> line %d '%s'", (unsigned)i, res.line, res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }

    /* validate() is unchanged: a hand-built 639-2/B code still passes, a 2-letter one does not. */
    char err[96];
    show_profile_default(&prof, "Cinema");
    strcpy(prof.bcast[1].lang, "gre");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    strcpy(prof.bcast[1].lang, "el");
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.2.lang: 3 lowercase letters (ISO 639-3)", err);
}

/* ---------------------------------------------------------------------------------------- */
/* Stereo versions and the Auracast layout "S" (2026-10-29, ADR-0036)                       */
/* ---------------------------------------------------------------------------------------- */

static void run_bad_cases(const bad_case_t *cases, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        bool ok = parse_str(cases[i].text);
        char label[200];
        snprintf(label, sizeof label, "case %u -> line %d '%s'", (unsigned)i, res.line, res.message);
        TEST_ASSERT_FALSE_MESSAGE(ok, label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].line, res.line, label);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cases[i].needle, res.message, label);
    }
}

/* Every existing profile reads as mono and layout A, and is written without the new keys. */
static void test_stereo_absent_means_mono(void)
{
    static const char *const files[] = {
        "festival_8ch", "festival_el", "festival_mono16", "festival_mono8", "festival_usbauto",
        "kit_one_s31", "kit_one_s31_16",
    };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[96];
        snprintf(path, sizeof path, "tools/ui_sim/profiles/%s.ini", files[f]);
        size_t n = read_repo_file(path);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), path);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(SHOW_AURACAST_LAYOUT_A, prof.auracast_layout, path);
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            TEST_ASSERT_FALSE_MESSAGE(prof.bcast[i].stereo, path);
            TEST_ASSERT_FALSE_MESSAGE(show_profile_bcast_air_stereo(&prof, i), path);
        }
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            TEST_ASSERT_FALSE_MESSAGE(prof.phone[i].stereo, path);
        }
        TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
        TEST_ASSERT_NULL_MESSAGE(strstr(out_text, "stereo"), path);
        TEST_ASSERT_NULL_MESSAGE(strstr(out_text, "auracast_layout"), path);
    }
    /* The defaults (the 8-channel one mixes four pairs to mono) are mono too; "A" and empty mean A. */
    show_profile_default_ch(&prof, "Cinema", 8);
    TEST_ASSERT_FALSE(prof.bcast[0].stereo);
    TEST_ASSERT_TRUE(show_stereo_pair_ok(prof.bcast[0].usb_channel, prof.bcast[0].mix, prof.bcast[0].mix_with));
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\nauracast_layout = a\n[broadcast.1]\nname = Hall INT\nlang = eng\n"
                                       "stereo = 0\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT8(SHOW_AURACAST_LAYOUT_A, prof.auracast_layout);
    TEST_ASSERT_FALSE(prof.bcast[0].stereo);
    TEST_ASSERT_TRUE(parse_str("[show]\nauracast_layout =\n[broadcast.1]\nname = Hall INT\nlang = eng\n"));
    TEST_ASSERT_EQUAL_UINT8(SHOW_AURACAST_LAYOUT_A, prof.auracast_layout);
}

static void test_stereo_pair_rule(void)
{
    TEST_ASSERT_TRUE(show_stereo_pair_ok(0, true, 1));
    TEST_ASSERT_TRUE(show_stereo_pair_ok(14, true, 15));
    TEST_ASSERT_FALSE(show_stereo_pair_ok(0, false, 1)); /* no mix: mono */
    TEST_ASSERT_FALSE(show_stereo_pair_ok(1, true, 2));  /* USB 2+3: starts on an even channel */
    TEST_ASSERT_FALSE(show_stereo_pair_ok(1, true, 0));  /* USB 2+1: right before left */
    TEST_ASSERT_FALSE(show_stereo_pair_ok(0, true, 2));  /* not adjacent */

    static const bad_case_t cases[] = {
        /* Syntax (the line of the key). */
        {"[broadcast.1]\nstereo = maybe\n", 2, "broadcast.1.stereo: 0 (mono) or 1 (stereo)"},
        {"[phone.3]\nstereo = 2\n", 2, "phone.3.stereo: 0 (mono) or 1 (stereo)"},
        /* Not a pair (line 0): refused, never silently mono. */
        {"[show]\ninput_channels = 16\n[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 0\nstereo = 1\n", 0,
         "broadcast.1 stereo: USB 1 is not a pair; use usb_channel = 0, mix_with = 1 (USB 1+2)"},
        {"[show]\ninput_channels = 16\n[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 1\nmix_with = 2\n"
         "stereo = 1\n",
         0, "broadcast.1 stereo: USB 2+3 is not a pair; use usb_channel = 0, mix_with = 1 (USB 1+2)"},
        {"[show]\ninput_channels = 16\n[broadcast.2]\nname = Hall EL\nlang = ell\nusb_channel = 3\nmix_with = 2\n"
         "stereo = 1\n",
         0, "broadcast.2 stereo: USB 4+3 is not a pair; use usb_channel = 2, mix_with = 3 (USB 3+4)"},
        {MONO16_HEAD "[phone.1]\nname = Hall FR\nlang = fra\nstereo = 1\n", 0,
         "phone.1 stereo: USB 5 is not a pair; use usb_channel = 4, mix_with = 5 (USB 5+6)"},
        {MONO16_HEAD "[phone.1]\nname = Hall FR\nlang = fra\nusb_channel = 5\nmix_with = 6\nstereo = 1\n", 0,
         "phone.1 stereo: USB 6+7 is not a pair; use usb_channel = 4, mix_with = 5 (USB 5+6)"},
        {MONO16_HEAD "[phone.12]\nname = Hall FR\nlang = fra\nusb_channel = 15\nmix_with = 14\nstereo = 1\n", 0,
         "phone.12 stereo: USB 16+15 is not a pair; use usb_channel = 14, mix_with = 15 (USB 15+16)"},
        /* The other card's route of a stereo version must be a pair too (an empty section: the default). */
        {"[show]\ninput_channels = 16\n[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
         "stereo = 1\n[routes.4ch]\n",
         0, "routes.4ch: broadcast.1 stereo: USB 1 is not a pair (use USB 1+2)"},
        {MONO16_HEAD "[phone.2]\nname = Hall FR\nlang = fra\nusb_channel = 6\nmix_with = 7\nstereo = 1\n"
                     "[routes.8ch]\nusb_channel.p2 = 7\nmix_with.p2 = 6\n",
         0, "routes.8ch: phone.2 stereo: USB 8+7 is not a pair (use USB 7+8)"},
    };
    run_bad_cases(cases, sizeof cases / sizeof cases[0]);

    /* A good pair, on both cards; disabled versions are not checked. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\ninput_channels = 16\n[broadcast.1]\nname = Hall INT\nlang = eng\n"
                                       "usb_channel = 0\nmix_with = 1\nstereo = yes\n"
                                       "[broadcast.2]\nenabled = false\nusb_channel = 3\nstereo = 1\n"
                                       "[phone.1]\nname = Hall FR\nlang = fra\nusb_channel = 6\nmix_with = 7\n"
                                       "stereo = 1\n[routes.8ch]\nusb_channel.p1 = 4\nmix_with.p1 = 5\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_TRUE(prof.bcast[0].stereo);
    TEST_ASSERT_TRUE(prof.bcast[0].mix); /* an older reader plays the pair's mono mix */
    TEST_ASSERT_EQUAL_UINT8(1, prof.bcast[0].mix_with);
    TEST_ASSERT_TRUE(prof.phone[0].stereo);
    TEST_ASSERT_FALSE(show_profile_bcast_air_stereo(&prof, 0)); /* layout A: phones only */
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 0\nmix_with = 1\nstereo = 1\nencrypted = false\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 6\nmix_with = 7\nstereo = 1\n"));
    char err[96];
    TEST_ASSERT_TRUE(show_profile_for_card(&prof, 8, err, sizeof err)); /* the 8-channel routes swap in */
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    TEST_ASSERT_EQUAL_UINT8(4, prof.phone[0].usb_channel);
    TEST_ASSERT_TRUE(show_stereo_pair_ok(prof.phone[0].usb_channel, prof.phone[0].mix, prof.phone[0].mix_with));

    /* A hand-built profile: the same rule in validate(). */
    show_profile_default_mono16(&prof, "Cinema");
    prof.phone[0].enabled = true;
    strcpy(prof.phone[0].name, "Cinema FR");
    strcpy(prof.phone[0].lang, "fra");
    prof.phone[0].stereo = true;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("phone.1 stereo: USB 5 is not a pair; use usb_channel = 4, mix_with = 5 (USB 5+6)", err);
    prof.phone[0].mix = true;
    prof.phone[0].mix_with = 5;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* docs/show-profile.md quotes these messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {
        "broadcast.2 stereo: USB 4+3 is not a pair; use usb_channel = 2, mix_with = 3 (USB 3+4)",
        "phone.1 stereo: USB 6+7 is not a pair; use usb_channel = 4, mix_with = 5 (USB 5+6)",
        "broadcast.1 stereo: USB 1 is not a pair; use usb_channel = 0, mix_with = 1 (USB 1+2)",
        "routes.4ch: broadcast.1 stereo: USB 1 is not a pair (use USB 1+2)",
    };
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

/* Layout S on board A: INT stereo (slots 0-2) and EL (slot 3); board B as layout A. */
#define LAYOUT_S_HEAD "[show]\ninput_channels = 16\nauracast_layout = S\n"
#define S_INT "[broadcast.1]\nname = Hall INT\nlang = eng\nboard = A\nslot = 0\nusb_channel = 0\nmix_with = 1\nstereo = 1\n"

static void test_layout_s(void)
{
    char err[96];
    static const bad_case_t cases[] = {
        {"[show]\nauracast_layout = B\n", 2, "show.auracast_layout: A or S (B is reserved)"},
        {"[show]\nauracast_layout = stereo\n", 2, "show.auracast_layout: A or S (B is reserved)"},
        {LAYOUT_S_HEAD "[broadcast.1]\nname = Hall INT\nlang = eng\nslot = 1\nusb_channel = 0\nmix_with = 1\nstereo = 1\n",
         0, "broadcast.1 stereo (layout S): slot must be 0 (left 0, right 1, mono copy 2)"},
        {LAYOUT_S_HEAD S_INT "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = A\nslot = 3\nusb_channel = 2\n"
                             "mix_with = 3\nstereo = 1\n",
         0, "broadcast.1 and broadcast.2: layout S takes one stereo broadcast per board"},
        {LAYOUT_S_HEAD S_INT "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = A\nslot = 2\nusb_channel = 2\n", 0,
         "broadcast.2: board A slot 2 is broadcast.1's (layout S: stereo on slots 0..2)"},
        {LAYOUT_S_HEAD S_INT "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = A\nslot = 1\nusb_channel = 2\n", 0,
         "broadcast.2: board A slot 1 is broadcast.1's (layout S: stereo on slots 0..2)"},
        {LAYOUT_S_HEAD S_INT "[broadcast.2]\nname = Hall INT mono\nlang = eng\nboard = A\nslot = 3\nusb_channel = 2\n", 0,
         "broadcast.1's mono copy has the name of broadcast.2"},
        {LAYOUT_S_HEAD S_INT "[phone.1]\nname = Hall INT mono\nlang = eng\n", 0,
         "broadcast.1's mono copy has the name of phone.1"},
        {LAYOUT_S_HEAD "[broadcast.1]\nname = ABCDEFGHIJKLMNOPQRSTUVWXYZ0x\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
                       "stereo = 1\n[broadcast.3]\nname = ABCDEFGHIJKLMNOPQRSTUVWXYZ0y\nlang = eng\nusb_channel = 2\n"
                       "mix_with = 3\nstereo = 1\n",
         0, "broadcast.1 and broadcast.3: their mono copies have the same name"},
    };
    run_bad_cases(cases, sizeof cases / sizeof cases[0]);

    /* Under layout A the same stereo broadcasts have no slot rule: each is one mono slot on Auracast. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\ninput_channels = 16\n" S_INT
                                       "[broadcast.2]\nname = Hall EL\nlang = ell\nboard = A\nslot = 1\nusb_channel = 2\n"
                                       "mix_with = 3\nstereo = 1\n[phone.1]\nname = Hall INT mono\nlang = eng\n"),
                             res.message);
    TEST_ASSERT_FALSE(show_profile_bcast_air_stereo(&prof, 0));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 2, err, sizeof err));

    /* The example: board A in layout S, board B as layout A. */
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_stereo.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT(0, res.lang_normalised);
    TEST_ASSERT_EQUAL_UINT8(SHOW_AURACAST_LAYOUT_S, prof.auracast_layout);
    TEST_ASSERT_TRUE(show_profile_bcast_air_stereo(&prof, 0));
    for (int i = 1; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_FALSE(prof.bcast[i].stereo);
        TEST_ASSERT_FALSE(show_profile_bcast_air_stereo(&prof, i));
    }
    TEST_ASSERT_EQUAL_UINT8(SHOW_LAYOUT_S_SLOT_LEFT, prof.bcast[0].slot);
    TEST_ASSERT_EQUAL_UINT8(SHOW_LAYOUT_S_SLOT_MONO, prof.bcast[1].slot);
    TEST_ASSERT_TRUE(prof.phone[0].stereo);
    TEST_ASSERT_EQUAL_UINT8(6, prof.phone[0].usb_channel);
    TEST_ASSERT_FALSE(prof.phone[1].stereo);
    TEST_ASSERT_TRUE(show_profile_check_card(&prof, 16, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_check_slots(&prof, 4, err, sizeof err));
    TEST_ASSERT_FALSE(show_profile_check_slots(&prof, 2, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.1 stereo needs slots 0..2; this Inclusia sends slots 0..1 per board", err);
    char name[SHOW_BCAST_NAME_MAX], info[SHOW_MONO_COPY_INFO_MAX], preset[SHOW_PRESET_MAX];
    show_mono_copy_name(prof.bcast[0].name, name);
    show_mono_copy_info(prof.bcast[0].program_info, info);
    show_mono_copy_preset(prof.bcast[0].preset, preset);
    TEST_ASSERT_EQUAL_STRING("EcoFrames INT mono", name);
    TEST_ASSERT_EQUAL_STRING("International - mono", info);
    TEST_ASSERT_EQUAL_STRING("24_2_1", preset);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "ui_lang = ell\nauracast_layout = S\n\n[broadcast.1]\n"));

    /* set_other_card() gives the default routes: on the 8-channel card a stereo phone stream on its blank
     * route (USB 5, mono) must be moved by the caller, as for any phone stream there. */
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 8));
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("routes.8ch: phone.1 stereo: USB 5 is not a pair (use USB 5+6)", err);

    /* validate() on a hand-built profile: the layout's value. */
    show_profile_default(&prof, "Cinema");
    prof.auracast_layout = 2;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("show.auracast_layout: A or S (B is reserved)", err);
    TEST_ASSERT_FALSE(show_profile_bcast_air_stereo(&prof, -1));
    TEST_ASSERT_FALSE(show_profile_bcast_air_stereo(&prof, SHOW_MAX_BROADCASTS));

    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {
        "broadcast.1 stereo (layout S): slot must be 0 (left 0, right 1, mono copy 2)",
        "broadcast.1 and broadcast.2: layout S takes one stereo broadcast per board",
        "broadcast.2: board A slot 2 is broadcast.1's (layout S: stereo on slots 0..2)",
        "broadcast.1's mono copy has the name of phone.1",
        "broadcast.1 stereo needs slots 0..2; this Inclusia sends slots 0..1 per board",
        "show.auracast_layout: A or S (B is reserved)",
    };
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

#undef S_INT
#undef LAYOUT_S_HEAD

#define GR_AD "\xCE\x91\xCE\xBA\xCE\xBF\xCF\x85\xCF\x83\xCF\x84\xCE\xB9\xCE\xBA\xCE\xAE " \
              "\xCF\x80\xCE\xB5\xCF\x81\xCE\xB9\xCE\xB3\xCF\x81\xCE\xB1\xCF\x86\xCE\xAE" /* Ακουστική περιγραφή, 37 bytes */

static void test_mono_copy_texts(void)
{
    char name[SHOW_BCAST_NAME_MAX], info[SHOW_MONO_COPY_INFO_MAX], preset[SHOW_PRESET_MAX];

    show_mono_copy_name("Cinema EL", name);
    TEST_ASSERT_EQUAL_STRING("Cinema EL mono", name);
    show_mono_copy_name("01234567890123456789012345678901", name); /* 32 bytes: cut to 27 */
    TEST_ASSERT_EQUAL_STRING("012345678901234567890123456 mono", name);
    show_mono_copy_name("01234567890123456789012345 7X", name); /* the cut ends in a space: dropped */
    TEST_ASSERT_EQUAL_STRING("01234567890123456789012345 mono", name);
    show_mono_copy_name(GR_AD, name); /* cut at 27 bytes, a UTF-8 boundary here */
    TEST_ASSERT_EQUAL_size_t(32, strlen(name));
    TEST_ASSERT_TRUE(show_utf8_valid(name, strlen(name)));
    TEST_ASSERT_EQUAL_MEMORY(GR_AD, name, 27);
    TEST_ASSERT_EQUAL_STRING(" mono", name + 27);
    show_mono_copy_name("x" GR_AD, name); /* byte 27 is inside a letter: cut back to 26 */
    TEST_ASSERT_EQUAL_STRING_LEN("x" GR_AD, name, 26);
    TEST_ASSERT_EQUAL_STRING(" mono", name + 26);
    TEST_ASSERT_TRUE(show_utf8_valid(name, strlen(name)));
    show_mono_copy_name("", name);
    TEST_ASSERT_EQUAL_STRING("mono", name);

    show_mono_copy_info("International", info);
    TEST_ASSERT_EQUAL_STRING("International - mono", info);
    show_mono_copy_info(GR_AD, info); /* 37 bytes: cut to 33, a boundary */
    TEST_ASSERT_EQUAL_size_t(40, strlen(info));
    TEST_ASSERT_EQUAL_MEMORY(GR_AD, info, 33);
    TEST_ASSERT_EQUAL_STRING(" - mono", info + 33);
    show_mono_copy_info("0123456789012345678901234567890123456789012345678901234567890AB", info); /* 63 bytes */
    TEST_ASSERT_EQUAL_STRING("012345678901234567890123456789012 - mono", info);
    show_mono_copy_info("", info);
    TEST_ASSERT_EQUAL_STRING("mono", info);
    show_mono_copy_info(NULL, info);
    TEST_ASSERT_EQUAL_STRING("mono", info);

    static const char *const presets[][2] = {
        {"24_2_1", "24_2_1"}, {"24_1_2", "24_1_2"}, {"16_2_2", "16_2_2"}, {"48_2_2", "24_2_2"},
        {"48_4_1", "24_2_1"}, {"441_2_1", "24_2_1"}, {"32_2_2", "24_2_2"}, {"8_1_1", "24_2_1"},
    };
    for (size_t i = 0; i < sizeof presets / sizeof presets[0]; i++) {
        show_mono_copy_preset(presets[i][0], preset);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(presets[i][1], preset, presets[i][0]);
        TEST_ASSERT_TRUE(show_preset_valid(preset));
    }
}

#undef GR_AD

static void test_doc_stereo_snippet(void)
{
    /* Block 7 of docs/show-profile.md: show_profile_default_mono16(p, "Cinema") with layout S, INT in
     * stereo on USB 1+2 (board A slots 0-2), EL on board A slot 3 (USB 3), AD and KIDS on USB 4 and 5. */
    char snippet[2048];
    read_repo_file("docs/show-profile.md");
    ini_block(7, snippet, sizeof snippet);
    show_profile_default_mono16(&prof, "Cinema");
    prof.auracast_layout = SHOW_AURACAST_LAYOUT_S;
    prof.bcast[0].mix = true;
    prof.bcast[0].mix_with = 1;
    prof.bcast[0].stereo = true;
    prof.bcast[1].slot = 3;
    prof.bcast[1].usb_channel = 2;
    prof.bcast[2].usb_channel = 3;
    prof.bcast[3].usb_channel = 4;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1197, n); /* as the doc says */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out_text, snippet), snippet);
    show_profile_t copy = prof;
    roundtrip(&copy);
}

/* ---------------------------------------------------------------------------------------- */
/* Each version's role and the film's original language (ADR-0036 S2, 2026-10-30)           */
/* ---------------------------------------------------------------------------------------- */

static void test_role_names_and_numbers(void)
{
    /* The numbers of hub_api_role_t and net_proto's np_role_t (control-api.md, multicast.md "The version's
     * role"): 0 unknown, then media's audio_roles order. */
    TEST_ASSERT_EQUAL_INT(0, SHOW_ROLE_UNKNOWN);
    TEST_ASSERT_EQUAL_INT(1, SHOW_ROLE_ORIGINAL);
    TEST_ASSERT_EQUAL_INT(2, SHOW_ROLE_DUB);
    TEST_ASSERT_EQUAL_INT(3, SHOW_ROLE_AD);
    TEST_ASSERT_EQUAL_INT(4, SHOW_ROLE_HOH);
    TEST_ASSERT_EQUAL_INT(5, SHOW_ROLE_KIDS);
    TEST_ASSERT_EQUAL_INT(6, SHOW_ROLE_EASY);
    TEST_ASSERT_EQUAL_INT(7, SHOW_ROLE_COMMENTARY);
    TEST_ASSERT_EQUAL_INT(8, SHOW_ROLE_SPOKEN);
    TEST_ASSERT_EQUAL_INT(9, SHOW_ROLES);
    static const char *const names[SHOW_ROLES] = {"unknown", "original", "dub",        "ad",    "hoh",
                                                  "kids",    "easy",     "commentary", "spoken"};
    char rule[128] = "";
    for (int i = 0; i < SHOW_ROLES; i++) {
        TEST_ASSERT_EQUAL_STRING(names[i], show_role_name(i));
        TEST_ASSERT_EQUAL_INT(i, show_role_parse(names[i], strlen(names[i])));
        if (i > 1) {
            strcat(rule, ", ");
        }
        if (i > 0) {
            strcat(rule, names[i]);
        }
    }
    strcat(rule, " or unknown");
    TEST_ASSERT_EQUAL_STRING(rule, SHOW_ROLE_RULE); /* HUB_API_ROLE_RULE's text */
    TEST_ASSERT_EQUAL_STRING("?", show_role_name(-1));
    TEST_ASSERT_EQUAL_STRING("?", show_role_name(SHOW_ROLES));
    TEST_ASSERT_EQUAL_INT(SHOW_ROLE_UNKNOWN, show_role_parse(NULL, 0));
    TEST_ASSERT_EQUAL_INT(SHOW_ROLE_UNKNOWN, show_role_parse("", 0));
    TEST_ASSERT_EQUAL_INT(SHOW_ROLE_AD, show_role_parse("AD", 2)); /* any case, as the profile's other words */
    TEST_ASSERT_EQUAL_INT(SHOW_ROLE_KIDS, show_role_parse("kidsXX", 4)); /* len bytes, no NUL needed */
    TEST_ASSERT_EQUAL_INT(-1, show_role_parse("describer", 9));
    TEST_ASSERT_EQUAL_INT(-1, show_role_parse("a", 1));
}

/* Every existing profile reads every role unknown and the original language unknown, and is written
 * without the keys. */
static void test_role_absent_means_unknown(void)
{
    static const char *const files[] = {
        "festival_8ch", "festival_el", "festival_mono16", "festival_mono8", "festival_usbauto",
        "kit_one_s31", "kit_one_s31_16", "festival_stereo",
    };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[96];
        snprintf(path, sizeof path, "tools/ui_sim/profiles/%s.ini", files[f]);
        size_t n = read_repo_file(path);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), path);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("", prof.original_lang, path);
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            TEST_ASSERT_EQUAL_UINT8_MESSAGE(SHOW_ROLE_UNKNOWN, prof.bcast[i].role, path);
        }
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            TEST_ASSERT_EQUAL_UINT8_MESSAGE(SHOW_ROLE_UNKNOWN, prof.phone[i].role, path);
        }
        TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
        TEST_ASSERT_NULL_MESSAGE(strstr(out_text, "role"), path);
        TEST_ASSERT_NULL_MESSAGE(strstr(out_text, "original_lang"), path);
    }
    /* Empty values mean unknown, as no key. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\noriginal_lang =\n[broadcast.1]\nname = Hall INT\nlang = eng\nrole =\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_STRING("", prof.original_lang);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_UNKNOWN, prof.bcast[0].role);
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\noriginal_lang = eng\n[broadcast.1]\nname = Hall INT\nlang = eng\n"
                                       "role = commentary\nrole = unknown\noriginal_lang = x\n"),
                             res.message); /* a later line wins; original_lang in [broadcast.N] is unknown there */
    TEST_ASSERT_EQUAL_UINT(1, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_UNKNOWN, prof.bcast[0].role);
    TEST_ASSERT_EQUAL_STRING("eng", prof.original_lang);
}

static void test_role_and_original_lang_parse_and_roundtrip(void)
{
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO16_HEAD "[show]\noriginal_lang = GRE\n"
                                                   "[broadcast.1]\nrole = Original\n"
                                                   "[broadcast.2]\nrole = DUB\n"
                                                   "[broadcast.3]\nenabled = false\nrole = ad\n"
                                                   "[phone.1]\nname = Hall CLEAR\nlang = ell\nrole = hoh\n"
                                                   "[phone.2]\nenabled = false\nrole = spoken\n"
                                                   "[phone.12]\nname = Hall FR\nlang = fra\nrole = dub\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_STRING("ell", prof.original_lang);
    TEST_ASSERT_EQUAL_UINT(1, res.lang_normalised);
    TEST_ASSERT_EQUAL_STRING("show.original_lang GRE -> ell", res.notes);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_ORIGINAL, prof.bcast[0].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_DUB, prof.bcast[1].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_AD, prof.bcast[2].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_UNKNOWN, prof.bcast[3].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_HOH, prof.phone[0].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_SPOKEN, prof.phone[1].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_DUB, prof.phone[11].role);
    /* A disabled phone stream with only a role is in use, so its role is written and read back. */
    TEST_ASSERT_TRUE(show_profile_phone_in_use(&prof, 1));
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, 2));
    show_profile_t copy = prof;
    roundtrip(&copy);
    /* Where the writer puts them: role after stereo (before encrypted; last in [phone.N]), original_lang
     * after auracast_layout; lowercase. */
    TEST_ASSERT_NOT_NULL(strstr(out_text, "input_channels = 16\noriginal_lang = ell\n\n[broadcast.1]\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 0\nrole = original\nencrypted = false\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 2\nrole = ad\nencrypted = false\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "[phone.2]\nenabled = false\nname =\nlang =\nprogram_info =\n"
                                          "usb_channel = 5\nrole = spoken\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "usb_channel = 15\nrole = dub\n"));

    /* With stereo and layout S. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str("[show]\ninput_channels = 16\nauracast_layout = S\noriginal_lang = el\n"
                                       "[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 0\nmix_with = 1\n"
                                       "stereo = 1\nrole = original\n"),
                             res.message);
    TEST_ASSERT_EQUAL_STRING("show.original_lang el -> ell", res.notes);
    copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "auracast_layout = S\noriginal_lang = ell\n"));
    TEST_ASSERT_NOT_NULL(strstr(out_text, "mix_with = 1\nstereo = 1\nrole = original\nencrypted = false\n"));

    /* The card swap and the one-board move keep the roles (they belong to the version, not its route). */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(MONO16_HEAD "[broadcast.4]\nrole = kids\n[phone.1]\nname = Hall FR\nlang = fra\n"
                                                   "role = dub\n[routes.8ch]\nusb_channel.1 = 0\nusb_channel.2 = 1\n"
                                                   "usb_channel.3 = 2\nusb_channel.4 = 3\nusb_channel.p1 = 4\n"),
                             res.message);
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_for_card(&prof, 8, err, sizeof err), err);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_KIDS, prof.bcast[3].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_DUB, prof.phone[0].role);
    TEST_ASSERT_TRUE(show_profile_onto_one_board(&prof, 'A'));
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_KIDS, prof.bcast[3].role);
}

static void test_role_and_original_lang_errors(void)
{
    static const bad_case_t cases[] = {
        {"[broadcast.1]\nrole = describer\n", 2,
         "broadcast.1.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown"},
        {"[broadcast.4]\nname = Hall KIDS\nrole = kids, easy\n", 3,
         "broadcast.4.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown"},
        {"[phone.12]\nrole = 3\n", 2, "phone.12.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown"},
        {"[show]\noriginal_lang = greek\n", 2,
         "show.original_lang: empty or a 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
        {"[show]\nname = x\noriginal_lang = e1l\n", 3,
         "show.original_lang: empty or a 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)"},
    };
    run_bad_cases(cases, sizeof cases / sizeof cases[0]);

    /* A hand-built profile: validate() checks every version's role, enabled or not, and original_lang. */
    char err[96];
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.bcast[3].enabled = false;
    prof.bcast[3].role = SHOW_ROLES;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("broadcast.4.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown", err);
    prof.bcast[3].role = SHOW_ROLE_SPOKEN;
    prof.phone[11].role = 200;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("phone.12.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown", err);
    prof.phone[11].role = SHOW_ROLE_UNKNOWN;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    static const char *const bad_langs[] = {"EL", "Ell", "el", "e", "ell1"};
    for (size_t i = 0; i < sizeof bad_langs / sizeof bad_langs[0]; i++) {
        memset(prof.original_lang, 0, sizeof prof.original_lang);
        memcpy(prof.original_lang, bad_langs[i], strlen(bad_langs[i]) < SHOW_LANG_MAX ? strlen(bad_langs[i]) : SHOW_LANG_MAX);
        TEST_ASSERT_FALSE_MESSAGE(show_profile_validate(&prof, err, sizeof err), bad_langs[i]);
        TEST_ASSERT_EQUAL_STRING("show.original_lang: empty or 3 lowercase letters (ISO 639-3)", err);
    }
    strcpy(prof.original_lang, "ell");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* docs/show-profile.md quotes these messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {
        "broadcast.1.role: original, dub, ad, hoh, kids, easy, commentary, spoken or unknown",
        "show.original_lang: empty or a 3-letter ISO 639-3 code (or 639-2/B gre, 639-1 el)",
        "show.original_lang: empty or 3 lowercase letters (ISO 639-3)",
        "show.original_lang el -> ell",
    };
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

static void test_example_profile_roles(void)
{
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_roles.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_STRING("eng", prof.original_lang);
    static const uint8_t bcast_roles[SHOW_MAX_BROADCASTS] = {SHOW_ROLE_ORIGINAL, SHOW_ROLE_DUB, SHOW_ROLE_AD,
                                                             SHOW_ROLE_KIDS};
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(bcast_roles[i], prof.bcast[i].role);
    }
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_HOH, prof.phone[0].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_SPOKEN, prof.phone[1].role);
    TEST_ASSERT_EQUAL_UINT8(SHOW_ROLE_DUB, prof.phone[2].role);
    TEST_ASSERT_TRUE(prof.phone[2].enabled);
    TEST_ASSERT_FALSE(show_profile_phone_in_use(&prof, 3));
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_check_card(&prof, 16, err, sizeof err), err);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_check_slots(&prof, 2, err, sizeof err), err);
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_doc_roles_snippet(void)
{
    /* Block 8 of docs/show-profile.md: show_profile_default(p, "Cinema") for a film made in English:
     * INT the original, EL a dub, AD the audio description, KIDS the children's version. */
    char snippet[2048];
    read_repo_file("docs/show-profile.md");
    ini_block(8, snippet, sizeof snippet);
    show_profile_default(&prof, "Cinema");
    strcpy(prof.original_lang, "eng");
    prof.bcast[0].role = SHOW_ROLE_ORIGINAL;
    prof.bcast[1].role = SHOW_ROLE_DUB;
    prof.bcast[2].role = SHOW_ROLE_AD;
    prof.bcast[3].role = SHOW_ROLE_KIDS;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_EQUAL_INT(1221, n); /* as the doc says */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out_text, snippet), snippet);
    show_profile_t copy = prof;
    roundtrip(&copy);
}

#undef MONO16_HEAD
#undef MONO8_HEAD
#undef GR_CLEAR

/* ---------------------------------------------------------------------------------------- */
/* The hall's line out ([line_out], 2026-11-04)                                             */
/* ---------------------------------------------------------------------------------------- */

static const char *LINE_BASE = "[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 2\n";

static bool parse_line(const char *line_section)
{
    snprintf(text, sizeof text, "%s%s", LINE_BASE, line_section);
    return parse_str(text);
}

static void assert_line_default(const show_line_out_t *lo)
{
    TEST_ASSERT_EQUAL_UINT8(SHOW_LINE_SRC_STREAM, lo->source);
    TEST_ASSERT_EQUAL_UINT8(1, lo->stream);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_NONE, lo->usb_channel);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_NONE, lo->usb_channel_r);
    TEST_ASSERT_FALSE(lo->mono);
    TEST_ASSERT_FALSE(lo->level_set);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, lo->other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, lo->other_usb_channel_r);
    TEST_ASSERT_TRUE(show_line_out_is_default(lo));
}

/* No section = today's behaviour: every existing profile and every default plays stream 1 at the build's
 * level, and is written without the section. The numbers are audio_hub's. */
static void test_line_out_absent_means_stream_1(void)
{
    static const char *const files[] = {
        "festival_8ch", "festival_el", "festival_mono16", "festival_mono8", "festival_usbauto",
        "kit_one_s31", "kit_one_s31_16", "festival_stereo", "festival_roles",
    };
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        char path[96];
        snprintf(path, sizeof path, "tools/ui_sim/profiles/%s.ini", files[f]);
        size_t n = read_repo_file(path);
        TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), path);
        assert_line_default(&prof.line_out);
        TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
        TEST_ASSERT_NULL_MESSAGE(strstr(out_text, "line_out"), path);
    }
    show_profile_blank(&prof);
    assert_line_default(&prof.line_out);
    show_profile_default_ch(&prof, "Cinema", 8);
    assert_line_default(&prof.line_out);
    show_profile_default_mono16(&prof, "Cinema");
    assert_line_default(&prof.line_out);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 8));
    assert_line_default(&prof.line_out);
    /* Zero-filled (a caller that memsets a profile) is the default too: stream 1 at the build's level. */
    show_line_out_t zero;
    memset(&zero, 0, sizeof zero);
    TEST_ASSERT_TRUE(show_line_out_is_default(&zero));

    /* An empty section is the default too, and is not written back. */
    TEST_ASSERT_TRUE_MESSAGE(parse_line("[line_out]\n"), res.message);
    assert_line_default(&prof.line_out);
    TEST_ASSERT_TRUE_MESSAGE(parse_line("[LINE_OUT]\nsource =\nstream =\nusb_channel =\nusb_channel_r =\nmono = no\n"
                                        "level_db =\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    assert_line_default(&prof.line_out);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NULL(strstr(out_text, "line_out"));

    TEST_ASSERT_EQUAL_STRING("stream", show_line_src_name(SHOW_LINE_SRC_STREAM));
    TEST_ASSERT_EQUAL_STRING("usb", show_line_src_name(SHOW_LINE_SRC_USB));
    TEST_ASSERT_EQUAL_STRING("off", show_line_src_name(SHOW_LINE_SRC_OFF));
    TEST_ASSERT_EQUAL_STRING("?", show_line_src_name(SHOW_LINE_SRCS));
    TEST_ASSERT_EQUAL_STRING("?", show_line_src_name(-1));
    /* audio_hub_line_src_t's and audio_hub_line_set_t's numbers (audio_hub.h, contract/audio-hub-line-source). */
    TEST_ASSERT_EQUAL_INT(0, SHOW_LINE_SRC_STREAM);
    TEST_ASSERT_EQUAL_INT(1, SHOW_LINE_SRC_USB);
    TEST_ASSERT_EQUAL_INT(2, SHOW_LINE_SRC_OFF);
    TEST_ASSERT_EQUAL_INT(-1, SHOW_LINE_NONE);       /* audio_hub_line_set_t.usb_r: usb_l on both sides */
}

static void test_line_out_parse_and_roundtrip(void)
{
    /* Our layout: USB 1+2 to the hall, a channel no version reads. */
    TEST_ASSERT_TRUE_MESSAGE(parse_line("[line_out]\nsource = USB\nusb_channel = 0\nusb_channel_r = 1\nlevel_db = -6\n"),
                             res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(SHOW_LINE_SRC_USB, prof.line_out.source);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, prof.line_out.usb_channel_r);
    TEST_ASSERT_FALSE(prof.line_out.mono);
    TEST_ASSERT_TRUE(prof.line_out.level_set);
    TEST_ASSERT_EQUAL_INT8(-6, prof.line_out.level_db);
    TEST_ASSERT_FALSE(show_line_out_is_default(&prof.line_out));
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(n > 0);
    const char *sec = strstr(out_text, "\n[line_out]\n");
    TEST_ASSERT_NOT_NULL(sec);
    TEST_ASSERT_EQUAL_STRING("\n[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 1\nlevel_db = -6\n", sec);
    show_profile_t copy = prof;
    roundtrip(&copy);

    /* A channel a broadcast also reads, either way round, a mono mix, one channel. */
    static const char *const good[] = {
        "[line_out]\nsource = usb\nusb_channel = 3\nusb_channel_r = 2\n",
        "[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 1\nmono = 1\nlevel_db = 0\n",
        "[line_out]\nsource = usb\nusb_channel = 7\n",
        "[line_out]\nsource = usb\nusb_channel = 7\nmono = yes\n", /* accepted, nothing to mix */
        "[line_out]\nsource = stream\nstream = 16\nlevel_db = -60\n",
        "[line_out]\nsource = Off\n",
        "[line_out]\nstream = 3\nusb_channel = 15\nusb_channel_r = 15\n", /* stream: the channels kept, not checked */
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(parse_line(good[i]), res.message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0, res.warnings, good[i]);
        copy = prof;
        roundtrip(&copy);
    }
    TEST_ASSERT_TRUE(parse_line("[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 1\nmono = true\n"));
    TEST_ASSERT_TRUE(prof.line_out.mono);
    TEST_ASSERT_TRUE(parse_line("[line_out]\nsource = off\n"));
    TEST_ASSERT_EQUAL_UINT8(SHOW_LINE_SRC_OFF, prof.line_out.source);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "\n[line_out]\nsource = off\n"));

    /* An unknown key is a warning, as everywhere. */
    TEST_ASSERT_TRUE_MESSAGE(parse_line("[line_out]\nsource = usb\nusb_channel = 0\nvolume = 3\n"), res.message);
    TEST_ASSERT_EQUAL_UINT(1, res.warnings);

    /* A hand-built profile, as p4-ctl or the Show Player's C ports would make it. */
    char err[96];
    show_profile_default_mono8(&prof, "Cinema");
    prof.line_out.source = SHOW_LINE_SRC_USB;
    prof.line_out.usb_channel = 6;
    prof.line_out.usb_channel_r = 7;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    copy = prof;
    roundtrip(&copy);
}

static void test_line_out_errors(void)
{
    static const bad_case_t cases[] = {
        {"[line_out]\nsource = dac\n", 2, "line_out.source: stream, usb or off"},
        {"[line_out]\nsource = usb 1\n", 2, "line_out.source: stream, usb or off"},
        {"[line_out]\nstream = 0\n", 2, "line_out.stream: 1..16"},
        {"[line_out]\nstream = 17\n", 2, "line_out.stream: 1..16"},
        {"[line_out]\nusb_channel = 16\n", 2, "line_out.usb_channel: empty or an integer 0..15"},
        {"[line_out]\nusb_channel = -1\n", 2, "line_out.usb_channel: empty or an integer 0..15"},
        {"[line_out]\nusb_channel_r = x\n", 2, "line_out.usb_channel_r: empty, or another channel than usb_channel"},
        {"[line_out]\nmono = stereo\n", 2, "line_out.mono: true or false"},
        {"[line_out]\nlevel_db = 1\n", 2, "line_out.level_db: -60..0"},
        {"[line_out]\nlevel_db = -61\n", 2, "line_out.level_db: -60..0"},
        {"[line_out]\nlevel_db = -6.5\n", 2, "line_out.level_db: -60..0"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n", 0,
         "line_out: source usb needs usb_channel"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel_r = 1\n",
         0, "line_out: source usb needs usb_channel"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 8\n",
         0, "line_out.usb_channel: USB 1..8 on this 8-channel profile"},
        {"[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 4\n", 0,
         "line_out.usb_channel_r: USB 1..4 on this 4-channel profile"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 1\nusb_channel_r = 1\n",
         0, "line_out.usb_channel_r: empty, or another channel than usb_channel"},
    };
    run_bad_cases(cases, sizeof cases / sizeof cases[0]);

    /* A hand-built profile: validate() checks every field. */
    char err[96];
    show_profile_default(&prof, "Cinema");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.line_out.source = SHOW_LINE_SRCS;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out.source: stream, usb or off", err);
    prof.line_out.source = SHOW_LINE_SRC_STREAM;
    prof.line_out.stream = 0; /* zero-filled: stream 1 */
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.line_out.stream = 17;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out.stream: 1..16", err);
    prof.line_out.stream = 1;
    prof.line_out.level_db = 1; /* not set: not used */
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.line_out.level_set = true;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out.level_db: -60..0", err);
    prof.line_out.level_set = false;
    prof.line_out.usb_channel_r = 16; /* not used with a stream */
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.line_out.source = SHOW_LINE_SRC_USB;
    prof.line_out.usb_channel = 0;
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("line_out.usb_channel: empty or an integer 0..15", err);
    prof.line_out.usb_channel_r = SHOW_LINE_SAME; /* only the other card's values may be "the same" */
    TEST_ASSERT_FALSE(show_profile_validate(&prof, err, sizeof err));
    prof.line_out.usb_channel_r = SHOW_LINE_NONE;
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* docs/show-profile.md quotes these messages as the code writes them. */
    read_repo_file("docs/show-profile.md");
    static const char *quoted[] = {
        "line_out.source: stream, usb or off",
        "line_out.stream: 1..16",
        "line_out.usb_channel: empty or an integer 0..15",
        "line_out.mono: true or false",
        "line_out.level_db: -60..0",
        "line_out: source usb needs usb_channel",
        "line_out.usb_channel: USB 1..8 on this 8-channel profile",
        "line_out.usb_channel_r: empty, or another channel than usb_channel",
        "routes.4ch: line_out.usb_channel: USB 1..4 on this 4-channel profile",
    };
    for (size_t i = 0; i < sizeof quoted / sizeof quoted[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(file_buf, quoted[i]), quoted[i]);
    }
}

/* [routes.<n>ch] line_out.usb_channel(_r): the line out's channels on the other card. */
static void test_line_out_on_the_other_card(void)
{
    char err[96];
    static const char *BOTH =
        "[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\nusb_channel = 2\n"
        "[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 1\n"
        "[routes.4ch]\nusb_channel.1 = 2\n";

    /* No line_out keys there: [line_out]'s USB 1+2 on the 4-channel card too. */
    TEST_ASSERT_TRUE_MESSAGE(parse_str(BOTH), res.message);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel_r);
    TEST_ASSERT_TRUE(show_profile_serialize(&prof, out_text, sizeof out_text) > 0);
    TEST_ASSERT_NULL(strstr(out_text, "line_out.usb_channel"));
    TEST_ASSERT_TRUE_MESSAGE(show_profile_for_card(&prof, 4, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, prof.line_out.usb_channel_r);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);

    /* Its own pair on the 4-channel card: swapped in, and back. */
    snprintf(text, sizeof text, "%sline_out.usb_channel = 3\nline_out.usb_channel_r = 0\n", BOTH);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.other_usb_channel_r);
    show_profile_t copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_NOT_NULL(strstr(out_text, "\nline_out.usb_channel = 3\nline_out.usb_channel_r = 0\n"));
    TEST_ASSERT_TRUE_MESSAGE(show_profile_for_card(&prof, 4, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel_r);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, prof.line_out.other_usb_channel_r);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    copy = prof;
    roundtrip(&copy);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_for_card(&prof, 8, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, prof.line_out.usb_channel_r);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.other_usb_channel);

    /* line_out.usb_channel alone: one channel on both sides there, whatever the order. */
    snprintf(text, sizeof text, "%sline_out.usb_channel = 3\n", BOTH);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_NONE, prof.line_out.other_usb_channel_r);
    copy = prof;
    roundtrip(&copy);
    /* line_out.usb_channel_r alone: the left channel stays [line_out]'s. */
    snprintf(text, sizeof text, "%sline_out.usb_channel_r = 3\n", BOTH);
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.other_usb_channel_r);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_for_card(&prof, 4, err, sizeof err), err);
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(3, prof.line_out.usb_channel_r);

    /* Checked against that card as the routes are. */
    static const bad_case_t cases[] = {
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 6\nusb_channel_r = 7\n[routes.4ch]\n",
         0, "routes.4ch: line_out.usb_channel: USB 1..4 on this 4-channel profile"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 0\nusb_channel_r = 1\n[routes.4ch]\nline_out.usb_channel_r = 5\n",
         0, "routes.4ch: line_out.usb_channel_r: USB 1..4 on this 4-channel profile"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 0\nusb_channel_r = 1\n[routes.4ch]\nline_out.usb_channel = 1\n"
         "line_out.usb_channel_r = 1\n",
         0, "routes.4ch: line_out.usb_channel_r: empty, or another channel than usb_channel"},
        {"[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n[line_out]\nsource = usb\n"
         "usb_channel = 0\n[routes.4ch]\nline_out.usb_channel =\n",
         0, "routes.4ch: line_out: source usb needs usb_channel"},
    };
    run_bad_cases(cases, sizeof cases / sizeof cases[0]);
    TEST_ASSERT_FALSE(parse_str("[show]\ninput_channels = 8\n[routes.4ch]\nline_out.usb_channel_r = 16\n"));
    TEST_ASSERT_EQUAL_INT(4, res.line);
    TEST_ASSERT_EQUAL_STRING("routes.4ch.line_out.usb_channel_r: empty or an integer 0..15", res.message);

    /* With a stream the other card's channels are kept, not checked. */
    snprintf(text, sizeof text, "%s", "[show]\ninput_channels = 8\n[broadcast.1]\nname = Hall INT\nlang = eng\n"
                                      "[line_out]\nusb_channel = 6\n[routes.4ch]\n");
    TEST_ASSERT_TRUE_MESSAGE(parse_str(text), res.message);

    /* set_other_card(): [line_out]'s channels on the new card; 0 removes the other card's values. */
    TEST_ASSERT_TRUE(parse_line("[line_out]\nsource = usb\nusb_channel = 0\nusb_channel_r = 1\n"));
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 4));
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel);
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    prof.line_out.other_usb_channel = 2;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&prof, 0));
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel);
    TEST_ASSERT_EQUAL_INT8(SHOW_LINE_SAME, prof.line_out.other_usb_channel_r);
}

static void test_example_profile_hall_pair(void)
{
    size_t n = read_repo_file("tools/ui_sim/profiles/festival_hall_pair.ini");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_parse(file_buf, n, &prof, &res), res.message);
    TEST_ASSERT_EQUAL_UINT(0, res.warnings);
    TEST_ASSERT_EQUAL_UINT8(8, prof.input_channels);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) { /* the four broadcasts on USB 3..6 */
        TEST_ASSERT_TRUE(prof.bcast[i].enabled);
        TEST_ASSERT_EQUAL_UINT8(2 + i, prof.bcast[i].usb_channel);
        TEST_ASSERT_FALSE(prof.bcast[i].mix);
    }
    TEST_ASSERT_EQUAL_UINT8(SHOW_LINE_SRC_USB, prof.line_out.source); /* the hall: USB 1+2 */
    TEST_ASSERT_EQUAL_INT8(0, prof.line_out.usb_channel);
    TEST_ASSERT_EQUAL_INT8(1, prof.line_out.usb_channel_r);
    TEST_ASSERT_FALSE(prof.line_out.mono);
    TEST_ASSERT_EQUAL_INT8(-6, prof.line_out.level_db);
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_check_card(&prof, 8, err, sizeof err), err);
    show_profile_t copy = prof;
    roundtrip(&copy);
}

static void test_doc_line_out_snippet(void)
{
    /* Block 9 of docs/show-profile.md: show_profile_default_mono8(p, "Cinema") with the hall's pair USB 1+2
     * at -6 dB, written last. */
    char snippet[512];
    read_repo_file("docs/show-profile.md");
    ini_block(9, snippet, sizeof snippet);
    show_profile_default_mono8(&prof, "Cinema");
    prof.line_out.source = SHOW_LINE_SRC_USB;
    prof.line_out.usb_channel = 0;
    prof.line_out.usb_channel_r = 1;
    prof.line_out.level_set = true;
    prof.line_out.level_db = -6;
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&prof, err, sizeof err), err);
    int n = show_profile_serialize(&prof, out_text, sizeof out_text);
    TEST_ASSERT_TRUE(n > 0);
    size_t sn = strlen(snippet);
    TEST_ASSERT_TRUE((size_t)n > sn);
    TEST_ASSERT_EQUAL_STRING(snippet, out_text + n - sn); /* the end of the file */
    show_profile_t copy = prof;
    roundtrip(&copy);
}

void run_show_profile_tests(void)
{
    RUN_TEST(test_parse_example);
    RUN_TEST(test_default_profile_matches_study);
    RUN_TEST(test_default_long_greek_venue_is_cut_on_utf8_boundary);
    RUN_TEST(test_roundtrip_default_and_custom);
    RUN_TEST(test_greek_utf8_roundtrip_and_invalid_utf8);
    RUN_TEST(test_bom_crlf_comments_quotes_and_warnings);
    RUN_TEST(test_errors_report_line_and_message);
    RUN_TEST(test_disabled_broadcasts_are_not_cross_checked);
    RUN_TEST(test_serializer_buffer_too_small);
    RUN_TEST(test_preset_validation);
    RUN_TEST(test_parse_does_not_need_nul_termination);
    RUN_TEST(test_mix_with_parse_serialize_roundtrip);
    RUN_TEST(test_mono_profiles_serialize_as_before);
    RUN_TEST(test_zero_filled_broadcast_means_no_mix);
    RUN_TEST(test_default_ch_layouts);
    RUN_TEST(test_mix_errors);
    RUN_TEST(test_doc_examples_are_what_the_code_writes);
    RUN_TEST(test_example_profiles_parse);
    RUN_TEST(test_card_check);
    RUN_TEST(test_both_cards_example_file);
    RUN_TEST(test_routes_section_defaults_and_mono);
    RUN_TEST(test_routes_section_errors);
    RUN_TEST(test_set_other_card);
    RUN_TEST(test_doc_both_cards_snippet);
    RUN_TEST(test_presentation_time_parse_and_serialize);
    RUN_TEST(test_presentation_time_errors);
    RUN_TEST(test_doc_presentation_time_snippet);
    RUN_TEST(test_phone_streams_parse_and_roundtrip);
    RUN_TEST(test_no_phone_streams_serialize_as_before);
    RUN_TEST(test_default_mono8);
    RUN_TEST(test_phone_stream_errors);
    RUN_TEST(test_phone_streams_on_the_other_card);
    RUN_TEST(test_example_profile_with_phone_streams);
    RUN_TEST(test_doc_phone_streams_snippet);
    RUN_TEST(test_largest_profile_fits);
    RUN_TEST(test_default_mono16);
    RUN_TEST(test_phone_streams_5_to_12);
    RUN_TEST(test_film_plan_keys);
    RUN_TEST(test_ui_lang);
    RUN_TEST(test_example_profile_sixteen_versions);
    RUN_TEST(test_doc_film_plan_snippet);
    RUN_TEST(test_largest_sixteen_version_profile_fits);
    RUN_TEST(test_four_slots_per_board);
    RUN_TEST(test_doc_one_board_snippet);
    RUN_TEST(test_example_profile_one_board);
    RUN_TEST(test_example_profile_kit_one_s31_16);
    RUN_TEST(test_example_profiles_broadcast_program_info_fits_s31);
    RUN_TEST(test_example_profiles_carry_presentation_ms);
    RUN_TEST(test_lang_codes);
    RUN_TEST(test_stereo_absent_means_mono);
    RUN_TEST(test_stereo_pair_rule);
    RUN_TEST(test_layout_s);
    RUN_TEST(test_mono_copy_texts);
    RUN_TEST(test_doc_stereo_snippet);
    RUN_TEST(test_role_names_and_numbers);
    RUN_TEST(test_role_absent_means_unknown);
    RUN_TEST(test_role_and_original_lang_parse_and_roundtrip);
    RUN_TEST(test_role_and_original_lang_errors);
    RUN_TEST(test_example_profile_roles);
    RUN_TEST(test_doc_roles_snippet);
    RUN_TEST(test_line_out_absent_means_stream_1);
    RUN_TEST(test_line_out_parse_and_roundtrip);
    RUN_TEST(test_line_out_errors);
    RUN_TEST(test_line_out_on_the_other_card);
    RUN_TEST(test_example_profile_hall_pair);
    RUN_TEST(test_doc_line_out_snippet);
}
