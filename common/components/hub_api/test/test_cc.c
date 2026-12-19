/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Captions on phones (control-api.md "Captions on phones", ADR-0026; added 2026-10-07): the fields, base64url, the
 * cue list's structure, the upload, the rule during a film, the timeline and the film position in now_playing. */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

/* ---- a form of fields for the parsers ---- */

typedef struct {
    const char *k[24];
    const char *v[24];
    int n;
} form_t;

static const char *form_get(void *ctx, const char *key)
{
    const form_t *f = ctx;
    for (int i = 0; i < f->n; i++) {
        if (strcmp(f->k[i], key) == 0) {
            return f->v[i];
        }
    }
    return NULL;
}

static void form_set(form_t *f, const char *k, const char *v)
{
    for (int i = 0; i < f->n; i++) {
        if (strcmp(f->k[i], k) == 0) {
            f->v[i] = v;
            return;
        }
    }
    f->k[f->n] = k;
    f->v[f->n++] = v;
}

/* ---- a cue list writer (the player's side) ---- */

static size_t put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
    return 4;
}

static size_t list_header(uint8_t *b, const char *lang, uint8_t kind, uint32_t film, uint32_t count)
{
    memcpy(b, "ACU\x01", 4);
    memcpy(b + 4, lang, 3);
    b[7] = kind;
    put32(b + 8, film);
    put32(b + 12, count);
    return 16;
}

static size_t cue(uint8_t *b, uint32_t start, uint32_t end, uint8_t kind, const char *sp, const char *l1,
                  const char *l2)
{
    put32(b, start);
    put32(b + 4, end);
    b[8] = kind;
    b[9] = (uint8_t)strlen(sp);
    b[10] = (uint8_t)strlen(l1);
    b[11] = (uint8_t)strlen(l2);
    size_t o = 12;
    memcpy(b + o, sp, strlen(sp));
    o += strlen(sp);
    memcpy(b + o, l1, strlen(l1));
    o += strlen(l1);
    memcpy(b + o, l2, strlen(l2));
    return o + strlen(l2);
}

static size_t two_cues(uint8_t *b)
{
    size_t n = list_header(b, "ell", HUB_API_CC_SUBTITLES, 7, 2);
    n += cue(b + n, 1000, 3500, 0, "", "Καλησπέρα.", "");
    n += cue(b + n, 4000, 6000, 1, "ΑΝΝΑ", "[χτυπά η πόρτα]", "Ποιος είναι;");
    return n;
}

static void test_cc_names_and_b64(void)
{
    TEST_ASSERT_EQUAL_STRING("subtitles", hub_api_cc_kind_name(1));
    TEST_ASSERT_EQUAL_STRING("sdh", hub_api_cc_kind_name(2));
    TEST_ASSERT_EQUAL_STRING("live", hub_api_cc_kind_name(3));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_cc_kind_name(0));
    TEST_ASSERT_EQUAL_STRING("music", hub_api_cc_cue_kind_name(2));
    TEST_ASSERT_EQUAL_STRING("waiting", hub_api_cc_air_name(0));
    TEST_ASSERT_EQUAL_STRING("on_air", hub_api_cc_air_name(1));
    TEST_ASSERT_EQUAL_STRING("play_now", hub_api_cc_reason_name(HUB_API_CC_PLAY_NOW));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_cc_reason_name(7));
    TEST_ASSERT_EQUAL_STRING("paused", hub_api_cc_state_name(2));
    TEST_ASSERT_EQUAL_STRING("FILM_PLAYING", hub_api_err_name(HUB_API_ERR_FILM_PLAYING));
    TEST_ASSERT_EQUAL_INT(409, hub_api_err_http(HUB_API_ERR_FILM_PLAYING));
    TEST_ASSERT_EQUAL_STRING(HUB_API_CC_FILM_TEXT, hub_api_err_text(HUB_API_ERR_FILM_PLAYING));
    hub_api_cmd_t c;
    TEST_ASSERT_TRUE(hub_api_cmd_parse("caption_upload", &c));
    TEST_ASSERT_EQUAL_INT(HUB_API_CMD_CAPTION_UPLOAD, c);
    TEST_ASSERT_TRUE(hub_api_cmd_parse("caption_live", &c));
    TEST_ASSERT_EQUAL_STRING("caption_delete", hub_api_cmd_name(HUB_API_CMD_CAPTION_DELETE));

    /* RFC 4648 test vectors, the url alphabet, no padding */
    static const char *const want[] = {"", "Zg", "Zm8", "Zm9v", "Zm9vYg", "Zm9vYmE", "Zm9vYmFy"};
    char out[32];
    uint8_t back[16];
    for (int n = 0; n <= 6; n++) {
        TEST_ASSERT_EQUAL_INT((int)strlen(want[n]), hub_api_b64url_encode((const uint8_t *)"foobar", (size_t)n, out, sizeof out));
        TEST_ASSERT_EQUAL_STRING(want[n], out);
        TEST_ASSERT_EQUAL_INT(n, hub_api_b64url_decode(want[n], back, sizeof back));
        if (n > 0) {
            TEST_ASSERT_EQUAL_MEMORY("foobar", back, (size_t)n);
        }
    }
    const uint8_t hi[3] = {0xFB, 0xFF, 0xBF};
    TEST_ASSERT_EQUAL_INT(4, hub_api_b64url_encode(hi, 3, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("-_-_", out);
    TEST_ASSERT_EQUAL_INT(-1, hub_api_b64url_decode("Zm9v+g", back, sizeof back)); /* not the url alphabet */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_b64url_decode("Zm9vY", back, sizeof back));  /* 1 extra character */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_b64url_decode("Zm9vYmFy", back, 5));         /* too long for cap */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_b64url_encode(hi, 3, out, 4));
    /* a full chunk encodes into 10 923 characters */
    static uint8_t chunk[HUB_API_CC_CHUNK_MAX];
    static char text[12000];
    TEST_ASSERT_EQUAL_INT(10923, hub_api_b64url_encode(chunk, sizeof chunk, text, sizeof text));
}

static void test_cc_list_info(void)
{
    static uint8_t b[1024];
    size_t n = two_cues(b), off = 99;
    hub_api_cc_info_t info;
    TEST_ASSERT_NULL(hub_api_cc_list_info(b, n, &info, &off));
    TEST_ASSERT_EQUAL_STRING("ell", info.lang);
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_SUBTITLES, info.kind);
    TEST_ASSERT_EQUAL_UINT(7, info.film);
    TEST_ASSERT_EQUAL_UINT(2, info.cues);
    TEST_ASSERT_EQUAL_UINT(1000, info.first_ms);
    TEST_ASSERT_EQUAL_UINT(6000, info.last_ms);
    TEST_ASSERT_EQUAL_UINT(0, off);
    /* an empty list is a list */
    size_t e = list_header(b, "eng", HUB_API_CC_SDH, 3, 0);
    TEST_ASSERT_NULL(hub_api_cc_list_info(b, e, &info, NULL));
    TEST_ASSERT_EQUAL_UINT(0, info.cues);

    n = two_cues(b);
    TEST_ASSERT_EQUAL_STRING("size", hub_api_cc_list_info(b, 15, NULL, &off));
    TEST_ASSERT_EQUAL_STRING("trailing", hub_api_cc_list_info(b, n + 1, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(n, off);
    TEST_ASSERT_EQUAL_STRING("truncated", hub_api_cc_list_info(b, n - 1, NULL, &off));
    b[3] = 2;
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    b[3] = 1;
    b[7] = 3;
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    b[7] = 1;
    put32(b + 8, 0);
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    put32(b + 8, 7);
    b[4] = 'E';
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    b[4] = 'e';
    put32(b + 16 + 4, 1000); /* end = start */
    TEST_ASSERT_EQUAL_STRING("times", hub_api_cc_list_info(b, n, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(16, off);

    /* starts out of order; a cue kind of 3; an empty first line; a control character; an overlong form */
    n = list_header(b, "ell", 1, 7, 2);
    n += cue(b + n, 5000, 6000, 0, "", "b", "");
    n += cue(b + n, 4000, 7000, 0, "", "a", "");
    TEST_ASSERT_EQUAL_STRING("order", hub_api_cc_list_info(b, n, NULL, &off));
    n = list_header(b, "ell", 1, 7, 1);
    n += cue(b + n, 0, 1, 3, "", "a", "");
    TEST_ASSERT_EQUAL_STRING("kind", hub_api_cc_list_info(b, n, NULL, &off));
    n = list_header(b, "ell", 1, 7, 1);
    n += cue(b + n, 0, 1, 0, "", "", "x");
    TEST_ASSERT_EQUAL_STRING("text", hub_api_cc_list_info(b, n, NULL, &off));
    n = list_header(b, "ell", 1, 7, 1);
    n += cue(b + n, 0, 1, 0, "", "a\tb", "");
    TEST_ASSERT_EQUAL_STRING("text", hub_api_cc_list_info(b, n, NULL, &off));
    n = list_header(b, "ell", 1, 7, 1);
    n += cue(b + n, 0, 1, 0, "", "\xC0\xAF", "");
    TEST_ASSERT_EQUAL_STRING("text", hub_api_cc_list_info(b, n, NULL, &off));
    n = list_header(b, "ell", 1, 7, 1);
    n += cue(b + n, 0, 1, 0, "", "\xE2\x80\xA8", ""); /* U+2028 */
    TEST_ASSERT_EQUAL_STRING("text", hub_api_cc_list_info(b, n, NULL, &off));
    /* overlapping cues are allowed (two speakers at once) */
    n = list_header(b, "ell", 1, 7, 2);
    n += cue(b + n, 1000, 5000, 0, "", "a", "");
    n += cue(b + n, 1000, 3000, 0, "", "b", "");
    TEST_ASSERT_NULL(hub_api_cc_list_info(b, n, NULL, &off));
}

/* An audio description list (kind 4 ad, added 2026-10-29): description cues (kind 3) only there. */
static void test_cc_ad_list(void)
{
    TEST_ASSERT_EQUAL_STRING("ad", hub_api_cc_kind_name(HUB_API_CC_AD));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_cc_kind_name(5));
    TEST_ASSERT_EQUAL_STRING("description", hub_api_cc_cue_kind_name((int)HUB_API_CC_CUE_DESCRIPTION));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_cc_cue_kind_name(4));
    static uint8_t b[1024];
    size_t off = 99;
    hub_api_cc_info_t info;
    /* a plain .ad.srt: every cue a description */
    size_t n = list_header(b, "ell", HUB_API_CC_AD, 7, 2);
    n += cue(b + n, 2000, 5000, 3, "", "Μια γυναίκα ανοίγει την πόρτα.", "");
    n += cue(b + n, 9000, 12000, 3, "", "Βρέχει.", "");
    TEST_ASSERT_NULL(hub_api_cc_list_info(b, n, &info, &off));
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_AD, info.kind);
    TEST_ASSERT_EQUAL_UINT(2, info.cues);
    TEST_ASSERT_EQUAL_STRING("ell", info.lang);
    /* a deaf-blind script: dialogue, sound and music cues mixed with the descriptions */
    n = list_header(b, "eng", HUB_API_CC_AD, 7, 4);
    n += cue(b + n, 1000, 2000, 0, "ANNA", "Who is it?", "");
    n += cue(b + n, 1500, 2500, 1, "", "[door slams]", "");
    n += cue(b + n, 3000, 4000, 2, "", "♪", ""); /* the music note */
    n += cue(b + n, 4000, 6000, 3, "", "Anna runs to the window.", "");
    TEST_ASSERT_NULL(hub_api_cc_list_info(b, n, &info, NULL));
    TEST_ASSERT_EQUAL_UINT(4, info.cues);
    /* a cue kind past description, in an AD list */
    n = list_header(b, "ell", HUB_API_CC_AD, 7, 1);
    n += cue(b + n, 0, 1, 4, "", "a", "");
    TEST_ASSERT_EQUAL_STRING("kind", hub_api_cc_list_info(b, n, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(16 + 8, off);
    /* a description cue in a subtitles or sdh list: "kind" at the cue's kind byte */
    for (uint8_t k = HUB_API_CC_SUBTITLES; k <= HUB_API_CC_SDH; k++) {
        n = list_header(b, "ell", k, 7, 2);
        n += cue(b + n, 0, 1000, 0, "", "a", "");
        const size_t second = n;
        n += cue(b + n, 2000, 3000, 3, "", "b", "");
        TEST_ASSERT_EQUAL_STRING("kind", hub_api_cc_list_info(b, n, NULL, &off));
        TEST_ASSERT_EQUAL_UINT(second + 8, off);
    }
    /* header kinds: 3 (live) is never a list, 5 unknown */
    n = list_header(b, "ell", HUB_API_CC_LIVE, 7, 0);
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(7, off);
    n = list_header(b, "ell", 5, 7, 0);
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(7, off);
    /* an AD list's film 0 */
    n = list_header(b, "ell", HUB_API_CC_AD, 0, 0);
    TEST_ASSERT_EQUAL_STRING("header", hub_api_cc_list_info(b, n, NULL, &off));
    TEST_ASSERT_EQUAL_UINT(8, off);
}

static void test_cc_parse(void)
{
    static uint8_t buf[HUB_API_CC_CHUNK_MAX];
    hub_api_cc_req_t rq;
    const char *field;
    char msg[96];
    form_t f = {.n = 0};
    form_set(&f, "session", "1");
    form_set(&f, "label", "Ελληνικά");
    form_set(&f, "size", "85320");
    form_set(&f, "hash", "1f2e3d4c5b6a7980");
    form_set(&f, "offset", "8192");
    form_set(&f, "data", "Zm9vYmFy");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK,
                          hub_api_cc_parse(HUB_API_CMD_CAPTION_UPLOAD, &rq, buf, sizeof buf, form_get, &f, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(1, rq.session);
    TEST_ASSERT_EQUAL_STRING("Ελληνικά", rq.label);
    TEST_ASSERT_EQUAL_UINT(85320, rq.size);
    TEST_ASSERT_TRUE(rq.hash == 0x1f2e3d4c5b6a7980ULL);
    TEST_ASSERT_EQUAL_UINT(8192, rq.offset);
    TEST_ASSERT_EQUAL_UINT(6, rq.data_len);
    TEST_ASSERT_EQUAL_MEMORY("foobar", rq.data, 6);

    static const struct {
        const char *k, *v, *field, *msg;
    } bad[] = {
        {"session", "9", "session", "session: 1..8"},
        {"session", "all", "session", "session: 1..8"},
        {"label", "", "label", "label: 1..64 bytes of UTF-8 text"},
        {"label", "a\nb", "label", "label: 1..64 bytes of UTF-8 text"},
        {"size", "15", "size", "size: 16..204800"},
        {"size", "204801", "size", "size: 16..204800"},
        {"hash", "1F2E3D4C5B6A7980", "hash", "hash: 16 hex digits"},
        {"hash", "0000000000000000", "hash", "hash: 16 hex digits"},
        {"hash", "1f2e", "hash", "hash: 16 hex digits"},
        {"offset", "100", "offset", "offset: a multiple of 8192 below size"},
        {"offset", "-8192", "offset", "offset: a multiple of 8192 below size"},
        {"data", "Zm9v+g", "data", "data: base64url, at most 8192 bytes"},
        {"data", "", "data", "data: base64url, at most 8192 bytes"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        form_t g = f;
        form_set(&g, bad[i].k, bad[i].v);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_API_ERR_BAD_ARG,
                                      hub_api_cc_parse(HUB_API_CMD_CAPTION_UPLOAD, &rq, buf, sizeof buf, form_get, &g,
                                                       &field, msg, sizeof msg),
                                      bad[i].msg);
        TEST_ASSERT_EQUAL_STRING(bad[i].field, field);
        TEST_ASSERT_EQUAL_STRING(bad[i].msg, msg);
    }

    /* delete: a session or all */
    form_t d = {.n = 0};
    form_set(&d, "session", "all");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_parse(HUB_API_CMD_CAPTION_DELETE, &rq, buf, sizeof buf, form_get, &d,
                                                       &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(0, rq.session);
    form_set(&d, "session", "0");
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_parse(HUB_API_CMD_CAPTION_DELETE, &rq, buf, sizeof buf,
                                                                form_get, &d, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("session: 1..8 or all", msg);

    /* live */
    form_t l = {.n = 0};
    form_set(&l, "session", "3");
    form_set(&l, "line1", "Καλώς ήρθατε στο EcoFrames.");
    form_set(&l, "kind", "music");
    form_set(&l, "show_ms", "8000");
    form_set(&l, "lang", "ell");
    form_set(&l, "label", "Ζωντανά");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_parse(HUB_API_CMD_CAPTION_LIVE, &rq, buf, sizeof buf, form_get, &l,
                                                       &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("Καλώς ήρθατε στο EcoFrames.", rq.line1);
    TEST_ASSERT_EQUAL_UINT(2, rq.cue_kind);
    TEST_ASSERT_EQUAL_UINT(8000, rq.show_ms);
    TEST_ASSERT_EQUAL_STRING("ell", rq.lang);
    TEST_ASSERT_FALSE(rq.clear);
    static const struct {
        const char *k, *v, *msg;
    } lbad[] = {
        {"line1", "", "line1: 1..200 bytes of UTF-8 text"},
        {"kind", "noise", "kind: dialogue, sound or music"},
        {"kind", "description", "kind: dialogue, sound or music"}, /* no AD in a live cue (2026-10-29) */
        {"show_ms", "600001", "show_ms: 0..600000"},
        {"lang", "EL", "lang: 3 lowercase letters (ISO 639-3)"},
        {"clear", "2", "clear: 0 or 1"},
    };
    for (size_t i = 0; i < sizeof lbad / sizeof lbad[0]; i++) {
        form_t g = l;
        form_set(&g, lbad[i].k, lbad[i].v);
        TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_parse(HUB_API_CMD_CAPTION_LIVE, &rq, buf, sizeof buf,
                                                                    form_get, &g, &field, msg, sizeof msg));
        TEST_ASSERT_EQUAL_STRING(lbad[i].msg, msg);
    }
    form_t c = {.n = 0};
    form_set(&c, "session", "3");
    form_set(&c, "clear", "1");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_parse(HUB_API_CMD_CAPTION_LIVE, &rq, buf, sizeof buf, form_get, &c,
                                                       &field, msg, sizeof msg));
    TEST_ASSERT_TRUE(rq.clear);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_NOT_FOUND, hub_api_cc_parse(HUB_API_CMD_START, &rq, buf, sizeof buf, form_get,
                                                                  &c, &field, msg, sizeof msg));
}

static hub_api_cc_req_t chunk_of(const uint8_t *list, uint32_t size, uint32_t offset)
{
    hub_api_cc_req_t rq;
    memset(&rq, 0, sizeof rq);
    rq.session = 2;
    strcpy(rq.label, "Greek");
    rq.size = size;
    rq.hash = 0x0102030405060708ULL;
    rq.offset = offset;
    rq.data = list + offset;
    rq.data_len = size - offset < HUB_API_CC_CHUNK_MAX ? size - offset : HUB_API_CC_CHUNK_MAX;
    return rq;
}

static void test_cc_upload(void)
{
    static uint8_t list[20000], buf[HUB_API_CC_LIST_MAX];
    for (size_t i = 0; i < sizeof list; i++) {
        list[i] = (uint8_t)(i * 7u);
    }
    hub_api_cc_upload_t u;
    memset(&u, 0, sizeof u);
    u.buf = buf;
    u.cap = sizeof buf;
    hub_api_cc_chunk_t res;
    const char *field;
    char msg[96];
    const uint32_t size = 20000; /* 8192 + 8192 + 3616 */

    hub_api_cc_req_t rq = chunk_of(list, size, 8192);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("offset", field); /* no upload yet */
    rq = chunk_of(list, size, 0);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_INT(HUB_API_CC_CHUNK_TAKEN, res);
    TEST_ASSERT_EQUAL_UINT(8192, u.received);
    /* the same chunk again: offset 0 starts again, the same state */
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(8192, u.received);
    /* a skipped chunk names the offset expected */
    rq = chunk_of(list, size, 16384);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("offset: 8192", msg);
    rq = chunk_of(list, size, 8192);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    /* its retry (a lost answer) is ok and changes nothing */
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_INT(HUB_API_CC_CHUNK_REPEAT, res);
    TEST_ASSERT_EQUAL_UINT(16384, u.received);
    /* another session, size, hash or label in the middle */
    rq = chunk_of(list, size, 16384);
    rq.session = 3;
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("session: 2, as at offset 0", msg);
    rq = chunk_of(list, size, 16384);
    rq.hash = 9;
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("hash", field);
    /* a short chunk that is not the last */
    rq = chunk_of(list, size, 16384);
    rq.data_len = 100;
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("data: 8192 bytes, the last chunk the rest", msg);
    /* the last chunk completes it */
    rq = chunk_of(list, size, 16384);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_INT(HUB_API_CC_CHUNK_COMPLETE, res);
    TEST_ASSERT_FALSE(u.active);
    TEST_ASSERT_EQUAL_MEMORY(list, buf, size);
    /* a new offset 0 drops an unfinished upload of another session */
    rq = chunk_of(list, size, 0);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    rq.session = 5;
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(5, u.session);
    /* a list of one chunk */
    rq = chunk_of(list, 100, 0);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_INT(HUB_API_CC_CHUNK_COMPLETE, res);
    /* an offset at or past the size */
    rq = chunk_of(list, 100, 0);
    rq.offset = 8192;
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_cc_upload_chunk(&u, &rq, &res, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("offset", field);
}

static void report(hub_api_np_t *np, const char *state, int32_t countdown, uint32_t film, uint64_t now)
{
    hub_api_np_report_t r;
    form_t f = {.n = 0};
    char cd[16], fm[16];
    snprintf(cd, sizeof cd, "%ld", (long)countdown);
    snprintf(fm, sizeof fm, "%lu", (unsigned long)film);
    form_set(&f, "state", state);
    form_set(&f, "countdown_ms", cd);
    form_set(&f, "position_ms", "3725000");
    if (film != 0) {
        form_set(&f, "film", fm);
    }
    form_set(&f, "epoch", "77");
    form_set(&f, "usb_pos", "178800000");
    form_set(&f, "reason", "seek");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_np_parse(&r, form_get, &f, NULL, NULL, 0));
    uint32_t retry;
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_np_report(np, "lan 10.0.0.2 player/1", &r, now, NULL, &retry, NULL));
}

static void test_cc_rule_and_timeline(void)
{
    static hub_api_np_t np;
    hub_api_np_init(&np);
    uint64_t now = 10000;
    /* no report: any change */
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 7, 7));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(NULL, now, 7, 0));
    hub_api_cc_timeline_t t;
    TEST_ASSERT_FALSE(hub_api_cc_timeline(&np, now, &t));

    /* film 7 plays: its lists stay; the next film's (8) may change in sessions film 7 does not use */
    report(&np, "playing", 0, 7, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 7, 7));
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 7, 0)); /* delete */
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 8, 7));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 0, 8));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 8, 8));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 8, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 0, 0));
    TEST_ASSERT_TRUE(hub_api_cc_timeline(&np, now + 1000, &t));
    TEST_ASSERT_EQUAL_UINT(7, t.film);
    TEST_ASSERT_EQUAL_UINT(1, t.state);
    TEST_ASSERT_EQUAL_UINT(3726000, t.position_ms); /* moved on by the hub's clock */
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_RATE_ONE, t.rate);
    TEST_ASSERT_FALSE(t.approx);
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_SEEK, t.reason);
    TEST_ASSERT_EQUAL_UINT(77, t.epoch);
    TEST_ASSERT_TRUE(t.usb_pos == 178800000ULL);

    /* the film number unknown: no list changes while a film plays */
    now += 1000;
    report(&np, "paused", 0, 0, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 0, 8));
    TEST_ASSERT_TRUE(hub_api_cc_timeline(&np, now, &t));
    TEST_ASSERT_EQUAL_UINT(2, t.state);
    TEST_ASSERT_EQUAL_UINT(0, t.rate);
    /* armed: under 10 s refuses, 10 s or more is between films; holding and stopped too */
    now += 1000;
    report(&np, "armed", 9999, 7, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 7, 7));
    now += 1000;
    report(&np, "armed", 10000, 7, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 7, 7));
    TEST_ASSERT_TRUE(hub_api_cc_timeline(&np, now, &t));
    TEST_ASSERT_EQUAL_UINT(0, t.state);
    TEST_ASSERT_EQUAL_UINT(0, t.film);
    now += 1000;
    report(&np, "blackout", 0, 7, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 7, 7));
    TEST_ASSERT_TRUE(hub_api_cc_timeline(&np, now, &t));
    TEST_ASSERT_EQUAL_UINT(1, t.state); /* BLACKOUT: the sound plays on */
    now += 1000;
    report(&np, "holding", 0, 7, now);
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_cc_change_check(&np, now, 7, 7));
    /* a stale report counts by its last state */
    now += 1000;
    report(&np, "playing", 0, 7, now);
    now += 60000;
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_FILM_PLAYING, hub_api_cc_change_check(&np, now, 7, 7));
    TEST_ASSERT_TRUE(hub_api_cc_timeline(&np, now, &t));
    TEST_ASSERT_TRUE(t.stale);
}

static void test_np_film_position(void)
{
    hub_api_np_report_t r;
    const char *field;
    char msg[96];
    form_t f = {.n = 0};
    form_set(&f, "state", "playing");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_np_parse(&r, form_get, &f, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(0, r.film); /* defaults: none, unknown, normal speed, tick */
    TEST_ASSERT_EQUAL_UINT(0, r.epoch);
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_RATE_ONE, r.rate);
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_TICK, r.reason);
    form_set(&f, "film", "4294967295");
    form_set(&f, "epoch", "3000000001");
    form_set(&f, "usb_pos", "999999999999");
    form_set(&f, "rate", "32768");
    form_set(&f, "reason", "play_now");
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_np_parse(&r, form_get, &f, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_UINT(4294967295u, r.film);
    TEST_ASSERT_EQUAL_UINT(3000000001u, r.epoch);
    TEST_ASSERT_TRUE(r.usb_pos == 999999999999ULL);
    TEST_ASSERT_EQUAL_UINT(32768, r.rate);
    TEST_ASSERT_EQUAL_UINT(HUB_API_CC_PLAY_NOW, r.reason);
    static const struct {
        const char *k, *v, *msg;
    } bad[] = {
        {"film", "4294967296", "film: 1..4294967295"},
        {"epoch", "-1", "epoch: 1..4294967295"},
        {"usb_pos", "1000000000000", "usb_pos: 0..999999999999"},
        {"rate", "524289", "rate: 0..524288"},
        {"reason", "jump", "reason: tick, seek, pause, play, film, play_now or stop"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        form_t g = f;
        form_set(&g, bad[i].k, bad[i].v);
        TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_np_parse(&r, form_get, &g, &field, msg, sizeof msg));
        TEST_ASSERT_EQUAL_STRING(bad[i].msg, msg);
    }
    form_t g = {.n = 0};
    form_set(&g, "state", "playing");
    form_set(&g, "usb_pos", "48000");
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_BAD_ARG, hub_api_np_parse(&r, form_get, &g, &field, msg, sizeof msg));
    TEST_ASSERT_EQUAL_STRING("usb_pos: needs epoch", msg);
}

static void test_cc_journal(void)
{
    hub_api_cc_req_t cc;
    memset(&cc, 0, sizeof cc);
    cc.session = 2;
    cc.size = 85320;
    hub_api_req_t rq = {.cmd = HUB_API_CMD_CAPTION_UPLOAD, .cc = &cc};
    const hub_api_who_t who = {HUB_API_FROM_LAN, "show-player/0.32", "192.168.50.20"};
    char buf[200];
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 show-player/0.32 caption_upload session=2 size=85320 -> STARTED",
                             hub_api_journal_text(&who, &rq, "STARTED", buf, sizeof buf));
    rq.cmd = HUB_API_CMD_CAPTION_DELETE;
    cc.session = 0;
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 show-player/0.32 caption_delete session=all -> OK",
                             hub_api_journal_text(&who, &rq, "OK", buf, sizeof buf));
}

void run_cc_tests(void);
void run_cc_tests(void)
{
    RUN_TEST(test_cc_names_and_b64);
    RUN_TEST(test_cc_list_info);
    RUN_TEST(test_cc_ad_list);
    RUN_TEST(test_cc_parse);
    RUN_TEST(test_cc_upload);
    RUN_TEST(test_cc_rule_and_timeline);
    RUN_TEST(test_np_film_position);
    RUN_TEST(test_cc_journal);
}
