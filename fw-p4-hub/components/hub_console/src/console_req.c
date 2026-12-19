/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_req - see console_req.h.
 */
#include "console_req.h"

#include <string.h>

static int hexval(char c)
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

/* Percent-decode s in place ('+' is a space when plus_is_space). False on a bad escape or a NUL byte. */
static bool decode(char *s, bool plus_is_space)
{
    char *out = s;
    for (const char *p = s; *p != '\0'; p++) {
        char c = *p;
        if (c == '%') {
            const int hi = hexval(p[1]);
            const int lo = hi < 0 ? -1 : hexval(p[2]);
            if (lo < 0) {
                return false;
            }
            c = (char)(hi * 16 + lo);
            if (c == '\0') {
                return false;
            }
            p += 2;
        } else if (c == '+' && plus_is_space) {
            c = ' ';
        }
        *out++ = c;
    }
    *out = '\0';
    return true;
}

/* Split "a=1&b=2" into fields, decoding each key and value. NULL on success, else a message. */
static const char *parse_fields(char *s, console_field_t *f, size_t max, size_t *n)
{
    *n = 0;
    while (s != NULL && *s != '\0') {
        char *next = strchr(s, '&');
        if (next != NULL) {
            *next++ = '\0';
        }
        if (*s != '\0') {
            if (*n >= max) {
                return "Too many fields.";
            }
            char *eq = strchr(s, '=');
            char *val = s + strlen(s); /* "key" alone: an empty value (writable, unlike "") */
            if (eq != NULL) {
                *eq = '\0';
                val = eq + 1;
            }
            if (!decode(s, true) || !decode(val, true)) {
                return "A field is not URL-encoded correctly.";
            }
            f[*n].key = s;
            f[*n].val = val;
            (*n)++;
        }
        s = next;
    }
    return NULL;
}

const char *console_req_parse(char *line, console_req_t *out)
{
    memset(out, 0, sizeof *out);
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ')) {
        line[--len] = '\0';
    }

    char *target = strchr(line, ' ');
    if (target == NULL) {
        return "Expected \"<method> <path> [<form body>]\".";
    }
    *target++ = '\0';
    if (strcmp(line, "GET") == 0) {
        out->method = CONSOLE_GET;
    } else if (strcmp(line, "POST") == 0) {
        out->method = CONSOLE_POST;
    } else {
        return "Unknown method: GET or POST.";
    }

    char *body = strchr(target, ' ');
    if (body != NULL) {
        *body++ = '\0';
    }
    if (target[0] != '/') {
        return "The path must start with /.";
    }
    char *query = strchr(target, '?');
    if (query != NULL) {
        *query++ = '\0';
    }
    if (!decode(target, false)) {
        return "The path is not URL-encoded correctly.";
    }
    out->path = target;

    const char *err = parse_fields(query, out->query, CONSOLE_REQ_MAX_FIELDS, &out->n_query);
    if (err == NULL) {
        err = parse_fields(body, out->form, CONSOLE_REQ_MAX_FORM, &out->n_form);
    }
    return err;
}

const char *console_req_field(const console_field_t *f, size_t n, const char *key)
{
    const char *v = NULL;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(f[i].key, key) == 0) {
            v = f[i].val;
        }
    }
    return v;
}

bool console_req_int(const char *s, int *out)
{
    if (s == NULL) {
        return false;
    }
    const bool neg = *s == '-';
    if (neg) {
        s++;
    }
    int v = 0;
    size_t digits = 0;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9' || digits >= 9) {
            return false;
        }
        v = v * 10 + (*s - '0');
        digits++;
    }
    if (digits == 0) {
        return false;
    }
    *out = neg ? -v : v;
    return true;
}
