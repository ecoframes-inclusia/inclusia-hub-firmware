/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * json_w - see json_w.h.
 */
#include "json_w.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static void put(json_w_t *w, const char *s, size_t n)
{
    if (w->overflow) {
        return;
    }
    if (w->len + n + 1 > w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

static void putc_(json_w_t *w, char c)
{
    put(w, &c, 1);
}

static void put_u64(json_w_t *w, uint64_t u)
{
    char tmp[21];
    size_t i = sizeof tmp;
    do {
        tmp[--i] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u != 0 && i > 0);
    put(w, tmp + i, sizeof tmp - i);
}

/* A comma between elements; nothing after a key or before the first element. */
static void before_value(json_w_t *w)
{
    if (w->after_key) {
        w->after_key = false;
        return;
    }
    if (w->depth > 0) {
        if (!w->first[w->depth]) {
            putc_(w, ',');
        }
        w->first[w->depth] = false;
    }
}

void json_w_init(json_w_t *w, char *buf, size_t cap)
{
    memset(w, 0, sizeof *w);
    w->buf = buf;
    w->cap = cap;
    if (cap > 0) {
        buf[0] = '\0';
    } else {
        w->overflow = true;
    }
}

static void open_(json_w_t *w, char c)
{
    before_value(w);
    putc_(w, c);
    if (w->depth >= JSON_W_MAX_DEPTH) {
        w->overflow = true; /* too deep: mark the text unusable */
        return;
    }
    w->depth++;
    w->first[w->depth] = true;
}

static void close_(json_w_t *w, char c)
{
    if (w->depth == 0) {
        w->overflow = true;
        return;
    }
    w->depth--;
    w->after_key = false;
    putc_(w, c);
}

void json_w_obj_begin(json_w_t *w)
{
    open_(w, '{');
}

void json_w_obj_end(json_w_t *w)
{
    close_(w, '}');
}

void json_w_arr_begin(json_w_t *w)
{
    open_(w, '[');
}

void json_w_arr_end(json_w_t *w)
{
    close_(w, ']');
}

/* The bytes s[0..n) escaped, without quotes; a NUL byte ends them earlier. */
static void put_escaped_part(json_w_t *w, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    for (const unsigned char *p = (const unsigned char *)s; n > 0 && *p != '\0'; p++, n--) {
        const unsigned char c = *p;
        switch (c) {
            case '"':
                put(w, "\\\"", 2);
                break;
            case '\\':
                put(w, "\\\\", 2);
                break;
            case '\n':
                put(w, "\\n", 2);
                break;
            case '\r':
                put(w, "\\r", 2);
                break;
            case '\t':
                put(w, "\\t", 2);
                break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    const char u[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
                    put(w, u, sizeof u);
                } else {
                    putc_(w, (char)c);
                }
                break;
        }
    }
}

static void put_escaped(json_w_t *w, const char *s)
{
    putc_(w, '"');
    put_escaped_part(w, s, SIZE_MAX);
    putc_(w, '"');
}

void json_w_key(json_w_t *w, const char *key)
{
    before_value(w);
    put_escaped(w, key);
    putc_(w, ':');
    w->after_key = true;
}

void json_w_str(json_w_t *w, const char *s)
{
    if (s == NULL) {
        json_w_null(w);
        return;
    }
    before_value(w);
    put_escaped(w, s);
}

void json_w_int(json_w_t *w, int64_t v)
{
    before_value(w);
    if (v < 0) {
        putc_(w, '-');
        put_u64(w, (uint64_t)(-(v + 1)) + 1u);
    } else {
        put_u64(w, (uint64_t)v);
    }
}

void json_w_bool(json_w_t *w, bool v)
{
    before_value(w);
    if (v) {
        put(w, "true", 4);
    } else {
        put(w, "false", 5);
    }
}

void json_w_null(json_w_t *w)
{
    before_value(w);
    put(w, "null", 4);
}

void json_w_fixed(json_w_t *w, double v, unsigned decimals)
{
    if (decimals > 6) {
        decimals = 6;
    }
    uint64_t scale = 1;
    for (unsigned i = 0; i < decimals; i++) {
        scale *= 10u;
    }
    const double s = v * (double)scale;
    if (!isfinite(s) || s > 9.0e18 || s < -9.0e18) {
        json_w_null(w);
        return;
    }
    const bool neg = s < 0;
    const uint64_t u = (uint64_t)(neg ? -s + 0.5 : s + 0.5);
    before_value(w);
    if (neg && u != 0) {
        putc_(w, '-');
    }
    put_u64(w, u / scale);
    if (decimals > 0) {
        char frac[6];
        uint64_t f = u % scale;
        for (unsigned i = decimals; i > 0; i--) {
            frac[i - 1] = (char)('0' + (f % 10u));
            f /= 10u;
        }
        putc_(w, '.');
        put(w, frac, decimals);
    }
}

void json_w_kstr(json_w_t *w, const char *key, const char *s)
{
    json_w_key(w, key);
    json_w_str(w, s);
}

void json_w_kint(json_w_t *w, const char *key, int64_t v)
{
    json_w_key(w, key);
    json_w_int(w, v);
}

void json_w_kbool(json_w_t *w, const char *key, bool v)
{
    json_w_key(w, key);
    json_w_bool(w, v);
}

void json_w_knull(json_w_t *w, const char *key)
{
    json_w_key(w, key);
    json_w_null(w);
}

void json_w_kfixed(json_w_t *w, const char *key, double v, unsigned decimals)
{
    json_w_key(w, key);
    json_w_fixed(w, v, decimals);
}

void json_w_str_begin(json_w_t *w)
{
    before_value(w);
    putc_(w, '"');
}

void json_w_str_part(json_w_t *w, const char *s, size_t n)
{
    put_escaped_part(w, s, n);
}

void json_w_str_end(json_w_t *w)
{
    putc_(w, '"');
}

size_t json_w_room(const json_w_t *w)
{
    return w->overflow || w->len + 1 >= w->cap ? 0 : w->cap - w->len - 1;
}

void json_w_restart(json_w_t *w)
{
    if (!w->overflow) {
        w->len = 0;
        w->buf[0] = '\0';
    }
}

bool json_w_ok(const json_w_t *w)
{
    return !w->overflow && w->depth == 0 && !w->after_key;
}
