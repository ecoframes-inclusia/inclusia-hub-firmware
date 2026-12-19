/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * bcast_layout: slot-to-BIG plan, preset choice, extended-advertising data and BASE budget.
 * Pure C on purpose (see bcast_layout.h): the host tests check exactly the bytes bcast.c sends.
 */
#include "bcast_layout.h"

#include <stdio.h>
#include <string.h>

#include "am_adv.h"
#include "am_airtime.h"
#include "am_base.h"
#include "am_ltv.h"

unsigned bcast_lay_plan(unsigned slot_count, unsigned per_big, bcast_lay_big_t out[BCAST_LAY_MAX_BIGS])
{
    if (slot_count == 0 || per_big == 0 || slot_count > BCAST_LAY_MAX_BIS || out == NULL) {
        return 0;
    }
    unsigned n_bigs = (slot_count + per_big - 1) / per_big;
    if (n_bigs > BCAST_LAY_MAX_BIGS) {
        return 0;
    }
    for (unsigned b = 0; b < n_bigs; b++) {
        unsigned first = b * per_big;
        unsigned n = slot_count - first < per_big ? slot_count - first : per_big;
        out[b] = (bcast_lay_big_t){.first_slot = (uint8_t)first, .n_slots = (uint8_t)n};
    }
    return n_bigs;
}

static bool family_offered(const char *family)
{
    static const char *const k_families[] = {"24_2", "48_1", "48_2", "48_3", "48_4", "48_5", "48_6"};
    for (size_t i = 0; i < sizeof k_families / sizeof k_families[0]; i++) {
        if (strcmp(family, k_families[i]) == 0) {
            return true;
        }
    }
    return false;
}

const am_preset_t *bcast_lay_preset(const char *name, bool high_reliability)
{
    char family[8];
    char full[12];

    if (name == NULL || name[0] == '\0') {
        name = "24_2";
    }
    size_t n = strlen(name);
    if (n == 4) {
        memcpy(family, name, 5);
        snprintf(full, sizeof full, "%s_%c", family, high_reliability ? '2' : '1');
    } else if (n == 6 && name[4] == '_' && (name[5] == '1' || name[5] == '2')) {
        memcpy(family, name, 4);
        family[4] = '\0';
        memcpy(full, name, 7);
    } else {
        return NULL;
    }
    if (!family_offered(family)) {
        return NULL;
    }
    return am_preset_find(full);
}

int bcast_lay_ext_adv(uint8_t *out, size_t cap, uint32_t broadcast_id, const char *name, bool encrypted,
                      const char *program_info, const am_preset_t *preset)
{
    uint8_t meta[2 + 255];
    size_t meta_len = 0;
    size_t pi_len = program_info ? strlen(program_info) : 0;

    if (preset == NULL) {
        return AM_ERR_INVALID;
    }
    if (pi_len > 0) {
        if (pi_len > 253) {
            return AM_ERR_INVALID;
        }
        int rc = am_ltv_append(meta, sizeof meta, &meta_len, AM_MD_PROGRAM_INFO, program_info, (uint8_t)pi_len);
        if (rc != 0) {
            return rc;
        }
    }
    am_pbp_quality_t q = am_preset_pbp_quality(preset);
    const am_auracast_adv_t a = {
        .broadcast_id = broadcast_id,
        .broadcast_name = name,
        .encrypted = encrypted,
        .sq = q == AM_PBP_QUALITY_SQ,
        .hq = q == AM_PBP_QUALITY_HQ,
        .pba_metadata = meta_len ? meta : NULL,
        .pba_metadata_len = (uint8_t)meta_len,
    };
    return am_auracast_adv_build(&a, out, cap);
}

size_t bcast_lay_base_len(unsigned n_subgroups, const uint8_t *pi_len)
{
    return bcast_lay_base_len_bis(n_subgroups, pi_len, 1);
}

size_t bcast_lay_base_len_bis(unsigned n_subgroups, const uint8_t *pi_len, unsigned bis_per_subgroup)
{
    /* One BIS: index + CC_Len 0. A stereo pair: each BIS also carries its allocation LTV (6). */
    size_t per_bis = bis_per_subgroup > 1 ? 2 + BCAST_LAY_BIS_ALLOC_LEN : 2;
    /* UUID (2) + Presentation_Delay (3) + Num_Subgroups (1) */
    size_t len = 2 + 3 + 1;
    for (unsigned i = 0; i < n_subgroups; i++) {
        /* Num_BIS + Codec_ID + CC_Len + CC + Metadata_Len + metadata + the BIS */
        len += 1 + 5 + 1 + BCAST_LAY_LC3_CC_LEN + 1 + BCAST_LAY_META_FIXED_LEN + bis_per_subgroup * per_bis;
        if (pi_len && pi_len[i]) {
            len += BCAST_LAY_PI_HDR_LEN + pi_len[i];
        }
    }
    return len;
}

size_t bcast_lay_utf8_cut(const char *s, size_t max)
{
    size_t n = s ? strlen(s) : 0;
    if (n <= max) {
        return n;
    }
    n = max;
    /* s[n] is the first octet left out: a continuation octet means a character would be split. */
    while (n > 0 && ((uint8_t)s[n] & 0xC0u) == 0x80u) {
        n--;
    }
    return n;
}

bool bcast_lay_base_fit(unsigned n_subgroups, const char *const program_info[], uint8_t out_len[])
{
    return bcast_lay_base_fit_bis(n_subgroups, program_info, out_len, 1, BCAST_LAY_BASE_MAX);
}

bool bcast_lay_base_fit_bis(unsigned n_subgroups, const char *const program_info[], uint8_t out_len[],
                            unsigned bis_per_subgroup, size_t max_len)
{
    if (n_subgroups == 0 || bis_per_subgroup == 0 || n_subgroups * bis_per_subgroup > BCAST_LAY_MAX_BIS) {
        return false;
    }
    size_t longest = 0;
    for (unsigned i = 0; i < n_subgroups; i++) {
        size_t n = program_info && program_info[i] ? strlen(program_info[i]) : 0;
        longest = n > longest ? n : longest;
    }
    if (longest > 255) {
        longest = 255;
    }
    /* Largest common cap that fits; cap 0 = no Program_Info at all. */
    for (size_t cap = longest + 1; cap-- > 0;) {
        for (unsigned i = 0; i < n_subgroups; i++) {
            const char *pi = program_info ? program_info[i] : NULL;
            size_t whole = pi ? strlen(pi) : 0;
            size_t n = bcast_lay_utf8_cut(pi, cap);
            /* A stub of a cut text says nothing: leave it out. */
            out_len[i] = (uint8_t)(n < whole && n < BCAST_LAY_PI_MIN ? 0 : n);
        }
        if (bcast_lay_base_len_bis(n_subgroups, out_len, bis_per_subgroup) <= max_len) {
            return true;
        }
    }
    return false;
}

unsigned bcast_lay_airtime_permille(const am_preset_t *p, unsigned rtn, unsigned n_bis, bool encrypted)
{
    am_bis_load_t bis[BCAST_LAY_MAX_BIS];
    if (p == NULL || n_bis == 0 || n_bis > BCAST_LAY_MAX_BIS || p->sdu_interval_us == 0) {
        return 0;
    }
    for (unsigned i = 0; i < n_bis; i++) {
        bis[i] = (am_bis_load_t){.octets = p->octets_per_frame, .rtn = (uint8_t)rtn};
    }
    uint32_t us = am_airtime_total_us(bis, n_bis, AM_PHY_2M, encrypted);
    return (unsigned)((uint64_t)us * 1000u / p->sdu_interval_us);
}

void bcast_lay_static_addr(const uint8_t public_lsb[6], uint8_t set, uint8_t out_lsb[6])
{
    /* FNV-1a over a tag, the public address and the set number: stable, different per set. */
    static const uint8_t tag[4] = {'A', 'C', 'S', 'A'};
    uint32_t h1 = 2166136261u;
    uint32_t h2 = 2166136261u ^ 0x5bd1e995u;
    for (size_t i = 0; i < sizeof tag; i++) {
        h1 = (h1 ^ tag[i]) * 16777619u;
    }
    for (size_t i = 0; i < 6; i++) {
        h1 = (h1 ^ public_lsb[i]) * 16777619u;
        h2 = (h2 ^ public_lsb[5 - i]) * 16777619u;
    }
    h1 = (h1 ^ set) * 16777619u;
    h2 = (h2 ^ set) * 16777619u;
    for (int i = 0; i < 4; i++) {
        out_lsb[i] = (uint8_t)(h1 >> (8 * i));
    }
    out_lsb[4] = (uint8_t)h2;
    out_lsb[5] = (uint8_t)((h2 >> 8) | 0xC0u); /* static random: the two most significant bits 11 */
    /* The 46 random bits may be neither all 0 nor all 1. */
    bool all0 = (out_lsb[5] & 0x3Fu) == 0, all1 = (out_lsb[5] & 0x3Fu) == 0x3Fu;
    for (int i = 0; i < 5; i++) {
        all0 = all0 && out_lsb[i] == 0x00;
        all1 = all1 && out_lsb[i] == 0xFF;
    }
    if (all0 || all1) {
        out_lsb[0] ^= 0x01;
    }
}

/* English name of an ISO 639-3 language (the code itself when it is not in the table). */
static const char *lang_english_name(const char *lang)
{
    static const struct {
        const char *lang;
        const char *name;
    } k_names[] = {
        {"eng", "English"}, {"ell", "Greek"},   {"deu", "German"},    {"fra", "French"}, {"spa", "Spanish"},
        {"ita", "Italian"}, {"por", "Portuguese"}, {"bul", "Bulgarian"}, {"tur", "Turkish"}, {"rus", "Russian"},
    };
    const char *name = lang ? lang : "";
    for (size_t i = 0; i < sizeof k_names / sizeof k_names[0]; i++) {
        if (lang && strcmp(lang, k_names[i].lang) == 0) {
            name = k_names[i].name;
        }
    }
    return name;
}

size_t bcast_lay_ascii_program_info(const char *lang, const char *program_info, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    const char *pi = program_info ? program_info : "";
    size_t ascii = 0;
    while (pi[ascii] != '\0' && (uint8_t)pi[ascii] < 0x80u) {
        ascii++;
    }
    if (pi[ascii] == '\0') { /* already ASCII: unchanged */
        snprintf(out, cap, "%s", pi);
        return strlen(out);
    }
    const char *name = lang_english_name(lang);
    /* Keep an ASCII lead-in up to its last space, such as "2 " (the receiver-test number), then
     * the language's name: "4 Français" -> "4 French". */
    size_t lead = ascii;
    while (lead > 0 && pi[lead - 1] != ' ') {
        lead--;
    }
    snprintf(out, cap, "%.*s%s", (int)lead, pi, name);
    return strlen(out);
}

size_t bcast_lay_ltv_remove(uint8_t *data, size_t len, uint8_t type)
{
    size_t pos = 0;
    while (data != NULL && pos < len) {
        size_t l = data[pos];
        if (l == 0 || pos + 1 + l > len) {
            return len; /* malformed: leave it alone */
        }
        if (data[pos + 1] == type) {
            memmove(data + pos, data + pos + 1 + l, len - pos - 1 - l);
            len -= 1 + l;
            continue;
        }
        pos += 1 + l;
    }
    return len;
}

unsigned bcast_lay_wifi_chan_map(unsigned wifi_channel, uint8_t map[5])
{
    /* LE data channels 0..36: 2404 + 2k MHz (k 0..10), 2428 + 2(k - 11) MHz (k 11..36). */
    memset(map, 0, 5);
    unsigned used = 0;
    int fc = (wifi_channel >= 1 && wifi_channel <= 13) ? 2407 + 5 * (int)wifi_channel : 0;
    for (int k = 0; k < 37; k++) {
        int f = k <= 10 ? 2404 + 2 * k : 2428 + 2 * (k - 11);
        /* A 20 MHz Wi-Fi channel spans fc +- 10 MHz; an LE channel is 2 MHz wide. */
        bool bad = fc != 0 && f >= fc - 11 && f <= fc + 11;
        if (!bad) {
            map[k / 8] |= (uint8_t)(1u << (k % 8));
            used++;
        }
    }
    return used;
}

int bcast_lay_ext_adv_add_appearance(uint8_t *buf, size_t len, size_t cap, uint16_t appearance)
{
    const uint8_t v[2] = {(uint8_t)(appearance & 0xFFu), (uint8_t)(appearance >> 8)};
    int rc = am_ad_append(buf, cap, &len, BCAST_LAY_AD_TYPE_APPEARANCE, v, sizeof v);
    return rc == 0 ? (int)len : rc;
}

/* ------------------------------------------------------------------------- */
/* 2026-10-24: live relabel, allocation per broadcast, channel map           */
/* ------------------------------------------------------------------------- */

size_t bcast_lay_base_budget(bool single_pdu, bool encrypted)
{
    if (!single_pdu) {
        return BCAST_LAY_BASE_MAX;
    }
    return encrypted ? BCAST_LAY_BASE_SINGLE_PDU_ENC : BCAST_LAY_BASE_SINGLE_PDU;
}

size_t bcast_lay_alloc_apply(uint8_t *data, size_t len, size_t cap, bool present, uint32_t value)
{
    uint8_t tmp[255];
    if (data == NULL || len > sizeof tmp) {
        return len;
    }
    memcpy(tmp, data, len);
    size_t n = bcast_lay_ltv_remove(tmp, len, 0x03);
    if (present) {
        if (n + 6 > cap || n + 6 > sizeof tmp) {
            return len; /* no room for the new LTV: data unchanged */
        }
        const uint8_t ltv[6] = {0x05, 0x03, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
                                (uint8_t)(value >> 24)};
        memcpy(tmp + n, ltv, sizeof ltv);
        n += sizeof ltv;
    }
    memcpy(data, tmp, n);
    return n;
}

int bcast_lay_base_check(const uint8_t *base, size_t len, unsigned n_subgroups, const uint8_t *const meta[],
                         const size_t meta_len[])
{
    am_base_t b;
    if (base == NULL || am_base_parse(base, len, true, &b) != 0 || b.num_subgroups != n_subgroups) {
        return -1;
    }
    for (unsigned i = 0; i < n_subgroups; i++) {
        const am_base_subgroup_t *sg = &b.subgroups[i];
        if (sg->metadata_len != meta_len[i] || (meta_len[i] && memcmp(sg->metadata, meta[i], meta_len[i]) != 0)) {
            return (int)i + 1;
        }
    }
    return 0;
}

/* ---- ASCII-safe Program_Info --------------------------------------------- */

/* Next code point of s at *i; an invalid octet is skipped (returned as U+FFFD). */
static uint32_t utf8_next(const char *s, size_t *i)
{
    const uint8_t *p = (const uint8_t *)s + *i;
    uint32_t cp = 0xFFFDu;
    size_t n = 1;
    if (p[0] < 0x80u) {
        cp = p[0];
    } else if ((p[0] & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
        n = 2;
    } else if ((p[0] & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
        n = 3;
    } else if ((p[0] & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u &&
               (p[3] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) | ((uint32_t)(p[2] & 0x3Fu) << 6) |
             (p[3] & 0x3Fu);
        n = 4;
    }
    *i += n;
    return cp;
}

/* Greek letter -> its lowercase base letter (U+03B1..U+03C9); 0 when cp is not a Greek letter. */
static uint32_t greek_base(uint32_t cp, bool *upper, bool *dia)
{
    static const struct {
        uint16_t cp, base;
        uint8_t upper, dia;
    } k_marked[] = {
        {0x386, 0x3B1, 1, 0}, {0x388, 0x3B5, 1, 0}, {0x389, 0x3B7, 1, 0}, {0x38A, 0x3B9, 1, 0},
        {0x38C, 0x3BF, 1, 0}, {0x38E, 0x3C5, 1, 0}, {0x38F, 0x3C9, 1, 0}, {0x390, 0x3B9, 0, 1},
        {0x3AA, 0x3B9, 1, 1}, {0x3AB, 0x3C5, 1, 1}, {0x3AC, 0x3B1, 0, 0}, {0x3AD, 0x3B5, 0, 0},
        {0x3AE, 0x3B7, 0, 0}, {0x3AF, 0x3B9, 0, 0}, {0x3B0, 0x3C5, 0, 1}, {0x3CA, 0x3B9, 0, 1},
        {0x3CB, 0x3C5, 0, 1}, {0x3CC, 0x3BF, 0, 0}, {0x3CD, 0x3C5, 0, 0}, {0x3CE, 0x3C9, 0, 0},
    };
    *upper = false;
    *dia = false;
    for (size_t k = 0; k < sizeof k_marked / sizeof k_marked[0]; k++) {
        if (k_marked[k].cp == cp) {
            *upper = k_marked[k].upper;
            *dia = k_marked[k].dia;
            return k_marked[k].base;
        }
    }
    if (cp >= 0x391 && cp <= 0x3A9 && cp != 0x3A2) {
        *upper = true;
        return cp + 0x20;
    }
    return (cp >= 0x3B1 && cp <= 0x3C9) ? cp : 0;
}

/* Cyrillic letter -> index 0..31 of its lowercase base (а..я) or 32..35 (є і ї ґ); -1 otherwise. */
static int cyr_index(uint32_t cp, bool *upper)
{
    static const struct {
        uint16_t cp;
        uint8_t idx, upper;
    } k_more[] = {
        {0x401, 5, 1},  {0x451, 5, 0},  /* Ё ё -> e */
        {0x404, 32, 1}, {0x454, 32, 0}, /* Є є (Ukrainian) */
        {0x406, 33, 1}, {0x456, 33, 0}, /* І і */
        {0x407, 34, 1}, {0x457, 34, 0}, /* Ї ї */
        {0x490, 35, 1}, {0x491, 35, 0}, /* Ґ ґ */
    };
    *upper = false;
    if (cp >= 0x410 && cp <= 0x42F) {
        *upper = true;
        return (int)(cp - 0x410);
    }
    if (cp >= 0x430 && cp <= 0x44F) {
        return (int)(cp - 0x430);
    }
    for (size_t k = 0; k < sizeof k_more / sizeof k_more[0]; k++) {
        if (k_more[k].cp == cp) {
            *upper = k_more[k].upper;
            return k_more[k].idx;
        }
    }
    return -1;
}

/* Latin letter with marks (Latin-1 Supplement, Latin Extended-A, Romanian comma letters) without
 * them, in its own case; NULL for anything else. */
static const char *latin_plain(uint32_t cp, char one[2])
{
    static const char k_l1[] = "AAAAAA?CEEEEIIIIDNOOOOOxOUUUUY??aaaaaa?ceeeeiiiidnooooo/ouuuuy?y";
    static const char k_xa[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi??JjKkkLlLlLlLlLlNnNnNnnNnOoOoOo??"
                               "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    _Static_assert(sizeof k_l1 == 0x40 + 1 && sizeof k_xa == 0x80 + 1, "one letter per code point");
    switch (cp) {
        case 0xC6: return "AE";
        case 0xDE: return "Th";
        case 0xDF: return "ss";
        case 0xE6: return "ae";
        case 0xFE: return "th";
        case 0x132: return "IJ";
        case 0x133: return "ij";
        case 0x152: return "OE";
        case 0x153: return "oe";
        case 0x218: return "S";
        case 0x219: return "s";
        case 0x21A: return "T";
        case 0x21B: return "t";
        default: break;
    }
    if (cp >= 0xC0 && cp <= 0xFF) {
        one[0] = k_l1[cp - 0xC0];
    } else if (cp >= 0x100 && cp <= 0x17F) {
        one[0] = k_xa[cp - 0x100];
    } else {
        return NULL;
    }
    one[1] = '\0';
    return one;
}

/* Typographic punctuation and spaces as ASCII; NULL when cp is none of them. */
static const char *punct_plain(uint32_t cp)
{
    switch (cp) {
        case 0xA0: case 0x2002: case 0x2003: case 0x2009: case 0x202F:
            return " ";
        case 0xAB: case 0xBB: case 0x201C: case 0x201D: case 0x201E:
            return "\"";
        case 0x2018: case 0x2019: case 0x201A: case 0x201B:
            return "'";
        case 0x2010: case 0x2011: case 0x2013: case 0x2014: case 0x2212: case 0x2022:
            return "-";
        case 0x2026:
            return "...";
        case 0xB7: case 0x387:
            return ".";
        case 0x37E: /* Greek question mark */
            return ";";
        default:
            return NULL;
    }
}

/* Greek letter's Latin spelling (ELOT 743 basics: ου -> ou; αυ/ευ/ηυ -> av/ev/iv, or af/ef/if
 * before a voiceless consonant and at the end of a word). */
static const char *greek_latin(const uint32_t *cps, size_t n_cp, size_t k, bool *upper, bool *upper_word)
{
    static const char *const k_greek[25] = {"a", "v", "g", "d", "e", "z", "i", "th", "i", "k", "l", "m", "n",
                                            "x", "o", "p", "r", "s", "s", "t", "y", "f", "ch", "ps", "o"};
    static const uint16_t k_voiceless[] = {0x3B8, 0x3BA, 0x3BE, 0x3C0, 0x3C2, 0x3C3, 0x3C4, 0x3C6, 0x3C7, 0x3C8};
    bool dia = false, pu = false, pd = false, nu = false, nd = false;
    uint32_t base = greek_base(cps[k], upper, &dia);
    uint32_t prev = k > 0 ? greek_base(cps[k - 1], &pu, &pd) : 0;
    uint32_t next = k + 1 < n_cp ? greek_base(cps[k + 1], &nu, &nd) : 0;
    *upper_word = *upper && (pu || nu);
    if (base == 0x3C5 && !dia && prev == 0x3BF) {
        return "u";
    }
    if (base == 0x3C5 && !dia && (prev == 0x3B1 || prev == 0x3B5 || prev == 0x3B7)) {
        bool f = next == 0;
        for (size_t v = 0; v < sizeof k_voiceless / sizeof k_voiceless[0]; v++) {
            f = f || next == k_voiceless[v];
        }
        return f ? "f" : "v";
    }
    return k_greek[base - 0x3B1];
}

static const char *cyr_latin(const uint32_t *cps, size_t n_cp, size_t k, bool bul, bool *upper, bool *upper_word)
{
    static const char *const k_cyr[36] = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l",
                                          "m", "n", "o", "p", "r", "s", "t", "u", "f", "kh", "ts", "ch",
                                          "sh", "shch", "", "y", "", "e", "yu", "ya", "ye", "i", "yi", "g"};
    bool pu = false, nu = false;
    int ci = cyr_index(cps[k], upper);
    *upper_word = *upper && ((k > 0 && cyr_index(cps[k - 1], &pu) >= 0 && pu) ||
                             (k + 1 < n_cp && cyr_index(cps[k + 1], &nu) >= 0 && nu));
    if (bul && ci == 21) {
        return "h"; /* Bulgarian: х h, щ sht, ъ a */
    }
    if (bul && ci == 25) {
        return "sht";
    }
    if (bul && ci == 26) {
        return "a";
    }
    return k_cyr[ci];
}

#define PI_MAX_CP 128

size_t bcast_lay_pi_ascii_safe(const char *lang, const char *program_info, char *out, size_t cap)
{
    const bool bul = lang != NULL && strcmp(lang, "bul") == 0;
    uint32_t cps[PI_MAX_CP];
    size_t n_cp = 0;

    if (out == NULL || cap == 0) {
        return 0;
    }
    const char *pi = program_info ? program_info : "";
    for (size_t i = 0; pi[i] != '\0' && n_cp < PI_MAX_CP;) {
        cps[n_cp++] = utf8_next(pi, &i);
    }

    size_t n = 0;
    bool readable = false;
    for (size_t k = 0; k < n_cp; k++) {
        uint32_t cp = cps[k];
        char one[2];
        char cased[8];
        const char *s = NULL;
        bool upper = false, upper_word = false, dia = false;

        if (cp < 0x80u) {
            one[0] = (cp >= 0x20u && cp != 0x7Fu) ? (char)cp : ' ';
            one[1] = '\0';
            s = one;
        } else if (greek_base(cp, &upper, &dia) != 0) {
            s = greek_latin(cps, n_cp, k, &upper, &upper_word);
        } else if (cyr_index(cp, &upper) >= 0) {
            s = cyr_latin(cps, n_cp, k, bul, &upper, &upper_word);
        } else if ((s = latin_plain(cp, one)) == NULL) {
            s = punct_plain(cp); /* NULL: left out */
        }
        if (s == NULL || s[0] == '\0') {
            continue;
        }
        if (upper) {
            size_t l = strnlen(s, sizeof cased - 1);
            for (size_t j = 0; j < l; j++) {
                char c = s[j];
                cased[j] = (j == 0 || upper_word) && c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
            }
            cased[l] = '\0';
            s = cased;
        }
        for (const char *c = s; *c != '\0' && n + 1 < cap; c++) {
            if (*c == ' ' && (n == 0 || out[n - 1] == ' ')) {
                continue; /* no leading or double spaces (a left-out character between two) */
            }
            out[n++] = *c;
            readable = readable || (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z');
        }
    }
    while (n > 0 && out[n - 1] == ' ') {
        n--;
    }
    out[n] = '\0';
    if (!readable && n_cp > 0) {
        /* Nothing readable left (another script): the language's English name. */
        snprintf(out, cap, "%s", lang_english_name(lang));
        n = strlen(out);
    }
    return n;
}

/* ---- channel map ---------------------------------------------------------- */

unsigned bcast_lay_chan_map_used(const uint8_t map[5])
{
    unsigned used = 0;
    for (unsigned k = 0; k < 37; k++) {
        used += (map[k / 8] >> (k % 8)) & 1u;
    }
    return used;
}

void bcast_lay_chan_map_all(uint8_t map[5])
{
    memset(map, 0xFF, 4);
    map[4] = 0x1F;
}

static bool chan_used(const uint8_t map[5], unsigned k)
{
    return (map[k / 8] >> (k % 8)) & 1u;
}

size_t bcast_lay_chan_map_describe(const uint8_t map[5], char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    int n = snprintf(out, cap, "0x%02x%02x%02x%02x%02x, %u of 37 used", map[4] & 0x1Fu, map[3], map[2], map[1],
                     map[0], bcast_lay_chan_map_used(map));
    bool first = true;
    for (unsigned k = 0; k < 37 && n > 0 && (size_t)n < cap;) {
        if (chan_used(map, k)) {
            k++;
            continue;
        }
        unsigned e = k;
        while (e + 1 < 37 && !chan_used(map, e + 1)) {
            e++;
        }
        const char *sep = first ? ", unused " : ",";
        n += e > k ? snprintf(out + n, cap - (size_t)n, "%s%u-%u", sep, k, e)
                   : snprintf(out + n, cap - (size_t)n, "%s%u", sep, k);
        first = false;
        k = e + 1;
    }
    return strnlen(out, cap);
}

unsigned bcast_lay_adv_advice(uint32_t ext_min_us, uint32_t ext_max_us, uint32_t pa_min_us, uint32_t pa_max_us)
{
    unsigned f = 0;
    f |= ext_max_us > 60000u ? BCAST_LAY_ADV_EXT_SLOW : 0u;
    f |= ext_min_us < 30000u ? BCAST_LAY_ADV_EXT_FAST : 0u;
    f |= pa_max_us > 100000u ? BCAST_LAY_ADV_PA_SLOW : 0u;
    f |= pa_min_us < 60000u ? BCAST_LAY_ADV_PA_FAST : 0u;
    return f;
}
