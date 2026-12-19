/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * json_w - a small JSON writer into a fixed buffer (the hub only writes JSON, docs/control-api.md).
 *
 * No allocation, no floating-point printf: numbers with decimals are written as fixed point. Commas
 * and nesting are tracked by the writer, so callers only say what comes next. When the buffer is too
 * small the writer stops writing and json_w_ok() turns false; the text is then incomplete.
 * Pure C, host-tested (test/test_hub_console.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JSON_W_MAX_DEPTH 12

typedef struct {
    char *buf;
    size_t cap;  /* bytes available, a terminating NUL included */
    size_t len;  /* bytes written, without the NUL */
    bool overflow;
    bool after_key;
    uint8_t depth;
    bool first[JSON_W_MAX_DEPTH + 1]; /* no element written yet at this depth */
} json_w_t;

/** Start writing into buf (cap bytes, >= 1). */
void json_w_init(json_w_t *w, char *buf, size_t cap);

void json_w_obj_begin(json_w_t *w);
void json_w_obj_end(json_w_t *w);
void json_w_arr_begin(json_w_t *w);
void json_w_arr_end(json_w_t *w);

/** An object key; the next call writes its value. */
void json_w_key(json_w_t *w, const char *key);

/** A string, escaped; NULL writes null. Bytes >= 0x80 pass through (UTF-8). */
void json_w_str(json_w_t *w, const char *s);
void json_w_int(json_w_t *w, int64_t v);
void json_w_bool(json_w_t *w, bool v);
void json_w_null(json_w_t *w);

/** v with `decimals` digits after the point (0..6), rounded half away from zero; null if not finite. */
void json_w_fixed(json_w_t *w, double v, unsigned decimals);

/* key + value in one call */
void json_w_kstr(json_w_t *w, const char *key, const char *s);
void json_w_kint(json_w_t *w, const char *key, int64_t v);
void json_w_kbool(json_w_t *w, const char *key, bool v);
void json_w_knull(json_w_t *w, const char *key);
void json_w_kfixed(json_w_t *w, const char *key, double v, unsigned decimals);

/** A string written in parts (a text longer than the buffer, sent in pieces): the opening quote,
 *  then the first n bytes of s escaped (a NUL ends them earlier), then the closing quote. */
void json_w_str_begin(json_w_t *w);
void json_w_str_part(json_w_t *w, const char *s, size_t n);
void json_w_str_end(json_w_t *w);

/** Bytes that can still be written (0 after an overflow). */
size_t json_w_room(const json_w_t *w);

/** An answer sent in pieces: the caller has sent buf[0..len); write on from the start of the buffer,
 *  with the nesting and commas carried on. Nothing changes after an overflow. */
void json_w_restart(json_w_t *w);

/** True while everything fitted and every begin had its end (the text is complete JSON). */
bool json_w_ok(const json_w_t *w);

#ifdef __cplusplus
}
#endif
