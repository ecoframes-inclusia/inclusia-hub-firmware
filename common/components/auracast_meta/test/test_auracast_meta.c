/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "auracast_meta.h"
#include "unity.h"

#include <math.h>
#include <string.h>

/* ---------------- presets ---------------- */

static void test_preset_lookup_and_fields(void)
{
    const am_preset_t *p = am_preset_find("24_2_1");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL(AM_PRESET_24_2_1, p->id);
    TEST_ASSERT_EQUAL_UINT32(24000, p->sampling_hz);
    TEST_ASSERT_EQUAL_UINT16(10000, p->frame_duration_us);
    TEST_ASSERT_EQUAL_UINT16(60, p->octets_per_frame);
    TEST_ASSERT_EQUAL_UINT32(10000, p->sdu_interval_us);
    TEST_ASSERT_FALSE(p->framed);
    TEST_ASSERT_EQUAL_UINT8(2, p->rtn);
    TEST_ASSERT_EQUAL_UINT8(10, p->max_transport_latency_ms);
    TEST_ASSERT_EQUAL_UINT32(40000, p->presentation_delay_us);
    TEST_ASSERT_EQUAL_UINT32(48000, am_preset_bitrate_bps(p));

    p = am_preset_find("48_2_1");
    TEST_ASSERT_EQUAL_UINT8(4, p->rtn);
    TEST_ASSERT_EQUAL_UINT32(80000, am_preset_bitrate_bps(p));
    p = am_preset_get(AM_PRESET_441_2_2);
    TEST_ASSERT_TRUE(p->framed);
    TEST_ASSERT_EQUAL_UINT32(10884, p->sdu_interval_us);
    TEST_ASSERT_TRUE(p->high_reliability);
    p = am_preset_find("24_2_2");
    TEST_ASSERT_EQUAL_UINT8(4, p->rtn);
    TEST_ASSERT_EQUAL_UINT8(60, p->max_transport_latency_ms);

    TEST_ASSERT_NULL(am_preset_find("24_2_3"));
    TEST_ASSERT_NULL(am_preset_find(NULL));
    TEST_ASSERT_NULL(am_preset_get(AM_PRESET_COUNT));
    for (int i = 0; i < AM_PRESET_COUNT; i++) {
        const am_preset_t *q = am_preset_get((am_preset_id_t)i);
        TEST_ASSERT_EQUAL(i, q->id);
        TEST_ASSERT_EQUAL_PTR(q, am_preset_find(q->name));
        TEST_ASSERT_EQUAL_UINT32(40000, q->presentation_delay_us);
    }
}

static void test_preset_pbp_quality(void)
{
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_SQ, am_preset_pbp_quality(am_preset_find("24_2_1")));
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_SQ, am_preset_pbp_quality(am_preset_find("16_2_2")));
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_NONE, am_preset_pbp_quality(am_preset_find("24_1_1")));
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_NONE, am_preset_pbp_quality(am_preset_find("32_2_1")));
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_HQ, am_preset_pbp_quality(am_preset_find("48_4_2")));
    TEST_ASSERT_EQUAL(AM_PBP_QUALITY_HQ, am_preset_pbp_quality(am_preset_find("48_1_1")));
}

/* ---------------- airtime (study p.9 and p.20 tables) ---------------- */

static int tenths(float pct)
{
    return (int)lroundf(pct * 10.0f);
}

static float n_bis(const char *preset, unsigned n)
{
    return am_preset_airtime_percent(am_preset_find(preset), n, AM_PHY_2M, false);
}

static float n_custom(uint16_t octets, uint8_t rtn, unsigned n)
{
    am_bis_load_t load[8];
    for (unsigned i = 0; i < n; i++) {
        load[i].octets = octets;
        load[i].rtn = rtn;
    }
    return am_airtime_percent(load, n, 10000, AM_PHY_2M, false);
}

static void test_airtime_reproduces_study_tables(void)
{
    TEST_ASSERT_EQUAL_UINT32(1302, am_bis_airtime_us(60, 2, AM_PHY_2M, false));
    TEST_ASSERT_EQUAL_INT(130, tenths(n_bis("24_2_1", 1)));   /* SIG guide 13.0 % */
    TEST_ASSERT_EQUAL_INT(297, tenths(n_bis("48_2_1", 1)));   /* SIG guide 29.7 % */
    TEST_ASSERT_EQUAL_INT(425, tenths(n_bis("16_2_1", 4)));   /* 4 mono 16 kHz */
    TEST_ASSERT_EQUAL_INT(521, tenths(n_bis("24_2_1", 4)));   /* recommended 4 mono 24 kHz */
    TEST_ASSERT_EQUAL_INT(868, tenths(n_bis("24_2_2", 4)));   /* high reliability */
    TEST_ASSERT_EQUAL_INT(713, tenths(n_custom(100, 2, 4)));  /* "48_2" with RTN 2 */
    TEST_ASSERT_EQUAL_INT(1188, tenths(n_bis("48_2_1", 4)));  /* does not fit */
    TEST_ASSERT_EQUAL_INT(850, tenths(n_bis("16_2_1", 8)));   /* 4 stereo 16 kHz */
    TEST_ASSERT_EQUAL_INT(1042, tenths(n_bis("24_2_1", 8)));  /* 4 stereo 24 kHz */
    TEST_ASSERT_EQUAL_INT(434, tenths(n_bis("24_2_2", 2)));   /* 2 per S31, RTN 4 */
    TEST_ASSERT_EQUAL_INT(594, tenths(n_bis("48_2_1", 2)));   /* 2 mono 48 kHz per S31 */
}

static void test_airtime_phy_and_encryption(void)
{
    TEST_ASSERT_EQUAL_UINT32((60 + 11) * 4 + 150, am_bis_subevent_us(60, AM_PHY_2M, false));
    TEST_ASSERT_EQUAL_UINT32((64 + 11) * 4 + 150, am_bis_subevent_us(60, AM_PHY_2M, true));
    TEST_ASSERT_EQUAL_UINT32((60 + 10) * 8 + 150, am_bis_subevent_us(60, AM_PHY_1M, false));
    TEST_ASSERT_EQUAL_UINT32(0, am_airtime_total_us(NULL, 3, AM_PHY_2M, false));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, am_airtime_percent(NULL, 0, 0, AM_PHY_2M, false));
}

/* ---------------- LTV: codec config and metadata ---------------- */

static void test_codec_cfg_bytes_for_24_2_1(void)
{
    static const uint8_t expect[] = {0x02, 0x01, 0x05, 0x02, 0x02, 0x01, 0x03, 0x04, 0x3C, 0x00};
    am_codec_cfg_t cfg, back;
    uint8_t buf[32];
    am_codec_cfg_from_preset(am_preset_find("24_2_1"), &cfg);
    int n = am_codec_cfg_build(&cfg, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(sizeof expect, n);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, sizeof expect);
    TEST_ASSERT_EQUAL_INT(0, am_codec_cfg_parse(buf, (size_t)n, &back));
    TEST_ASSERT_EQUAL_UINT32(24000, back.sampling_hz);
    TEST_ASSERT_EQUAL_UINT16(10000, back.frame_duration_us);
    TEST_ASSERT_EQUAL_UINT16(60, back.octets_per_frame);
    TEST_ASSERT_FALSE(back.has_channel_allocation);
}

static void test_codec_cfg_optional_fields_and_errors(void)
{
    am_codec_cfg_t cfg = {.sampling_hz = 48000, .frame_duration_us = 7500, .has_channel_allocation = true,
                          .channel_allocation = AM_LOCATION_FRONT_LEFT | AM_LOCATION_FRONT_RIGHT,
                          .octets_per_frame = 117, .frame_blocks_per_sdu = 1};
    am_codec_cfg_t back;
    uint8_t buf[32];
    int n = am_codec_cfg_build(&cfg, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(3 + 3 + 6 + 4 + 3, n);
    TEST_ASSERT_EQUAL_INT(0, am_codec_cfg_parse(buf, (size_t)n, &back));
    TEST_ASSERT_EQUAL_UINT32(48000, back.sampling_hz);
    TEST_ASSERT_EQUAL_UINT16(7500, back.frame_duration_us);
    TEST_ASSERT_TRUE(back.has_channel_allocation);
    TEST_ASSERT_EQUAL_HEX32(3, back.channel_allocation);
    TEST_ASSERT_EQUAL_UINT8(1, back.frame_blocks_per_sdu);

    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_codec_cfg_build(&cfg, buf, 10));
    cfg.sampling_hz = 12345;
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_codec_cfg_build(&cfg, buf, sizeof buf));
    cfg.sampling_hz = 48000;
    cfg.frame_duration_us = 5000;
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_codec_cfg_build(&cfg, buf, sizeof buf));

    static const uint8_t bad_len[] = {0x03, 0x01, 0x05, 0x00}; /* freq with 2-byte value */
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_codec_cfg_parse(bad_len, sizeof bad_len, &back));
    static const uint8_t truncated[] = {0x02, 0x01, 0x05, 0x03, 0x04, 0x3C};
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_codec_cfg_parse(truncated, sizeof truncated, &back));

    TEST_ASSERT_EQUAL_INT(8, am_sampling_freq_code(48000));
    TEST_ASSERT_EQUAL_INT(5, am_sampling_freq_code(24000));
    TEST_ASSERT_EQUAL_INT(-1, am_sampling_freq_code(0));
    TEST_ASSERT_EQUAL_UINT32(44100, am_sampling_freq_hz(0x07));
    TEST_ASSERT_EQUAL_UINT32(0, am_sampling_freq_hz(0x0E));
}

static void test_metadata_build_parse_greek(void)
{
    am_metadata_t m;
    am_metadata_view_t v;
    uint8_t buf[64];
    const char *pi = "Ελληνικά"; /* 8 chars, 16 bytes UTF-8 */
    am_metadata_init(&m);
    m.program_info = pi;
    m.language = "ell";
    int n = am_metadata_build(&m, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(4 + 2 + 16 + 5, n);
    /* Streaming_Audio_Contexts = Media */
    static const uint8_t ctx[] = {0x03, 0x02, 0x04, 0x00};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(ctx, buf, 4);
    TEST_ASSERT_EQUAL_UINT8(17, buf[4]);
    TEST_ASSERT_EQUAL_UINT8(AM_MD_PROGRAM_INFO, buf[5]);
    static const uint8_t lang[] = {0x04, 0x04, 'e', 'l', 'l'};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(lang, &buf[22], 5);
    /* The immediate-rendering flag is never set unless asked for (study p.13). */
    TEST_ASSERT_FALSE(am_ltv_find(buf, (size_t)n, AM_MD_IMMEDIATE_RENDERING, NULL));

    TEST_ASSERT_EQUAL_INT(0, am_metadata_parse(buf, (size_t)n, &v));
    TEST_ASSERT_TRUE(v.has_streaming_contexts);
    TEST_ASSERT_EQUAL_HEX16(AM_CONTEXT_MEDIA, v.streaming_contexts);
    TEST_ASSERT_EQUAL_UINT8(16, v.program_info_len);
    TEST_ASSERT_EQUAL_MEMORY(pi, v.program_info, 16);
    TEST_ASSERT_TRUE(v.has_language);
    TEST_ASSERT_EQUAL_STRING("ell", v.language);
    TEST_ASSERT_EQUAL_INT16(-1, v.parental_rating);
    TEST_ASSERT_FALSE(v.immediate_rendering);
}

static void test_metadata_options_and_validation(void)
{
    am_metadata_t m;
    am_metadata_view_t v;
    uint8_t buf[64];
    am_metadata_init(&m);
    m.immediate_rendering = true;
    m.parental_rating = 0x06;
    int n = am_metadata_build(&m, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(4 + 3 + 2, n);
    TEST_ASSERT_EQUAL_INT(0, am_metadata_parse(buf, (size_t)n, &v));
    TEST_ASSERT_TRUE(v.immediate_rendering);
    TEST_ASSERT_EQUAL_INT16(6, v.parental_rating);
    TEST_ASSERT_FALSE(v.has_language);

    am_metadata_init(&m);
    m.language = "EL";
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_metadata_build(&m, buf, sizeof buf));
    m.language = "Ell";
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_metadata_build(&m, buf, sizeof buf));
    m.language = NULL;
    m.program_info = "\xC3\x28"; /* invalid UTF-8 */
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_metadata_build(&m, buf, sizeof buf));
    m.program_info = NULL;
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_metadata_build(&m, buf, 3));
    TEST_ASSERT_TRUE(am_language_valid("eng"));
    TEST_ASSERT_FALSE(am_language_valid("engl"));
    TEST_ASSERT_FALSE(am_language_valid(NULL));
}

static void test_ltv_iterator(void)
{
    static const uint8_t data[] = {0x02, 0x01, 0xAA, 0x00, 0x01, 0x09, 0x03, 0x05, 0x01, 0x02};
    am_ltv_iter_t it;
    am_ltv_t ltv;
    am_ltv_iter_init(&it, data, sizeof data);
    TEST_ASSERT_EQUAL_INT(1, am_ltv_iter_next(&it, &ltv));
    TEST_ASSERT_EQUAL_UINT8(0x01, ltv.type);
    TEST_ASSERT_EQUAL_UINT8(1, ltv.len);
    TEST_ASSERT_EQUAL_INT(1, am_ltv_iter_next(&it, &ltv)); /* zero-length entry skipped */
    TEST_ASSERT_EQUAL_UINT8(0x09, ltv.type);
    TEST_ASSERT_EQUAL_UINT8(0, ltv.len);
    TEST_ASSERT_EQUAL_INT(1, am_ltv_iter_next(&it, &ltv));
    TEST_ASSERT_EQUAL_UINT8(0x05, ltv.type);
    TEST_ASSERT_EQUAL_INT(0, am_ltv_iter_next(&it, &ltv));
    TEST_ASSERT_TRUE(am_ltv_validate(data, sizeof data));
    TEST_ASSERT_FALSE(am_ltv_validate(data, sizeof data - 1));
    TEST_ASSERT_TRUE(am_ltv_validate(NULL, 0));
}

/* ---------------- BASE ---------------- */

static void test_base_exact_bytes_single_subgroup(void)
{
    static const uint8_t expect[] = {
        0x51, 0x18,                   /* UUID 0x1851 */
        0x40, 0x9C, 0x00,             /* presentation delay 40000 us */
        0x01,                         /* 1 subgroup */
        0x01,                         /* 1 BIS */
        0x06, 0x00, 0x00, 0x00, 0x00, /* LC3 */
        0x0A, 0x02, 0x01, 0x05, 0x02, 0x02, 0x01, 0x03, 0x04, 0x3C, 0x00,
        0x09, 0x03, 0x02, 0x04, 0x00, 0x04, 0x04, 'e', 'n', 'g',
        0x01, 0x00, /* BIS 1, no level-3 config */
    };
    uint8_t cc[16], md[16], out[64];
    am_codec_cfg_t cfg;
    am_metadata_t m;
    am_codec_cfg_from_preset(am_preset_find("24_2_1"), &cfg);
    am_metadata_init(&m);
    m.language = "eng";

    am_base_t base = {.presentation_delay_us = 40000, .num_subgroups = 1};
    am_base_set_lc3(&base.subgroups[0]);
    base.subgroups[0].codec_cfg = cc;
    base.subgroups[0].codec_cfg_len = (uint8_t)am_codec_cfg_build(&cfg, cc, sizeof cc);
    base.subgroups[0].metadata = md;
    base.subgroups[0].metadata_len = (uint8_t)am_metadata_build(&m, md, sizeof md);
    base.subgroups[0].num_bis = 1;
    base.subgroups[0].bis[0].bis_index = 1;

    int n = am_base_build(&base, true, out, sizeof out);
    TEST_ASSERT_EQUAL_INT(sizeof expect, n);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, out, sizeof expect);
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_base_build(&base, true, out, sizeof expect - 1));
    TEST_ASSERT_EQUAL_INT((int)sizeof expect - 2, am_base_build(&base, false, out, sizeof out));
}

/* Variant A of the study: one BIG, four subgroups with one mono BIS each. */
static void test_base_variant_a_roundtrip(void)
{
    static const char *langs[4] = {"eng", "ell", "ell", "ell"};
    static const char *infos[4] = {"International", "Ελληνικά", "Ακουστική περιγραφή", "Παιδική εκδοχή"};
    uint8_t cc[16], md[4][64], out[255];
    am_codec_cfg_t cfg;
    am_base_t base = {.presentation_delay_us = 40000, .num_subgroups = 4}, back;
    am_codec_cfg_from_preset(am_preset_find("24_2_1"), &cfg);
    int cc_len = am_codec_cfg_build(&cfg, cc, sizeof cc);
    for (int s = 0; s < 4; s++) {
        am_metadata_t m;
        am_metadata_init(&m);
        m.language = langs[s];
        m.program_info = infos[s];
        am_base_subgroup_t *sg = &base.subgroups[s];
        am_base_set_lc3(sg);
        sg->codec_cfg = cc;
        sg->codec_cfg_len = (uint8_t)cc_len;
        sg->metadata = md[s];
        sg->metadata_len = (uint8_t)am_metadata_build(&m, md[s], sizeof md[s]);
        sg->num_bis = 1;
        sg->bis[0].bis_index = (uint8_t)(s + 1);
    }
    int n = am_base_build(&base, true, out, sizeof out);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_INT(0, am_base_parse(out, (size_t)n, true, &back));
    TEST_ASSERT_EQUAL_UINT32(40000, back.presentation_delay_us);
    TEST_ASSERT_EQUAL_UINT8(4, back.num_subgroups);
    TEST_ASSERT_EQUAL_UINT(4, am_base_bis_count(&back));
    for (int s = 0; s < 4; s++) {
        am_metadata_view_t v;
        am_codec_cfg_t c;
        TEST_ASSERT_EQUAL_UINT8(AM_CODEC_ID_LC3, back.subgroups[s].codec_id[0]);
        TEST_ASSERT_EQUAL_INT(0, am_codec_cfg_parse(back.subgroups[s].codec_cfg, back.subgroups[s].codec_cfg_len, &c));
        TEST_ASSERT_EQUAL_UINT16(60, c.octets_per_frame);
        TEST_ASSERT_EQUAL_INT(0, am_metadata_parse(back.subgroups[s].metadata, back.subgroups[s].metadata_len, &v));
        TEST_ASSERT_EQUAL_STRING(langs[s], v.language);
        TEST_ASSERT_EQUAL_UINT8(strlen(infos[s]), v.program_info_len);
        TEST_ASSERT_EQUAL_MEMORY(infos[s], v.program_info, v.program_info_len);
        TEST_ASSERT_EQUAL_UINT8(s + 1, back.subgroups[s].bis[0].bis_index);
    }
}

static void test_base_parse_rejects_bad_input(void)
{
    uint8_t good[] = {0x40, 0x9C, 0x00, 0x01, 0x01, 0x06, 0, 0, 0, 0, 0x00, 0x00, 0x05, 0x00};
    am_base_t b;
    TEST_ASSERT_EQUAL_INT(0, am_base_parse(good, sizeof good, false, &b));
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(good, sizeof good - 1, false, &b));
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(good, sizeof good, true, &b)); /* no UUID */
    uint8_t trailing[sizeof good + 1];
    memcpy(trailing, good, sizeof good);
    trailing[sizeof good] = 0xEE;
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(trailing, sizeof trailing, false, &b));
    good[12] = 0;  /* BIS index 0 is invalid */
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(good, sizeof good, false, &b));
    good[12] = 32; /* > 31 */
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(good, sizeof good, false, &b));

    uint8_t dup[] = {0x40, 0x9C, 0x00, 0x01, 0x02, 0x06, 0, 0, 0, 0, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00};
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(dup, sizeof dup, false, &b));
    uint8_t bad_meta[] = {0x40, 0x9C, 0x00, 0x01, 0x01, 0x06, 0, 0, 0, 0, 0x00, 0x02, 0x05, 0x02, 0x01, 0x00};
    TEST_ASSERT_EQUAL_INT(AM_ERR_MALFORMED, am_base_parse(bad_meta, sizeof bad_meta, false, &b));
}

/* ---------------- advertising ---------------- */

static void test_service_data_bytes(void)
{
    uint8_t buf[32];
    static const uint8_t baa[] = {0x52, 0x18, 0xE9, 0x51, 0xDE};
    TEST_ASSERT_EQUAL_INT(5, am_svcdata_broadcast_audio(0xDE51E9, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(baa, buf, 5);
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_svcdata_broadcast_audio(0x1000000, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_svcdata_broadcast_audio(1, buf, 4));

    static const uint8_t md[] = {0x05, 0x03, 'E', 'L', ' ', 'X'};
    static const uint8_t pba[] = {0x56, 0x18, 0x02, 0x06, 0x05, 0x03, 'E', 'L', ' ', 'X'};
    TEST_ASSERT_EQUAL_HEX8(0x02, am_pba_features(false, true, false));
    TEST_ASSERT_EQUAL_HEX8(0x07, am_pba_features(true, true, true));
    TEST_ASSERT_EQUAL_INT(sizeof pba, am_svcdata_pba(0x02, md, sizeof md, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pba, buf, sizeof pba);
    TEST_ASSERT_EQUAL_INT(4, am_svcdata_pba(0x02, NULL, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_svcdata_pba(0x08, NULL, 0, buf, sizeof buf));
}

static void test_auracast_adv_payload(void)
{
    uint8_t md[32], out[128];
    am_metadata_t m;
    am_metadata_init(&m);
    m.streaming_contexts = 0;
    m.program_info = "Greek";
    int md_len = am_metadata_build(&m, md, sizeof md);
    am_auracast_adv_t a = {.broadcast_id = 0x123456, .broadcast_name = "Cinema EL", .sq = true,
                           .pba_metadata = md, .pba_metadata_len = (uint8_t)md_len};
    static const uint8_t expect[] = {
        0x06, 0x16, 0x52, 0x18, 0x56, 0x34, 0x12,                               /* BAA */
        0x0C, 0x16, 0x56, 0x18, 0x02, 0x07, 0x06, 0x03, 'G', 'r', 'e', 'e', 'k', /* PBA, SQ */
        0x0A, 0x30, 'C', 'i', 'n', 'e', 'm', 'a', ' ', 'E', 'L',                 /* Broadcast_Name */
    };
    int n = am_auracast_adv_build(&a, out, sizeof out);
    TEST_ASSERT_EQUAL_INT(sizeof expect, n);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, out, sizeof expect);
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_auracast_adv_build(&a, out, sizeof expect - 1));
    a.broadcast_name = "EL";
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_auracast_adv_build(&a, out, sizeof out));
}

static void test_broadcast_name_rules(void)
{
    TEST_ASSERT_TRUE(am_broadcast_name_valid("Cinema INT"));
    TEST_ASSERT_TRUE(am_broadcast_name_valid("Χώρος"));           /* 5 chars, 10 bytes */
    TEST_ASSERT_TRUE(am_broadcast_name_valid("ABCD"));
    TEST_ASSERT_FALSE(am_broadcast_name_valid("ABC"));
    TEST_ASSERT_TRUE(am_broadcast_name_valid("12345678901234567890123456789012"));
    TEST_ASSERT_FALSE(am_broadcast_name_valid("123456789012345678901234567890123"));
    /* 32 Greek characters = 64 bytes is still valid (the limit is in characters). */
    TEST_ASSERT_TRUE(am_broadcast_name_valid("ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩΑΒΓΔΕΖΗΘ"));
    TEST_ASSERT_FALSE(am_broadcast_name_valid("Tab\there"));
    TEST_ASSERT_FALSE(am_broadcast_name_valid("Bad \xC0\xAF name")); /* overlong */
    TEST_ASSERT_FALSE(am_broadcast_name_valid("Sur \xED\xA0\x80 x"));  /* surrogate */
    TEST_ASSERT_FALSE(am_broadcast_name_valid(NULL));
    TEST_ASSERT_EQUAL_INT(5, am_utf8_codepoints((const uint8_t *)"Χώρος", strlen("Χώρος")));
    TEST_ASSERT_EQUAL_INT(1, am_utf8_codepoints((const uint8_t *)"\xF0\x9F\x8E\xAC", 4)); /* U+1F3AC */
    TEST_ASSERT_EQUAL_INT(-1, am_utf8_codepoints((const uint8_t *)"\xE2\x80", 2));
}

static void test_broadcast_id_stable_and_valid(void)
{
    const uint8_t a[6] = {0x7C, 0xDF, 0xA1, 0x00, 0x11, 0x22};
    const uint8_t b[6] = {0x7C, 0xDF, 0xA1, 0x00, 0x11, 0x23};
    uint32_t id0 = am_broadcast_id_derive(a, 0);
    TEST_ASSERT_EQUAL_HEX32(id0, am_broadcast_id_derive(a, 0));
    TEST_ASSERT_NOT_EQUAL(id0, am_broadcast_id_derive(a, 1));
    TEST_ASSERT_NOT_EQUAL(id0, am_broadcast_id_derive(b, 0));
    uint8_t addr[6] = {0};
    for (uint32_t i = 0; i < 200000u; i++) {
        addr[0] = (uint8_t)i;
        addr[1] = (uint8_t)(i >> 8);
        addr[2] = (uint8_t)(i >> 16);
        uint32_t id = am_broadcast_id_derive(addr, (uint8_t)(i & 1));
        TEST_ASSERT_TRUE(id > 0 && id < 0xFFFFFF);
    }
}

/* ---------------- Broadcast Audio URI ---------------- */

static void test_base64_rfc4648_vectors(void)
{
    static const char *in[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    static const char *out[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    char buf[16];
    for (size_t i = 0; i < 7; i++) {
        TEST_ASSERT_EQUAL_INT(strlen(out[i]), am_base64_encode((const uint8_t *)in[i], strlen(in[i]), buf, sizeof buf));
        TEST_ASSERT_EQUAL_STRING(out[i], buf);
    }
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_base64_encode((const uint8_t *)"foo", 3, buf, 4));
}

/* BAU v1.0 example "sports bar" — must match byte for byte. */
static void test_uri_spec_example_hockey(void)
{
    static const uint8_t addr[6] = {0xAA, 0xBB, 0xCC, 0x00, 0x11, 0x22};
    static const am_uri_subgroup_t sg = {.bis_sync = 1};
    char buf[160];
    am_uri_t u;
    am_uri_init(&u, "Hockey");
    u.sq = 1;
    u.addr = addr;
    u.addr_type = 0;
    u.adv_sid = 1;
    u.has_broadcast_id = true;
    u.broadcast_id = 0xDE51E9;
    u.pa_interval = 0xFFFF;
    u.emit_num_subgroups = true;
    u.num_subgroups = 1;
    u.subgroups = &sg;
    const char *expect = "BLUETOOTH:UUID:184F;BN:SG9ja2V5;SQ:1;AT:0;AD:AABBCC001122;AS:1;BI:DE51E9;PI:FFFF;NS:1;BS:1;;";
    TEST_ASSERT_EQUAL_INT(strlen(expect), am_uri_build(&u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING(expect, buf);
    TEST_ASSERT_EQUAL_INT(AM_ERR_NOSPACE, am_uri_build(&u, buf, strlen(expect)));
}

/* BAU v1.0 example "multi-lingual TV" (encrypted, subgroup metadata deu + parental rating). */
static void test_uri_spec_example_tv(void)
{
    static const uint8_t addr[6] = {0xAA, 0xBB, 0xCC, 0x01, 0x23, 0x45};
    static const uint8_t md[] = {0x04, 0x04, 'd', 'e', 'u', 0x02, 0x06, 0x01};
    static const am_uri_subgroup_t sg = {.metadata = md, .metadata_len = sizeof md};
    char buf[160];
    am_uri_t u;
    am_uri_init(&u, "Robin\xE2\x80\x99s TV");
    u.addr = addr;
    u.addr_type = 0;
    u.broadcast_code = (const uint8_t *)"FilmFlicsA1";
    u.broadcast_code_len = 11;
    u.num_subgroups = 1;
    u.subgroups = &sg;
    TEST_ASSERT_GREATER_THAN_INT(0, am_uri_build(&u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING(
        "BLUETOOTH:UUID:184F;BN:Um9iaW7igJlzIFRW;AT:0;AD:AABBCC012345;BC:RmlsbUZsaWNzQTE=;SM:BARkZXUCBgE=;;", buf);
}

static void test_uri_minimal_and_invalid(void)
{
    char buf[96];
    am_uri_t u;
    am_uri_init(&u, "Cinema EL");
    TEST_ASSERT_GREATER_THAN_INT(0, am_uri_build(&u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("BLUETOOTH:UUID:184F;BN:Q2luZW1hIEVM;;", buf);
    am_uri_init(&u, "EL");
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_uri_build(&u, buf, sizeof buf));
    am_uri_init(&u, "Cinema EL");
    u.adv_sid = 16;
    TEST_ASSERT_EQUAL_INT(AM_ERR_INVALID, am_uri_build(&u, buf, sizeof buf));
}

void run_auracast_meta_tests(void)
{
    RUN_TEST(test_preset_lookup_and_fields);
    RUN_TEST(test_preset_pbp_quality);
    RUN_TEST(test_airtime_reproduces_study_tables);
    RUN_TEST(test_airtime_phy_and_encryption);
    RUN_TEST(test_codec_cfg_bytes_for_24_2_1);
    RUN_TEST(test_codec_cfg_optional_fields_and_errors);
    RUN_TEST(test_metadata_build_parse_greek);
    RUN_TEST(test_metadata_options_and_validation);
    RUN_TEST(test_ltv_iterator);
    RUN_TEST(test_base_exact_bytes_single_subgroup);
    RUN_TEST(test_base_variant_a_roundtrip);
    RUN_TEST(test_base_parse_rejects_bad_input);
    RUN_TEST(test_service_data_bytes);
    RUN_TEST(test_auracast_adv_payload);
    RUN_TEST(test_broadcast_name_rules);
    RUN_TEST(test_broadcast_id_stable_and_valid);
    RUN_TEST(test_base64_rfc4648_vectors);
    RUN_TEST(test_uri_spec_example_hockey);
    RUN_TEST(test_uri_spec_example_tv);
    RUN_TEST(test_uri_minimal_and_invalid);
}
