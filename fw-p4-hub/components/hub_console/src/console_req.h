/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_req - one request line of the laptop cable (docs/control-api.md "Laptop cable"):
 *
 *     <method> <path>[?query] [<form body>]
 *
 * e.g. "POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1". The query and the body are
 * URL-encoded as in HTTP ('+' is a space, %XX a byte); the path is percent-decoded. Parsed in place:
 * the request points into the line. Pure C, host-tested.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONSOLE_REQ_MAX_FIELDS 16 /* the query's */
#define CONSOLE_REQ_MAX_FORM   32 /* the form body's: now_playing has 16, and a newer player may send more (2026-10-02) */

typedef struct {
    const char *key;
    const char *val;
} console_field_t;

typedef enum {
    CONSOLE_GET = 0,
    CONSOLE_POST,
} console_method_t;

typedef struct {
    console_method_t method;
    const char *path; /* decoded, starts with '/' */
    console_field_t query[CONSOLE_REQ_MAX_FIELDS];
    size_t n_query;
    console_field_t form[CONSOLE_REQ_MAX_FORM];
    size_t n_form;
} console_req_t;

/**
 * Parse `line` (without its newline; a trailing '\r' or spaces are ignored) in place.
 * @return NULL on success, else a sentence for a BAD_REQUEST answer
 */
const char *console_req_parse(char *line, console_req_t *out);

/** The value of `key`, the last one when it is repeated (as HTTP form parsers do), or NULL. */
const char *console_req_field(const console_field_t *f, size_t n, const char *key);

/** A strict decimal integer: an optional '-' and 1..9 digits, nothing else. */
bool console_req_int(const char *s, int *out);

#ifdef __cplusplus
}
#endif
