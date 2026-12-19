/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Captions (ADR-0026, docs/multicast.md "Captions on phones"): the cue list and its rules, the caption session's SDP,
 * the PIECE / TIMELINE / LIVE messages and their check, the film clock, a phone's assembler, and the caption push bits
 * of the direct copies.
 */
#include "net_proto.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

#define HUB_IP   NP_IPV4(192, 168, 50, 10)
#define HUB_MASK NP_IPV4(255, 255, 255, 0)
#define PHONE(n) NP_IPV4(192, 168, 50, 100 + (n))

static const uint8_t key16[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static np_caption_cue_t cue(uint32_t start, uint32_t end, uint8_t kind, const char *speaker, const char *l1,
                            const char *l2)
{
    np_caption_cue_t c = {.start_ms = start, .end_ms = end, .kind = kind, .speaker = speaker, .line1 = l1,
                          .line2 = l2};
    c.speaker_len = (uint8_t)(speaker != NULL ? strlen(speaker) : 0);
    c.line1_len = (uint8_t)(l1 != NULL ? strlen(l1) : 0);
    c.line2_len = (uint8_t)(l2 != NULL ? strlen(l2) : 0);
    return c;
}

static const np_caption_list_t ell_hdr = {.lang = "ell", .kind = NP_CAPTION_KIND_SUBTITLES, .film = 7};

/* Three cues: two Greek lines with a speaker, a sound, music. */
static int three_cues(uint8_t *out, size_t cap)
{
    np_caption_cue_t c[3] = {
        cue(1000, 3500, NP_CAPTION_CUE_DIALOGUE, "Μαρία", "Πού πας;", "Περίμενε λίγο!"),
        cue(4000, 5000, NP_CAPTION_CUE_SOUND, NULL, "[πόρτα κλείνει]", NULL),
        cue(4000, 9000, NP_CAPTION_CUE_MUSIC, NULL, "♪ ήσυχη μουσική ♪", NULL),
    };
    return np_caption_list_build(&ell_hdr, c, 3, out, cap);
}

static void test_crc32_check_value(void)
{
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, np_crc32((const uint8_t *)"123456789", 9));
    TEST_ASSERT_EQUAL_HEX32(0, np_crc32(NULL, 0));
    TEST_ASSERT_EQUAL_HEX32(0xD202EF8Du, np_crc32((const uint8_t *)"\0", 1));
}

static void test_list_roundtrip(void)
{
    uint8_t buf[512];
    int n = three_cues(buf, sizeof buf);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_MEMORY("ACU\x01" "ell\x01\x00\x00\x00\x07\x00\x00\x00\x03", buf, 16);
    np_caption_list_t info;
    TEST_ASSERT_EQUAL_INT(0, np_caption_list_check(buf, (size_t)n, &info));
    TEST_ASSERT_EQUAL_STRING("ell", info.lang);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_SUBTITLES, info.kind);
    TEST_ASSERT_EQUAL_UINT32(7, info.film);
    TEST_ASSERT_EQUAL_UINT32(3, info.count);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)n, info.size);
    TEST_ASSERT_EQUAL_UINT16(1, info.pieces);
    TEST_ASSERT_EQUAL_UINT32(1000, info.first_ms);
    TEST_ASSERT_EQUAL_UINT32(9000, info.last_ms);
    TEST_ASSERT_TRUE(info.hash == np_caption_list_hash(buf, (size_t)n));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_LIST_OK, info.error);

    size_t off = NP_CAPTION_LIST_HDR;
    np_caption_cue_t c;
    TEST_ASSERT_EQUAL_INT(1, np_caption_cue_next(buf, (size_t)n, &off, &c));
    TEST_ASSERT_EQUAL_UINT32(1000, c.start_ms);
    TEST_ASSERT_EQUAL_UINT32(3500, c.end_ms);
    TEST_ASSERT_EQUAL_UINT8(strlen("Μαρία"), c.speaker_len);
    TEST_ASSERT_EQUAL_MEMORY("Μαρία", c.speaker, c.speaker_len);
    TEST_ASSERT_EQUAL_MEMORY("Πού πας;", c.line1, c.line1_len);
    TEST_ASSERT_EQUAL_MEMORY("Περίμενε λίγο!", c.line2, c.line2_len);
    TEST_ASSERT_EQUAL_INT(1, np_caption_cue_next(buf, (size_t)n, &off, &c));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_CUE_SOUND, c.kind);
    TEST_ASSERT_NULL(c.speaker);
    TEST_ASSERT_NULL(c.line2);
    TEST_ASSERT_EQUAL_INT(1, np_caption_cue_next(buf, (size_t)n, &off, &c));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_CUE_MUSIC, c.kind);
    TEST_ASSERT_EQUAL_INT(0, np_caption_cue_next(buf, (size_t)n, &off, &c));
    TEST_ASSERT_EQUAL_size_t((size_t)n, off);

    /* the same bytes, the same hash; one byte more of text, another */
    uint8_t again[512];
    TEST_ASSERT_EQUAL_INT(n, three_cues(again, sizeof again));
    TEST_ASSERT_TRUE(np_caption_list_hash(again, (size_t)n) == info.hash);
    again[n - 1] ^= 0x01; /* '♪' last byte stays a continuation byte: still a list, another hash */
    TEST_ASSERT_FALSE(np_caption_list_hash(again, (size_t)n) == info.hash);

    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, three_cues(buf, (size_t)n - 1));
    /* no cues: a valid list of 16 bytes */
    TEST_ASSERT_EQUAL_INT(16, np_caption_list_build(&ell_hdr, NULL, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(0, np_caption_list_check(buf, 16, &info));
    TEST_ASSERT_EQUAL_UINT32(0, info.count);
    TEST_ASSERT_EQUAL_UINT32(0, info.first_ms);
}

static void expect_error(const uint8_t *list, size_t len, uint8_t error, uint32_t offset)
{
    np_caption_list_t info;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_list_check(list, len, &info));
    TEST_ASSERT_EQUAL_STRING(np_caption_error_name(error), np_caption_error_name(info.error));
    TEST_ASSERT_EQUAL_UINT32(offset, info.bad_offset);
}

static void test_list_errors(void)
{
    uint8_t good[512], b[512];
    int n = three_cues(good, sizeof good);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    const size_t c2 = 16 + 12 + strlen("Μαρία") + strlen("Πού πας;") + strlen("Περίμενε λίγο!"); /* the 2nd cue */
    const size_t c3 = c2 + 12 + strlen("[πόρτα κλείνει]");

    expect_error(good, 15, NP_CAPTION_LIST_SIZE, 0);
    expect_error(NULL, 16, NP_CAPTION_LIST_SIZE, 0);
    struct {
        size_t at;
        uint8_t value;
        uint8_t error;
        uint32_t offset;
    } flips[] = {
        {0, 'X', NP_CAPTION_LIST_HEADER, 0},     {3, 2, NP_CAPTION_LIST_HEADER, 0},
        {4, 'E', NP_CAPTION_LIST_HEADER, 4},     {7, 3, NP_CAPTION_LIST_HEADER, 7},
        {7, 0, NP_CAPTION_LIST_HEADER, 7},       {11, 0, NP_CAPTION_LIST_HEADER, 8}, /* film 7 -> 0 */
        {15, 4, NP_CAPTION_LIST_TRUNCATED, (uint32_t)n}, {15, 2, NP_CAPTION_LIST_TRAILING, (uint32_t)c3},
        {c2 + 8, 3, NP_CAPTION_LIST_KIND, (uint32_t)c2},
        {c2 + 9, 33, NP_CAPTION_LIST_TEXT, (uint32_t)c2},      /* a speaker of 33 bytes */
        {c2 + 9, 80, NP_CAPTION_LIST_TRUNCATED, (uint32_t)c2}, /* ... of 80 runs past the end */
        {c2 + 10, 0, NP_CAPTION_LIST_TEXT, (uint32_t)c2},      /* line 1 empty (its bytes become line 2) */
        {c2 + 12, '\n', NP_CAPTION_LIST_TEXT, (uint32_t)c2},
        {c2 + 12, 0x7F, NP_CAPTION_LIST_TEXT, (uint32_t)c2},
        {c2 + 12, 0x80, NP_CAPTION_LIST_TEXT, (uint32_t)c2},   /* a stray continuation byte */
        {c3 + 6, 0x0F, NP_CAPTION_LIST_TIMES, (uint32_t)c3},   /* end 9000 -> 3880: not after start 4000 */
        {c3 + 3, 0x00, NP_CAPTION_LIST_ORDER, (uint32_t)c3},   /* start 4000 -> 3840: before the cue before */
    };
    for (size_t i = 0; i < sizeof flips / sizeof flips[0]; i++) {
        memcpy(b, good, (size_t)n);
        b[flips[i].at] = flips[i].value;
        char msg[64];
        snprintf(msg, sizeof msg, "flip %u", (unsigned)i);
        np_caption_list_t info;
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_MALFORMED, np_caption_list_check(b, (size_t)n, &info), msg);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(np_caption_error_name(flips[i].error), np_caption_error_name(info.error), msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(flips[i].offset, info.bad_offset, msg);
    }
    memcpy(b, good, (size_t)n);
    b[n] = 0;
    expect_error(b, (size_t)n + 1, NP_CAPTION_LIST_TRAILING, (uint32_t)n);
    expect_error(good, (size_t)n - 1, NP_CAPTION_LIST_TRUNCATED, (uint32_t)c3);
}

/* Text the rules refuse, as one line of one cue: the builder refuses it and the checker finds it. */
static void test_list_text_rules(void)
{
    static const char *const bad[] = {
        "a\rb", "tab\there", "nul\x01", "del\x7f", "\xc2\x85" "NEL", "\xe2\x80\xa8" "LS", "\xe2\x80\xa9" "PS",
        "\xc0\x80", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "cut \xce", "\xff",
    };
    static const char *const good[] = {"ok", "Ελληνικά", "♪ la", "emoji \xf0\x9f\x8e\xac", "\xc2\xa0nbsp", "  spaces  "};
    uint8_t buf[600];
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        np_caption_cue_t c = cue(0, 1, 0, NULL, bad[i], NULL);
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf), bad[i]);
        np_caption_cue_t ok = cue(0, 1, 0, NULL, "x", NULL);
        int n = np_caption_list_build(&ell_hdr, &ok, 1, buf, sizeof buf);
        /* put the bad text in its place by hand */
        size_t bl = strlen(bad[i]);
        buf[12 + 16 - 2] = (uint8_t)bl;
        memcpy(&buf[28], bad[i], bl);
        expect_error(buf, (size_t)n - 1 + bl, NP_CAPTION_LIST_TEXT, 16);
    }
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        np_caption_cue_t c = cue(0, 1, 0, good[i], good[i], good[i]);
        TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf), good[i]);
    }
    /* the limits: speaker 32, lines 200 */
    char s33[34], l201[202];
    memset(s33, 'a', 33), s33[33] = '\0';
    memset(l201, 'b', 201), l201[201] = '\0';
    np_caption_cue_t c = cue(0, 1, 0, s33, "x", NULL);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    c.speaker_len = 32;
    TEST_ASSERT_GREATER_THAN_INT(0, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    c = cue(0, 1, 0, NULL, l201, l201);
    c.line1_len = 200;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    c.line2_len = 200;
    TEST_ASSERT_EQUAL_INT(16 + 12 + 400, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    /* the header and the cue rules in the builder */
    np_caption_list_t h = ell_hdr;
    c = cue(5, 6, 0, NULL, "x", NULL);
    h.film = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &c, 1, buf, sizeof buf));
    h = ell_hdr, h.kind = NP_CAPTION_KIND_LIVE;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &c, 1, buf, sizeof buf));
    h = ell_hdr, memcpy(h.lang, "EL\0", 4);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &c, 1, buf, sizeof buf));
    c.end_ms = 5;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    c = cue(5, 6, 3, NULL, "x", NULL);
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, &c, 1, buf, sizeof buf));
    np_caption_cue_t two[2] = {cue(5, 6, 0, NULL, "x", NULL), cue(4, 6, 0, NULL, "y", NULL)};
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, two, 2, buf, sizeof buf));
}

/* A list of exactly 204 800 bytes is the largest; one byte more is refused. */
static void test_list_max_size(void)
{
    static uint8_t buf[NP_CAPTION_LIST_MAX + 64];
    static np_caption_cue_t cues[1000];
    char line[201];
    memset(line, 'a', 200), line[200] = '\0';
    size_t len = 16, n = 0;
    while (len + 212 <= NP_CAPTION_LIST_MAX) {
        cues[n] = cue((uint32_t)n * 1000u, (uint32_t)n * 1000u + 900u, 0, NULL, line, NULL);
        len += 212, n++;
    }
    size_t rest = NP_CAPTION_LIST_MAX - len - 12; /* one more cue fills it to the byte */
    TEST_ASSERT_TRUE(rest >= 1 && rest <= 200);
    cues[n] = cue((uint32_t)n * 1000u, (uint32_t)n * 1000u + 1u, 0, NULL, line, NULL);
    cues[n].line1_len = (uint8_t)rest;
    n++;
    TEST_ASSERT_EQUAL_INT((int)NP_CAPTION_LIST_MAX, np_caption_list_build(&ell_hdr, cues, n, buf, sizeof buf));
    np_caption_list_t info;
    TEST_ASSERT_EQUAL_INT(0, np_caption_list_check(buf, NP_CAPTION_LIST_MAX, &info));
    TEST_ASSERT_EQUAL_UINT16(207, info.pieces);
    cues[n - 1].line1_len++;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ell_hdr, cues, n, buf, sizeof buf));
    expect_error(buf, NP_CAPTION_LIST_MAX + 1, NP_CAPTION_LIST_SIZE, 0);
}

static void test_pieces_count(void)
{
    TEST_ASSERT_EQUAL_UINT16(1, np_caption_pieces(16));
    TEST_ASSERT_EQUAL_UINT16(1, np_caption_pieces(992));
    TEST_ASSERT_EQUAL_UINT16(2, np_caption_pieces(993));
    TEST_ASSERT_EQUAL_UINT16(87, np_caption_pieces(85320));
    TEST_ASSERT_EQUAL_UINT16(207, np_caption_pieces(NP_CAPTION_LIST_MAX));
    TEST_ASSERT_EQUAL_INT(207, NP_CAPTION_PIECES_MAX);
    TEST_ASSERT_EQUAL_INT(1020, NP_CAPTION_PIECE_MAX_LEN);
    TEST_ASSERT_EQUAL_INT(164, NP_CAPTION_TIMELINE_MAX_LEN);
    TEST_ASSERT_EQUAL_INT(456, NP_CAPTION_LIVE_MAX_LEN);
}

/* A list of n cues of text to make pieces from (n * 52 + 16 bytes). */
static size_t make_list(uint8_t *out, size_t cap, unsigned n)
{
    static np_caption_cue_t c[400];
    TEST_ASSERT_TRUE(n <= 400);
    for (unsigned i = 0; i < n; i++) {
        c[i] = cue(i * 2000u, i * 2000u + 1500u, 0, NULL, "The quick brown fox jumps over it.", "Line 2");
    }
    int len = np_caption_list_build(&ell_hdr, c, n, out, cap);
    TEST_ASSERT_GREATER_THAN_INT(0, len);
    return (size_t)len;
}

static np_caption_msg_t piece_of(const uint8_t *list, size_t len, uint64_t hash, uint16_t index)
{
    uint16_t count = np_caption_pieces((uint32_t)len);
    size_t off = (size_t)index * NP_CAPTION_PIECE_DATA;
    np_caption_msg_t m = {.type = NP_CAPTION_PIECE, .session = 2, .hash = hash, .size = (uint32_t)len,
                          .index = index, .count = count, .data = list + off,
                          .data_len = (uint16_t)(len - off < NP_CAPTION_PIECE_DATA ? len - off : NP_CAPTION_PIECE_DATA)};
    return m;
}

static void test_piece_roundtrip_and_errors(void)
{
    static uint8_t list[4096];
    size_t len = make_list(list, sizeof list, 60); /* 3136 bytes: 4 pieces, the last of 160 */
    TEST_ASSERT_EQUAL_size_t(16 + 60 * 52, len);
    uint64_t hash = np_caption_list_hash(list, len);
    uint8_t buf[NP_CAPTION_PIECE_MAX_LEN];
    for (uint16_t i = 0; i < 4; i++) {
        np_caption_msg_t m = piece_of(list, len, hash, i);
        int n = np_caption_msg_build(&m, buf, sizeof buf);
        TEST_ASSERT_EQUAL_INT(24 + (i < 3 ? 992 : 160) + 4, n);
        TEST_ASSERT_EQUAL_MEMORY("ACC\x01\x01\x02\x00\x00", buf, 8);
        np_caption_msg_t r;
        TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(buf, (size_t)n, &r));
        TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_PIECE, r.type);
        TEST_ASSERT_EQUAL_UINT8(2, r.session);
        TEST_ASSERT_TRUE(r.hash == hash);
        TEST_ASSERT_EQUAL_UINT32(len, r.size);
        TEST_ASSERT_EQUAL_UINT16(i, r.index);
        TEST_ASSERT_EQUAL_UINT16(4, r.count);
        TEST_ASSERT_EQUAL_MEMORY(list + i * 992u, r.data, r.data_len);
        /* any flipped bit fails the check */
        for (int k = 0; k < n; k += 97) {
            buf[k] ^= 0x10;
            TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_msg_parse(buf, (size_t)n, &r));
            buf[k] ^= 0x10;
        }
        TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_msg_parse(buf, (size_t)n - 1, &r));
        TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_caption_msg_build(&m, buf, (size_t)n - 1));
    }
    np_caption_msg_t m = piece_of(list, len, hash, 0);
    m.data_len = 991;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m = piece_of(list, len, hash, 3), m.data_len = 161;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m = piece_of(list, len, hash, 3), m.index = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m = piece_of(list, len, hash, 0), m.count = 5;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m = piece_of(list, len, hash, 0), m.session = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m.session = 9;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    m = piece_of(list, len, hash, 0), m.type = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&m, buf, sizeof buf));
    np_caption_msg_t r;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_msg_parse(buf, 9, &r));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_msg_parse(NULL, 100, &r));
}

static void test_assembler(void)
{
    static uint8_t list[20000], other[20000], out[20000];
    size_t len = make_list(list, sizeof list, 300); /* 15616 bytes: 16 pieces */
    size_t len2 = make_list(other, sizeof other, 100);
    uint64_t hash = np_caption_list_hash(list, len), hash2 = np_caption_list_hash(other, len2);
    uint16_t count = np_caption_pieces((uint32_t)len);
    TEST_ASSERT_EQUAL_UINT16(16, count);
    np_caption_asm_t a;
    np_caption_asm_init(&a, out, sizeof out);
    /* a phone that joins at piece 9 of a round, loses piece 12, gets it the next round */
    np_caption_msg_t p = piece_of(list, len, hash, 9);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_STARTED, np_caption_asm_piece(&a, &p));
    for (uint16_t i = 10; i < 16; i++) {
        if (i != 12) {
            p = piece_of(list, len, hash, i);
            TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_ADDED, np_caption_asm_piece(&a, &p));
        }
    }
    for (uint16_t i = 0; i < 12; i++) {
        p = piece_of(list, len, hash, i);
        TEST_ASSERT_EQUAL_INT(i == 9 || i == 10 || i == 11 ? NP_CAPTION_ASM_DUPLICATE : NP_CAPTION_ASM_ADDED,
                              np_caption_asm_piece(&a, &p));
    }
    TEST_ASSERT_FALSE(a.complete);
    p = piece_of(list, len, hash, 12);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_COMPLETE, np_caption_asm_piece(&a, &p));
    TEST_ASSERT_TRUE(a.complete);
    TEST_ASSERT_EQUAL_UINT32(len, a.size);
    TEST_ASSERT_EQUAL_MEMORY(list, out, len);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_DUPLICATE, np_caption_asm_piece(&a, &p)); /* stays complete */
    /* the player uploads another list: a piece of it starts again */
    p = piece_of(other, len2, hash2, 1);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_STARTED, np_caption_asm_piece(&a, &p));
    TEST_ASSERT_FALSE(a.complete);
    for (uint16_t i = 0; i < np_caption_pieces((uint32_t)len2); i++) {
        p = piece_of(other, len2, hash2, i);
        np_caption_asm_piece(&a, &p);
    }
    TEST_ASSERT_TRUE(a.complete);
    TEST_ASSERT_EQUAL_MEMORY(other, out, len2);
    /* pieces that do not make the announced hash: BAD, emptied */
    np_caption_asm_init(&a, out, sizeof out);
    for (uint16_t i = 0; i < count; i++) {
        p = piece_of(list, len, hash ^ 1u, i);
        np_caption_asm_result_t r = np_caption_asm_piece(&a, &p);
        TEST_ASSERT_EQUAL_INT(i == 0 ? NP_CAPTION_ASM_STARTED : i + 1 < count ? NP_CAPTION_ASM_ADDED : NP_CAPTION_ASM_BAD,
                              r);
    }
    TEST_ASSERT_FALSE(a.complete);
    TEST_ASSERT_EQUAL_UINT16(0, a.have);
    /* a buffer too small, and not a piece */
    np_caption_asm_init(&a, out, 1000);
    p = piece_of(list, len, hash, 0);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_TOO_BIG, np_caption_asm_piece(&a, &p));
    np_caption_msg_t tl = {.type = NP_CAPTION_TIMELINE, .session = 2};
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_ASM_IGNORED, np_caption_asm_piece(&a, &tl));
}

static np_caption_msg_t timeline(unsigned n)
{
    np_caption_msg_t m = {.type = NP_CAPTION_TIMELINE, .session = 1, .state = NP_CAPTION_PLAYING,
                          .reason = NP_CAPTION_REASON_SEEK, .n = (uint8_t)n, .film = 7, .seq = 0xFFFFFFFEu,
                          .position_ms = 3600000u, .rate = NP_CAPTION_RATE_ONE};
    for (unsigned i = 0; i < n; i++) {
        m.stream[i] = (uint8_t)(i + 1);
        m.rtp_ts[i] = 0x10000000u * i + 0x01234567u;
    }
    return m;
}

static void test_timeline_roundtrip_and_errors(void)
{
    uint8_t buf[NP_CAPTION_TIMELINE_MAX_LEN];
    for (unsigned n = 0; n <= 16; n += 4) {
        np_caption_msg_t m = timeline(n);
        m.flags = NP_CAPTION_FLAG_APPROX | NP_CAPTION_FLAG_STALE;
        int len = np_caption_msg_build(&m, buf, sizeof buf);
        TEST_ASSERT_EQUAL_INT(36 + 8 * (int)n, len);
        np_caption_msg_t r;
        TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(buf, (size_t)len, &r));
        TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_PLAYING, r.state);
        TEST_ASSERT_EQUAL_UINT8(3, r.flags);
        TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_REASON_SEEK, r.reason);
        TEST_ASSERT_EQUAL_UINT8(n, r.n);
        TEST_ASSERT_EQUAL_UINT32(7, r.film);
        TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFEu, r.seq);
        TEST_ASSERT_EQUAL_UINT32(3600000u, r.position_ms);
        TEST_ASSERT_EQUAL_UINT32(65536u, r.rate);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(m.stream, r.stream, n == 0 ? 1 : n);
        if (n > 0) {
            TEST_ASSERT_EQUAL_HEX32_ARRAY(m.rtp_ts, r.rtp_ts, n);
        }
    }
    np_caption_msg_t m = timeline(16);
    TEST_ASSERT_EQUAL_INT(164, np_caption_msg_build(&m, buf, sizeof buf));
    np_caption_msg_t bad[8];
    for (int i = 0; i < 8; i++) {
        bad[i] = timeline(3);
    }
    bad[0].stream[1] = 1;               /* not ascending */
    bad[1].stream[0] = 0;
    bad[2].stream[2] = 17;
    bad[3].n = 17;
    bad[4].rate = NP_CAPTION_RATE_MAX + 1;
    bad[5].flags = 4;
    bad[6].state = 3;
    bad[7].reason = 7;
    for (int i = 0; i < 8; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_INVALID, np_caption_msg_build(&bad[i], buf, sizeof buf), "bad timeline");
    }
    /* a length that does not match n */
    m = timeline(2);
    int len = np_caption_msg_build(&m, buf, sizeof buf);
    np_caption_msg_t r;
    buf[9] = 3;
    uint32_t crc = np_crc32(buf, (size_t)len - 4);
    buf[len - 4] = (uint8_t)(crc >> 24), buf[len - 3] = (uint8_t)(crc >> 16), buf[len - 2] = (uint8_t)(crc >> 8),
    buf[len - 1] = (uint8_t)crc;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_msg_parse(buf, (size_t)len, &r));
}

static void test_film_clock(void)
{
    np_caption_msg_t t = timeline(3); /* stream 2 at R = 0x11234567, film 3 600 000 ms */
    const uint32_t r = t.rtp_ts[1];
    int64_t ms = 0;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r, &ms));
    TEST_ASSERT_EQUAL_INT64(3600000, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 48000u, &ms));
    TEST_ASSERT_EQUAL_INT64(3601000, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 47u, &ms));
    TEST_ASSERT_EQUAL_INT64(3600000, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r - 1u, &ms)); /* floor, not toward 0 */
    TEST_ASSERT_EQUAL_INT64(3599999, ms);
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r - 48u, &ms));
    TEST_ASSERT_EQUAL_INT64(3599999, ms);
    /* across the 32-bit wrap of the RTP timestamp */
    t.rtp_ts[1] = 0xFFFFFF00u;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, 0x00000100u + 48000u - 0x200u, &ms));
    TEST_ASSERT_EQUAL_INT64(3601000, ms);
    /* twice as fast, half as fast */
    t.rtp_ts[1] = r;
    t.rate = 2 * NP_CAPTION_RATE_ONE;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 48000u, &ms));
    TEST_ASSERT_EQUAL_INT64(3602000, ms);
    t.rate = NP_CAPTION_RATE_ONE / 2;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 48000u, &ms));
    TEST_ASSERT_EQUAL_INT64(3600500, ms);
    /* an hour on: 172 800 000 samples */
    t.rate = NP_CAPTION_RATE_ONE;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 172800000u, &ms));
    TEST_ASSERT_EQUAL_INT64(7200000, ms);
    /* paused: the position whatever the timestamp; stopped or another stream: nothing */
    t.state = NP_CAPTION_PAUSED;
    TEST_ASSERT_TRUE(np_caption_film_ms(&t, 2, r + 999999u, &ms));
    TEST_ASSERT_EQUAL_INT64(3600000, ms);
    TEST_ASSERT_FALSE(np_caption_film_ms(&t, 9, r, &ms));
    t.state = NP_CAPTION_STOPPED;
    TEST_ASSERT_FALSE(np_caption_film_ms(&t, 2, r, &ms));
}

static void test_live_roundtrip_and_errors(void)
{
    uint8_t buf[NP_CAPTION_LIVE_MAX_LEN];
    np_caption_msg_t m = {.type = NP_CAPTION_LIVE, .session = 3, .id = 42, .show_ms = 8000,
                          .cue = cue(0, 0, NP_CAPTION_CUE_DIALOGUE, "Director", "Welcome to EcoFrames!", "Καλώς ήρθατε!")};
    int n = np_caption_msg_build(&m, buf, sizeof buf);
    TEST_ASSERT_EQUAL_INT(20 + 8 + 21 + (int)strlen("Καλώς ήρθατε!") + 4, n);
    np_caption_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(buf, (size_t)n, &r));
    TEST_ASSERT_EQUAL_UINT32(42, r.id);
    TEST_ASSERT_EQUAL_UINT32(8000, r.show_ms);
    TEST_ASSERT_EQUAL_MEMORY("Director", r.cue.speaker, r.cue.speaker_len);
    TEST_ASSERT_EQUAL_MEMORY("Welcome to EcoFrames!", r.cue.line1, r.cue.line1_len);
    TEST_ASSERT_EQUAL_MEMORY("Καλώς ήρθατε!", r.cue.line2, r.cue.line2_len);
    np_caption_msg_t clear = {.type = NP_CAPTION_LIVE, .session = 3, .id = 43, .flags = NP_CAPTION_FLAG_CLEAR};
    TEST_ASSERT_EQUAL_INT(24, np_caption_msg_build(&clear, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(0, np_caption_msg_parse(buf, 24, &r));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_FLAG_CLEAR, r.flags);
    TEST_ASSERT_NULL(r.cue.line1);
    np_caption_msg_t bad = m;
    bad.id = 0;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    bad = m, bad.show_ms = NP_CAPTION_LIVE_SHOW_MAX_MS + 1;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    bad = m, bad.flags = NP_CAPTION_FLAG_CLEAR; /* clear with text */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    bad = clear, bad.flags = 0; /* no text without clear */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    bad = m, bad.cue.kind = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    bad = m, bad.cue.line1 = "a\nb", bad.cue.line1_len = 3;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_msg_build(&bad, buf, sizeof buf));
    /* the largest live cue */
    char s32[33], l200[201];
    memset(s32, 's', 32), s32[32] = '\0';
    memset(l200, 'l', 200), l200[200] = '\0';
    m.cue = cue(0, 0, 0, s32, l200, l200);
    TEST_ASSERT_EQUAL_INT(NP_CAPTION_LIVE_MAX_LEN, np_caption_msg_build(&m, buf, sizeof buf));
}

static const char doc_sdp[] = "v=0\r\n"
                              "o=- 1101 1 IN IP4 192.168.50.10\r\n"
                              "s=Ελληνικά\r\n"
                              "c=IN IP4 239.255.10.17/1\r\n"
                              "t=0 0\r\n"
                              "a=recvonly\r\n"
                              "a=lang:el\r\n"
                              "a=x-direct:5000\r\n"
                              "a=x-cc:subtitles ell 7 1f2e3d4c5b6a7980 85320 87\r\n"
                              "m=text 5036 UDP/ACC acc\r\n";

static np_caption_sdp_params_t doc_params(void)
{
    np_caption_sdp_params_t p = {.session = 1, .session_version = 1, .origin_ip = HUB_IP, .label = "Ελληνικά",
                                 .group = np_default_caption_sessions[0].group, .ttl = 1,
                                 .port = np_default_caption_sessions[0].port, .direct_port = 5000,
                                 .kind = NP_CAPTION_KIND_SUBTITLES, .lang = "ell", .film = 7,
                                 .hash = 0x1f2e3d4c5b6a7980ull, .size = 85320};
    return p;
}

/* The example of docs/multicast.md byte for byte; read back; older audio readers refuse it. */
static void test_caption_sdp_doc_example(void)
{
    char sdp[512];
    np_caption_sdp_params_t p = doc_params();
    int n = np_caption_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT((int)strlen(doc_sdp), n);
    TEST_ASSERT_EQUAL_STRING(doc_sdp, sdp);
    np_caption_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_caption_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_TRUE(d.session_id == 1101 && d.session_version == 1);
    TEST_ASSERT_EQUAL_HEX32(HUB_IP, d.origin_ip);
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", d.label);
    TEST_ASSERT_EQUAL_STRING("el", d.lang_tag);
    TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 17), d.group);
    TEST_ASSERT_EQUAL_UINT8(1, d.ttl);
    TEST_ASSERT_EQUAL_UINT16(5036, d.port);
    TEST_ASSERT_EQUAL_UINT16(5000, d.direct_port);
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_SUBTITLES, d.kind);
    TEST_ASSERT_EQUAL_STRING("ell", d.lang);
    TEST_ASSERT_EQUAL_UINT32(7, d.film);
    TEST_ASSERT_TRUE(d.hash == 0x1f2e3d4c5b6a7980ull);
    TEST_ASSERT_EQUAL_UINT32(85320, d.size);
    TEST_ASSERT_EQUAL_UINT16(87, d.pieces);
    np_sdp_desc_t audio;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(sdp, (size_t)n, &audio)); /* every audio reader skips it */
    /* and an audio SDP is no caption SDP */
    np_sdp_params_t ap = {.session_id = 1002, .session_version = 1, .origin_ip = HUB_IP, .name = "EL",
                          .group = NP_IPV4(239, 255, 10, 2), .ttl = 1, .language = "ell", .port = 5006,
                          .payload_type = 96, .ptime_ms = 20};
    char asdp[512];
    int an = np_sdp_build(&ap, asdp, sizeof asdp);
    TEST_ASSERT_GREATER_THAN_INT(0, an);
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_sdp_parse(asdp, (size_t)an, &d));
}

static void test_caption_sdp_live_and_limits(void)
{
    char sdp[512];
    np_caption_sdp_params_t p = doc_params();
    p.kind = NP_CAPTION_KIND_LIVE, p.film = 0, p.hash = 0, p.size = 0, p.lang = "por", p.label = "Q&A PT-BR";
    p.direct_port = 0, p.session = 8, p.group = np_default_caption_sessions[7].group;
    p.port = np_default_caption_sessions[7].port;
    int n = np_caption_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_NOT_NULL(strstr(sdp, "o=- 1108 1 IN IP4"));
    TEST_ASSERT_NOT_NULL(strstr(sdp, "a=x-cc:live por 0 0000000000000000 0 0\r\n"));
    TEST_ASSERT_NULL(strstr(sdp, "a=lang:")); /* por is not in np_lang_bcp47's map */
    TEST_ASSERT_NULL(strstr(sdp, "a=x-direct"));
    np_caption_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_caption_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_LIVE, d.kind);
    TEST_ASSERT_EQUAL_STRING("por", d.lang);
    TEST_ASSERT_EQUAL_UINT16(0, d.pieces);

    /* the largest caption SDP and its SAP packet */
    char label[NP_CAPTION_LABEL_MAX + 1];
    memset(label, 'L', NP_CAPTION_LABEL_MAX), label[NP_CAPTION_LABEL_MAX] = '\0';
    p = doc_params();
    p.label = label, p.session_version = UINT32_MAX, p.origin_ip = NP_IPV4(255, 255, 255, 254);
    p.group = NP_IPV4(239, 255, 255, 254), p.ttl = 255, p.port = 65534, p.direct_port = 65535;
    p.film = UINT32_MAX, p.hash = UINT64_MAX, p.size = NP_CAPTION_LIST_MAX;
    n = np_caption_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_EQUAL_INT(282, n);
    uint8_t sap[NP_SAP_MAX_LEN];
    np_sap_header_t h = {.msg_id_hash = np_sap_msg_id_hash(sdp, (size_t)n), .origin_ip = p.origin_ip};
    TEST_ASSERT_EQUAL_INT(306, np_sap_build(&h, sdp, (size_t)n, sap, sizeof sap));
    TEST_ASSERT_EQUAL_INT(NP_ERR_NOSPACE, np_caption_sdp_build(&p, sdp, (size_t)n));

    /* parameters a sender must refuse */
    np_caption_sdp_params_t bad[11];
    for (int i = 0; i < 11; i++) {
        bad[i] = doc_params();
    }
    bad[0].session = 0;
    bad[1].session = 9;
    bad[2].label = "a\r\nb=evil";
    char l65[66];
    memset(l65, 'x', 65), l65[65] = '\0';
    bad[3].label = l65;
    bad[4].lang = "EL1";
    bad[5].kind = 0;
    bad[6].film = 0;
    bad[7].hash = 0;
    bad[8].size = 15;
    bad[9].kind = NP_CAPTION_KIND_LIVE; /* live with a list's numbers */
    bad[10].port = 0;
    for (int i = 0; i < 11; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(NP_ERR_INVALID, np_caption_sdp_build(&bad[i], sdp, sizeof sdp), "bad params");
    }
}

static int parse_with(const char *x_cc_line, const char *media)
{
    char sdp[512];
    snprintf(sdp, sizeof sdp, "v=0\no=- 1101 4 IN IP4 192.168.50.10\ns=EN\nc=IN IP4 239.255.10.17/1\nt=0 0\n%s%s",
             x_cc_line, media);
    np_caption_desc_t d;
    return np_caption_sdp_parse(sdp, strlen(sdp), &d);
}

static void test_caption_sdp_parse_rules(void)
{
    const char *m = "m=text 5036 UDP/ACC acc\n";
    TEST_ASSERT_EQUAL_INT(0, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\n", m));
    TEST_ASSERT_EQUAL_INT(0, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2 later tokens\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 3\n", m)); /* pieces */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000FF 993 2\n", m)); /* upper */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 ff 993 2\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:forced eng 9 00000000000000ff 993 2\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh en 9 00000000000000ff 993 2\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 0 00000000000000ff 993 2\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000ff 204801 207\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:live eng 9 0000000000000000 0 0\n", m));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("", m)); /* no x-cc */
    /* a bad line after a good one leaves the good one; a later good one replaces it */
    TEST_ASSERT_EQUAL_INT(0, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\na=x-cc:bad\n", m));
    /* the media line: text, UDP/ACC, a port */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\n",
                                                       "m=text 5036 RTP/AVP 96\n"));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\n",
                                                       "m=application 5036 UDP/ACC acc\n"));
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\n",
                                                       "m=text 0 UDP/ACC acc\n"));
    TEST_ASSERT_EQUAL_INT(0, parse_with("a=x-cc:sdh eng 9 00000000000000ff 993 2\n",
                                        "m=audio 5006 RTP/AVP 96\nm=text 5036 UDP/ACC acc\n"));
    /* x-cc in the media section is not read */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, parse_with("", "m=text 5036 UDP/ACC acc\n"
                                                           "a=x-cc:sdh eng 9 00000000000000ff 993 2\n"));
}

/* The 16 audio defaults and the 8 caption defaults are one valid plan. */
static void test_default_sessions(void)
{
    np_mcast_stream_t all[NP_MAX_STREAMS + NP_CAPTION_MAX_SESSIONS];
    memcpy(all, np_default_streams, sizeof np_default_streams);
    memcpy(&all[4], np_default_phone_streams_all, sizeof np_default_phone_streams_all);
    memcpy(&all[16], np_default_caption_sessions, sizeof np_default_caption_sessions);
    TEST_ASSERT_EQUAL_INT(NP_MCAST_OK, np_mcast_check_plan(all, 24));
    for (int c = 1; c <= NP_CAPTION_MAX_SESSIONS; c++) {
        TEST_ASSERT_EQUAL_HEX32(NP_IPV4(239, 255, 10, 16 + c), np_default_caption_sessions[c - 1].group);
        TEST_ASSERT_EQUAL_UINT16(5034 + 2 * c, np_default_caption_sessions[c - 1].port);
    }
}

/* ---------------- the caption push on direct copies ---------------- */

static np_direct_msg_t s_last;
static unsigned s_sent;

static void capture(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len)
{
    (void)ctx, (void)ip, (void)port;
    TEST_ASSERT_EQUAL_size_t(NP_DIRECT_HUB_LEN, len);
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(msg, len, &s_last));
    s_sent++;
}

static void hub_setup(np_direct_hub_t *h, np_direct_sub_t *subs, uint16_t cap)
{
    np_direct_hub_init(h, subs, cap, key16, capture, NULL);
    np_direct_hub_set_net(h, HUB_IP, HUB_MASK);
    np_direct_stream_t st[2] = {{.group = np_default_streams[0].group, .port = 5004, .ssrc = {0x11}},
                                {.group = np_default_streams[1].group, .port = 5006, .ssrc = {0x22}}};
    np_direct_hub_set_streams(h, st, 2);
}

/* A REQUEST with a valid cookie from phone n: the ACCEPTED's flags and byte 34. */
static np_direct_msg_t ask(np_direct_hub_t *h, unsigned n, uint8_t flags, uint8_t cc, uint32_t now)
{
    const uint32_t ip = PHONE(n);
    np_direct_msg_t m = {.type = NP_DIRECT_REQUEST, .tag = 9, .group = np_default_streams[1].group, .port = 5006,
                         .frames = 1, .cookie = np_direct_cookie(key16, ip, 5006, now / NP_DIRECT_EPOCH_MS),
                         .flags = flags, .cc = cc};
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    TEST_ASSERT_EQUAL_INT(NP_DIRECT_PHONE_LEN, np_direct_build(&m, buf, sizeof buf));
    unsigned before = s_sent;
    np_direct_hub_rx(h, buf, sizeof buf, ip, 5006, now);
    TEST_ASSERT_EQUAL_UINT(before + 1, s_sent);
    TEST_ASSERT_EQUAL_UINT8(NP_DIRECT_ACCEPTED, s_last.type);
    return s_last;
}

static void test_direct_cc_bytes(void)
{
    uint8_t buf[NP_DIRECT_PHONE_LEN];
    np_direct_msg_t m = {.type = NP_DIRECT_RENEW, .group = 1, .port = 2, .flags = NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES,
                         .cc = 3};
    TEST_ASSERT_EQUAL_INT(48, np_direct_build(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL_HEX8(0x06, buf[15]);
    TEST_ASSERT_EQUAL_HEX8(3, buf[34]);
    np_direct_msg_t r;
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, sizeof buf, &r));
    TEST_ASSERT_EQUAL_UINT8(3, r.cc);
    m.type = NP_DIRECT_ACCEPTED;
    TEST_ASSERT_EQUAL_INT(36, np_direct_build(&m, buf, sizeof buf));
    TEST_ASSERT_EQUAL_HEX8(3, buf[34]);
    TEST_ASSERT_EQUAL_INT(0, np_direct_parse(buf, 36, &r));
    TEST_ASSERT_EQUAL_UINT8(3, r.cc);
}

typedef struct {
    uint16_t slot[16];
    uint32_t ip[16];
    unsigned n;
} cc_log_t;

static void cc_capture(void *ctx, uint32_t ip, uint16_t port, uint16_t slot)
{
    cc_log_t *l = ctx;
    TEST_ASSERT_EQUAL_UINT16(5006, port);
    TEST_ASSERT_LESS_THAN_UINT(16, l->n);
    l->slot[l->n] = slot, l->ip[l->n] = ip;
    l->n++;
}

static void test_direct_cc_grant_and_push(void)
{
    static np_direct_sub_t subs[8];
    np_direct_hub_t h;
    hub_setup(&h, subs, 8);
    TEST_ASSERT_EQUAL_HEX8(0, h.cc_mask); /* np_direct_hub_init: the hub of before */
    const uint8_t all = NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES | NP_DIRECT_FLAG_NO_AUDIO;
    np_direct_msg_t a = ask(&h, 1, all, 2, 1000);
    TEST_ASSERT_EQUAL_HEX8(0, a.flags);
    TEST_ASSERT_EQUAL_UINT8(0, a.cc);
    TEST_ASSERT_TRUE(np_direct_hub_copy_audio(&h, &subs[0])); /* NO_AUDIO not granted: audio as always */
    cc_log_t log = {0};
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_captions(&h, 2, NP_DIRECT_FLAG_CC, cc_capture, &log));

    h.cc_mask = 0x03; /* sessions 1 and 2 */
    h.announce = true;
    a = ask(&h, 1, all | NP_DIRECT_FLAG_ANNOUNCE, 2, 2000);
    TEST_ASSERT_EQUAL_HEX8(0x0F, a.flags);
    TEST_ASSERT_EQUAL_UINT8(2, a.cc);
    TEST_ASSERT_FALSE(np_direct_hub_copy_audio(&h, &subs[0]));
    TEST_ASSERT_EQUAL_HEX8(NP_DIRECT_FLAG_ANNOUNCE, subs[0].flags); /* flags keeps the announcement bit only */
    a = ask(&h, 2, NP_DIRECT_FLAG_CC, 2, 2100);               /* timelines only */
    TEST_ASSERT_EQUAL_HEX8(NP_DIRECT_FLAG_CC, a.flags);
    a = ask(&h, 3, NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_CC_PIECES, 1, 2200); /* another session */
    TEST_ASSERT_EQUAL_UINT8(1, a.cc);
    a = ask(&h, 4, NP_DIRECT_FLAG_CC, 5, 2300); /* a session that does not exist */
    TEST_ASSERT_EQUAL_HEX8(0, a.flags);
    TEST_ASSERT_EQUAL_UINT8(0, a.cc);
    a = ask(&h, 5, NP_DIRECT_FLAG_CC_PIECES | NP_DIRECT_FLAG_NO_AUDIO, 2, 2400); /* without CC: nothing */
    TEST_ASSERT_EQUAL_HEX8(0, a.flags);
    TEST_ASSERT_TRUE(np_direct_hub_copy_audio(&h, &subs[4]));
    a = ask(&h, 6, NP_DIRECT_FLAG_CC, 0, 2500); /* CC without a session */
    TEST_ASSERT_EQUAL_HEX8(0, a.flags);

    TEST_ASSERT_EQUAL_UINT(2, np_direct_hub_captions(&h, 2, NP_DIRECT_FLAG_CC, cc_capture, &log));
    TEST_ASSERT_EQUAL_HEX32(PHONE(1), log.ip[0]);
    TEST_ASSERT_EQUAL_HEX32(PHONE(2), log.ip[1]);
    TEST_ASSERT_EQUAL_UINT16(0, log.slot[0]);
    TEST_ASSERT_EQUAL_UINT16(1, log.slot[1]);
    log.n = 0;
    TEST_ASSERT_EQUAL_UINT(1, np_direct_hub_captions(&h, 2, NP_DIRECT_FLAG_CC_PIECES, cc_capture, &log));
    TEST_ASSERT_EQUAL_HEX32(PHONE(1), log.ip[0]);
    log.n = 0;
    TEST_ASSERT_EQUAL_UINT(1, np_direct_hub_captions(&h, 1, NP_DIRECT_FLAG_CC_PIECES, cc_capture, &log));
    TEST_ASSERT_EQUAL_HEX32(PHONE(3), log.ip[0]);

    /* the phone has the list: it clears the pieces bit */
    a = ask(&h, 1, NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_NO_AUDIO, 2, 4000);
    TEST_ASSERT_EQUAL_HEX8(NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_NO_AUDIO, a.flags);
    log.n = 0;
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_captions(&h, 2, NP_DIRECT_FLAG_CC_PIECES, cc_capture, &log));
    /* session 2 ends: nothing pushed, the captions-only copy carries audio again */
    h.cc_mask = 0x01;
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_captions(&h, 2, NP_DIRECT_FLAG_CC, cc_capture, &log));
    TEST_ASSERT_TRUE(np_direct_hub_copy_audio(&h, &subs[0]));
    a = ask(&h, 1, NP_DIRECT_FLAG_CC | NP_DIRECT_FLAG_NO_AUDIO, 2, 6000);
    TEST_ASSERT_EQUAL_HEX8(0, a.flags);
    /* off: nothing */
    h.cc_mask = 0xFF;
    np_direct_hub_set_on(&h, false);
    TEST_ASSERT_EQUAL_UINT(0, np_direct_hub_captions(&h, 1, NP_DIRECT_FLAG_CC, cc_capture, &log));
}

static void test_caption_names(void)
{
    TEST_ASSERT_EQUAL_STRING("piece", np_caption_type_name(1));
    TEST_ASSERT_EQUAL_STRING("live", np_caption_type_name(3));
    TEST_ASSERT_NULL(np_caption_type_name(0));
    TEST_ASSERT_NULL(np_caption_type_name(4));
    TEST_ASSERT_EQUAL_STRING("sdh", np_caption_kind_name(2));
    TEST_ASSERT_EQUAL_STRING("ad", np_caption_kind_name(4)); /* added 2026-10-29 */
    TEST_ASSERT_NULL(np_caption_kind_name(5));
    TEST_ASSERT_EQUAL_STRING("music", np_caption_cue_kind_name(2));
    TEST_ASSERT_EQUAL_STRING("description", np_caption_cue_kind_name(3)); /* added 2026-10-29 */
    TEST_ASSERT_NULL(np_caption_cue_kind_name(4));
    TEST_ASSERT_EQUAL_STRING("paused", np_caption_state_name(2));
    TEST_ASSERT_EQUAL_STRING("play_now", np_caption_reason_name(5));
    TEST_ASSERT_NULL(np_caption_reason_name(7));
    TEST_ASSERT_EQUAL_STRING("trailing", np_caption_error_name(8));
    TEST_ASSERT_NULL(np_caption_error_name(9));
}

/* ---------------- audio description as text (added 2026-10-29) ---------------- */

static const np_caption_list_t ad_hdr = {.lang = "ell", .kind = NP_CAPTION_KIND_AD, .film = 7};

/* An AD list takes descriptions and, mixed in, the cue kinds of every list; the cue kinds come back as written. */
static void test_ad_list_roundtrip(void)
{
    np_caption_cue_t c[4] = {
        cue(1000, 3500, NP_CAPTION_CUE_DIALOGUE, "ΝΙΚΟΣ", "Τράβα!", NULL),
        cue(3500, 6000, NP_CAPTION_CUE_DESCRIPTION, NULL, "Τραβά το δίχτυ στο κατάστρωμα.", NULL),
        cue(6000, 7000, NP_CAPTION_CUE_SOUND, NULL, "[γλάροι]", NULL),
        cue(6000, 9000, NP_CAPTION_CUE_DESCRIPTION, "Περιγραφή", "Ο ήλιος βγαίνει.", "Η θάλασσα λάμπει."),
    };
    uint8_t buf[1024];
    int n = np_caption_list_build(&ad_hdr, c, 4, buf, sizeof buf);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_UINT8(4, buf[7]);
    np_caption_list_t info;
    TEST_ASSERT_EQUAL_INT(0, np_caption_list_check(buf, (size_t)n, &info));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_AD, info.kind);
    TEST_ASSERT_EQUAL_UINT32(4, info.count);
    size_t off = NP_CAPTION_LIST_HDR;
    np_caption_cue_t r;
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(1, np_caption_cue_next(buf, (size_t)n, &off, &r));
        TEST_ASSERT_EQUAL_UINT8(c[i].kind, r.kind);
    }
    TEST_ASSERT_EQUAL_INT(0, np_caption_cue_next(buf, (size_t)n, &off, &r));
}

/* A description only in an AD list (an older reader refuses a list with one, and never fetches an AD list); list
 * kinds above 4 and cue kinds above 3 are refused. */
static void test_ad_kind_rules(void)
{
    np_caption_cue_t d = cue(1000, 2000, NP_CAPTION_CUE_DESCRIPTION, NULL, "Night.", NULL);
    uint8_t buf[256];
    np_caption_list_t h = ell_hdr;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &d, 1, buf, sizeof buf));
    h.kind = NP_CAPTION_KIND_SDH;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &d, 1, buf, sizeof buf));
    h.kind = NP_CAPTION_KIND_LIVE;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &d, 1, buf, sizeof buf));
    h.kind = 5;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&h, &d, 1, buf, sizeof buf));
    d.kind = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_list_build(&ad_hdr, &d, 1, buf, sizeof buf));
    d.kind = NP_CAPTION_CUE_DESCRIPTION;
    int n = np_caption_list_build(&ad_hdr, &d, 1, buf, sizeof buf);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    np_caption_list_t info;
    buf[7] = NP_CAPTION_KIND_SUBTITLES; /* the same bytes as subtitles: the description is refused */
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_list_check(buf, (size_t)n, &info));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_LIST_KIND, info.error);
    TEST_ASSERT_EQUAL_UINT32(NP_CAPTION_LIST_HDR, info.bad_offset);
    size_t off = NP_CAPTION_LIST_HDR;
    np_caption_cue_t r;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_cue_next(buf, (size_t)n, &off, &r));
    buf[7] = 5;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_list_check(buf, (size_t)n, &info));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_LIST_HEADER, info.error);
    TEST_ASSERT_EQUAL_UINT32(7, info.bad_offset);
    buf[7] = NP_CAPTION_KIND_AD;
    buf[NP_CAPTION_LIST_HDR + 8] = 4;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_list_check(buf, (size_t)n, &info));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_LIST_KIND, info.error);
}

/* The AD session's SDP: a=x-cc:ad, read back; the kind is case-sensitive; an audio reader refuses it. */
static void test_ad_caption_sdp(void)
{
    np_caption_sdp_params_t p = {.session = 3, .session_version = 1, .origin_ip = HUB_IP, .label = "EL AD",
                                 .group = np_default_caption_sessions[2].group, .ttl = 1,
                                 .port = np_default_caption_sessions[2].port, .kind = NP_CAPTION_KIND_AD,
                                 .lang = "ell", .film = 7, .hash = 0xabcull, .size = 278};
    char sdp[NP_SAP_MAX_LEN];
    int n = np_caption_sdp_build(&p, sdp, sizeof sdp);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_NOT_NULL(strstr(sdp, "\r\na=x-cc:ad ell 7 0000000000000abc 278 1\r\n"));
    np_caption_desc_t d;
    TEST_ASSERT_EQUAL_INT(0, np_caption_sdp_parse(sdp, (size_t)n, &d));
    TEST_ASSERT_EQUAL_UINT8(NP_CAPTION_KIND_AD, d.kind);
    TEST_ASSERT_EQUAL_STRING("EL AD", d.label);
    TEST_ASSERT_EQUAL_STRING("el", d.lang_tag);
    np_sdp_desc_t a;
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_sdp_parse(sdp, (size_t)n, &a));
    char *k = strstr(sdp, "x-cc:ad");
    k[5] = 'A', k[6] = 'D';
    TEST_ASSERT_EQUAL_INT(NP_ERR_MALFORMED, np_caption_sdp_parse(sdp, (size_t)n, &d));
    p.hash = 0, p.size = 0, p.film = 0; /* an AD session always has a list */
    TEST_ASSERT_EQUAL_INT(NP_ERR_INVALID, np_caption_sdp_build(&p, sdp, sizeof sdp));
}

void run_net_proto_caption_tests(void)
{
    RUN_TEST(test_crc32_check_value);
    RUN_TEST(test_list_roundtrip);
    RUN_TEST(test_list_errors);
    RUN_TEST(test_list_text_rules);
    RUN_TEST(test_list_max_size);
    RUN_TEST(test_pieces_count);
    RUN_TEST(test_piece_roundtrip_and_errors);
    RUN_TEST(test_assembler);
    RUN_TEST(test_timeline_roundtrip_and_errors);
    RUN_TEST(test_film_clock);
    RUN_TEST(test_live_roundtrip_and_errors);
    RUN_TEST(test_caption_sdp_doc_example);
    RUN_TEST(test_caption_sdp_live_and_limits);
    RUN_TEST(test_caption_sdp_parse_rules);
    RUN_TEST(test_default_sessions);
    RUN_TEST(test_direct_cc_bytes);
    RUN_TEST(test_direct_cc_grant_and_push);
    RUN_TEST(test_caption_names);
    RUN_TEST(test_ad_list_roundtrip);
    RUN_TEST(test_ad_kind_rules);
    RUN_TEST(test_ad_caption_sdp);
}
