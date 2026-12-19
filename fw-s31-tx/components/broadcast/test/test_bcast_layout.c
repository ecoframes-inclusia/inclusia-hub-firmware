/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests for bcast_layout: the advertising data bcast puts on air, the BASE budget of the
 * subgroups layout (bench 2026-10-22: 'ext adv data(0) failed', never on air), the slot-to-BIG
 * plan within the S31 controller limits, and the preset choice (24_2_x and 48_x_x).
 */
#include "bcast_layout.h"
#include "unity.h"

#include <string.h>

#include "am_adv.h"
#include "am_base.h"
#include "am_ltv.h"

/* tx_app's default versions (study p.12): the subgroups layout carries all four on one board. */
static const char *const k_default_pi[4] = {"International", "Ελληνικά", "Ακουστική περιγραφή", "Παιδική εκδοχή"};
static const char *const k_default_lang[4] = {"eng", "ell", "ell", "ell"};

/* Walk the AD structures of an advertising payload; returns the count, -1 on a malformed one. */
static int ad_find(const uint8_t *buf, size_t len, uint8_t type, uint16_t uuid, const uint8_t **data,
                   size_t *data_len)
{
    int count = 0;
    size_t pos = 0;
    while (pos < len) {
        uint8_t l = buf[pos];
        if (l == 0 || pos + 1 + l > len) {
            return -1;
        }
        const uint8_t *d = buf + pos + 2;
        size_t dl = (size_t)l - 1;
        bool uuid_ok = type != AM_AD_TYPE_SERVICE_DATA16 ||
                       (dl >= 2 && (uint16_t)(d[0] | (d[1] << 8)) == uuid);
        if (buf[pos + 1] == type && uuid_ok) {
            *data = d;
            *data_len = dl;
            count++;
        }
        pos += 1 + l;
    }
    return count;
}

static void test_ext_adv_separate_slot(void)
{
    uint8_t out[BCAST_LAY_EXT_ADV_LIVE_MAX];
    const am_preset_t *p = bcast_lay_preset(NULL, false);
    int n = bcast_lay_ext_adv(out, sizeof out, 0x123456, "EcoFrames EL", false, "Ελληνικά", p);
    TEST_ASSERT_GREATER_THAN(0, n);

    const uint8_t *d;
    size_t dl;
    TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_SERVICE_DATA16, AM_UUID_BROADCAST_AUDIO_ANNOUNCE, &d, &dl));
    TEST_ASSERT_EQUAL(5, dl);
    TEST_ASSERT_EQUAL_HEX8(0x56, d[2]);
    TEST_ASSERT_EQUAL_HEX8(0x34, d[3]);
    TEST_ASSERT_EQUAL_HEX8(0x12, d[4]);

    TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_SERVICE_DATA16, AM_UUID_PUBLIC_BROADCAST_ANNOUNCE, &d, &dl));
    TEST_ASSERT_EQUAL_HEX8(AM_PBA_FEATURE_SQ, d[2]);
    size_t pi = strlen("Ελληνικά");
    TEST_ASSERT_EQUAL(2 + pi, d[3]); /* Metadata_Length: one Program_Info LTV */
    TEST_ASSERT_EQUAL(1 + pi, d[4]);
    TEST_ASSERT_EQUAL_HEX8(AM_MD_PROGRAM_INFO, d[5]);
    TEST_ASSERT_EQUAL_MEMORY("Ελληνικά", d + 6, pi);

    TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_BROADCAST_NAME, 0, &d, &dl));
    TEST_ASSERT_EQUAL(strlen("EcoFrames EL"), dl);
    TEST_ASSERT_EQUAL_MEMORY("EcoFrames EL", d, dl);
}

/* The bench failure: no Program_Info (always so for the subgroups layout's single broadcast). The
 * old code handed ESP-BLE-AUDIO a metadata pointer with length 0, which it rejects (EINVAL). */
static void test_ext_adv_without_program_info(void)
{
    uint8_t out[BCAST_LAY_EXT_ADV_LIVE_MAX];
    const am_preset_t *p = bcast_lay_preset(NULL, false);
    const char *none[] = {NULL, ""};
    for (int i = 0; i < 2; i++) {
        int n = bcast_lay_ext_adv(out, sizeof out, 0xABCDEF, "Auracast Cinema", false, none[i], p);
        TEST_ASSERT_GREATER_THAN(0, n);
        const uint8_t *d;
        size_t dl;
        TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_SERVICE_DATA16, AM_UUID_PUBLIC_BROADCAST_ANNOUNCE, &d, &dl));
        TEST_ASSERT_EQUAL(4, dl);       /* UUID + features + Metadata_Length */
        TEST_ASSERT_EQUAL(0, d[3]);
        TEST_ASSERT_EQUAL(7 + 6 + 2 + 15, n);
    }
}

static void test_ext_adv_features_follow_preset(void)
{
    uint8_t out[BCAST_LAY_EXT_ADV_LIVE_MAX];
    const uint8_t *d;
    size_t dl;
    int n = bcast_lay_ext_adv(out, sizeof out, 1, "Cinema HQ", true, NULL, bcast_lay_preset("48_2", true));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_SERVICE_DATA16, AM_UUID_PUBLIC_BROADCAST_ANNOUNCE, &d, &dl));
    TEST_ASSERT_EQUAL_HEX8(AM_PBA_FEATURE_HQ | AM_PBA_FEATURE_ENCRYPTED, d[2]);

    n = bcast_lay_ext_adv(out, sizeof out, 1, "Cinema RTN4", false, NULL, bcast_lay_preset("24_2_2", false));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL(1, ad_find(out, (size_t)n, AM_AD_TYPE_SERVICE_DATA16, AM_UUID_PUBLIC_BROADCAST_ANNOUNCE, &d, &dl));
    TEST_ASSERT_EQUAL_HEX8(AM_PBA_FEATURE_SQ, d[2]);

    TEST_ASSERT_LESS_THAN(0, bcast_lay_ext_adv(out, sizeof out, 1, "Cinema", false, NULL, NULL));
    TEST_ASSERT_LESS_THAN(0, bcast_lay_ext_adv(out, sizeof out, 1, "abc", false, NULL, bcast_lay_preset(NULL, 0)));
}

/* Longest texts bcast accepts (32-octet name, 40-octet Program_Info) still fit one HCI op, so the
 * data can also be replaced while advertising. */
static void test_ext_adv_worst_case_fits_live_update(void)
{
    char name[33];
    char pi[41];
    memset(name, 'N', 32);
    name[32] = '\0';
    memset(pi, 'P', 40);
    pi[40] = '\0';
    uint8_t out[300];
    int n = bcast_lay_ext_adv(out, sizeof out, 0x7FFFFF, name, true, pi, bcast_lay_preset("48_6", true));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_LESS_OR_EQUAL(BCAST_LAY_EXT_ADV_LIVE_MAX, n);
    TEST_ASSERT_EQUAL(7 + (6 + 42) + 34, n);
}

/* The model BASE: what ESP-BLE-AUDIO's bt_bap_broadcast_source_get_base() writes for our presets
 * (19-octet LC3 configuration, context + language + Program_Info metadata, one BIS per subgroup
 * with an empty level-3 configuration). Returns the length, fills base_out. */
static int model_base(unsigned n, const char *const pi[], const uint8_t pi_len[], const char *const lang[],
                      const am_preset_t *p, uint8_t *out, size_t cap, uint8_t cc[19],
                      uint8_t meta[][64])
{
    am_codec_cfg_t c;
    am_codec_cfg_from_preset(p, &c);
    c.has_channel_allocation = true; /* the ESP presets always carry it (Mono Audio = 0) */
    c.channel_allocation = 0;
    c.frame_blocks_per_sdu = 0; /* the ESP macro leaves 1 block per SDU out */
    int cc_len = am_codec_cfg_build(&c, cc, 19);
    TEST_ASSERT_EQUAL(BCAST_LAY_LC3_CC_LEN, cc_len);

    am_base_t b = {.presentation_delay_us = p->presentation_delay_us, .num_subgroups = (uint8_t)n};
    for (unsigned i = 0; i < n; i++) {
        char text[64] = "";
        if (pi && pi[i] && pi_len[i]) {
            memcpy(text, pi[i], pi_len[i]);
            text[pi_len[i]] = '\0';
        }
        am_metadata_t m;
        am_metadata_init(&m);
        m.language = lang[i];
        m.program_info = text;
        int ml = am_metadata_build(&m, meta[i], 64);
        TEST_ASSERT_GREATER_THAN(0, ml);
        am_base_subgroup_t *sg = &b.subgroups[i];
        am_base_set_lc3(sg);
        sg->codec_cfg = cc;
        sg->codec_cfg_len = (uint8_t)cc_len;
        sg->metadata = meta[i];
        sg->metadata_len = (uint8_t)ml;
        sg->num_bis = 1;
        sg->bis[0] = (am_base_bis_t){.bis_index = (uint8_t)(i + 1)};
    }
    return am_base_build(&b, true, out, cap);
}

static void test_base_len_matches_model(void)
{
    uint8_t out[400], cc[19], meta[6][64];
    uint8_t full[4];
    for (int i = 0; i < 4; i++) {
        full[i] = (uint8_t)strlen(k_default_pi[i]);
    }
    const am_preset_t *p = bcast_lay_preset(NULL, false);
    for (unsigned n = 1; n <= 4; n++) {
        int len = model_base(n, k_default_pi, full, k_default_lang, p, out, sizeof out, cc, meta);
        TEST_ASSERT_EQUAL((int)bcast_lay_base_len(n, full), len);
    }
    uint8_t zero[4] = {0};
    TEST_ASSERT_EQUAL((int)bcast_lay_base_len(4, zero), model_base(4, NULL, zero, k_default_lang, p, out, sizeof out, cc, meta));
    TEST_ASSERT_EQUAL(bcast_lay_base_len(4, NULL), bcast_lay_base_len(4, zero));
}

/* The bench (s31-clip 31568e33, 2026-10-22) logged 'BASE 201 octets' for the receiver-test
 * labels: the model must give exactly that. */
static void test_base_matches_bench_log(void)
{
    const char *const bench[4] = {"1 English", "2 Ελληνικά", "3 Deutsch", "4 Français"};
    uint8_t len[4];
    for (int i = 0; i < 4; i++) {
        len[i] = (uint8_t)strlen(bench[i]);
    }
    TEST_ASSERT_EQUAL(201, bcast_lay_base_len(4, len));
}

/* tx_app's four default versions fit whole (247 octets). */
static void test_base_defaults_fit_whole(void)
{
    uint8_t full[4], fit[4];
    for (int i = 0; i < 4; i++) {
        full[i] = (uint8_t)strlen(k_default_pi[i]);
    }
    TEST_ASSERT_EQUAL(247, bcast_lay_base_len(4, full));
    TEST_ASSERT_TRUE(bcast_lay_base_fit(4, k_default_pi, fit));
    TEST_ASSERT_EQUAL_MEMORY(full, fit, 4);
}

/* Four 40-octet texts (the most bcast accepts) need 314 octets: more than one AD structure can hold.
 * The fit cuts them to a common cap, on character boundaries, and the result parses. */
static void test_base_long_texts_fit_after_trim(void)
{
    static const char *const pi[4] = {"ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥ", "αβγδεζηθικλμνξοπρστυ", "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcd",
                                      "ΦΧΨΩφχψωΆΈΉΊΌΎΏάέήίό"};
    uint8_t full[4], fit[4];
    for (int i = 0; i < 4; i++) {
        full[i] = (uint8_t)strlen(pi[i]);
        TEST_ASSERT_EQUAL(40, full[i]);
    }
    TEST_ASSERT_EQUAL(314, bcast_lay_base_len(4, full));

    TEST_ASSERT_TRUE(bcast_lay_base_fit(4, pi, fit));
    TEST_ASSERT_LESS_OR_EQUAL(BCAST_LAY_BASE_MAX, bcast_lay_base_len(4, fit));
    TEST_ASSERT_EQUAL(24, fit[0]); /* cap 25, cut back to a whole Greek character */
    TEST_ASSERT_EQUAL(25, fit[2]);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE(am_utf8_valid((const uint8_t *)pi[i], fit[i]));
    }

    uint8_t out[300], cc[19], meta[6][64];
    int len = model_base(4, pi, fit, k_default_lang, bcast_lay_preset(NULL, false), out, sizeof out, cc, meta);
    TEST_ASSERT_EQUAL((int)bcast_lay_base_len(4, fit), len);
    am_base_t parsed;
    TEST_ASSERT_EQUAL(0, am_base_parse(out, (size_t)len, true, &parsed));
    TEST_ASSERT_EQUAL(4, parsed.num_subgroups);
    TEST_ASSERT_EQUAL(4, am_base_bis_count(&parsed));
    for (int i = 0; i < 4; i++) {
        am_metadata_view_t v;
        TEST_ASSERT_EQUAL(0, am_metadata_parse(parsed.subgroups[i].metadata, parsed.subgroups[i].metadata_len, &v));
        TEST_ASSERT_EQUAL_STRING(k_default_lang[i], v.language);
        TEST_ASSERT_EQUAL(fit[i], v.program_info_len);
        TEST_ASSERT_EQUAL_MEMORY(pi[i], v.program_info, fit[i]);
    }
}

static void test_base_fit_keeps_short_texts_and_limits(void)
{
    const char *const shorts[4] = {"INT", "EL", "AD", "KIDS"};
    uint8_t fit[6];
    TEST_ASSERT_TRUE(bcast_lay_base_fit(4, shorts, fit));
    TEST_ASSERT_EQUAL(3, fit[0]);
    TEST_ASSERT_EQUAL(4, fit[3]);

    /* The receiver-test labels (AURACAST_TX_BENCH_SUBGROUP_LABELS) go on air whole. */
    const char *const bench[4] = {"1 English", "2 Ελληνικά", "3 Deutsch", "4 Français"};
    TEST_ASSERT_TRUE(bcast_lay_base_fit(4, bench, fit));
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(strlen(bench[i]), fit[i]);
    }

    /* Two subgroups always keep 40-octet texts (the mixed layout: 2 per BIG). */
    const char *const long2[2] = {"0123456789012345678901234567890123456789", "ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥ"};
    TEST_ASSERT_TRUE(bcast_lay_base_fit(2, long2, fit));
    TEST_ASSERT_EQUAL(40, fit[0]);
    TEST_ASSERT_EQUAL(40, fit[1]);

    /* Six subgroups (the controller's BIS limit) keep 4 octets of Program_Info each. */
    const char *const six[6] = {"abcdefgh", "abcdefgh", "abcdefgh", "abcdefgh", "abcdefgh", "abcdefgh"};
    TEST_ASSERT_TRUE(bcast_lay_base_fit(6, six, fit));
    TEST_ASSERT_LESS_OR_EQUAL(BCAST_LAY_BASE_MAX, bcast_lay_base_len(6, fit));
    TEST_ASSERT_EQUAL(4, fit[0]);
    const char *const six_greek[6] = {"ΑΒΓΔΕ", "ΑΒΓΔΕ", "ΑΒΓΔΕ", "ΑΒΓΔΕ", "ΑΒΓΔΕ", "ΑΒΓΔΕ"};
    TEST_ASSERT_TRUE(bcast_lay_base_fit(6, six_greek, fit));
    TEST_ASSERT_EQUAL(4, fit[5]);
    TEST_ASSERT_FALSE(bcast_lay_base_fit(7, six, fit));
    TEST_ASSERT_FALSE(bcast_lay_base_fit(0, six, fit));
    TEST_ASSERT_TRUE(bcast_lay_base_fit(4, NULL, fit));
    TEST_ASSERT_EQUAL(0, fit[2]);
}

static void test_utf8_cut(void)
{
    TEST_ASSERT_EQUAL(3, bcast_lay_utf8_cut("abc", 10));
    TEST_ASSERT_EQUAL(2, bcast_lay_utf8_cut("abc", 2));
    TEST_ASSERT_EQUAL(2, bcast_lay_utf8_cut("ΑΒΓ", 3)); /* never half of Β */
    TEST_ASSERT_EQUAL(4, bcast_lay_utf8_cut("ΑΒΓ", 4));
    TEST_ASSERT_EQUAL(0, bcast_lay_utf8_cut("Α", 1));
    TEST_ASSERT_EQUAL(0, bcast_lay_utf8_cut(NULL, 5));
}

static void test_plan(void)
{
    bcast_lay_big_t b[BCAST_LAY_MAX_BIGS];
    TEST_ASSERT_EQUAL(2, bcast_lay_plan(2, 1, b)); /* default: two named broadcasts */
    TEST_ASSERT_EQUAL(0, b[0].first_slot);
    TEST_ASSERT_EQUAL(1, b[1].first_slot);
    TEST_ASSERT_EQUAL(1, b[1].n_slots);

    TEST_ASSERT_EQUAL(1, bcast_lay_plan(4, 4, b)); /* subgroups layout */
    TEST_ASSERT_EQUAL(4, b[0].n_slots);

    TEST_ASSERT_EQUAL(2, bcast_lay_plan(4, 2, b)); /* two broadcasts with two subgroups each */
    TEST_ASSERT_EQUAL(2, b[1].first_slot);
    TEST_ASSERT_EQUAL(2, b[1].n_slots);

    TEST_ASSERT_EQUAL(2, bcast_lay_plan(3, 2, b));
    TEST_ASSERT_EQUAL(1, b[1].n_slots);

    TEST_ASSERT_EQUAL(2, bcast_lay_plan(6, 3, b)); /* controller maximum: 2 BIGs, 6 BIS */
    TEST_ASSERT_EQUAL(0, bcast_lay_plan(3, 1, b)); /* a third BIG: the controller has 2 */
    TEST_ASSERT_EQUAL(0, bcast_lay_plan(7, 7, b)); /* a seventh BIS */
    TEST_ASSERT_EQUAL(0, bcast_lay_plan(0, 1, b));
    TEST_ASSERT_EQUAL(0, bcast_lay_plan(2, 0, b));
}

static void test_preset_choice(void)
{
    const am_preset_t *p = bcast_lay_preset(NULL, false);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("24_2_1", p->name);
    TEST_ASSERT_EQUAL_STRING("24_2_2", bcast_lay_preset("", true)->name);
    TEST_ASSERT_EQUAL_STRING("24_2_2", bcast_lay_preset("24_2", true)->name);

    p = bcast_lay_preset("48_2", false);
    TEST_ASSERT_EQUAL_STRING("48_2_1", p->name);
    TEST_ASSERT_EQUAL(48000, p->sampling_hz);
    TEST_ASSERT_EQUAL(100, p->octets_per_frame);
    TEST_ASSERT_EQUAL(4, p->rtn);
    p = bcast_lay_preset("48_2", true);
    TEST_ASSERT_EQUAL_STRING("48_2_2", p->name);
    TEST_ASSERT_EQUAL(65, p->max_transport_latency_ms);
    p = bcast_lay_preset("48_1_2", false); /* a full name wins over the flag */
    TEST_ASSERT_EQUAL_STRING("48_1_2", p->name);
    TEST_ASSERT_EQUAL(7500, p->sdu_interval_us);
    TEST_ASSERT_EQUAL(155, bcast_lay_preset("48_6", false)->octets_per_frame);

    TEST_ASSERT_NULL(bcast_lay_preset("16_2", false)); /* the S31 encodes 24 or 48 kHz only */
    TEST_ASSERT_NULL(bcast_lay_preset("24_1_1", false));
    TEST_ASSERT_NULL(bcast_lay_preset("48_7", false));
    TEST_ASSERT_NULL(bcast_lay_preset("48_2_3", false));
    TEST_ASSERT_NULL(bcast_lay_preset("48", false));
    TEST_ASSERT_NULL(bcast_lay_preset("441_2_1", false));
}

/* The bench's CreateBigFail (4 x 48_2_1 at its RTN 4) and what fits instead. */
static void test_airtime(void)
{
    const am_preset_t *p48 = bcast_lay_preset("48_2", false);
    TEST_ASSERT_EQUAL(4, p48->rtn);
    TEST_ASSERT_EQUAL(1188, bcast_lay_airtime_permille(p48, p48->rtn, 4, false)); /* does not fit */
    TEST_ASSERT_EQUAL(712, bcast_lay_airtime_permille(p48, 2, 4, false));
    TEST_ASSERT_EQUAL(950, bcast_lay_airtime_permille(p48, 3, 4, false));
    TEST_ASSERT_EQUAL(891, bcast_lay_airtime_permille(p48, 4, 3, false));
    TEST_ASSERT_EQUAL(594, bcast_lay_airtime_permille(p48, 4, 2, false));
    const am_preset_t *p24 = bcast_lay_preset(NULL, false);
    TEST_ASSERT_EQUAL(520, bcast_lay_airtime_permille(p24, p24->rtn, 4, false)); /* the 4-in-1 that went on air */
    TEST_ASSERT_EQUAL(0, bcast_lay_airtime_permille(NULL, 2, 4, false));
    TEST_ASSERT_EQUAL(0, bcast_lay_airtime_permille(p24, 2, 7, false));
}

static void test_static_addr(void)
{
    const uint8_t pub[6] = {0x11, 0x79, 0xD0, 0x04, 0x29, 0x1C}; /* the bench board, LSB first */
    uint8_t a0[6], a1[6], again[6];
    bcast_lay_static_addr(pub, 0, a0);
    bcast_lay_static_addr(pub, 1, a1);
    bcast_lay_static_addr(pub, 0, again);
    TEST_ASSERT_EQUAL_HEX8(0xC0, a0[5] & 0xC0);
    TEST_ASSERT_EQUAL_HEX8(0xC0, a1[5] & 0xC0);
    TEST_ASSERT_EQUAL_MEMORY(a0, again, 6);      /* stable */
    TEST_ASSERT_TRUE(memcmp(a0, a1, 6) != 0);    /* one per set */
    TEST_ASSERT_TRUE(memcmp(a0, pub, 6) != 0);

    const uint8_t pub2[6] = {0x12, 0x79, 0xD0, 0x04, 0x29, 0x1C};
    uint8_t b0[6];
    bcast_lay_static_addr(pub2, 0, b0);
    TEST_ASSERT_TRUE(memcmp(a0, b0, 6) != 0);    /* another board, another address */
}

static void test_ascii_program_info(void)
{
    char out[BCAST_LAY_PI_HDR_LEN + 41];
    TEST_ASSERT_EQUAL(5, bcast_lay_ascii_program_info("ell", "Ελληνικά", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("Greek", out);
    bcast_lay_ascii_program_info("ell", "2 Ελληνικά", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("2 Greek", out);
    bcast_lay_ascii_program_info("fra", "4 Français", out, sizeof out); /* lead-in up to its last space */
    TEST_ASSERT_EQUAL_STRING("4 French", out);
    bcast_lay_ascii_program_info("eng", "International", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("International", out);
    bcast_lay_ascii_program_info("jpn", "日本語", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("jpn", out);
    bcast_lay_ascii_program_info("ell", NULL, out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("", out);
}

/* Stereo pairs: BIS per board and BASE sizes for 1-3 languages (the controller has 6 BIS). */
static void test_base_pairs(void)
{
    const char *const bench[3] = {"1 English", "2 Ελληνικά", "3 Deutsch"};
    uint8_t fit[3];
    TEST_ASSERT_TRUE(bcast_lay_base_fit_bis(3, bench, fit, 2, BCAST_LAY_BASE_MAX));
    TEST_ASSERT_EQUAL(strlen(bench[1]), fit[1]);
    uint8_t one = (uint8_t)strlen(bench[0]);
    /* one subgroup, 2 BIS with a 6-octet allocation each: 6 + 33 + 2 x 8 + 11 */
    TEST_ASSERT_EQUAL(6 + 33 + 16 + 2 + 9, bcast_lay_base_len_bis(1, &one, 2));
    TEST_ASSERT_FALSE(bcast_lay_base_fit_bis(4, NULL, fit, 2, BCAST_LAY_BASE_MAX)); /* 8 BIS */
    TEST_ASSERT_EQUAL(bcast_lay_base_len(2, NULL), bcast_lay_base_len_bis(2, NULL, 1));
}

/* AURACAST_TX_MONO_AS_OMITTED: the preset's 16-octet configuration loses its 6-octet allocation. */
static void test_ltv_remove_allocation(void)
{
    uint8_t cc[16] = {0x02, 0x01, 0x08,                   /* 48 kHz */
                      0x02, 0x02, 0x01,                   /* 10 ms */
                      0x05, 0x03, 0x00, 0x00, 0x00, 0x00, /* allocation 0 */
                      0x03, 0x04, 0x64, 0x00};            /* 100 octets */
    const uint8_t want[10] = {0x02, 0x01, 0x08, 0x02, 0x02, 0x01, 0x03, 0x04, 0x64, 0x00};
    TEST_ASSERT_EQUAL(10, bcast_lay_ltv_remove(cc, sizeof cc, 0x03));
    TEST_ASSERT_EQUAL_MEMORY(want, cc, 10);
    am_codec_cfg_t c;
    TEST_ASSERT_EQUAL(0, am_codec_cfg_parse(cc, 10, &c));
    TEST_ASSERT_FALSE(c.has_channel_allocation);
    TEST_ASSERT_EQUAL(100, c.octets_per_frame);

    TEST_ASSERT_EQUAL(10, bcast_lay_ltv_remove(cc, 10, 0x03)); /* nothing left to remove */
    uint8_t bad[4] = {0x05, 0x03, 0x00, 0x00};                 /* truncated LTV: untouched */
    TEST_ASSERT_EQUAL(4, bcast_lay_ltv_remove(bad, sizeof bad, 0x03));
}

static void test_wifi_chan_map(void)
{
    uint8_t map[5];
    TEST_ASSERT_EQUAL(37, bcast_lay_wifi_chan_map(0, map)); /* off: every data channel */
    TEST_ASSERT_EQUAL_HEX8(0x1F, map[4]);
    TEST_ASSERT_EQUAL(26, bcast_lay_wifi_chan_map(6, map)); /* 2437 MHz: LE 11..21 out */
    TEST_ASSERT_EQUAL_HEX8(0xFF, map[0]);                    /* LE 0..7 kept */
    TEST_ASSERT_EQUAL_HEX8(0x07, map[1]);                    /* 8..10 kept, 11..15 out */
    TEST_ASSERT_EQUAL_HEX8(0x00, map[2] & 0x3F);             /* 16..21 out */
    TEST_ASSERT_EQUAL(27, bcast_lay_wifi_chan_map(1, map));  /* 2412 MHz: LE 0..9 out */
    TEST_ASSERT_EQUAL(28, bcast_lay_wifi_chan_map(13, map)); /* 2472 MHz: LE 28..36 out */
    TEST_ASSERT_EQUAL(37, bcast_lay_wifi_chan_map(14, map)); /* not a 20 MHz channel here: off */
}

/* AURACAST_TX_BASE_SINGLE_PDU: what fits one AUX_SYNC_IND (bench: 201 found, 247 not). */
static void test_base_single_pdu(void)
{
    const char *const five[5] = {"1 English", "2 Ελληνικά", "3 Deutsch", "4 Français", "1 English"};
    uint8_t fit[6];
    TEST_ASSERT_TRUE(bcast_lay_base_fit_bis(4, five, fit, 1, BCAST_LAY_BASE_SINGLE_PDU)); /* 201: whole */
    TEST_ASSERT_EQUAL(strlen(five[1]), fit[1]);
    TEST_ASSERT_TRUE(bcast_lay_base_fit_bis(5, five, fit, 1, BCAST_LAY_BASE_SINGLE_PDU));
    TEST_ASSERT_LESS_OR_EQUAL(BCAST_LAY_BASE_SINGLE_PDU, bcast_lay_base_len(5, fit));
    TEST_ASSERT_EQUAL(4, fit[0]); /* "1 En": cap 5 cut back to the 4-octet minimum */
    TEST_ASSERT_EQUAL(181, bcast_lay_base_len(5, NULL));
    TEST_ASSERT_EQUAL(216, bcast_lay_base_len(6, NULL)); /* 6 subgroups never fit one PDU */
    TEST_ASSERT_FALSE(bcast_lay_base_fit_bis(6, NULL, fit, 1, BCAST_LAY_BASE_SINGLE_PDU));
}

static void test_appearance(void)
{
    uint8_t out[BCAST_LAY_EXT_ADV_LIVE_MAX];
    int n = bcast_lay_ext_adv(out, sizeof out, 0x123456, "Cinema EL", false, NULL, bcast_lay_preset("48_2", true));
    TEST_ASSERT_GREATER_THAN(0, n);
    int m = bcast_lay_ext_adv_add_appearance(out, (size_t)n, sizeof out, BCAST_LAY_APPEARANCE_BROADCAST_SRC);
    TEST_ASSERT_EQUAL(n + 4, m);
    const uint8_t want[4] = {0x03, 0x19, 0x85, 0x08};
    TEST_ASSERT_EQUAL_MEMORY(want, out + n, 4);
    TEST_ASSERT_LESS_THAN(0, bcast_lay_ext_adv_add_appearance(out, (size_t)n, (size_t)n + 3, 0x0885)); /* no room */
}

/* Encrypted BIGs carry a 24-octet longer BIGInfo: the one-PDU BASE budget shrinks with it. */
static void test_base_budget(void)
{
    TEST_ASSERT_EQUAL(254, bcast_lay_base_budget(false, false));
    TEST_ASSERT_EQUAL(254, bcast_lay_base_budget(false, true));
    TEST_ASSERT_EQUAL(214, bcast_lay_base_budget(true, false));
    TEST_ASSERT_EQUAL(190, bcast_lay_base_budget(true, true));
    /* Live periodic update (one HCI op): the largest one-PDU BASE plus its AD header fits. */
    TEST_ASSERT_LESS_OR_EQUAL(BCAST_LAY_PER_ADV_LIVE_MAX, BCAST_LAY_BASE_SINGLE_PDU + 2);
}

/* Allocation per broadcast: the preset's LTV replaced, left out, or added where there was none. */
static void test_alloc_apply(void)
{
    uint8_t cc[16] = {0x02, 0x01, 0x05, 0x02, 0x02, 0x01, 0x05, 0x03, 0x00, 0x00, 0x00, 0x00, 0x03, 0x04, 0x3C, 0x00};
    uint8_t buf[16];
    am_codec_cfg_t c;

    memcpy(buf, cc, sizeof cc);
    size_t n = bcast_lay_alloc_apply(buf, sizeof cc, sizeof buf, true, 0x00000001u); /* FL */
    TEST_ASSERT_EQUAL(16, n);
    TEST_ASSERT_EQUAL(0, am_codec_cfg_parse(buf, n, &c));
    TEST_ASSERT_TRUE(c.has_channel_allocation);
    TEST_ASSERT_EQUAL_HEX32(0x00000001u, c.channel_allocation);
    TEST_ASSERT_EQUAL(60, c.octets_per_frame);

    n = bcast_lay_alloc_apply(buf, n, sizeof buf, false, 0); /* NONE: the SIG's mono */
    TEST_ASSERT_EQUAL(10, n);
    TEST_ASSERT_EQUAL(0, am_codec_cfg_parse(buf, n, &c));
    TEST_ASSERT_FALSE(c.has_channel_allocation);

    n = bcast_lay_alloc_apply(buf, n, sizeof buf, true, 0x00000003u); /* back, FL | FR */
    TEST_ASSERT_EQUAL(16, n);
    TEST_ASSERT_EQUAL(0, am_codec_cfg_parse(buf, n, &c));
    TEST_ASSERT_EQUAL_HEX32(0x00000003u, c.channel_allocation);

    memcpy(buf, cc, sizeof cc);
    n = bcast_lay_ltv_remove(buf, sizeof cc, 0x03);
    TEST_ASSERT_EQUAL(n, bcast_lay_alloc_apply(buf, n, n + 5, true, 1)); /* no room: unchanged */
}

/* The live relabel checks the BASE the stack rebuilt: each subgroup's metadata exactly as asked. */
static void test_base_check(void)
{
    static const uint8_t cc[10] = {0x02, 0x01, 0x05, 0x02, 0x02, 0x01, 0x03, 0x04, 0x3C, 0x00};
    static const uint8_t m0[] = {0x03, 0x02, 0x04, 0x00, 0x04, 0x04, 'e', 'n', 'g'};
    static const uint8_t m1[] = {0x03, 0x02, 0x04, 0x00, 0x04, 0x04, 'e', 'l', 'l', 0x03, 0x03, 'H', 'i'};
    am_base_t b;
    memset(&b, 0, sizeof b);
    b.presentation_delay_us = 40000;
    b.num_subgroups = 2;
    for (int i = 0; i < 2; i++) {
        am_base_set_lc3(&b.subgroups[i]);
        b.subgroups[i].codec_cfg = cc;
        b.subgroups[i].codec_cfg_len = sizeof cc;
        b.subgroups[i].num_bis = 1;
        b.subgroups[i].bis[0].bis_index = (uint8_t)(i + 1);
    }
    b.subgroups[0].metadata = m0;
    b.subgroups[0].metadata_len = sizeof m0;
    b.subgroups[1].metadata = m1;
    b.subgroups[1].metadata_len = sizeof m1;
    uint8_t base[128];
    int len = am_base_build(&b, true, base, sizeof base);
    TEST_ASSERT_GREATER_THAN(0, len);

    const uint8_t *meta[2] = {m0, m1};
    size_t mlen[2] = {sizeof m0, sizeof m1};
    TEST_ASSERT_EQUAL(0, bcast_lay_base_check(base, (size_t)len, 2, meta, mlen));
    const uint8_t *same[2] = {m0, m0}; /* the stack wrote subgroup 0's metadata into both */
    size_t slen[2] = {sizeof m0, sizeof m0};
    TEST_ASSERT_EQUAL(2, bcast_lay_base_check(base, (size_t)len, 2, same, slen));
    TEST_ASSERT_EQUAL(-1, bcast_lay_base_check(base, (size_t)len, 1, meta, mlen)); /* count differs */
    TEST_ASSERT_EQUAL(-1, bcast_lay_base_check(base, 5, 2, meta, mlen));           /* does not parse */
}

static void test_pi_ascii_safe(void)
{
    char out[64];
    TEST_ASSERT_EQUAL(9, bcast_lay_pi_ascii_safe("ell", "Ο Θίασος", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("O Thiasos", out);
    bcast_lay_pi_ascii_safe("ell", "Ελληνικά", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("Ellinika", out);
    bcast_lay_pi_ascii_safe("ell", "Ακουστική περιγραφή", out, sizeof out); /* ου -> ou */
    TEST_ASSERT_EQUAL_STRING("Akoustiki perigrafi", out);
    bcast_lay_pi_ascii_safe("ell", "αύριο, Ευτέρπη", out, sizeof out); /* αυ -> av, ευ before τ -> ef */
    TEST_ASSERT_EQUAL_STRING("avrio, Efterpi", out);
    bcast_lay_pi_ascii_safe("ell", "ΘΕΑΤΡΟ ΧΩΡΑΣ", out, sizeof out); /* whole words in capitals */
    TEST_ASSERT_EQUAL_STRING("THEATRO CHORAS", out);
    bcast_lay_pi_ascii_safe("ell", "Παιδική εκδοχή", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("Paidiki ekdochi", out);
    bcast_lay_pi_ascii_safe("fra", "4 Français – « Été »", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("4 Francais - \" Ete \"", out); /* the spaces inside the guillemets stay */
    bcast_lay_pi_ascii_safe("deu", "Straße über Łódź", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("Strasse uber Lodz", out);
    bcast_lay_pi_ascii_safe("ron", "Țară și mare", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("Tara si mare", out);
    bcast_lay_pi_ascii_safe("rus", "Щука и ёж", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("Shchuka i ezh", out);
    bcast_lay_pi_ascii_safe("bul", "Щастие", out, sizeof out); /* Bulgarian щ -> sht */
    TEST_ASSERT_EQUAL_STRING("Shtastie", out);
    bcast_lay_pi_ascii_safe("kor", "한국어", out, sizeof out); /* nothing readable: the language */
    TEST_ASSERT_EQUAL_STRING("kor", out);
    bcast_lay_pi_ascii_safe("ell", "Ελληνικά 日本", out, sizeof out); /* other script left out, no trailing space */
    TEST_ASSERT_EQUAL_STRING("Ellinika", out);
    bcast_lay_pi_ascii_safe("eng", "International", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("International", out);
    TEST_ASSERT_EQUAL(0, bcast_lay_pi_ascii_safe("eng", "", out, sizeof out));
    TEST_ASSERT_EQUAL(0, bcast_lay_pi_ascii_safe("eng", NULL, out, sizeof out));
    char small[6];
    TEST_ASSERT_EQUAL(5, bcast_lay_pi_ascii_safe("ell", "Ο Θίασος", small, sizeof small)); /* cut to the buffer */
    TEST_ASSERT_EQUAL_STRING("O Thi", small);
    /* Every output octet is printable ASCII. */
    bcast_lay_pi_ascii_safe("ell", "Ά\x01Έ\xff\x80Ή", out, sizeof out);
    for (const char *c = out; *c; c++) {
        TEST_ASSERT_TRUE(*c >= 0x20 && *c < 0x7F);
    }
}

static void test_chan_map(void)
{
    uint8_t map[5];
    char txt[96];
    bcast_lay_chan_map_all(map);
    TEST_ASSERT_EQUAL(37, bcast_lay_chan_map_used(map));
    bcast_lay_chan_map_describe(map, txt, sizeof txt);
    TEST_ASSERT_EQUAL_STRING("0x1fffffffff, 37 of 37 used", txt);
    bcast_lay_wifi_chan_map(6, map);
    TEST_ASSERT_EQUAL(26, bcast_lay_chan_map_used(map));
    bcast_lay_chan_map_describe(map, txt, sizeof txt);
    TEST_ASSERT_EQUAL_STRING("0x1fffc007ff, 26 of 37 used, unused 11-21", txt);
    memset(map, 0, sizeof map);
    map[0] = 0x05; /* channels 0 and 2 */
    bcast_lay_chan_map_describe(map, txt, sizeof txt);
    TEST_ASSERT_EQUAL_STRING("0x0000000005, 2 of 37 used, unused 1,3-36", txt);
    map[4] = 0xE0; /* bits above 36 are not channels */
    TEST_ASSERT_EQUAL(2, bcast_lay_chan_map_used(map));
    char tiny[8];
    TEST_ASSERT_EQUAL(sizeof tiny - 1, bcast_lay_chan_map_describe(map, tiny, sizeof tiny)); /* cut, terminated */
}

static void test_adv_advice(void)
{
    TEST_ASSERT_EQUAL(0, bcast_lay_adv_advice(45000, 45000, 75000, 75000)); /* the advint variant */
    TEST_ASSERT_EQUAL(BCAST_LAY_ADV_EXT_SLOW, bcast_lay_adv_advice(100000, 100000, 100000, 100000)); /* default */
    TEST_ASSERT_EQUAL(BCAST_LAY_ADV_EXT_SLOW, bcast_lay_adv_advice(60000, 70000, 76250, 81250));     /* persetA set 0 */
    TEST_ASSERT_EQUAL(BCAST_LAY_ADV_EXT_FAST | BCAST_LAY_ADV_PA_FAST, bcast_lay_adv_advice(20000, 25000, 50000, 55000));
    TEST_ASSERT_EQUAL(BCAST_LAY_ADV_PA_SLOW, bcast_lay_adv_advice(30000, 60000, 60000, 150000));
}

void run_broadcast_tests(void)
{
    RUN_TEST(test_base_budget);
    RUN_TEST(test_alloc_apply);
    RUN_TEST(test_base_check);
    RUN_TEST(test_pi_ascii_safe);
    RUN_TEST(test_chan_map);
    RUN_TEST(test_adv_advice);
    RUN_TEST(test_appearance);
    RUN_TEST(test_base_single_pdu);
    RUN_TEST(test_wifi_chan_map);
    RUN_TEST(test_ltv_remove_allocation);
    RUN_TEST(test_ascii_program_info);
    RUN_TEST(test_base_pairs);
    RUN_TEST(test_static_addr);
    RUN_TEST(test_airtime);
    RUN_TEST(test_ext_adv_separate_slot);
    RUN_TEST(test_ext_adv_without_program_info);
    RUN_TEST(test_ext_adv_features_follow_preset);
    RUN_TEST(test_ext_adv_worst_case_fits_live_update);
    RUN_TEST(test_base_len_matches_model);
    RUN_TEST(test_base_matches_bench_log);
    RUN_TEST(test_base_defaults_fit_whole);
    RUN_TEST(test_base_long_texts_fit_after_trim);
    RUN_TEST(test_base_fit_keeps_short_texts_and_limits);
    RUN_TEST(test_utf8_cut);
    RUN_TEST(test_plan);
    RUN_TEST(test_preset_choice);
}
