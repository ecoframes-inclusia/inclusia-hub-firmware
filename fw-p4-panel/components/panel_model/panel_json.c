/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_json: see panel_json.h. */
#include "panel_json.h"

#include <math.h>
#include <string.h>

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* One past a string that starts at p (on its opening quote), NULL if it does not close or holds a raw control
 * character or a bad escape. */
static const char *skip_string(const char *p, const char *end)
{
    p++;
    while (p < end) {
        const unsigned char c = (unsigned char)*p;
        if (c == '"') {
            return p + 1;
        }
        if (c < 0x20) {
            return NULL;
        }
        if (c != '\\') {
            p++;
            continue;
        }
        if (p + 1 >= end) {
            return NULL;
        }
        const char e = p[1];
        if (e == 'u') {
            if (end - p < 6) {
                return NULL;
            }
            for (int i = 2; i < 6; i++) {
                if (hex_val(p[i]) < 0) {
                    return NULL;
                }
            }
            p += 6;
        } else if (strchr("\"\\/bfnrt", e) != NULL && e != '\0') {
            p += 2;
        } else {
            return NULL;
        }
    }
    return NULL;
}

static const char *skip_number(const char *p, const char *end)
{
    if (p < end && *p == '-') {
        p++;
    }
    if (p >= end || !is_digit(*p)) {
        return NULL;
    }
    if (*p == '0') {
        p++;
    } else {
        while (p < end && is_digit(*p)) {
            p++;
        }
    }
    if (p < end && *p == '.') {
        p++;
        if (p >= end || !is_digit(*p)) {
            return NULL;
        }
        while (p < end && is_digit(*p)) {
            p++;
        }
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) {
            p++;
        }
        if (p >= end || !is_digit(*p)) {
            return NULL;
        }
        while (p < end && is_digit(*p)) {
            p++;
        }
    }
    return p;
}

static const char *skip_word(const char *p, const char *end, const char *word)
{
    const size_t n = strlen(word);
    return (size_t)(end - p) >= n && memcmp(p, word, n) == 0 ? p + n : NULL;
}

/* One past the value at p, NULL if it is not valid JSON. Recursive, at most PJ_DEPTH_MAX deep. */
static const char *skip_value(const char *p, const char *end, int depth)
{
    if (p >= end || depth > PJ_DEPTH_MAX) {
        return NULL;
    }
    switch (*p) {
        case '"':
            return skip_string(p, end);
        case 't':
            return skip_word(p, end, "true");
        case 'f':
            return skip_word(p, end, "false");
        case 'n':
            return skip_word(p, end, "null");
        case '{':
        case '[': {
            const bool obj = *p == '{';
            const char close = obj ? '}' : ']';
            p = skip_ws(p + 1, end);
            if (p < end && *p == close) {
                return p + 1;
            }
            while (p < end) {
                if (obj) {
                    if (*p != '"' || (p = skip_string(p, end)) == NULL) {
                        return NULL;
                    }
                    p = skip_ws(p, end);
                    if (p >= end || *p != ':') {
                        return NULL;
                    }
                    p = skip_ws(p + 1, end);
                }
                if ((p = skip_value(p, end, depth + 1)) == NULL) {
                    return NULL;
                }
                p = skip_ws(p, end);
                if (p < end && *p == close) {
                    return p + 1;
                }
                if (p >= end || *p != ',') {
                    return NULL;
                }
                p = skip_ws(p + 1, end);
            }
            return NULL;
        }
        default:
            return skip_number(p, end);
    }
}

bool pj_doc(const char *text, size_t len, pj_t *out)
{
    out->p = out->end = NULL;
    if (text == NULL) {
        return false;
    }
    const char *const end = text + len;
    const char *const p = skip_ws(text, end);
    const char *const after = skip_value(p, end, 0);
    if (after == NULL || skip_ws(after, end) != end) {
        return false;
    }
    out->p = p;
    out->end = after;
    return true;
}

bool pj_is_null(const pj_t *v)
{
    return v->p == NULL || *v->p == 'n';
}

bool pj_is_obj(const pj_t *v)
{
    return v->p != NULL && *v->p == '{';
}

bool pj_is_arr(const pj_t *v)
{
    return v->p != NULL && *v->p == '[';
}

/* Inside a checked document no skip below can fail, except when a caller made a span by hand: then "not there". */
void pj_iter(const pj_t *arr, pj_iter_t *it)
{
    it->at = it->end = NULL;
    if (pj_is_arr(arr) || pj_is_obj(arr)) {
        it->at = skip_ws(arr->p + 1, arr->end);
        it->end = arr->end - 1;
    }
}

bool pj_next(pj_iter_t *it, pj_t *out)
{
    out->p = out->end = NULL;
    if (it->at == NULL || it->at >= it->end) {
        return false;
    }
    const char *const after = skip_value(it->at, it->end, 1);
    if (after == NULL) {
        it->at = NULL;
        return false;
    }
    out->p = it->at;
    out->end = after;
    const char *p = skip_ws(after, it->end);
    if (p < it->end && *p == ',') {
        p = skip_ws(p + 1, it->end);
    }
    it->at = p;
    return true;
}

size_t pj_len(const pj_t *arr)
{
    if (!pj_is_arr(arr)) {
        return 0;
    }
    pj_iter_t it;
    pj_t v;
    size_t n = 0;
    pj_iter(arr, &it);
    while (pj_next(&it, &v)) {
        n++;
    }
    return n;
}

bool pj_get(const pj_t *obj, const char *key, pj_t *out)
{
    out->p = out->end = NULL;
    if (!pj_is_obj(obj)) {
        return false;
    }
    const size_t klen = strlen(key);
    const char *const end = obj->end - 1;
    const char *p = skip_ws(obj->p + 1, end);
    while (p < end && *p == '"') {
        const char *const after_key = skip_string(p, end);
        if (after_key == NULL) {
            return false;
        }
        const bool match = (size_t)(after_key - p) == klen + 2 && memcmp(p + 1, key, klen) == 0;
        p = skip_ws(after_key, end);
        if (p >= end || *p != ':') {
            return false;
        }
        p = skip_ws(p + 1, end);
        const char *const after = skip_value(p, end, 1);
        if (after == NULL) {
            return false;
        }
        if (match) {
            out->p = p;
            out->end = after;
            return true;
        }
        p = skip_ws(after, end);
        if (p < end && *p == ',') {
            p = skip_ws(p + 1, end);
        }
    }
    return false;
}

/* A number's text: -?digits(.digits)?([eE][+-]?digits)? By hand: no locale, no NUL needed. */
static bool parse_number(const char *p, const char *end, double *out)
{
    bool neg = false;
    if (p < end && *p == '-') {
        neg = true;
        p++;
    }
    if (p >= end || !is_digit(*p)) {
        return false;
    }
    double v = 0.0;
    while (p < end && is_digit(*p)) {
        v = v * 10.0 + (double)(*p++ - '0');
    }
    if (p < end && *p == '.') {
        p++;
        double scale = 1.0, frac = 0.0;
        while (p < end && is_digit(*p)) {
            frac = frac * 10.0 + (double)(*p++ - '0');
            scale *= 10.0;
        }
        v += frac / scale;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        bool eneg = false;
        if (p < end && (*p == '+' || *p == '-')) {
            eneg = *p == '-';
            p++;
        }
        int e = 0;
        while (p < end && is_digit(*p)) {
            e = e < 400 ? e * 10 + (*p - '0') : e;
            p++;
        }
        v *= pow(10.0, eneg ? -e : e);
    }
    if (p != end) {
        return false; /* a string with something else in it */
    }
    *out = neg ? -v : v;
    return true;
}

bool pj_num(const pj_t *v, double *out)
{
    if (v->p == NULL) {
        return false;
    }
    if (*v->p == '"') {
        return v->end - v->p >= 2 && parse_number(v->p + 1, v->end - 1, out);
    }
    return parse_number(v->p, v->end, out);
}

bool pj_bool(const pj_t *v, bool *out)
{
    if (v->p == NULL || (*v->p != 't' && *v->p != 'f')) {
        return false;
    }
    *out = *v->p == 't';
    return true;
}

static size_t utf8_put(uint32_t cp, char u[4])
{
    if (cp < 0x80) {
        u[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        u[0] = (char)(0xC0 | cp >> 6);
        u[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        u[0] = (char)(0xE0 | cp >> 12);
        u[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        u[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    u[0] = (char)(0xF0 | cp >> 18);
    u[1] = (char)(0x80 | (cp >> 12 & 0x3F));
    u[2] = (char)(0x80 | (cp >> 6 & 0x3F));
    u[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static uint32_t hex4(const char *p)
{
    return (uint32_t)hex_val(p[0]) << 12 | (uint32_t)hex_val(p[1]) << 8 | (uint32_t)hex_val(p[2]) << 4 |
           (uint32_t)hex_val(p[3]);
}

/* The next character of a string's inside into u[]: its bytes, 0 at the end. An escape never runs past end: the span
 * was checked by skip_string, or the escape counts as its own text. */
static size_t next_char(const char **pp, const char *end, char u[4])
{
    const char *p = *pp;
    if (p >= end) {
        return 0;
    }
    if (*p != '\\' || end - p < 2) {
        u[0] = *p;
        *pp = p + 1;
        return 1;
    }
    const char e = p[1];
    if (e == 'u' && end - p >= 6) {
        uint32_t cp = hex4(p + 2);
        p += 6;
        if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            const uint32_t lo = hex4(p + 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p += 6;
            }
        }
        *pp = p;
        return utf8_put(cp, u);
    }
    char c = e;
    switch (e) {
        case 'b':
            c = '\b';
            break;
        case 'f':
            c = '\f';
            break;
        case 'n':
            c = '\n';
            break;
        case 'r':
            c = '\r';
            break;
        case 't':
            c = '\t';
            break;
        default:
            break;
    }
    u[0] = c;
    *pp = p + 2;
    return 1;
}

bool pj_str(const pj_t *v, char *out, size_t cap)
{
    if (cap > 0) {
        out[0] = '\0';
    }
    if (v->p == NULL || *v->p != '"' || cap == 0) {
        return false;
    }
    const char *p = v->p + 1;
    const char *const end = v->end - 1;
    size_t n = 0;
    while (p < end) {
        /* One whole UTF-8 character at a time: a cut never leaves half of one for the screen's font. */
        char u[4];
        size_t k = next_char(&p, end, u);
        if (k == 1 && ((unsigned char)u[0] & 0xC0) == 0xC0) { /* raw UTF-8: its lead byte, then its continuation bytes */
            const unsigned char lead = (unsigned char)u[0];
            const size_t want = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            while (k < want && p < end && ((unsigned char)*p & 0xC0) == 0x80) {
                u[k++] = *p++;
            }
        }
        if (n + k >= cap) {
            break;
        }
        memcpy(out + n, u, k);
        n += k;
    }
    out[n] = '\0';
    return true;
}

bool pj_str_is(const pj_t *v, const char *s)
{
    if (v->p == NULL || *v->p != '"') {
        return false;
    }
    const char *p = v->p + 1;
    const char *const end = v->end - 1;
    while (p < end) {
        char u[4];
        const size_t k = next_char(&p, end, u);
        for (size_t i = 0; i < k; i++) {
            if (*s == '\0' || *s != u[i]) {
                return false;
            }
            s++;
        }
    }
    return *s == '\0';
}

double pj_get_num(const pj_t *obj, const char *key, double dflt)
{
    pj_t v;
    double d;
    return pj_get(obj, key, &v) && pj_num(&v, &d) ? d : dflt;
}

int64_t pj_get_int(const pj_t *obj, const char *key, int64_t dflt)
{
    pj_t v;
    double d;
    if (!pj_get(obj, key, &v) || !pj_num(&v, &d)) {
        return dflt;
    }
    return (int64_t)(d >= 0.0 ? d + 0.5 : d - 0.5);
}

bool pj_get_bool(const pj_t *obj, const char *key, bool dflt)
{
    pj_t v;
    bool b;
    return pj_get(obj, key, &v) && pj_bool(&v, &b) ? b : dflt;
}

void pj_get_str(const pj_t *obj, const char *key, char *out, size_t cap)
{
    pj_t v;
    if (!pj_get(obj, key, &v) || !pj_str(&v, out, cap)) {
        if (cap > 0) {
            out[0] = '\0';
        }
    }
}
