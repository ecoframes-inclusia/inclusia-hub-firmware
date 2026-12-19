/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_storage's pure file logic (storage_files.h, docs/storage.md). Builds on the hub (FATFS through
 * the VFS) and on the PC for the host tests; FAT and Windows both refuse a rename over an existing
 * file, so a replace always removes the old file first.
 */
#include "storage_files.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#define STEM_MAX    32
#define LIVE_NAME   "profile.ini"
#define RECOVER_MAX 16 /* leftovers handled per pass */

const char *hub_storage_err_name(hub_storage_err_t err)
{
    switch (err) {
        case HUB_STORAGE_OK:
            return "OK";
        case HUB_STORAGE_ERR_NO_CARD:
            return "NO_CARD";
        case HUB_STORAGE_ERR_BAD_NAME:
            return "BAD_NAME";
        case HUB_STORAGE_ERR_NOT_FOUND:
            return "NOT_FOUND";
        case HUB_STORAGE_ERR_TOO_LARGE:
            return "TOO_LARGE";
        case HUB_STORAGE_ERR_INVALID:
            return "INVALID";
        case HUB_STORAGE_ERR_IO:
            return "IO";
        case HUB_STORAGE_ERR_BUSY:
            return "BUSY";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Names and paths                                                            */
/* ------------------------------------------------------------------------- */

static bool stem_ok(const char *s, size_t n)
{
    if (n < 1 || n > STEM_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool hub_storage_profile_name_ok(const char *name)
{
    if (name == NULL) {
        return false;
    }
    size_t n = strnlen(name, HUB_STORAGE_PROFILE_NAME_MAX + 1);
    if (n < 5 || n > HUB_STORAGE_PROFILE_NAME_MAX || strcmp(name + n - 4, ".ini") != 0) {
        return false;
    }
    return stem_ok(name, n - 4) && strcmp(name, LIVE_NAME) != 0;
}

static bool join(char *out, size_t cap, const char *dir, const char *name)
{
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

static bool join_stem(char *out, size_t cap, const char *dir, const char *stem, size_t stem_len, const char *ext)
{
    int n = snprintf(out, cap, "%s/%.*s%s", dir, (int)stem_len, stem, ext);
    return n > 0 && (size_t)n < cap;
}

static int sync_file(FILE *f)
{
#if defined(_WIN32)
    return _commit(_fileno(f));
#else
    return fsync(fileno(f));
#endif
}

/* ------------------------------------------------------------------------- */
/* Writes: one gate; the first write the card fails makes it read-only        */
/* ------------------------------------------------------------------------- */

static atomic_bool s_read_only;
static atomic_flag s_fail_taken = ATOMIC_FLAG_INIT;
static struct {
    char what[SF_PATH_MAX + 16]; /* "mkdir /sdcard/logs": written once, before s_read_only is set */
    int err;
} s_fail;
static sf_write_hook_t s_hook;

bool sf_card_error(int err)
{
    return err == EIO || err == ENODEV || err == ENXIO || err == EROFS;
}

bool sf_read_only(void)
{
    return atomic_load(&s_read_only);
}

void sf_writes_reset(void)
{
    atomic_store(&s_read_only, false);
    atomic_flag_clear(&s_fail_taken);
    s_fail.what[0] = '\0';
    s_fail.err = 0;
}

void sf_set_write_hook(sf_write_hook_t hook)
{
    s_hook = hook;
}

size_t sf_read_only_text(char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!sf_read_only()) {
        return 0;
    }
    int n = snprintf(out, cap,
                     "microSD card cannot be written (faulty card?): %s failed (errno %d); nothing more is written "
                     "this boot: no black-box log, no journal, no profile saves",
                     s_fail.what, s_fail.err);
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

/* A write failed with errno set: an error of the card itself makes the card read-only (the first
 * one is kept for the log line). errno is left as it was. */
static void write_failed(const char *op, const char *path)
{
    int err = errno;
    if (sf_card_error(err) && !atomic_flag_test_and_set(&s_fail_taken)) {
        snprintf(s_fail.what, sizeof s_fail.what, "%s %s", op, path);
        s_fail.err = err;
        atomic_store(&s_read_only, true);
    }
    errno = err;
}

/* Before every write. false (errno set) when the card is read-only or the tests' fake card fails it. */
static bool write_begin(const char *op, const char *path)
{
    if (sf_read_only()) {
        errno = EROFS;
        return false;
    }
    int err = s_hook ? s_hook(op, path) : 0;
    if (err != 0) {
        errno = err;
        write_failed(op, path);
        return false;
    }
    return true;
}

/* remove(): 0, or -1 with errno; a missing file (ENOENT) is not a failed write. */
static int w_remove(const char *path)
{
    if (!write_begin("remove", path)) {
        return -1;
    }
    errno = 0;
    if (remove(path) == 0) {
        return 0;
    }
    if (errno != ENOENT) {
        write_failed("remove", path);
    }
    return -1;
}

static int w_rename(const char *from, const char *to)
{
    if (!write_begin("rename", from)) {
        return -1;
    }
    errno = 0;
    if (rename(from, to) == 0) {
        return 0;
    }
    if (errno != ENOENT) {
        write_failed("rename", from);
    }
    return -1;
}

/* fopen() for writing ("wb") or appending ("a"). */
static FILE *w_open(const char *path, const char *mode)
{
    if (!write_begin("open", path)) {
        return NULL;
    }
    errno = 0;
    FILE *f = fopen(path, mode);
    if (f == NULL) {
        write_failed("open", path);
    }
    return f;
}

/* Everything written so far onto the card. */
static bool w_sync(FILE *f, const char *path)
{
    if (!write_begin("sync", path)) {
        return false;
    }
    errno = 0;
    if (fflush(f) != 0 || sync_file(f) != 0) {
        if (errno == 0) {
            errno = EIO; /* a short write without a reason */
        }
        write_failed("sync", path);
        return false;
    }
    return true;
}

/* fclose() after a failure: the file must be closed, errno stays the failure's. */
static void w_abandon(FILE *f)
{
    int err = errno;
    fclose(f);
    errno = err;
}

bool sf_make_dir(const char *path)
{
    if (!write_begin("mkdir", path)) {
        return false;
    }
    errno = 0;
#if defined(_WIN32)
    int r = _mkdir(path);
#else
    int r = mkdir(path, 0775);
#endif
    if (r == 0 || errno == EEXIST) {
        return true;
    }
    write_failed("mkdir", path);
    return false;
}

hub_storage_err_t sf_write_file(const char *path, const char *data, size_t len)
{
    FILE *f = w_open(path, "wb");
    if (f == NULL) {
        return HUB_STORAGE_ERR_IO;
    }
    if (!write_begin("write", path)) {
        w_abandon(f);
        return HUB_STORAGE_ERR_IO;
    }
    errno = 0;
    if (fwrite(data, 1, len, f) != len) {
        if (errno == 0) {
            errno = EIO;
        }
        write_failed("write", path);
        w_abandon(f);
        return HUB_STORAGE_ERR_IO;
    }
    if (!w_sync(f, path)) {
        w_abandon(f);
        return HUB_STORAGE_ERR_IO;
    }
    errno = 0;
    if (fclose(f) != 0) {
        write_failed("close", path);
        return HUB_STORAGE_ERR_IO;
    }
    return HUB_STORAGE_OK;
}

uint32_t sf_boot_counter_read(const char *path)
{
    unsigned long v = 0;
    FILE *f = fopen(path, "r");
    if (f != NULL) {
        if (fscanf(f, "%lu", &v) != 1) {
            v = 0;
        }
        fclose(f);
    }
    return (uint32_t)v;
}

/* ------------------------------------------------------------------------- */
/* The log writer's files                                                     */
/* ------------------------------------------------------------------------- */

static bool out_fail(sf_out_t *o)
{
    w_abandon(o->f);
    o->f = NULL;
    o->pending = 0;
    return false;
}

bool sf_out_open(sf_out_t *o, const char *path, const char *first_line)
{
    struct stat st;
    bool new_file = stat(path, &st) != 0 || st.st_size == 0;
    o->path = path;
    o->pending = 0;
    o->reported_drops = 0;
    o->f = w_open(path, "a");
    if (o->f == NULL) {
        return false;
    }
    if (new_file && first_line != NULL) {
        if (!write_begin("write", path)) {
            return out_fail(o);
        }
        errno = 0;
        if (fprintf(o->f, "%s\n", first_line) < 0) {
            if (errno == 0) {
                errno = EIO;
            }
            write_failed("write", path);
            return out_fail(o);
        }
        o->pending = 1; /* the next sf_out_sync() puts the header on the card */
    }
    return true;
}

bool sf_out_line(sf_out_t *o, const char *line, uint32_t dropped)
{
    if (o->f == NULL) {
        errno = EBADF;
        return false;
    }
    if (!write_begin("write", o->path)) {
        return out_fail(o);
    }
    errno = 0;
    bool ok = true;
    if (dropped != o->reported_drops) {
        ok = fprintf(o->f, "# %" PRIu32 " line(s) dropped\n", dropped - o->reported_drops) >= 0;
        o->reported_drops = dropped;
    }
    if (!ok || fputs(line, o->f) < 0 || fputc('\n', o->f) == EOF) {
        if (errno == 0) {
            errno = EIO;
        }
        write_failed("write", o->path);
        return out_fail(o);
    }
    o->pending++;
    return true;
}

bool sf_out_sync(sf_out_t *o)
{
    if (o->f == NULL || o->pending == 0) {
        return true;
    }
    if (!w_sync(o->f, o->path)) {
        return out_fail(o);
    }
    o->pending = 0;
    return true;
}

void sf_out_close(sf_out_t *o)
{
    if (o->f != NULL) {
        fclose(o->f);
        o->f = NULL;
    }
    o->pending = 0;
}

/* ------------------------------------------------------------------------- */
/* List, read, check                                                          */
/* ------------------------------------------------------------------------- */

hub_storage_err_t sf_list(const char *dir, hub_storage_profile_info_t *out, int max, int *total)
{
    *total = 0;
    if (out == NULL) {
        max = 0;
    }
    errno = 0;
    DIR *d = opendir(dir);
    if (d == NULL) {
        return errno == ENOENT ? HUB_STORAGE_OK : HUB_STORAGE_ERR_IO;
    }
    int kept = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!hub_storage_profile_name_ok(e->d_name)) {
            continue;
        }
        char path[SF_PATH_MAX];
        struct stat st;
        if (!join(path, sizeof path, dir, e->d_name) || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        (*total)++;
        /* Insertion into the sorted array; when it is full the largest name falls off. */
        int pos = kept;
        while (pos > 0 && strcmp(out[pos - 1].name, e->d_name) > 0) {
            pos--;
        }
        if (pos >= max) {
            continue;
        }
        int end = kept < max ? kept : max - 1;
        memmove(&out[pos + 1], &out[pos], (size_t)(end - pos) * sizeof out[0]);
        memcpy(out[pos].name, e->d_name, strlen(e->d_name) + 1); /* a valid name fits */
        out[pos].bytes = (uint32_t)st.st_size;
        if (kept < max) {
            kept++;
        }
    }
    closedir(d);
    return HUB_STORAGE_OK;
}

hub_storage_err_t sf_read(const char *path, char *buf, size_t cap, size_t *len)
{
    *len = 0;
    if (cap == 0) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    buf[0] = '\0';
    errno = 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return errno == ENOENT ? HUB_STORAGE_ERR_NOT_FOUND : HUB_STORAGE_ERR_IO;
    }
    size_t limit = cap - 1;
    if (limit > HUB_STORAGE_PROFILE_MAX_BYTES) {
        limit = HUB_STORAGE_PROFILE_MAX_BYTES;
    }
    size_t n = fread(buf, 1, limit, f);
    hub_storage_err_t r = HUB_STORAGE_OK;
    if (ferror(f)) {
        r = HUB_STORAGE_ERR_IO;
    } else if (n == limit && fgetc(f) != EOF) {
        r = HUB_STORAGE_ERR_TOO_LARGE;
    }
    fclose(f);
    if (r != HUB_STORAGE_OK) {
        buf[0] = '\0';
        return r;
    }
    buf[n] = '\0';
    *len = n;
    return HUB_STORAGE_OK;
}

hub_storage_err_t sf_check_profile(const char *text, size_t len, show_profile_t *out, int *line, char *msg,
                                   size_t msg_len, unsigned *warnings)
{
    if (line) {
        *line = 0;
    }
    if (msg && msg_len) {
        msg[0] = '\0';
    }
    if (warnings) {
        *warnings = 0;
    }
    if (len > HUB_STORAGE_PROFILE_MAX_BYTES) {
        if (msg && msg_len) {
            snprintf(msg, msg_len, "larger than %d bytes", HUB_STORAGE_PROFILE_MAX_BYTES);
        }
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    show_parse_result_t res;
    if (!show_profile_parse(text, len, out, &res)) {
        if (line) {
            *line = res.line;
        }
        if (msg && msg_len) {
            snprintf(msg, msg_len, "%s", res.message);
        }
        return HUB_STORAGE_ERR_INVALID;
    }
    if (warnings) {
        *warnings = res.warnings;
    }
    return HUB_STORAGE_OK;
}

size_t sf_example_profile(show_profile_t *p, const char *venue, char *buf, size_t cap)
{
    if (cap > HUB_STORAGE_PROFILE_MAX_BYTES + 1) {
        cap = HUB_STORAGE_PROFILE_MAX_BYTES + 1;
    }
    show_profile_default(p, venue);
    show_profile_set_other_card(p, 8); /* either card of the usbauto build (ADR-0011) */
    int n = show_profile_serialize(p, buf, cap);
    if (n <= 0) {
        if (cap) {
            buf[0] = '\0';
        }
        return 0;
    }
    return (size_t)n;
}

/* ------------------------------------------------------------------------- */
/* Atomic replace, remove, recovery                                           */
/* ------------------------------------------------------------------------- */

hub_storage_err_t sf_replace(const char *dir, const char *name, const char *data, size_t len)
{
    size_t n = strlen(name);
    if (n < 5 || strcmp(name + n - 4, ".ini") != 0) {
        return HUB_STORAGE_ERR_BAD_NAME;
    }
    char tmp[SF_PATH_MAX], fresh[SF_PATH_MAX], dst[SF_PATH_MAX];
    if (!join_stem(tmp, sizeof tmp, dir, name, n - 4, ".tmp") ||
        !join_stem(fresh, sizeof fresh, dir, name, n - 4, ".new") || !join(dst, sizeof dst, dir, name)) {
        return HUB_STORAGE_ERR_BAD_NAME;
    }

    /* Every step is a write through the gate: on a card that went read-only they all fail at once. */
    /* 1. The whole text in <stem>.tmp, on the card. */
    w_remove(tmp);
    if (sf_write_file(tmp, data, len) != HUB_STORAGE_OK) {
        w_remove(tmp);
        return HUB_STORAGE_ERR_IO;
    }
    /* 2. <stem>.new marks a complete text: the recovery at mount finishes from here on. */
    w_remove(fresh);
    if (w_rename(tmp, fresh) != 0) {
        w_remove(tmp);
        return HUB_STORAGE_ERR_IO;
    }
    /* 3. and 4. The old file out, the new one in. */
    if (w_remove(dst) != 0 && errno != ENOENT) {
        w_remove(fresh);
        return HUB_STORAGE_ERR_IO;
    }
    if (w_rename(fresh, dst) != 0) {
        return HUB_STORAGE_ERR_IO; /* <stem>.new stays: the next mount finishes the replace */
    }
    return HUB_STORAGE_OK;
}

hub_storage_err_t sf_kit_read(const char *dir, char *buf, size_t cap, size_t *len)
{
    char path[SF_PATH_MAX];
    *len = 0;
    if (cap == 0 || buf == NULL) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    buf[0] = '\0';
    if (!join(path, sizeof path, dir, "kit.ini")) {
        return HUB_STORAGE_ERR_BAD_NAME;
    }
    /* sf_read() refuses a file over its buffer, so a 1024-byte window gives the limit exactly. */
    char text[HUB_STORAGE_KIT_MAX_BYTES + 1];
    size_t n = 0;
    hub_storage_err_t r = sf_read(path, text, sizeof text, &n);
    if (r == HUB_STORAGE_OK && n > cap - 1) {
        r = HUB_STORAGE_ERR_TOO_LARGE;
    }
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    memcpy(buf, text, n + 1);
    *len = n;
    return HUB_STORAGE_OK;
}

hub_storage_err_t sf_kit_write(const char *dir, const char *text, size_t len)
{
    if (len > HUB_STORAGE_KIT_MAX_BYTES) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    return sf_replace(dir, "kit.ini", text ? text : "", text ? len : 0);
}

hub_storage_err_t sf_remove(const char *path)
{
    if (w_remove(path) == 0) {
        return HUB_STORAGE_OK;
    }
    return errno == ENOENT ? HUB_STORAGE_ERR_NOT_FOUND : HUB_STORAGE_ERR_IO;
}

int sf_recover(const char *dir, const char *only_stem)
{
    int handled = 0;
    for (int pass = 0; pass < 4; pass++) {
        char names[RECOVER_MAX][HUB_STORAGE_PROFILE_NAME_MAX + 1];
        int found = 0;
        DIR *d = opendir(dir);
        if (d == NULL) {
            return handled;
        }
        struct dirent *e;
        while (found < RECOVER_MAX && (e = readdir(d)) != NULL) {
            size_t n = strnlen(e->d_name, HUB_STORAGE_PROFILE_NAME_MAX + 1);
            if (n < 5 || n > HUB_STORAGE_PROFILE_NAME_MAX) {
                continue;
            }
            const char *ext = e->d_name + n - 4;
            if (strcmp(ext, ".tmp") != 0 && strcmp(ext, ".new") != 0) {
                continue;
            }
            bool mine = only_stem ? strlen(only_stem) == n - 4 && strncmp(e->d_name, only_stem, n - 4) == 0
                                  : stem_ok(e->d_name, n - 4);
            if (mine) {
                memcpy(names[found], e->d_name, n + 1);
                found++;
            }
        }
        closedir(d);

        for (int i = 0; i < found; i++) {
            size_t n = strlen(names[i]);
            char path[SF_PATH_MAX], dst[SF_PATH_MAX];
            if (!join(path, sizeof path, dir, names[i]) || !join_stem(dst, sizeof dst, dir, names[i], n - 4, ".ini")) {
                continue;
            }
            if (strcmp(names[i] + n - 4, ".tmp") == 0) {
                if (w_remove(path) == 0) {
                    handled++; /* an unfinished write: the old file is still there */
                }
            } else {
                w_remove(dst);
                if (w_rename(path, dst) == 0) {
                    handled++; /* a complete text that was not in place yet */
                }
            }
        }
        if (found < RECOVER_MAX || sf_read_only()) {
            break;
        }
    }
    return handled;
}

/* ------------------------------------------------------------------------- */
/* control.ini                                                                */
/* ------------------------------------------------------------------------- */

static bool is_blank(char c)
{
    return c == ' ' || c == '\t';
}

static bool span_is(const char *s, size_t n, const char *word)
{
    return strlen(word) == n && memcmp(s, word, n) == 0;
}

hub_storage_pin_t sf_parse_pin(const char *text, size_t len, char *pin, size_t cap, int *line)
{
    if (pin && cap) {
        pin[0] = '\0';
    }
    if (line) {
        *line = 0;
    }
    if (len > SF_CONTROL_MAX_BYTES) {
        return HUB_STORAGE_PIN_INVALID;
    }
    size_t i = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        i = 3; /* UTF-8 BOM (Windows Notepad) */
    }
    char found[HUB_STORAGE_PIN_MAX + 1] = "";
    bool in_control = false;
    hub_storage_pin_t state = HUB_STORAGE_PIN_NONE;
    for (int ln = 1; i < len; ln++) {
        size_t a = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        size_t b = i;
        if (i < len) {
            i++;
        }
        while (a < b && is_blank(text[a])) {
            a++;
        }
        while (b > a && (text[b - 1] == '\r' || is_blank(text[b - 1]))) {
            b--;
        }
        if (a == b || text[a] == ';' || text[a] == '#') {
            continue;
        }
        if (text[a] == '[') {
            size_t sa = a + 1, sb = b;
            in_control = false;
            if (text[b - 1] == ']' && b - a >= 2) {
                sb = b - 1;
                while (sa < sb && is_blank(text[sa])) {
                    sa++;
                }
                while (sb > sa && is_blank(text[sb - 1])) {
                    sb--;
                }
                in_control = span_is(text + sa, sb - sa, "control");
            }
            continue;
        }
        const char *eq = memchr(text + a, '=', b - a);
        if (!in_control || eq == NULL) {
            continue;
        }
        size_t ka = a, kb = (size_t)(eq - text), va = kb + 1, vb = b;
        while (kb > ka && is_blank(text[kb - 1])) {
            kb--;
        }
        while (va < vb && is_blank(text[va])) {
            va++;
        }
        if (!span_is(text + ka, kb - ka, "pin")) {
            continue; /* other keys are for later additions */
        }
        bool digits = vb - va >= HUB_STORAGE_PIN_MIN && vb - va <= HUB_STORAGE_PIN_MAX;
        for (size_t k = va; digits && k < vb; k++) {
            digits = text[k] >= '0' && text[k] <= '9';
        }
        if (state != HUB_STORAGE_PIN_NONE || !digits) {
            if (line) {
                *line = ln;
            }
            memset(found, 0, sizeof found);
            return HUB_STORAGE_PIN_INVALID;
        }
        memcpy(found, text + va, vb - va);
        found[vb - va] = '\0';
        state = HUB_STORAGE_PIN_SET;
    }
    if (state == HUB_STORAGE_PIN_SET) {
        size_t n = strlen(found);
        if (pin == NULL || cap < HUB_STORAGE_PIN_MAX + 1) {
            state = HUB_STORAGE_PIN_NONE;
        } else {
            memcpy(pin, found, n + 1);
        }
    }
    memset(found, 0, sizeof found);
    return state;
}

/* ------------------------------------------------------------------------- */
/* control.ini: the venue details ([venue], ADR-0012)                        */
/* ------------------------------------------------------------------------- */

/* No control characters in UTF-8 text already checked: C0, DEL and C1 (U+0080-U+009F = C2 80..C2 9F). */
static bool no_control_chars(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F || (c == 0xC2 && i + 1 < len && (unsigned char)s[i + 1] <= 0x9F)) {
            return false;
        }
    }
    return true;
}

static bool uri_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c != '\0' && strchr("-._~:/?#[]@!$&'()*+,;=%", c) != NULL);
}

static bool url_ok(const char *s, size_t len)
{
    size_t p;
    if (len >= 7 && memcmp(s, "http://", 7) == 0) {
        p = 7;
    } else if (len >= 8 && memcmp(s, "https://", 8) == 0) {
        p = 8;
    } else {
        return false;
    }
    if (p >= len || s[p] == '/' || s[p] == '?' || s[p] == '#') {
        return false; /* no host */
    }
    for (size_t i = 0; i < len; i++) {
        if (!uri_char((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

bool hub_storage_venue_ok(hub_storage_venue_field_t field, const char *s, size_t len)
{
    if (s == NULL || len == 0) {
        return false;
    }
    switch (field) {
        case HUB_STORAGE_VENUE_WIFI_NAME:
        case HUB_STORAGE_VENUE_NAME: {
            size_t max = field == HUB_STORAGE_VENUE_WIFI_NAME ? HUB_STORAGE_VENUE_WIFI_MAX : HUB_STORAGE_VENUE_NAME_MAX;
            return len <= max && show_utf8_valid(s, len) && no_control_chars(s, len);
        }
        case HUB_STORAGE_VENUE_URL:
            return len <= HUB_STORAGE_VENUE_URL_MAX && url_ok(s, len);
        default:
            return false;
    }
}

bool hub_storage_venue_rate_ok(const char *s, size_t len)
{
    static const unsigned char rates[] = {6, 9, 12, 18, 24, 36, 48, 54}; /* np_air_rate_ok() */
    if (s == NULL || len == 0 || len > 2 || s[0] == '0') {
        return false;
    }
    unsigned v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (unsigned)(s[i] - '0');
    }
    for (size_t i = 0; i < sizeof rates; i++) {
        if (rates[i] == v) {
            return true;
        }
    }
    return false;
}

const char *sf_venue_key(hub_storage_venue_field_t field)
{
    switch (field) {
        case HUB_STORAGE_VENUE_WIFI_NAME:
            return "wifi_name";
        case HUB_STORAGE_VENUE_NAME:
            return "name";
        case HUB_STORAGE_VENUE_URL:
            return "url";
        default:
            return "?";
    }
}

static char *venue_value(hub_storage_venue_t *v, int field, size_t *cap)
{
    switch (field) {
        case HUB_STORAGE_VENUE_WIFI_NAME:
            *cap = sizeof v->wifi_name;
            return v->wifi_name;
        case HUB_STORAGE_VENUE_NAME:
            *cap = sizeof v->name;
            return v->name;
        default:
            *cap = sizeof v->url;
            return v->url;
    }
}

static const char *const k_venue_defaults[HUB_STORAGE_VENUE_FIELDS] = {
    HUB_STORAGE_VENUE_WIFI_DEFAULT, HUB_STORAGE_VENUE_NAME_DEFAULT, HUB_STORAGE_VENUE_URL_DEFAULT};

static void venue_set_default(hub_storage_venue_t *v, int field, hub_storage_venue_src_t src, int line)
{
    size_t cap;
    char *dst = venue_value(v, field, &cap);
    snprintf(dst, cap, "%s", k_venue_defaults[field]);
    v->src[field] = src;
    v->line[field] = line;
}

void sf_venue_defaults(hub_storage_venue_t *out)
{
    memset(out, 0, sizeof *out);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        venue_set_default(out, f, HUB_STORAGE_VENUE_DEFAULT, 0);
    }
    out->multicast_rate = HUB_STORAGE_VENUE_RATE_DEFAULT;
    out->rate_src = HUB_STORAGE_VENUE_DEFAULT;
    out->rate_line = 0;
}

/* [venue] multicast_rate: as the other keys (empty = not set, a second line or a refused value = 6, INVALID). */
static void venue_parse_rate(hub_storage_venue_t *out, bool *seen, int ln, const char *v, size_t n)
{
    if (out->rate_src == HUB_STORAGE_VENUE_INVALID) {
        return; /* keep the first refused line */
    }
    if (*seen) {
        out->multicast_rate = HUB_STORAGE_VENUE_RATE_DEFAULT;
        out->rate_src = HUB_STORAGE_VENUE_INVALID;
        out->rate_line = ln;
        return;
    }
    *seen = true;
    if (n == 0) {
        return;
    }
    if (!hub_storage_venue_rate_ok(v, n)) {
        out->rate_src = HUB_STORAGE_VENUE_INVALID;
        out->rate_line = ln;
        return;
    }
    out->multicast_rate = (uint8_t)((n == 1) ? v[0] - '0' : (v[0] - '0') * 10 + (v[1] - '0'));
    out->rate_src = HUB_STORAGE_VENUE_SET;
    out->rate_line = ln;
}

/* ------------------------------------------------------------------------- */
/* control.ini: the hub's address ([venue] hub_*, 2026-10-26)                 */
/* ------------------------------------------------------------------------- */

static const char *const k_hub_keys[HUB_STORAGE_HUB_KEYS] = {"hub_address", "hub_netmask", "hub_gateway", "hub_dhcp",
                                                            "hub_dhcp_wait"};

const char *hub_storage_hub_key_name(hub_storage_hub_key_t key)
{
    return (unsigned)key < HUB_STORAGE_HUB_KEYS ? k_hub_keys[key] : "?";
}

const char *sf_hub_key_rule(hub_storage_hub_key_t key)
{
    switch (key) {
        case HUB_STORAGE_HUB_KEY_ADDRESS:
            return "must be the hub's IPv4 address (a.b.c.d; not 0.x, 127.x, 169.254.x, 224.0.0.0 and above, "
                   "the subnet's network or broadcast address), set once";
        case HUB_STORAGE_HUB_KEY_NETMASK:
            return "must be a contiguous mask from 255.0.0.0 to 255.255.255.252, set once";
        case HUB_STORAGE_HUB_KEY_GATEWAY:
            return "must be 0.0.0.0 or an address of the hub's subnet other than hub_address, set once";
        case HUB_STORAGE_HUB_KEY_DHCP:
            return "must be off or first, set once";
        case HUB_STORAGE_HUB_KEY_DHCP_WAIT:
            return "must be 2 to 120 (seconds), set once";
        default:
            return "?";
    }
}

const char *hub_storage_hub_addr_err_name(hub_storage_hub_addr_err_t err)
{
    switch (err) {
        case HUB_STORAGE_HUB_ADDR_OK:
            return "OK";
        case HUB_STORAGE_HUB_ADDR_ON_AIR:
            return "ON_AIR";
        case HUB_STORAGE_HUB_ADDR_INVALID:
            return "INVALID";
        case HUB_STORAGE_HUB_ADDR_NO_CARD:
            return "NO_CARD";
        case HUB_STORAGE_HUB_ADDR_READ_ONLY:
            return "READ_ONLY";
        case HUB_STORAGE_HUB_ADDR_TOO_LARGE:
            return "TOO_LARGE";
        case HUB_STORAGE_HUB_ADDR_IO:
            return "IO";
        case HUB_STORAGE_HUB_ADDR_BUSY:
            return "BUSY";
    }
    return "?";
}

/* Network byte order (the first byte in memory is the first number) to a.b.c.d as a number, and back. */
static uint32_t ip_host(uint32_t net)
{
    unsigned char b[4];
    memcpy(b, &net, sizeof b);
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | (uint32_t)b[3];
}

static uint32_t ip_net(uint32_t host)
{
    unsigned char b[4] = {(unsigned char)(host >> 24), (unsigned char)(host >> 16), (unsigned char)(host >> 8),
                          (unsigned char)host};
    uint32_t net;
    memcpy(&net, b, sizeof net);
    return net;
}

size_t sf_ipv4_text(uint32_t net, char *out, size_t cap)
{
    uint32_t h = ip_host(net);
    int n = snprintf(out, cap, "%u.%u.%u.%u", (unsigned)(h >> 24), (unsigned)((h >> 16) & 0xFFu),
                     (unsigned)((h >> 8) & 0xFFu), (unsigned)(h & 0xFFu));
    return n < 0 || cap == 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

bool hub_storage_ipv4_parse(const char *s, size_t len, uint32_t *out)
{
    if (s == NULL) {
        return false;
    }
    uint32_t host = 0;
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        if (part > 0) {
            if (i >= len || s[i] != '.') {
                return false;
            }
            i++;
        }
        size_t start = i;
        unsigned v = 0;
        while (i < len && i - start < 3 && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (unsigned)(s[i] - '0');
            i++;
        }
        size_t n = i - start;
        if (n == 0 || v > 255 || (n > 1 && s[start] == '0')) {
            return false;
        }
        host = host << 8 | v;
    }
    if (i != len) {
        return false;
    }
    if (out) {
        *out = ip_net(host);
    }
    return true;
}

/* Host order: not 0.x.x.x, 127.x.x.x, 169.254.x.x, 224.0.0.0 and above. */
static bool ip_usable(uint32_t h)
{
    uint32_t a = h >> 24;
    return a != 0 && a != 127 && a < 224 && (h >> 16) != 0xA9FEu;
}

/* Host order: contiguous, 255.0.0.0 .. 255.255.255.252. */
static bool mask_ok(uint32_t m)
{
    uint32_t inv = ~m;
    return m >= 0xFF000000u && m <= 0xFFFFFFFCu && (inv & (inv + 1u)) == 0;
}

/* Host order: neither the subnet's network address nor its broadcast address. */
static bool host_part_ok(uint32_t h, uint32_t m)
{
    return (h & ~m) != 0 && (h & ~m) != ~m;
}

/* The first refused of address, netmask, gateway (network byte order), or HUB_STORAGE_HUB_KEYS. */
static hub_storage_hub_key_t addr_fault(uint32_t ip, uint32_t netmask, uint32_t gw)
{
    uint32_t h = ip_host(ip), m = ip_host(netmask), g = ip_host(gw);
    if (!ip_usable(h)) {
        return HUB_STORAGE_HUB_KEY_ADDRESS;
    }
    if (!mask_ok(m)) {
        return HUB_STORAGE_HUB_KEY_NETMASK;
    }
    if (!host_part_ok(h, m)) {
        return HUB_STORAGE_HUB_KEY_ADDRESS;
    }
    if (g != 0 && (!ip_usable(g) || (g & m) != (h & m) || !host_part_ok(g, m) || g == h)) {
        return HUB_STORAGE_HUB_KEY_GATEWAY;
    }
    return HUB_STORAGE_HUB_KEYS;
}

bool hub_storage_hub_addr_ok(uint32_t ip, uint32_t netmask, uint32_t gw)
{
    return addr_fault(ip, netmask, gw) == HUB_STORAGE_HUB_KEYS;
}

hub_storage_hub_key_t hub_storage_hub_addr_check(const hub_storage_hub_addr_t *a)
{
    if (a == NULL || a->ip == 0) {
        return HUB_STORAGE_HUB_KEYS; /* clear */
    }
    hub_storage_hub_key_t k = addr_fault(a->ip, a->netmask, a->gw);
    if (k != HUB_STORAGE_HUB_KEYS || a->dhcp == HUB_STORAGE_HUB_DHCP_OFF) {
        return k;
    }
    if (a->dhcp != HUB_STORAGE_HUB_DHCP_FIRST) {
        return HUB_STORAGE_HUB_KEY_DHCP;
    }
    if (a->dhcp_wait_s < HUB_STORAGE_HUB_DHCP_WAIT_MIN || a->dhcp_wait_s > HUB_STORAGE_HUB_DHCP_WAIT_MAX) {
        return HUB_STORAGE_HUB_KEY_DHCP_WAIT;
    }
    return HUB_STORAGE_HUB_KEYS;
}

/* hub_dhcp_wait: plain digits without a leading zero, 2..120. */
static bool dhcp_wait_parse(const char *s, size_t n, uint8_t *out)
{
    uint32_t v = 0;
    if (n == 0 || n > 3 || s[0] == '0') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (uint32_t)(s[i] - '0');
    }
    if (v < HUB_STORAGE_HUB_DHCP_WAIT_MIN || v > HUB_STORAGE_HUB_DHCP_WAIT_MAX) {
        return false;
    }
    *out = (uint8_t)v;
    return true;
}

/* One hub_* key as sf_parse_venue() met it in [venue]. */
typedef struct {
    int count;      /* lines with the key */
    int line;       /* the first one */
    int twice_line; /* the second one */
    size_t va, vb;  /* the first one's value in the text */
} hub_kv_t;

static int hub_key_of(const char *s, size_t n)
{
    for (int k = 0; k < HUB_STORAGE_HUB_KEYS; k++) {
        if (span_is(s, n, k_hub_keys[k])) {
            return k;
        }
    }
    return -1;
}

static void hub_addr_none(hub_storage_venue_t *v, hub_storage_venue_src_t src, int line, hub_storage_hub_key_t key)
{
    v->hub_ip = 0;
    v->hub_netmask = 0;
    v->hub_gw = 0;
    v->hub_dhcp = HUB_STORAGE_HUB_DHCP_OFF;
    v->hub_dhcp_wait_s = 0;
    v->hub_addr_src = src;
    v->hub_addr_line = line;
    v->hub_addr_key = (uint8_t)(src == HUB_STORAGE_VENUE_INVALID && line > 0 ? key : 0);
}

/* All five or none: not set without hub_address (or with it empty), else every key is checked in order
 * (once, its own rule), then the address and the gateway against the subnet; the first refused one makes
 * all five ignored. hub_dhcp_wait counts only with hub_dhcp = first. */
static void venue_resolve_hub(hub_storage_venue_t *out, const char *text, const hub_kv_t kv[HUB_STORAGE_HUB_KEYS])
{
    const hub_kv_t *a = &kv[HUB_STORAGE_HUB_KEY_ADDRESS];
    if (a->count == 0 || (a->count == 1 && a->va == a->vb)) {
        return; /* not set: the build's way, without a warning */
    }
    uint32_t ip = 0, mask = ip_net(0xFFFFFF00u), gw = 0;
    uint8_t dhcp = HUB_STORAGE_HUB_DHCP_OFF, wait = 0;
    for (int k = 0; k < HUB_STORAGE_HUB_KEYS; k++) {
        const hub_kv_t *e = &kv[k];
        if (k == HUB_STORAGE_HUB_KEY_DHCP_WAIT && dhcp != HUB_STORAGE_HUB_DHCP_FIRST) {
            break; /* read only with hub_dhcp = first */
        }
        if (e->count > 1) {
            hub_addr_none(out, HUB_STORAGE_VENUE_INVALID, e->twice_line, (hub_storage_hub_key_t)k);
            return;
        }
        if (e->count == 0 || e->va == e->vb) {
            continue; /* the key's default */
        }
        const char *s = text + e->va;
        size_t n = e->vb - e->va;
        bool ok;
        switch (k) {
            case HUB_STORAGE_HUB_KEY_ADDRESS:
                ok = hub_storage_ipv4_parse(s, n, &ip) && ip_usable(ip_host(ip));
                break;
            case HUB_STORAGE_HUB_KEY_NETMASK:
                ok = hub_storage_ipv4_parse(s, n, &mask) && mask_ok(ip_host(mask));
                break;
            case HUB_STORAGE_HUB_KEY_GATEWAY:
                ok = hub_storage_ipv4_parse(s, n, &gw);
                break;
            case HUB_STORAGE_HUB_KEY_DHCP:
                ok = span_is(s, n, "off") || span_is(s, n, "first");
                dhcp = span_is(s, n, "first") ? HUB_STORAGE_HUB_DHCP_FIRST : HUB_STORAGE_HUB_DHCP_OFF;
                break;
            default:
                ok = dhcp_wait_parse(s, n, &wait);
                break;
        }
        if (!ok) {
            hub_addr_none(out, HUB_STORAGE_VENUE_INVALID, e->line, (hub_storage_hub_key_t)k);
            return;
        }
    }
    hub_storage_hub_key_t bad = addr_fault(ip, mask, gw);
    if (bad != HUB_STORAGE_HUB_KEYS) {
        /* A refused netmask or gateway was written (the defaults pass); otherwise it is the address. */
        hub_addr_none(out, HUB_STORAGE_VENUE_INVALID, kv[bad].count > 0 ? kv[bad].line : a->line, bad);
        return;
    }
    out->hub_ip = ip;
    out->hub_netmask = mask;
    out->hub_gw = gw;
    out->hub_dhcp = dhcp;
    out->hub_dhcp_wait_s = dhcp == HUB_STORAGE_HUB_DHCP_FIRST ? (wait ? wait : HUB_STORAGE_HUB_DHCP_WAIT_DEFAULT) : 0;
    out->hub_addr_src = HUB_STORAGE_VENUE_SET;
    out->hub_addr_line = a->line;
    out->hub_addr_key = 0;
}

void sf_parse_venue(const char *text, size_t len, hub_storage_venue_t *out)
{
    sf_venue_defaults(out);
    if (len > SF_CONTROL_MAX_BYTES) {
        for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
            out->src[f] = HUB_STORAGE_VENUE_INVALID;
        }
        out->rate_src = HUB_STORAGE_VENUE_INVALID;
        out->hub_addr_src = HUB_STORAGE_VENUE_INVALID; /* line 0: the whole file */
        return;
    }
    size_t i = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        i = 3; /* UTF-8 BOM (Windows Notepad) */
    }
    bool seen[HUB_STORAGE_VENUE_FIELDS] = {false};
    bool rate_seen = false;
    hub_kv_t hub[HUB_STORAGE_HUB_KEYS];
    memset(hub, 0, sizeof hub);
    bool in_venue = false;
    for (int ln = 1; i < len; ln++) {
        size_t a = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        size_t b = i;
        if (i < len) {
            i++;
        }
        while (a < b && is_blank(text[a])) {
            a++;
        }
        while (b > a && (text[b - 1] == '\r' || is_blank(text[b - 1]))) {
            b--;
        }
        if (a == b || text[a] == ';' || text[a] == '#') {
            continue;
        }
        if (text[a] == '[') {
            size_t sa = a + 1, sb = b;
            in_venue = false;
            if (text[b - 1] == ']' && b - a >= 2) {
                sb = b - 1;
                while (sa < sb && is_blank(text[sa])) {
                    sa++;
                }
                while (sb > sa && is_blank(text[sb - 1])) {
                    sb--;
                }
                in_venue = span_is(text + sa, sb - sa, "venue");
            }
            continue;
        }
        const char *eq = memchr(text + a, '=', b - a);
        if (!in_venue || eq == NULL) {
            continue;
        }
        size_t ka = a, kb = (size_t)(eq - text), va = kb + 1, vb = b;
        while (kb > ka && is_blank(text[kb - 1])) {
            kb--;
        }
        while (va < vb && is_blank(text[va])) {
            va++;
        }
        int f = 0;
        while (f < HUB_STORAGE_VENUE_FIELDS && !span_is(text + ka, kb - ka, sf_venue_key((hub_storage_venue_field_t)f))) {
            f++;
        }
        if (f == HUB_STORAGE_VENUE_FIELDS) {
            int hk = hub_key_of(text + ka, kb - ka);
            if (span_is(text + ka, kb - ka, HUB_STORAGE_VENUE_RATE_KEY)) {
                venue_parse_rate(out, &rate_seen, ln, text + va, vb - va);
            } else if (hk >= 0 && hub[hk].count++ == 0) {
                hub[hk].line = ln;
                hub[hk].va = va;
                hub[hk].vb = vb;
            } else if (hk >= 0 && hub[hk].count == 2) {
                hub[hk].twice_line = ln;
            }
            continue; /* other keys are for later additions */
        }
        if (out->src[f] == HUB_STORAGE_VENUE_INVALID) {
            continue; /* keep the first refused line */
        }
        if (seen[f]) {
            venue_set_default(out, f, HUB_STORAGE_VENUE_INVALID, ln); /* set twice */
            continue;
        }
        seen[f] = true;
        if (va == vb) {
            continue; /* empty: the default */
        }
        if (!hub_storage_venue_ok((hub_storage_venue_field_t)f, text + va, vb - va)) {
            venue_set_default(out, f, HUB_STORAGE_VENUE_INVALID, ln);
            continue;
        }
        size_t cap;
        char *dst = venue_value(out, f, &cap);
        memcpy(dst, text + va, vb - va); /* vb - va <= the field's limit < cap */
        dst[vb - va] = '\0';
        out->src[f] = HUB_STORAGE_VENUE_SET;
        out->line[f] = ln;
    }
    venue_resolve_hub(out, text, hub);
}

hub_storage_err_t sf_control_read(const char *dir, char *buf, size_t cap, size_t *len)
{
    char path[SF_PATH_MAX];
    *len = 0;
    if (cap == 0 || buf == NULL) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    buf[0] = '\0';
    if (cap > SF_CONTROL_MAX_BYTES + 1) {
        cap = SF_CONTROL_MAX_BYTES + 1;
    }
    if (!join(path, sizeof path, dir, "control.ini")) {
        return HUB_STORAGE_ERR_BAD_NAME;
    }
    hub_storage_err_t r = sf_read(path, buf, cap, len);
    if (r == HUB_STORAGE_ERR_NOT_FOUND && join(path, sizeof path, dir, "control.new")) {
        r = sf_read(path, buf, cap, len); /* a replace cut after step 3: the whole new text */
    }
    return r;
}

/* ---- the hub's address: the write (the only lines of control.ini the hub writes) ---- */

/* An output buffer that counts what does not fit. */
typedef struct {
    char *p;
    size_t cap, n;
} obuf_t;

static void ob_put(obuf_t *o, const char *s, size_t n)
{
    if (o->n <= o->cap && n <= o->cap - o->n) {
        memcpy(o->p + o->n, s, n);
    }
    o->n += n;
}

typedef enum { LK_BLANK, LK_COMMENT, LK_VENUE, LK_SECTION, LK_HUB_KEY, LK_OTHER } line_kind_t;

/* A line [a, b) of control.ini (without its line end) as sf_parse_venue() reads it. */
static line_kind_t line_kind(const char *text, size_t a, size_t b)
{
    while (a < b && is_blank(text[a])) {
        a++;
    }
    while (b > a && (text[b - 1] == '\r' || is_blank(text[b - 1]))) {
        b--;
    }
    if (a == b) {
        return LK_BLANK;
    }
    if (text[a] == ';' || text[a] == '#') {
        return LK_COMMENT;
    }
    if (text[a] == '[') {
        size_t sa = a + 1, sb = b - 1;
        if (text[b - 1] != ']' || b - a < 2) {
            return LK_SECTION;
        }
        while (sa < sb && is_blank(text[sa])) {
            sa++;
        }
        while (sb > sa && is_blank(text[sb - 1])) {
            sb--;
        }
        return span_is(text + sa, sb - sa, "venue") ? LK_VENUE : LK_SECTION;
    }
    const char *eq = memchr(text + a, '=', b - a);
    if (eq == NULL) {
        return LK_OTHER;
    }
    size_t kb = (size_t)(eq - text);
    while (kb > a && is_blank(text[kb - 1])) {
        kb--;
    }
    return hub_key_of(text + a, kb - a) >= 0 ? LK_HUB_KEY : LK_OTHER;
}

/* The lines the hub writes, each with the file's line end: address, mask, gateway, dhcp (and its wait). */
static void hub_block(obuf_t *o, const hub_storage_hub_addr_t *a, const char *eol)
{
    char ip[16], line[48];
    const uint32_t vals[3] = {a->ip, a->netmask, a->gw};
    for (int k = 0; k < 3; k++) {
        sf_ipv4_text(vals[k], ip, sizeof ip);
        int n = snprintf(line, sizeof line, "%s = %s%s", k_hub_keys[k], ip, eol);
        ob_put(o, line, (size_t)n);
    }
    bool first = a->dhcp == HUB_STORAGE_HUB_DHCP_FIRST;
    int n = snprintf(line, sizeof line, "%s = %s%s", k_hub_keys[HUB_STORAGE_HUB_KEY_DHCP], first ? "first" : "off", eol);
    ob_put(o, line, (size_t)n);
    if (first) {
        n = snprintf(line, sizeof line, "%s = %u%s", k_hub_keys[HUB_STORAGE_HUB_KEY_DHCP_WAIT], (unsigned)a->dhcp_wait_s, eol);
        ob_put(o, line, (size_t)n);
    }
}

bool sf_hub_addr_edit(const char *text, size_t len, const hub_storage_hub_addr_t *addr, char *out, size_t cap,
                      size_t *out_len)
{
    size_t start = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        start = 3; /* the BOM is copied as it is */
    }
    const char *nl = len ? memchr(text, '\n', len) : NULL;
    const char *eol = nl != NULL && nl > text && nl[-1] == '\r' ? "\r\n" : "\n";
    bool set = addr != NULL && addr->ip != 0;

    /* Pass 1: where the lines go. The first hub_* line of [venue] (replaced in place), else after the last
     * non-blank line of the first [venue] section, else a new [venue] at the end. */
    size_t at = SIZE_MAX, venue_end = SIZE_MAX;
    bool in_venue = false, in_first = false, venue_seen = false;
    for (size_t i = start; i < len;) {
        size_t a = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        size_t b = i;
        if (i < len) {
            i++;
        }
        line_kind_t k = line_kind(text, a, b);
        if (k == LK_VENUE || k == LK_SECTION) {
            in_venue = k == LK_VENUE;
            in_first = in_venue && !venue_seen;
            venue_seen = venue_seen || in_venue;
        }
        if (k == LK_HUB_KEY && in_venue && at == SIZE_MAX) {
            at = a;
        }
        if (k != LK_BLANK && in_first) {
            venue_end = i; /* after this line's end */
        }
    }
    bool append = at == SIZE_MAX && venue_end == SIZE_MAX;
    if (at == SIZE_MAX) {
        at = venue_end;
    }

    /* Pass 2: every line but the hub_* ones of [venue], the new lines at their place. */
    obuf_t o = {out, cap, 0};
    ob_put(&o, text, start);
    in_venue = false;
    for (size_t i = start; i <= len;) {
        if (set && !append && i == at) {
            if (i > start && text[i - 1] != '\n') {
                ob_put(&o, eol, strlen(eol)); /* after a last line without a line end */
            }
            hub_block(&o, addr, eol);
        }
        if (i == len) {
            break;
        }
        size_t a = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        line_kind_t k = line_kind(text, a, i);
        if (i < len) {
            i++;
        }
        if (k == LK_VENUE || k == LK_SECTION) {
            in_venue = k == LK_VENUE;
        }
        if (!(k == LK_HUB_KEY && in_venue)) {
            ob_put(&o, text + a, i - a);
        }
    }
    if (set && append) {
        if (len > start && text[len - 1] != '\n') {
            ob_put(&o, eol, strlen(eol));
        }
        if (len > start) {
            ob_put(&o, eol, strlen(eol)); /* a blank line before the new section */
        }
        ob_put(&o, "[venue]", 7);
        ob_put(&o, eol, strlen(eol));
        hub_block(&o, addr, eol);
    }
    *out_len = o.n;
    return o.n <= cap;
}

hub_storage_hub_addr_err_t sf_hub_addr_write(const char *dir, const hub_storage_hub_addr_t *addr,
                                             bool no_film_playing, hub_storage_hub_key_t *bad_key)
{
    hub_storage_hub_key_t unused;
    if (bad_key == NULL) {
        bad_key = &unused;
    }
    *bad_key = HUB_STORAGE_HUB_KEYS;
    if (!no_film_playing) {
        return HUB_STORAGE_HUB_ADDR_ON_AIR;
    }
    *bad_key = hub_storage_hub_addr_check(addr);
    if (*bad_key != HUB_STORAGE_HUB_KEYS) {
        return HUB_STORAGE_HUB_ADDR_INVALID;
    }
    if (sf_read_only()) {
        return HUB_STORAGE_HUB_ADDR_READ_ONLY;
    }
    const size_t half = SF_CONTROL_MAX_BYTES + 1;
    char *buf = malloc(2 * half); /* the old text and the new one: off the caller's stack */
    if (buf == NULL) {
        return HUB_STORAGE_HUB_ADDR_IO;
    }
    char *old = buf, *fresh = buf + half;
    size_t n = 0, m = 0;
    char path[SF_PATH_MAX];
    struct stat st;
    hub_storage_hub_addr_err_t res;
    hub_storage_err_t r = sf_control_read(dir, old, half, &n);
    if (r == HUB_STORAGE_ERR_NOT_FOUND) {
        n = 0;
        r = HUB_STORAGE_OK;
    }
    if (r == HUB_STORAGE_ERR_TOO_LARGE) {
        res = HUB_STORAGE_HUB_ADDR_TOO_LARGE;
    } else if (r != HUB_STORAGE_OK) {
        res = HUB_STORAGE_HUB_ADDR_IO;
    } else if (!sf_hub_addr_edit(old, n, addr, fresh, SF_CONTROL_MAX_BYTES, &m)) {
        res = HUB_STORAGE_HUB_ADDR_TOO_LARGE;
    } else if (m == n && memcmp(old, fresh, n) == 0 &&
               (n == 0 || (join(path, sizeof path, dir, "control.ini") && stat(path, &st) == 0))) {
        res = HUB_STORAGE_HUB_ADDR_OK; /* the file says so already: nothing written */
    } else if (sf_replace(dir, "control.ini", fresh, m) == HUB_STORAGE_OK) {
        res = HUB_STORAGE_HUB_ADDR_OK;
    } else {
        res = sf_read_only() ? HUB_STORAGE_HUB_ADDR_READ_ONLY : HUB_STORAGE_HUB_ADDR_IO;
    }
    memset(buf, 0, 2 * half); /* the PIN does not stay in freed memory */
    free(buf);
    return res;
}

/* ------------------------------------------------------------------------- */
/* control.ini: direct copies ([direct], ADR-0014)                           */
/* ------------------------------------------------------------------------- */

const char *sf_direct_key(hub_storage_direct_key_t key)
{
    switch (key) {
        case HUB_STORAGE_DIRECT_KEY_ON:
            return "on";
        case HUB_STORAGE_DIRECT_KEY_MAX_COPIES:
            return "max_copies";
        case HUB_STORAGE_DIRECT_KEY_FRAMES:
            return "frames";
        default:
            return "?";
    }
}

void sf_direct_defaults(hub_storage_direct_t *out)
{
    memset(out, 0, sizeof *out); /* on false, 0 = the build's default, HUB_STORAGE_VENUE_DEFAULT, line 0 */
}

static bool direct_bool(const char *s, size_t n, bool *out)
{
    static const char *const yes[] = {"true", "yes", "on", "1"};
    static const char *const no[] = {"false", "no", "off", "0"};
    for (size_t i = 0; i < 4; i++) {
        if (span_is(s, n, yes[i])) {
            *out = true;
            return true;
        }
        if (span_is(s, n, no[i])) {
            *out = false;
            return true;
        }
    }
    return false;
}

/* Plain decimal digits, 1..max. */
static bool direct_number(const char *s, size_t n, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    if (n == 0) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (uint32_t)(s[i] - '0');
        if (v > max) {
            return false;
        }
    }
    *out = v;
    return v >= 1;
}

void sf_parse_direct(const char *text, size_t len, uint16_t copies_cap, hub_storage_direct_t *out)
{
    sf_direct_defaults(out);
    if (len > SF_CONTROL_MAX_BYTES) {
        for (int k = 0; k < HUB_STORAGE_DIRECT_KEYS; k++) {
            out->src[k] = HUB_STORAGE_VENUE_INVALID;
        }
        return;
    }
    if (copies_cap > HUB_STORAGE_DIRECT_COPIES_MAX) {
        copies_cap = HUB_STORAGE_DIRECT_COPIES_MAX;
    }
    size_t i = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        i = 3; /* UTF-8 BOM (Windows Notepad) */
    }
    bool seen[HUB_STORAGE_DIRECT_KEYS] = {false};
    bool in_direct = false;
    for (int ln = 1; i < len; ln++) {
        size_t a = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        size_t b = i;
        if (i < len) {
            i++;
        }
        while (a < b && is_blank(text[a])) {
            a++;
        }
        while (b > a && (text[b - 1] == '\r' || is_blank(text[b - 1]))) {
            b--;
        }
        if (a == b || text[a] == ';' || text[a] == '#') {
            continue;
        }
        if (text[a] == '[') {
            size_t sa = a + 1, sb = b;
            in_direct = false;
            if (text[b - 1] == ']' && b - a >= 2) {
                sb = b - 1;
                while (sa < sb && is_blank(text[sa])) {
                    sa++;
                }
                while (sb > sa && is_blank(text[sb - 1])) {
                    sb--;
                }
                in_direct = span_is(text + sa, sb - sa, "direct");
            }
            continue;
        }
        const char *eq = memchr(text + a, '=', b - a);
        if (!in_direct || eq == NULL) {
            continue;
        }
        size_t ka = a, kb = (size_t)(eq - text), va = kb + 1, vb = b;
        while (kb > ka && is_blank(text[kb - 1])) {
            kb--;
        }
        while (va < vb && is_blank(text[va])) {
            va++;
        }
        int k = 0;
        while (k < HUB_STORAGE_DIRECT_KEYS && !span_is(text + ka, kb - ka, sf_direct_key((hub_storage_direct_key_t)k))) {
            k++;
        }
        if (k == HUB_STORAGE_DIRECT_KEYS) {
            continue; /* other keys are for later additions */
        }
        if (out->src[k] == HUB_STORAGE_VENUE_INVALID) {
            continue; /* keep the first refused line */
        }
        bool ok = !seen[k]; /* a second line for the key is refused, also after an empty first one */
        seen[k] = true;
        if (ok && va == vb) {
            continue; /* empty: not set */
        }
        bool on = false;
        uint32_t num = 0;
        if (ok) {
            switch (k) {
                case HUB_STORAGE_DIRECT_KEY_ON:
                    ok = direct_bool(text + va, vb - va, &on);
                    break;
                case HUB_STORAGE_DIRECT_KEY_MAX_COPIES:
                    ok = direct_number(text + va, vb - va, copies_cap, &num);
                    break;
                default:
                    ok = direct_number(text + va, vb - va, HUB_STORAGE_DIRECT_FRAMES_MAX, &num);
                    break;
            }
        }
        /* A refused line leaves the key not set: never the first line's value or a nearest one. */
        if (k == HUB_STORAGE_DIRECT_KEY_ON) {
            out->on = ok && on;
        } else if (k == HUB_STORAGE_DIRECT_KEY_MAX_COPIES) {
            out->max_copies = (uint16_t)(ok ? num : 0);
        } else {
            out->frames = (uint8_t)(ok ? num : 0);
        }
        out->src[k] = ok ? HUB_STORAGE_VENUE_SET : HUB_STORAGE_VENUE_INVALID;
        out->line[k] = ln;
    }
}

/* ------------------------------------------------------------------------- */
/* Journal                                                                    */
/* ------------------------------------------------------------------------- */

void sf_journal_header(char *out, size_t cap, uint32_t boot)
{
    snprintf(out, cap, "# auracast-cinema journal v1, boot %05" PRIu32 ": <ms since boot> <entry> per line (docs/storage.md)",
             boot);
}

size_t sf_journal_format(char *out, size_t cap, uint32_t ms, const char *text)
{
    if (cap == 0) {
        return 0;
    }
    int n = snprintf(out, cap, "%" PRIu32 " ", ms);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    size_t pos = (size_t)n;
    size_t room = cap - 1 - pos;
    if (room > HUB_STORAGE_JOURNAL_TEXT_MAX) {
        room = HUB_STORAGE_JOURNAL_TEXT_MAX;
    }
    size_t take = text ? strnlen(text, room + 1) : 0;
    if (take > room) {
        take = room;
        while (take > 0 && ((unsigned char)text[take] & 0xC0) == 0x80) {
            take--; /* never end inside a UTF-8 character */
        }
    }
    for (size_t k = 0; k < take; k++) {
        unsigned char c = (unsigned char)text[k];
        out[pos++] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c;
    }
    out[pos] = '\0';
    return pos;
}
