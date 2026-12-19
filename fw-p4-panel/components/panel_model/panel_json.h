/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_json - a small JSON reader for the control API's answers: no allocation, no copies, no NUL needed, every access
 * bounds-checked. A value is a span of the answer's text; lookups walk the text. pj_doc() checks a whole answer once,
 * so nothing after it can run off the end, and the other calls still answer "not there" for anything unexpected: a
 * field of another type, a null or a key that is missing are all the same to the model (the API grows by additions, and
 * hub and panel update apart). Private to panel_model.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *p;   /* the value's first character; NULL = no value (any call on it answers "not there") */
    const char *end; /* one past its last character */
} pj_t;

typedef struct {
    const char *at;  /* the next element or key */
    const char *end; /* the array's or object's closing character */
} pj_iter_t;

/** Check a whole answer: one valid JSON value, nothing but whitespace after it, nesting at most PJ_DEPTH_MAX. */
#define PJ_DEPTH_MAX 16
bool pj_doc(const char *text, size_t len, pj_t *out);

/** The member `key` of object `obj` (an escaped key never matches). false: no such member, or obj is no object. */
bool pj_get(const pj_t *obj, const char *key, pj_t *out);

bool pj_is_null(const pj_t *v);
bool pj_is_obj(const pj_t *v);
bool pj_is_arr(const pj_t *v);

/** Walk an array: pj_iter(&arr, &it), then while (pj_next(&it, &element)). No array: no elements. */
void pj_iter(const pj_t *arr, pj_iter_t *it);
bool pj_next(pj_iter_t *it, pj_t *out);

/** The element count of an array; 0 for anything else. */
size_t pj_len(const pj_t *arr);

/** A number, or a string that holds one (some of the hub's numbers come as strings). false for anything else. */
bool pj_num(const pj_t *v, double *out);

/** A bool. false for anything else. */
bool pj_bool(const pj_t *v, bool *out);

/** A string, unescaped, always NUL-terminated (cap > 0), cut on a UTF-8 character's edge. false (out "") if no string. */
bool pj_str(const pj_t *v, char *out, size_t cap);

/** Whether a string value equals `s`, after unescaping (the names the API uses have no escapes; this allows them). */
bool pj_str_is(const pj_t *v, const char *s);

/** Key lookups with a default: missing, null or another type gives `dflt`. */
double pj_get_num(const pj_t *obj, const char *key, double dflt);
int64_t pj_get_int(const pj_t *obj, const char *key, int64_t dflt);
bool pj_get_bool(const pj_t *obj, const char *key, bool dflt);
/** out "" when missing. */
void pj_get_str(const pj_t *obj, const char *key, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
