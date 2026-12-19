/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_storage's pure file logic (storage_files.c, docs/storage.md): library names,
 * list, read, the atomic replace and its recovery, control.ini, the journal line, the log writer's
 * files and the card that cannot be written. Real files in a scratch folder next to the test
 * executable (hs_card/, removed at the end); the fake card (fake_card) fails the writes it is told to.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hub_api.h"
#include "net_proto.h"
#include "storage_files.h"
#include "unity.h"

#if defined(_WIN32)
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define RMDIR(p) _rmdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir((p), 0775)
#define RMDIR(p) rmdir(p)
#endif

#define CARD "hs_card"
#define LIB  CARD "/profiles"

static const char k_valid[] = "[broadcast.1]\nname = One1\nlang = eng\n";

/* ---- scratch folder ---- */

static void wipe_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return;
    }
    char names[64][300];
    int n = 0;
    struct dirent *e;
    while (n < 64 && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
            snprintf(names[n++], sizeof names[0], "%s/%s", dir, e->d_name);
        }
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        struct stat st;
        if (stat(names[i], &st) == 0 && S_ISDIR(st.st_mode)) {
            wipe_dir(names[i]);
            RMDIR(names[i]);
        } else {
            remove(names[i]);
        }
    }
}

static void fresh_card(void)
{
    wipe_dir(CARD);
    MKDIR(CARD);
    MKDIR(LIB);
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static void put_n(const char *path, char c, size_t n)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    for (size_t i = 0; i < n; i++) {
        fputc(c, f);
    }
    fclose(f);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* The file's text; "" when missing. */
static const char *get(const char *path)
{
    static char buf[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    size_t n = 0;
    if (sf_read(path, buf, sizeof buf, &n) != HUB_STORAGE_OK) {
        buf[0] = '\0';
    }
    return buf;
}

/* The file's text without the CRs a PC's text mode adds; "" when missing. */
static const char *get_text(const char *path)
{
    static char buf[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    const char *raw = get(path);
    size_t n = 0;
    for (size_t i = 0; raw[i] != '\0'; i++) {
        if (raw[i] != '\r') {
            buf[n++] = raw[i];
        }
    }
    buf[n] = '\0';
    return buf;
}

/* ---- the fake card: fails the writes it is told to (sf_set_write_hook) ---- */

static struct {
    int calls;           /* writes that reached the card */
    int fail_from;       /* from this write on (1 = the first) the card fails; 0 = never */
    int err;             /* ... with this errno */
    const char *only_op; /* ... and only this kind of write (NULL = every kind) */
} fake;

static int fake_card(const char *op, const char *path)
{
    (void)path;
    fake.calls++;
    if (fake.fail_from > 0 && fake.calls >= fake.fail_from && (fake.only_op == NULL || strcmp(op, fake.only_op) == 0)) {
        return fake.err;
    }
    return 0;
}

static void fake_card_in(int fail_from, int err, const char *only_op)
{
    fake.calls = 0;
    fake.fail_from = fail_from;
    fake.err = err;
    fake.only_op = only_op;
    sf_writes_reset();
    sf_set_write_hook(fake_card);
}

static void fake_card_out(void)
{
    sf_set_write_hook(NULL);
    sf_writes_reset();
}

/* ---- names and error names ---- */

static void test_name_rule(void)
{
    const char *good[] = {"a.ini", "cinema.ini", "Festival_EL-2.ini", "0.ini", "profile2.ini",
                          "abcdefghijklmnopqrstuvwxyz012345.ini" /* 32 */};
    const char *bad[] = {"",           ".ini",       "profile.ini", "a.INI",   "a.ini.bak",
                         "a b.ini",    "../x.ini",   "x/y.ini",     "x\\y.ini", "a.in",
                         "a",          "\xce\xb1.ini", "a.ini ",    " a.ini",   "abcdefghijklmnopqrstuvwxyz0123456.ini" /* 33 */};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(hub_storage_profile_name_ok(good[i]), good[i]);
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(hub_storage_profile_name_ok(bad[i]), bad[i]);
    }
    TEST_ASSERT_FALSE(hub_storage_profile_name_ok(NULL));
}

static void test_err_names(void)
{
    const char *want[] = {"OK", "NO_CARD", "BAD_NAME", "NOT_FOUND", "TOO_LARGE", "INVALID", "IO", "BUSY"};
    for (int e = HUB_STORAGE_OK; e <= HUB_STORAGE_ERR_BUSY; e++) {
        TEST_ASSERT_EQUAL_STRING(want[e], hub_storage_err_name((hub_storage_err_t)e));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_storage_err_name((hub_storage_err_t)99));
}

/* ---- list, read, check ---- */

static void test_list_sorted_and_bounded(void)
{
    fresh_card();
    put(LIB "/b.ini", "bb");
    put(LIB "/a.ini", "a");
    put(LIB "/C.ini", "ccc");
    put(LIB "/notes.txt", "x");
    put(LIB "/profile.ini", "x"); /* the live file's name: never a library file */
    put(LIB "/x y.ini", "x");
    put(LIB "/e.tmp", "x");
    MKDIR(LIB "/d.ini"); /* a folder, not a file */

    hub_storage_profile_info_t out[8];
    int total = -1;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_list(LIB, out, 8, &total));
    TEST_ASSERT_EQUAL_INT(3, total);
    TEST_ASSERT_EQUAL_STRING("C.ini", out[0].name); /* byte order: capitals first */
    TEST_ASSERT_EQUAL_STRING("a.ini", out[1].name);
    TEST_ASSERT_EQUAL_STRING("b.ini", out[2].name);
    TEST_ASSERT_EQUAL_UINT32(3, out[0].bytes);
    TEST_ASSERT_EQUAL_UINT32(1, out[1].bytes);
    TEST_ASSERT_EQUAL_UINT32(2, out[2].bytes);

    /* More files than room: the first names in order, total counts them all. */
    put(LIB "/0.ini", "0");
    memset(out, 0, sizeof out);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_list(LIB, out, 2, &total));
    TEST_ASSERT_EQUAL_INT(4, total);
    TEST_ASSERT_EQUAL_STRING("0.ini", out[0].name);
    TEST_ASSERT_EQUAL_STRING("C.ini", out[1].name);
    TEST_ASSERT_EQUAL_STRING("", out[2].name);

    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_list(LIB, NULL, 0, &total));
    TEST_ASSERT_EQUAL_INT(4, total);

    /* No profiles folder yet: an empty library. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_list(CARD "/missing", out, 8, &total));
    TEST_ASSERT_EQUAL_INT(0, total);
}

static void test_read_limits(void)
{
    fresh_card();
    char buf[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    size_t len = 99;

    put(LIB "/a.ini", "hello");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_read(LIB "/a.ini", buf, sizeof buf, &len));
    TEST_ASSERT_EQUAL_size_t(5, len);
    TEST_ASSERT_EQUAL_STRING("hello", buf);

    /* Exactly fits the caller's buffer, then one byte too many. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_read(LIB "/a.ini", buf, 6, &len));
    TEST_ASSERT_EQUAL_STRING("hello", buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_read(LIB "/a.ini", buf, 5, &len));
    TEST_ASSERT_EQUAL_size_t(0, len);
    TEST_ASSERT_EQUAL_STRING("", buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_read(LIB "/a.ini", buf, 0, &len));

    /* 8192 bytes is the largest profile file, whatever the buffer. */
    put_n(LIB "/big.ini", 'x', HUB_STORAGE_PROFILE_MAX_BYTES);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_read(LIB "/big.ini", buf, sizeof buf, &len));
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_PROFILE_MAX_BYTES, len);
    put_n(LIB "/big.ini", 'x', HUB_STORAGE_PROFILE_MAX_BYTES + 1);
    static char huge[3 * HUB_STORAGE_PROFILE_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_read(LIB "/big.ini", huge, sizeof huge, &len));

    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_read(LIB "/none.ini", buf, sizeof buf, &len));
}

static void test_check_profile(void)
{
    static show_profile_t p;
    int line = -1;
    char msg[96];
    unsigned warnings = 99;

    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_check_profile(k_valid, strlen(k_valid), &p, &line, msg, sizeof msg, &warnings));
    TEST_ASSERT_EQUAL_INT(0, line);
    TEST_ASSERT_EQUAL_STRING("", msg);
    TEST_ASSERT_EQUAL_UINT(0, warnings);
    TEST_ASSERT_EQUAL_STRING("One1", p.bcast[0].name);

    const char *bad = "[broadcast.1]\nrtn = 16\n";
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_INVALID, sf_check_profile(bad, strlen(bad), &p, &line, msg, sizeof msg, NULL));
    TEST_ASSERT_EQUAL_INT(2, line);
    TEST_ASSERT_NOT_NULL(strstr(msg, "rtn"));

    /* A cross-field error has no line. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_INVALID, sf_check_profile("", 0, &p, &line, msg, sizeof msg, NULL));
    TEST_ASSERT_EQUAL_INT(0, line);
    TEST_ASSERT_NOT_EQUAL(0, (int)strlen(msg));

    static char big[HUB_STORAGE_PROFILE_MAX_BYTES + 2];
    memset(big, ';', sizeof big - 1);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_check_profile(big, sizeof big - 1, &p, &line, msg, sizeof msg, NULL));
    TEST_ASSERT_EQUAL_STRING("larger than 8192 bytes", msg);

    /* line, msg and warnings may be NULL. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_INVALID, sf_check_profile(bad, strlen(bad), &p, NULL, NULL, 0, NULL));
}

/* profile.example.ini works on either card of the usbauto build (ADR-0011). */
static void test_example_profile(void)
{
    static show_profile_t p;
    static show_profile_t q;
    static char text[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
    size_t n = sf_example_profile(&p, "Venue", text, sizeof text);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_size_t(strlen(text), n);
    TEST_ASSERT_EQUAL_UINT(4, p.input_channels);
    TEST_ASSERT_EQUAL_UINT(8, p.other.input_channels);
    const char *sec = strstr(text, "[routes.8ch]\n");
    TEST_ASSERT_NOT_NULL(sec);
    TEST_ASSERT_TRUE(sec > strstr(text, "[broadcast.4]\n"));

    unsigned warnings = 99;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_check_profile(text, n, &q, NULL, NULL, 0, &warnings));
    TEST_ASSERT_EQUAL_UINT(0, warnings);
    char err[96];
    TEST_ASSERT_TRUE(show_profile_for_card(&q, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT(4, q.input_channels);
    TEST_ASSERT_TRUE(show_profile_for_card(&q, 8, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT(8, q.input_channels);
    TEST_ASSERT_TRUE(show_profile_validate(&q, err, sizeof err));

    /* Too small a buffer: nothing. */
    char small[64];
    TEST_ASSERT_EQUAL_size_t(0, sf_example_profile(&p, "Venue", small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("", small);
}

/* ---- atomic replace, remove, recovery ---- */

static void test_replace(void)
{
    fresh_card();
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_replace(LIB, "a.ini", "first", 5));
    TEST_ASSERT_EQUAL_STRING("first", get(LIB "/a.ini"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_replace(LIB, "a.ini", "second text", 11));
    TEST_ASSERT_EQUAL_STRING("second text", get(LIB "/a.ini"));
    TEST_ASSERT_FALSE(exists(LIB "/a.tmp"));
    TEST_ASSERT_FALSE(exists(LIB "/a.new"));

    /* Stale leftovers of an earlier failure do not stop a replace. */
    put(LIB "/a.tmp", "stale");
    put(LIB "/a.new", "stale");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_replace(LIB, "a.ini", "third", 5));
    TEST_ASSERT_EQUAL_STRING("third", get(LIB "/a.ini"));
    TEST_ASSERT_FALSE(exists(LIB "/a.tmp"));
    TEST_ASSERT_FALSE(exists(LIB "/a.new"));

    /* The live file in the card's root, an empty text. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_replace(CARD, "profile.ini", k_valid, strlen(k_valid)));
    TEST_ASSERT_EQUAL_STRING(k_valid, get(CARD "/profile.ini"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_replace(LIB, "empty.ini", "", 0));
    TEST_ASSERT_TRUE(exists(LIB "/empty.ini"));

    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_BAD_NAME, sf_replace(LIB, "a.txt", "x", 1));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(CARD "/missing", "a.ini", "x", 1));
}

static void test_remove(void)
{
    fresh_card();
    put(LIB "/a.ini", "a");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_remove(LIB "/a.ini"));
    TEST_ASSERT_FALSE(exists(LIB "/a.ini"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_remove(LIB "/a.ini"));
}

static void test_recover(void)
{
    fresh_card();
    /* Cut after step 2 (both files) and after step 3 (only .new): the new text wins. */
    put(LIB "/a.ini", "old a");
    put(LIB "/a.new", "new a");
    put(LIB "/c.new", "new c");
    /* Cut during step 1: the old file stays, the half-written .tmp goes. */
    put(LIB "/b.ini", "old b");
    put(LIB "/b.tmp", "half");
    put(LIB "/d.tmp", "half");
    /* Not the hub's: other stems and extensions are left alone. */
    put(LIB "/my notes.new", "x");
    put(LIB "/keep.txt", "x");

    TEST_ASSERT_EQUAL_INT(4, sf_recover(LIB, NULL));
    TEST_ASSERT_EQUAL_STRING("new a", get(LIB "/a.ini"));
    TEST_ASSERT_EQUAL_STRING("new c", get(LIB "/c.ini"));
    TEST_ASSERT_EQUAL_STRING("old b", get(LIB "/b.ini"));
    TEST_ASSERT_FALSE(exists(LIB "/a.new"));
    TEST_ASSERT_FALSE(exists(LIB "/b.tmp"));
    TEST_ASSERT_FALSE(exists(LIB "/c.new"));
    TEST_ASSERT_FALSE(exists(LIB "/d.tmp"));
    TEST_ASSERT_FALSE(exists(LIB "/d.ini"));
    TEST_ASSERT_TRUE(exists(LIB "/my notes.new"));
    TEST_ASSERT_TRUE(exists(LIB "/keep.txt"));
    TEST_ASSERT_EQUAL_INT(0, sf_recover(LIB, NULL));

    /* The card's root: only profile.* is the hub's. */
    put(CARD "/profile.ini", "old live");
    put(CARD "/profile.new", "new live");
    put(CARD "/other.new", "x");
    put(CARD "/other.tmp", "x");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "profile"));
    TEST_ASSERT_EQUAL_STRING("new live", get(CARD "/profile.ini"));
    TEST_ASSERT_TRUE(exists(CARD "/other.new"));
    TEST_ASSERT_TRUE(exists(CARD "/other.tmp"));

    /* More leftovers than one pass holds. */
    char path[64];
    for (int i = 0; i < 20; i++) {
        snprintf(path, sizeof path, LIB "/n%02d.new", i);
        put(path, "n");
    }
    TEST_ASSERT_EQUAL_INT(20, sf_recover(LIB, NULL));
    TEST_ASSERT_EQUAL_STRING("n", get(LIB "/n19.ini"));

    TEST_ASSERT_EQUAL_INT(0, sf_recover(CARD "/missing", NULL));
}

/* ---- kit.ini ---- */

static void test_kit_read_write(void)
{
    char buf[HUB_STORAGE_KIT_MAX_BYTES + 1];
    size_t n = 99;
    fresh_card();

    /* No file: NOT_FOUND, an empty buffer. */
    memset(buf, 'x', sizeof buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)n);
    TEST_ASSERT_EQUAL_STRING("", buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_kit_read(CARD "/missing", buf, sizeof buf, &n));

    /* Write, read back; a second write replaces the whole text; an empty text is a file. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, "first\n", 6));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(6, (unsigned)n);
    TEST_ASSERT_EQUAL_STRING("first\n", buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, "second text\n", 12));
    TEST_ASSERT_EQUAL_STRING("second text\n", get(CARD "/kit.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/kit.tmp"));
    TEST_ASSERT_FALSE(exists(CARD "/kit.new"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, "", 0));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)n);
    TEST_ASSERT_TRUE(exists(CARD "/kit.ini"));

    /* The limit: exactly 1024 bytes is fine, 1025 is refused on write (the old file stays) and on read. */
    char big[HUB_STORAGE_KIT_MAX_BYTES + 2];
    memset(big, 'a', sizeof big);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, big, HUB_STORAGE_KIT_MAX_BYTES));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(HUB_STORAGE_KIT_MAX_BYTES, (unsigned)n);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_kit_write(CARD, big, HUB_STORAGE_KIT_MAX_BYTES + 1));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(HUB_STORAGE_KIT_MAX_BYTES, (unsigned)n);
    put_n(CARD "/kit.ini", 'b', HUB_STORAGE_KIT_MAX_BYTES + 1); /* edited by the operator */
    memset(buf, 'x', sizeof buf);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)n);
    TEST_ASSERT_EQUAL_STRING("", buf);

    /* A caller's buffer smaller than the text: TOO_LARGE, empty, no overrun. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, "0123456789", 10));
    char small[10];
    memset(small, 'x', sizeof small);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_kit_read(CARD, small, sizeof small, &n));
    TEST_ASSERT_EQUAL_STRING("", small);
    char fit[11];
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, fit, sizeof fit, &n));
    TEST_ASSERT_EQUAL_STRING("0123456789", fit);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_TOO_LARGE, sf_kit_read(CARD, fit, 0, &n));

    /* A folder that is not there: IO, as for the profiles. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_kit_write(CARD "/missing", "x", 1));
}

/* The control API's own format goes through the file and back (hub_api_kit_format/parse). */
static void test_kit_round_trip(void)
{
    fresh_card();
    char text[HUB_API_KIT_MAX_BYTES], buf[HUB_STORAGE_KIT_MAX_BYTES + 1], msg[96];
    TEST_ASSERT_EQUAL_INT(HUB_API_KIT_MAX_BYTES, HUB_STORAGE_KIT_MAX_BYTES);

    const hub_api_kit_t w[] = {
        {.has_latency = true, .latency_us = 131000, .has_avoid = true, .avoid_wifi = 0x0021},
        {.has_latency = true, .latency_us = 20000},
        {.has_avoid = true, .avoid_wifi = 0x0001},
        {0},
    };
    for (size_t i = 0; i < sizeof w / sizeof w[0]; i++) {
        size_t len = hub_api_kit_format(&w[i], text, sizeof text);
        TEST_ASSERT_TRUE(len > 0);
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_write(CARD, text, len));
        size_t n = 0;
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
        TEST_ASSERT_EQUAL_UINT(len, (unsigned)n);
        hub_api_kit_t r;
        int line = -1;
        TEST_ASSERT_TRUE(hub_api_kit_parse(buf, n, &r, &line, msg, sizeof msg));
        TEST_ASSERT_EQUAL(w[i].has_latency, r.has_latency);
        TEST_ASSERT_EQUAL_UINT32(w[i].has_latency ? w[i].latency_us : 0, r.has_latency ? r.latency_us : 0);
        /* An unset avoid_wifi is written empty, which reads back as set with none avoided. */
        TEST_ASSERT_TRUE(r.has_avoid);
        TEST_ASSERT_EQUAL_UINT16(w[i].has_avoid ? w[i].avoid_wifi : 0, r.avoid_wifi);
    }
}

/* The interrupted write of kit.ini: the recovery at mount (stem "kit"), like profile.* in the root. */
static void test_kit_recover(void)
{
    char buf[HUB_STORAGE_KIT_MAX_BYTES + 1];
    size_t n;

    /* Cut after step 2 or 3: kit.new is complete and wins (with or without the old kit.ini). */
    fresh_card();
    put(CARD "/kit.ini", "old");
    put(CARD "/kit.new", "new");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "kit"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_kit_read(CARD, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_STRING("new", buf);
    TEST_ASSERT_FALSE(exists(CARD "/kit.new"));
    fresh_card();
    put(CARD "/kit.new", "new only");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "kit"));
    TEST_ASSERT_EQUAL_STRING("new only", get(CARD "/kit.ini"));

    /* Cut during step 1: the old file stays, the half-written kit.tmp goes. */
    fresh_card();
    put(CARD "/kit.ini", "old");
    put(CARD "/kit.tmp", "ha");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "kit"));
    TEST_ASSERT_EQUAL_STRING("old", get(CARD "/kit.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/kit.tmp"));
    fresh_card();
    put(CARD "/kit.tmp", "ha");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "kit"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_kit_read(CARD, buf, sizeof buf, &n));

    /* One stem at a time: the profile's pass leaves kit.* alone and the other way round. */
    fresh_card();
    put(CARD "/kit.new", "k");
    put(CARD "/profile.new", "p");
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "profile"));
    TEST_ASSERT_TRUE(exists(CARD "/kit.new"));
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "kit"));
    TEST_ASSERT_EQUAL_STRING("k", get(CARD "/kit.ini"));
    TEST_ASSERT_EQUAL_STRING("p", get(CARD "/profile.ini"));
}

/* The card fails the n-th write of a kit.ini replace, for every n: the old text or the whole new one
 * is there once the recovery has run, the failing card is not written again, and a card that is
 * already read-only fails the write at once, still reading. */
static void test_kit_on_failing_card(void)
{
    char buf[HUB_STORAGE_KIT_MAX_BYTES + 1];
    size_t n;
    bool finished = false;
    for (int at = 1; at <= 16 && !finished; at++) {
        fake_card_out();
        fresh_card();
        put(CARD "/kit.ini", "old");
        fake_card_in(at, EIO, NULL);
        hub_storage_err_t r = sf_kit_write(CARD, "new text", 8);
        if (r == HUB_STORAGE_OK) {
            TEST_ASSERT_FALSE(sf_read_only());
            TEST_ASSERT_EQUAL_STRING("new text", get(CARD "/kit.ini"));
            finished = true;
            break;
        }
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, r);
        TEST_ASSERT_TRUE(sf_read_only());
        TEST_ASSERT_EQUAL_INT_MESSAGE(at, fake.calls, "no write after the failed one");
        /* The next write on this boot does not reach the card, and reads still work. */
        const int calls = fake.calls;
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_kit_write(CARD, "later", 5));
        TEST_ASSERT_EQUAL_INT(calls, fake.calls);
        hub_storage_err_t rr = sf_kit_read(CARD, buf, sizeof buf, &n);
        TEST_ASSERT_TRUE(rr == HUB_STORAGE_OK || rr == HUB_STORAGE_ERR_NOT_FOUND);
        /* The next mount. */
        fake_card_out();
        sf_recover(CARD, "kit");
        const char *now = get(CARD "/kit.ini");
        TEST_ASSERT_TRUE_MESSAGE(strcmp(now, "old") == 0 || strcmp(now, "new text") == 0, now);
        TEST_ASSERT_FALSE(exists(CARD "/kit.tmp"));
        TEST_ASSERT_FALSE(exists(CARD "/kit.new"));
    }
    TEST_ASSERT_TRUE(finished);
    fake_card_out();
}

/* ---- control.ini ---- */

static hub_storage_pin_t pin_of(const char *text, char *pin, int *line)
{
    return sf_parse_pin(text, strlen(text), pin, HUB_STORAGE_PIN_MAX + 1, line);
}

static void test_pin(void)
{
    char pin[HUB_STORAGE_PIN_MAX + 1];
    int line = -1;

    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, pin_of("[control]\npin = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_STRING("123456", pin);
    TEST_ASSERT_EQUAL_INT(0, line);

    /* Windows Notepad: BOM and CRLF; comments, blank lines, other keys and sections. */
    const char *win = "\xEF\xBB\xBF; hub control\r\n\r\n[show]\r\npin = 999999\r\n[ control ]\r\n"
                      "# the PIN\r\nlan = on\r\n  pin\t=\t000123456789  \r\n";
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, pin_of(win, pin, &line));
    TEST_ASSERT_EQUAL_STRING("000123456789", pin);

    /* No file text, no section, no key, the key elsewhere. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("", pin, &line));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("pin = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("[control]\n; pin = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("[other]\npin = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("[Control]\npin = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, pin_of("[control]\nPIN = 123456\n", pin, &line));
    TEST_ASSERT_EQUAL_STRING("", pin);

    /* Refused: too short, too long, not digits, a comment after it, empty, twice. */
    const struct {
        const char *text;
        int line;
    } invalid[] = {
        {"[control]\npin = 12345\n", 2},
        {"[control]\npin = 1234567890123\n", 2},
        {"[control]\npin = 12a456\n", 2},
        {"[control]\npin = 123456 ; mine\n", 2},
        {"[control]\npin = -123456\n", 2},
        {"[control]\npin =\n", 2},
        {"[control]\npin = 123456\n\npin = 654321\n", 4},
        {"[control]\npin = 12345x\npin = 123456\n", 2},
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        strcpy(pin, "leftover");
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_PIN_INVALID, pin_of(invalid[i].text, pin, &line), invalid[i].text);
        TEST_ASSERT_EQUAL_INT_MESSAGE(invalid[i].line, line, invalid[i].text);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("", pin, invalid[i].text);
    }

    /* A file over 4 KB, and a buffer too small for any PIN. */
    static char big[SF_CONTROL_MAX_BYTES + 2];
    memset(big, '\n', sizeof big - 1);
    memcpy(big, "[control]\npin = 123456\n", 23);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_INVALID, sf_parse_pin(big, sizeof big - 1, pin, sizeof pin, &line));
    TEST_ASSERT_EQUAL_INT(0, line);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(big, SF_CONTROL_MAX_BYTES, pin, sizeof pin, &line));
    char small[8];
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, sf_parse_pin("[control]\npin = 123456\n", 23, small, sizeof small, NULL));
    TEST_ASSERT_EQUAL_STRING("", small);
}

/* ---- control.ini: the venue details ---- */

static bool venue_ok_z(hub_storage_venue_field_t f, const char *s)
{
    return hub_storage_venue_ok(f, s, strlen(s));
}

static void test_venue_value_rules(void)
{
    char buf[200];

    /* Wi-Fi name: 1..32 bytes, UTF-8, no control characters; spaces count as they are. */
    TEST_ASSERT_TRUE(venue_ok_z(HUB_STORAGE_VENUE_WIFI_NAME, HUB_STORAGE_VENUE_WIFI_DEFAULT));
    TEST_ASSERT_TRUE(venue_ok_z(HUB_STORAGE_VENUE_WIFI_NAME, "x"));
    TEST_ASSERT_TRUE(venue_ok_z(HUB_STORAGE_VENUE_WIFI_NAME, " x "));
    TEST_ASSERT_FALSE(venue_ok_z(HUB_STORAGE_VENUE_WIFI_NAME, ""));
    memset(buf, 'w', 33);
    TEST_ASSERT_TRUE(hub_storage_venue_ok(HUB_STORAGE_VENUE_WIFI_NAME, buf, 32));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_WIFI_NAME, buf, 33));
    /* 16 Greek letters are 32 bytes; 17 are too many. */
    buf[0] = '\0';
    for (int i = 0; i < 17; i++) {
        strcat(buf, "\xce\xb1");
    }
    TEST_ASSERT_TRUE(hub_storage_venue_ok(HUB_STORAGE_VENUE_WIFI_NAME, buf, 32));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_WIFI_NAME, buf, 34));
    TEST_ASSERT_TRUE(hub_storage_venue_ok(HUB_STORAGE_VENUE_NAME, buf, 34));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_WIFI_NAME, buf, 31)); /* cut inside a letter */
    const char *bad_text[] = {
        "a\tb",          /* tab */
        "a\x7f",         /* DEL */
        "a\xc2\x85" "b", /* U+0085, a C1 control */
        "\xc3\x28",      /* bad continuation */
        "\xc0\xaf",      /* overlong */
        "\xed\xa0\x80",  /* surrogate */
        "\xf4\x90\x80\x80", /* above U+10FFFF */
        "\xce",          /* cut */
    };
    for (size_t i = 0; i < sizeof bad_text / sizeof bad_text[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(venue_ok_z(HUB_STORAGE_VENUE_WIFI_NAME, bad_text[i]), bad_text[i]);
        TEST_ASSERT_FALSE_MESSAGE(venue_ok_z(HUB_STORAGE_VENUE_NAME, bad_text[i]), bad_text[i]);
    }
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_NAME, "a\0b", 3));
    TEST_ASSERT_TRUE(venue_ok_z(HUB_STORAGE_VENUE_NAME, "\xc2\xa0" "EcoFrames \xc2\xa9")); /* U+00A0, U+00A9 */

    /* Venue name: 1..64 bytes. */
    memset(buf, 'n', 65);
    TEST_ASSERT_TRUE(hub_storage_venue_ok(HUB_STORAGE_VENUE_NAME, buf, 64));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_NAME, buf, 65));

    /* Web page: lowercase http/https, a host, RFC 3986 characters, 1..128 bytes. */
    const char *good_url[] = {
        HUB_STORAGE_VENUE_URL_DEFAULT,
        "https://ecoframes.gr/",
        "https://xn--hxajbheg2az3al.xn--qxam/el/?q=1&x=%20#top",
        "http://192.168.4.1:8080/a_b~c",
        "http://[fe80::1]/",
        "https://user@host.example/p;x=1,y=(2)*+!$'",
    };
    for (size_t i = 0; i < sizeof good_url / sizeof good_url[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(venue_ok_z(HUB_STORAGE_VENUE_URL, good_url[i]), good_url[i]);
    }
    const char *bad_url[] = {
        "",
        "ecoframes.gr",
        "http://",
        "https://",
        "http:///path",
        "http://?q",
        "http://#x",
        "HTTP://ecoframes.gr",
        "Https://ecoframes.gr",
        "ftp://ecoframes.gr",
        "javascript:alert(1)",
        "file:///sdcard/control.ini",
        "intent://x#Intent;end",
        "http://eco frames.gr",
        "http://ecoframes.gr/\xce\xb1",
        "http://ecoframes.gr/a\"b",
        "http://ecoframes.gr/<b>",
        "http://ecoframes.gr/a\\b",
        "http://ecoframes.gr/{x}",
        "http://ecoframes.gr/a^b",
        "http://ecoframes.gr/a`b",
        "http://ecoframes.gr/a|b",
        "http://ecoframes.gr\t",
    };
    for (size_t i = 0; i < sizeof bad_url / sizeof bad_url[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(venue_ok_z(HUB_STORAGE_VENUE_URL, bad_url[i]), bad_url[i]);
    }
    strcpy(buf, "http://");
    memset(buf + 7, 'u', 121);
    buf[128] = 'u';
    TEST_ASSERT_TRUE(hub_storage_venue_ok(HUB_STORAGE_VENUE_URL, buf, 128));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_URL, buf, 129));

    /* NULL and an unknown field. */
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_NAME, NULL, 3));
    TEST_ASSERT_FALSE(hub_storage_venue_ok(HUB_STORAGE_VENUE_FIELDS, "x", 1));
    TEST_ASSERT_EQUAL_STRING("?", sf_venue_key(HUB_STORAGE_VENUE_FIELDS));
}

static void assert_default_venue(const hub_storage_venue_t *v)
{
    TEST_ASSERT_EQUAL_STRING("Cinema Wi-Fi", v->wifi_name);
    TEST_ASSERT_EQUAL_STRING("EcoFrames", v->name);
    TEST_ASSERT_EQUAL_STRING("http://ecoframes.gr", v->url);
}

static void test_venue_rate(void)
{
    hub_storage_venue_t v;
    const unsigned good[] = {6, 9, 12, 18, 24, 36, 48, 54};
    char t[16];
    for (unsigned n = 0; n < 100; n++) {
        snprintf(t, sizeof t, "%u", n);
        bool want = false;
        for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
            want = want || good[i] == n;
        }
        TEST_ASSERT_EQUAL_INT_MESSAGE(want, hub_storage_venue_rate_ok(t, strlen(t)), t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(np_air_rate_ok(n), hub_storage_venue_rate_ok(t, strlen(t)), t); /* net_proto's rule */
    }
    const char *bad[] = {"", "06", "+6", "-6", "6 ", "12M", "12.0", "1e1", "0x6", "five", "112", "\xef\xbc\x96"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(hub_storage_venue_rate_ok(bad[i], strlen(bad[i])), bad[i]);
    }
    TEST_ASSERT_FALSE(hub_storage_venue_rate_ok("6", 0));
    TEST_ASSERT_FALSE(hub_storage_venue_rate_ok(NULL, 1));
    TEST_ASSERT_FALSE(hub_storage_venue_rate_ok("6x", 2));
    TEST_ASSERT_TRUE(hub_storage_venue_rate_ok("6x", 1)); /* len bytes, no NUL needed */

    /* Parsing: set, beside the other keys, Notepad's BOM and CRLF, no final newline. */
    const char *ok = "[venue]\nname = X\nmulticast_rate = 12\nurl = http://x.gr\n";
    sf_parse_venue(ok, strlen(ok), &v);
    TEST_ASSERT_EQUAL_UINT8(12, v.multicast_rate);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.rate_src);
    TEST_ASSERT_EQUAL_INT(3, v.rate_line);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[HUB_STORAGE_VENUE_NAME]);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[HUB_STORAGE_VENUE_URL]);
    const char *win = "\xEF\xBB\xBF[venue]\r\n multicast_rate\t=  54 \r\n";
    sf_parse_venue(win, strlen(win), &v);
    TEST_ASSERT_EQUAL_UINT8(54, v.multicast_rate);
    const char *one = "[venue]\nmulticast_rate = 9";
    sf_parse_venue(one, strlen(one), &v);
    TEST_ASSERT_EQUAL_UINT8(9, v.multicast_rate);

    /* Refused: 6, INVALID, the line, and the other keys untouched. */
    const char *refused[] = {
        "[venue]\nmulticast_rate = 12M\n",
        "[venue]\nmulticast_rate = 7\n",
        "[venue]\nmulticast_rate = 06\n",
        "[venue]\nmulticast_rate = 12\nmulticast_rate = 12\n",
        "[venue]\nmulticast_rate = 7\nmulticast_rate = 12\n",
        "[venue]\nmulticast_rate = 6 Mbit\n",
    };
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        sf_parse_venue(refused[i], strlen(refused[i]), &v);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(6, v.multicast_rate, refused[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_INVALID, v.rate_src, refused[i]);
        TEST_ASSERT_TRUE_MESSAGE(v.rate_line >= 2, refused[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_DEFAULT, v.src[HUB_STORAGE_VENUE_NAME], refused[i]);
    }
    sf_parse_venue(refused[3], strlen(refused[3]), &v);
    TEST_ASSERT_EQUAL_INT(3, v.rate_line); /* the second line counts */
    sf_parse_venue(refused[4], strlen(refused[4]), &v);
    TEST_ASSERT_EQUAL_INT(2, v.rate_line); /* the first refused line is kept */

    /* Not set: no warning, 6. */
    const char *notset[] = {"[venue]\nmulticast_rate =\n", "[venue]\n; multicast_rate = 12\n",
                            "[direct]\nmulticast_rate = 12\n", "multicast_rate = 12\n",
                            "[venue]\nMulticast_Rate = 12\n", "[venue]\nrate = 12\n"};
    for (size_t i = 0; i < sizeof notset / sizeof notset[0]; i++) {
        sf_parse_venue(notset[i], strlen(notset[i]), &v);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(6, v.multicast_rate, notset[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_DEFAULT, v.rate_src, notset[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, v.rate_line, notset[i]);
    }

    /* Over 4 KB: the whole file is refused, the rate too (line 0). */
    static char big[SF_CONTROL_MAX_BYTES + 64];
    memset(big, ' ', sizeof big);
    memcpy(big, "[venue]\nmulticast_rate = 12\n", 28);
    sf_parse_venue(big, sizeof big, &v);
    TEST_ASSERT_EQUAL_UINT8(6, v.multicast_rate);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_INVALID, v.rate_src);
    TEST_ASSERT_EQUAL_INT(0, v.rate_line);

    /* The macro the consumers test, and the default as net_proto has it. */
    static char hdr[16 * 1024]; /* hub_storage.h is not compiled on the host: read its text */
    char hp[512];
    snprintf(hp, sizeof hp, "%s/fw-p4-hub/components/hub_storage/include/hub_storage.h", HUB_STORAGE_REPO_DIR);
    FILE *hf = fopen(hp, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(hf, hp);
    size_t hn = fread(hdr, 1, sizeof hdr - 1, hf);
    fclose(hf);
    hdr[hn] = 0;
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(hdr, "#define HUB_STORAGE_VENUE_MCAST_RATE 1"), "the macro p4-core tests");
    TEST_ASSERT_EQUAL_UINT(NP_AIR_RATE_DEFAULT_MBPS, HUB_STORAGE_VENUE_RATE_DEFAULT);
}

/* ---- the hub's address ([venue] hub_*, docs/storage.md "The hub's address") ---- */

/* a.b.c.d in network byte order (the first byte in memory is a), as esp_ip4_addr_t.addr. */
static uint32_t ip4(unsigned a, unsigned b, unsigned c, unsigned d)
{
    unsigned char x[4] = {(unsigned char)a, (unsigned char)b, (unsigned char)c, (unsigned char)d};
    uint32_t v;
    memcpy(&v, x, sizeof v);
    return v;
}

static uint32_t ip_of(const char *s)
{
    uint32_t v = 0xDEADBEEFu;
    TEST_ASSERT_TRUE_MESSAGE(hub_storage_ipv4_parse(s, strlen(s), &v), s);
    return v;
}

static hub_storage_hub_addr_t hub_addr(const char *ip, const char *mask, const char *gw, uint8_t dhcp, uint8_t wait)
{
    hub_storage_hub_addr_t a = {ip_of(ip), ip_of(mask), ip_of(gw), dhcp, wait};
    return a;
}

/* The rules: the vectors for net_proto's np_hub_addr_ok() (p4-mcast). */
static void test_hub_addr_rules(void)
{
    uint32_t v = 0;
    TEST_ASSERT_TRUE(hub_storage_ipv4_parse("192.168.50.10", 13, &v));
    TEST_ASSERT_EQUAL_HEX32(ip4(192, 168, 50, 10), v);
    const unsigned char *bytes = (const unsigned char *)&v;
    TEST_ASSERT_EQUAL_HEX8(192, bytes[0]); /* network byte order: the first number first in memory */
    TEST_ASSERT_EQUAL_HEX8(10, bytes[3]);
    char text[16];
    TEST_ASSERT_EQUAL_UINT(13, sf_ipv4_text(v, text, sizeof text));
    TEST_ASSERT_EQUAL_STRING("192.168.50.10", text);
    TEST_ASSERT_TRUE(hub_storage_ipv4_parse("0.0.0.0", 7, &v));
    TEST_ASSERT_EQUAL_HEX32(0, v);
    TEST_ASSERT_TRUE(hub_storage_ipv4_parse("255.255.255.255", 15, NULL));
    TEST_ASSERT_TRUE(hub_storage_ipv4_parse("10.0.0.1x", 8, NULL)); /* len bytes, no NUL needed */
    const char *bad[] = {"",          "1.2.3",       "1.2.3.4.5",   "1.2.3.",       ".1.2.3",     "1..2.3",
                         "256.1.1.1", "1.2.3.256",   "01.2.3.4",    "1.2.3.04",     "1.2.3.00",   "1.2.3.0004",
                         "+1.2.3.4",  "-1.2.3.4",    " 1.2.3.4",    "1.2.3.4 ",     "1.2 .3.4",   "1.2.3.4/24",
                         "0x1.2.3.4", "1,2,3,4",     "a.b.c.d",     "1.2.3.1000",   "1234.1.1.1", "\xef\xbc\x91.2.3.4"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(hub_storage_ipv4_parse(bad[i], strlen(bad[i]), NULL), bad[i]);
    }
    TEST_ASSERT_FALSE(hub_storage_ipv4_parse(NULL, 7, NULL));

    /* The address: refused ranges, and the subnet's network and broadcast addresses. */
    const uint32_t m24 = ip4(255, 255, 255, 0);
    const char *good_ip[] = {"192.168.50.10", "10.0.0.1", "1.0.0.1", "126.255.255.254", "128.0.0.1", "169.253.1.1",
                             "169.255.1.1", "172.16.0.5", "223.255.255.254", "192.168.1.254"};
    for (size_t i = 0; i < sizeof good_ip / sizeof good_ip[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(hub_storage_hub_addr_ok(ip_of(good_ip[i]), m24, 0), good_ip[i]);
    }
    const char *bad_ip[] = {"0.0.0.0",     "0.1.2.3",   "127.0.0.1",       "127.255.255.254", "169.254.0.1",
                            "169.254.9.9", "224.0.0.1", "239.255.255.250", "240.0.0.1",       "255.255.255.254",
                            "192.168.1.0", "192.168.1.255"};
    for (size_t i = 0; i < sizeof bad_ip / sizeof bad_ip[0]; i++) {
        TEST_ASSERT_FALSE_MESSAGE(hub_storage_hub_addr_ok(ip_of(bad_ip[i]), m24, 0), bad_ip[i]);
        hub_storage_hub_addr_t a = {ip_of(bad_ip[i]), m24, 0, HUB_STORAGE_HUB_DHCP_OFF, 0};
        TEST_ASSERT_EQUAL_INT_MESSAGE(bad_ip[i][0] == '0' && strcmp(bad_ip[i], "0.0.0.0") == 0 ? HUB_STORAGE_HUB_KEYS
                                                                                              : HUB_STORAGE_HUB_KEY_ADDRESS,
                                      hub_storage_hub_addr_check(&a), bad_ip[i]); /* ip 0 = clear */
    }

    /* The mask: every prefix length, contiguous only. */
    for (int prefix = 0; prefix <= 32; prefix++) {
        uint32_t host = prefix == 0 ? 0 : 0xFFFFFFFFu << (32 - prefix);
        uint32_t m = ip4(host >> 24, (host >> 16) & 0xFF, (host >> 8) & 0xFF, host & 0xFF);
        bool want = prefix >= 8 && prefix <= 30;
        char msg[16];
        snprintf(msg, sizeof msg, "/%d", prefix);
        TEST_ASSERT_EQUAL_INT_MESSAGE(want, hub_storage_hub_addr_ok(ip4(10, 0, 0, 1), m, 0), msg);
    }
    const char *bad_mask[] = {"255.0.255.0", "255.255.255.253", "0.255.255.255", "255.255.0.255", "128.0.0.0"};
    for (size_t i = 0; i < sizeof bad_mask / sizeof bad_mask[0]; i++) {
        hub_storage_hub_addr_t a = {ip4(10, 0, 0, 1), ip_of(bad_mask[i]), 0, HUB_STORAGE_HUB_DHCP_OFF, 0};
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_HUB_KEY_NETMASK, hub_storage_hub_addr_check(&a), bad_mask[i]);
    }
    /* /30: two hosts; /8 with the 0.0.0.0-like host part refused. */
    TEST_ASSERT_TRUE(hub_storage_hub_addr_ok(ip4(10, 0, 0, 1), ip4(255, 255, 255, 252), ip4(10, 0, 0, 2)));
    TEST_ASSERT_FALSE(hub_storage_hub_addr_ok(ip4(10, 0, 0, 3), ip4(255, 255, 255, 252), 0));
    TEST_ASSERT_FALSE(hub_storage_hub_addr_ok(ip4(10, 0, 0, 0), ip4(255, 0, 0, 0), 0));
    TEST_ASSERT_TRUE(hub_storage_hub_addr_ok(ip4(10, 0, 1, 0), ip4(255, 255, 0, 0), 0)); /* .0 can be a host */

    /* The gateway: 0, or a host of the subnet that is not the hub. */
    const uint32_t hub = ip4(192, 168, 50, 10);
    TEST_ASSERT_TRUE(hub_storage_hub_addr_ok(hub, m24, 0));
    TEST_ASSERT_TRUE(hub_storage_hub_addr_ok(hub, m24, ip4(192, 168, 50, 1)));
    TEST_ASSERT_TRUE(hub_storage_hub_addr_ok(hub, m24, ip4(192, 168, 50, 254)));
    const uint32_t bad_gw[] = {hub, ip4(192, 168, 50, 0), ip4(192, 168, 50, 255), ip4(192, 168, 51, 1),
                               ip4(10, 0, 0, 1), ip4(255, 255, 255, 255)};
    for (size_t i = 0; i < sizeof bad_gw / sizeof bad_gw[0]; i++) {
        hub_storage_hub_addr_t a = {hub, m24, bad_gw[i], HUB_STORAGE_HUB_DHCP_OFF, 0};
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEY_GATEWAY, hub_storage_hub_addr_check(&a));
        TEST_ASSERT_FALSE(hub_storage_hub_addr_ok(hub, m24, bad_gw[i]));
    }
    /* A gateway in a refused range, inside a /8 that holds it. */
    TEST_ASSERT_FALSE(hub_storage_hub_addr_ok(ip4(169, 1, 1, 1), ip4(255, 0, 0, 0), ip4(169, 254, 0, 1)));

    /* dhcp and its wait. */
    hub_storage_hub_addr_t a = {hub, m24, 0, HUB_STORAGE_HUB_DHCP_OFF, 0};
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEYS, hub_storage_hub_addr_check(&a));
    a.dhcp_wait_s = 250; /* ignored with off */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEYS, hub_storage_hub_addr_check(&a));
    a.dhcp = 2;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEY_DHCP, hub_storage_hub_addr_check(&a));
    a.dhcp = HUB_STORAGE_HUB_DHCP_FIRST;
    for (unsigned w = 0; w <= 255; w++) {
        a.dhcp_wait_s = (uint8_t)w;
        bool want = w >= HUB_STORAGE_HUB_DHCP_WAIT_MIN && w <= HUB_STORAGE_HUB_DHCP_WAIT_MAX;
        TEST_ASSERT_EQUAL_INT(want ? HUB_STORAGE_HUB_KEYS : HUB_STORAGE_HUB_KEY_DHCP_WAIT, hub_storage_hub_addr_check(&a));
    }
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEYS, hub_storage_hub_addr_check(NULL)); /* clear */

    /* Names. */
    const char *keys[] = {"hub_address", "hub_netmask", "hub_gateway", "hub_dhcp", "hub_dhcp_wait"};
    for (int k = 0; k < HUB_STORAGE_HUB_KEYS; k++) {
        TEST_ASSERT_EQUAL_STRING(keys[k], hub_storage_hub_key_name((hub_storage_hub_key_t)k));
        TEST_ASSERT_NOT_NULL(strstr(sf_hub_key_rule((hub_storage_hub_key_t)k), "set once"));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_storage_hub_key_name(HUB_STORAGE_HUB_KEYS));
    const char *errs[] = {"OK", "ON_AIR", "INVALID", "NO_CARD", "READ_ONLY", "TOO_LARGE", "IO", "BUSY"};
    for (int e = 0; e <= HUB_STORAGE_HUB_ADDR_BUSY; e++) {
        TEST_ASSERT_EQUAL_STRING(errs[e], hub_storage_hub_addr_err_name((hub_storage_hub_addr_err_t)e));
    }
}

static void assert_hub_not_set(const hub_storage_venue_t *v, hub_storage_venue_src_t src, const char *msg)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(src, v->hub_addr_src, msg);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0, v->hub_ip, msg);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0, v->hub_netmask, msg);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0, v->hub_gw, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(HUB_STORAGE_HUB_DHCP_OFF, v->hub_dhcp, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, v->hub_dhcp_wait_s, msg);
}

static void test_hub_addr_parse(void)
{
    hub_storage_venue_t v;

    /* Defaults: nothing set, all zero. */
    sf_venue_defaults(&v);
    assert_hub_not_set(&v, HUB_STORAGE_VENUE_DEFAULT, "defaults");
    TEST_ASSERT_EQUAL_INT(0, v.hub_addr_line);

    /* Set: only the address (the other four take their defaults), all five, Notepad's BOM and CRLF. */
    const char *only = "[venue]\nname = X\nhub_address = 192.168.50.10\n";
    sf_parse_venue(only, strlen(only), &v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
    TEST_ASSERT_EQUAL_HEX32(ip4(192, 168, 50, 10), v.hub_ip);
    TEST_ASSERT_EQUAL_HEX32(ip4(255, 255, 255, 0), v.hub_netmask);
    TEST_ASSERT_EQUAL_HEX32(0, v.hub_gw);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_OFF, v.hub_dhcp);
    TEST_ASSERT_EQUAL_UINT8(0, v.hub_dhcp_wait_s);
    TEST_ASSERT_EQUAL_INT(3, v.hub_addr_line);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[HUB_STORAGE_VENUE_NAME]); /* the other keys as before */
    const char *all = "\xEF\xBB\xBF[venue]\r\n hub_address\t= 10.1.2.3 \r\nhub_netmask = 255.255.0.0\r\n"
                      "hub_gateway = 10.1.0.1\r\nhub_dhcp = first\r\nhub_dhcp_wait = 120\r\n";
    sf_parse_venue(all, strlen(all), &v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
    TEST_ASSERT_EQUAL_HEX32(ip4(10, 1, 2, 3), v.hub_ip);
    TEST_ASSERT_EQUAL_HEX32(ip4(255, 255, 0, 0), v.hub_netmask);
    TEST_ASSERT_EQUAL_HEX32(ip4(10, 1, 0, 1), v.hub_gw);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_FIRST, v.hub_dhcp);
    TEST_ASSERT_EQUAL_UINT8(120, v.hub_dhcp_wait_s);
    TEST_ASSERT_EQUAL_INT(2, v.hub_addr_line);
    const char *first = "[venue]\nhub_dhcp = first\nhub_address = 10.0.0.9\nhub_dhcp_wait =\n";
    sf_parse_venue(first, strlen(first), &v);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_FIRST, v.hub_dhcp);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_WAIT_DEFAULT, v.hub_dhcp_wait_s); /* empty = 8 */
    /* With off, hub_dhcp_wait is not read at all (even a bad or doubled one). */
    const char *off = "[venue]\nhub_address = 10.0.0.9\nhub_dhcp_wait = 999\nhub_dhcp_wait = x\n";
    sf_parse_venue(off, strlen(off), &v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
    TEST_ASSERT_EQUAL_UINT8(0, v.hub_dhcp_wait_s);
    /* Two [venue] sections are one: keys from both. */
    const char *two = "[venue]\nhub_address = 10.0.0.9\n[direct]\non = true\n[venue]\nhub_gateway = 10.0.0.1\n";
    sf_parse_venue(two, strlen(two), &v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
    TEST_ASSERT_EQUAL_HEX32(ip4(10, 0, 0, 1), v.hub_gw);

    /* Not set: no hub_address (the others alone do nothing, even refused ones), or an empty one. */
    const char *notset[] = {"",
                            "[venue]\nname = X\n",
                            "[venue]\nhub_address =\n",
                            "[venue]\nhub_address =\nhub_netmask = 1.2.3.4\n",
                            "[venue]\nhub_netmask = 255.255.255.0\nhub_dhcp = first\nhub_dhcp = first\n",
                            "[venue]\n; hub_address = 192.168.50.10\n",
                            "[direct]\nhub_address = 192.168.50.10\n",
                            "[control]\nhub_address = 192.168.50.10\n",
                            "hub_address = 192.168.50.10\n",
                            "[venue]\nHub_Address = 192.168.50.10\n",
                            "[venue]\nhub_addr = 192.168.50.10\n",
                            "[Venue]\nhub_address = 192.168.50.10\n"};
    for (size_t i = 0; i < sizeof notset / sizeof notset[0]; i++) {
        sf_parse_venue(notset[i], strlen(notset[i]), &v);
        assert_hub_not_set(&v, HUB_STORAGE_VENUE_DEFAULT, notset[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, v.hub_addr_line, notset[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, v.hub_addr_key, notset[i]);
    }

    /* Invalid: all five ignored, the line and the key of the first refusal; the other venue keys untouched. */
    const struct {
        const char *text;
        int line;
        hub_storage_hub_key_t key;
    } refused[] = {
        {"[venue]\nhub_address = 192.168.050.10\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 192.168.50.10/24\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = hub.local\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 127.0.0.1\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 0.0.0.0\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 169.254.1.1\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 224.0.0.251\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 192.168.50.255\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_netmask = 255.255.255.0\nhub_address = 192.168.50.0\n", 3, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 10.0.0.1\nhub_address = 10.0.0.1\n", 3, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address =\nhub_address = 10.0.0.1\n", 3, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 10.0.0.1\nhub_netmask = 255.255.255.253\n", 3, HUB_STORAGE_HUB_KEY_NETMASK},
        {"[venue]\nhub_address = 10.0.0.1\nhub_netmask = 255.255.255.255\n", 3, HUB_STORAGE_HUB_KEY_NETMASK},
        {"[venue]\nhub_address = 10.0.0.1\nhub_netmask = 254.0.0.0\n", 3, HUB_STORAGE_HUB_KEY_NETMASK},
        {"[venue]\nhub_address = 10.0.0.1\nhub_netmask = /24\n", 3, HUB_STORAGE_HUB_KEY_NETMASK},
        {"[venue]\nhub_address = 10.0.0.1\nhub_netmask = 255.0.0.0\nhub_netmask = 255.0.0.0\n", 4,
         HUB_STORAGE_HUB_KEY_NETMASK},
        {"[venue]\nhub_address = 10.0.0.3\nhub_netmask = 255.255.255.252\n", 2, HUB_STORAGE_HUB_KEY_ADDRESS},
        {"[venue]\nhub_address = 10.0.0.1\nhub_gateway = 10.0.1.1\n", 3, HUB_STORAGE_HUB_KEY_GATEWAY},
        {"[venue]\nhub_address = 10.0.0.1\nhub_gateway = 10.0.0.1\n", 3, HUB_STORAGE_HUB_KEY_GATEWAY},
        {"[venue]\nhub_address = 10.0.0.1\nhub_gateway = 10.0.0.255\n", 3, HUB_STORAGE_HUB_KEY_GATEWAY},
        {"[venue]\nhub_address = 10.0.0.1\nhub_gateway = none\n", 3, HUB_STORAGE_HUB_KEY_GATEWAY},
        {"[venue]\nhub_gateway = 10.0.0.2\nhub_address = 10.0.0.1\nhub_gateway = 10.0.0.2\n", 4,
         HUB_STORAGE_HUB_KEY_GATEWAY},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = on\n", 3, HUB_STORAGE_HUB_KEY_DHCP},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = Off\n", 3, HUB_STORAGE_HUB_KEY_DHCP},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = off\nhub_dhcp = off\n", 4, HUB_STORAGE_HUB_KEY_DHCP},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = first\nhub_dhcp_wait = 1\n", 4, HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = first\nhub_dhcp_wait = 121\n", 4, HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = first\nhub_dhcp_wait = 08\n", 4, HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = first\nhub_dhcp_wait = 8s\n", 4, HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        {"[venue]\nhub_address = 10.0.0.1\nhub_dhcp = first\nhub_dhcp_wait = 8\nhub_dhcp_wait = 8\n", 5,
         HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        /* the first refusal in key order wins */
        {"[venue]\nhub_dhcp = maybe\nhub_address = 10.0.0.1\nhub_netmask = 1.1.1.1\n", 4, HUB_STORAGE_HUB_KEY_NETMASK},
    };
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        const char *t = refused[i].text;
        char with_name[256];
        snprintf(with_name, sizeof with_name, "%sname = X\n", t);
        sf_parse_venue(with_name, strlen(with_name), &v);
        assert_hub_not_set(&v, HUB_STORAGE_VENUE_INVALID, t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(refused[i].line, v.hub_addr_line, t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(refused[i].key, v.hub_addr_key, t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_SET, v.src[HUB_STORAGE_VENUE_NAME], t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_DEFAULT, v.rate_src, t);
    }

    /* Over 4 KB: the whole file is refused (line 0). */
    static char big[SF_CONTROL_MAX_BYTES + 64];
    memset(big, ' ', sizeof big);
    memcpy(big, "[venue]\nhub_address = 10.0.0.1\n", 31);
    sf_parse_venue(big, sizeof big, &v);
    assert_hub_not_set(&v, HUB_STORAGE_VENUE_INVALID, "over 4 KB");
    TEST_ASSERT_EQUAL_INT(0, v.hub_addr_line);
    TEST_ASSERT_EQUAL_INT(0, v.hub_addr_key);
    sf_parse_venue(big, SF_CONTROL_MAX_BYTES, &v); /* exactly 4 KB is read */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
}

/* sf_hub_addr_edit: only the hub_* lines of [venue] change; every other byte stays. */
static const char *edited(const char *text, const hub_storage_hub_addr_t *a)
{
    static char out[SF_CONTROL_MAX_BYTES + 1];
    size_t n = 0;
    TEST_ASSERT_TRUE(sf_hub_addr_edit(text, strlen(text), a, out, SF_CONTROL_MAX_BYTES, &n));
    out[n] = '\0';
    return out;
}

#define HUB_LINES_24 "hub_address = 192.168.50.10\nhub_netmask = 255.255.255.0\nhub_gateway = 0.0.0.0\nhub_dhcp = off\n"

static void test_hub_addr_edit(void)
{
    const hub_storage_hub_addr_t a24 = hub_addr("192.168.50.10", "255.255.255.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0);
    const hub_storage_hub_addr_t a16 =
        hub_addr("10.1.2.3", "255.255.0.0", "10.1.0.1", HUB_STORAGE_HUB_DHCP_FIRST, 20);

    /* No hub lines yet: after the last non-blank line of [venue] (a comment counts), before the blank line. */
    const char *plain = "; c\n[control]\npin = 123456\n\n[venue]\nname = X\n; note\n\n[direct]\non = true\n";
    TEST_ASSERT_EQUAL_STRING("; c\n[control]\npin = 123456\n\n[venue]\nname = X\n; note\n" HUB_LINES_24
                             "\n[direct]\non = true\n",
                             edited(plain, &a24));

    /* Hub lines there: the new ones where the first one was, the others removed, other keys kept in order. */
    const char *had = "[venue]\nhub_address = 10.0.0.5\nname = X\n  hub_dhcp\t= first  \nhub_dhcp_wait = 30\n"
                      "url = http://x.gr\nhub_address = 10.0.0.6\n";
    TEST_ASSERT_EQUAL_STRING("[venue]\nhub_address = 10.1.2.3\nhub_netmask = 255.255.0.0\nhub_gateway = 10.1.0.1\n"
                             "hub_dhcp = first\nhub_dhcp_wait = 20\nname = X\nurl = http://x.gr\n",
                             edited(had, &a16));

    /* Notepad: BOM and CRLF kept, no [venue] (a new section at the end), no final line end. */
    const char *win = "\xEF\xBB\xBF[control]\r\npin = 123456";
    TEST_ASSERT_EQUAL_STRING("\xEF\xBB\xBF[control]\r\npin = 123456\r\n\r\n[venue]\r\nhub_address = 192.168.50.10\r\n"
                             "hub_netmask = 255.255.255.0\r\nhub_gateway = 0.0.0.0\r\nhub_dhcp = off\r\n",
                             edited(win, &a24));
    /* An empty file (or a missing one) gets just the section. */
    TEST_ASSERT_EQUAL_STRING("[venue]\n" HUB_LINES_24, edited("", &a24));

    /* hub_* keys outside [venue] and commented ones are not ours; [venue] as the last line without a line end. */
    const char *other = "[direct]\nhub_address = 1.2.3.4\n[venue]\n; hub_address = 1.1.1.1\nname = X";
    TEST_ASSERT_EQUAL_STRING("[direct]\nhub_address = 1.2.3.4\n[venue]\n; hub_address = 1.1.1.1\nname = X\n" HUB_LINES_24,
                             edited(other, &a24));

    /* Two [venue] sections: the lines go where the first hub line was, the old ones of both sections go. */
    const char *two = "[venue]\nname = X\nhub_dhcp = off\n[direct]\non = 1\n[venue]\nhub_address = 10.9.9.9\n";
    TEST_ASSERT_EQUAL_STRING("[venue]\nname = X\n" HUB_LINES_24 "[direct]\non = 1\n[venue]\n", edited(two, &a24));

    /* Set twice: the second edit changes nothing. */
    const char *once = edited(plain, &a24);
    static char copy[SF_CONTROL_MAX_BYTES + 1];
    snprintf(copy, sizeof copy, "%s", once);
    TEST_ASSERT_EQUAL_STRING(copy, edited(copy, &a24));

    /* Clearing: the lines go, nothing else changes (a [venue] the hub added stays, empty). */
    TEST_ASSERT_EQUAL_STRING(plain, edited(copy, NULL));
    hub_storage_hub_addr_t zero = {0};
    TEST_ASSERT_EQUAL_STRING("[venue]\nname = X\nurl = http://x.gr\n", edited(had, &zero));
    TEST_ASSERT_EQUAL_STRING(plain, edited(plain, NULL));
    TEST_ASSERT_EQUAL_STRING("", edited("", NULL));
    TEST_ASSERT_EQUAL_STRING("[venue]\n", edited("[venue]\n" HUB_LINES_24, NULL));

    /* Every byte outside the hub lines, for every byte value in a comment and a value. */
    static char odd[600];
    size_t k = 0;
    k += (size_t)snprintf(odd + k, sizeof odd - k, "[venue]\n;");
    for (int c = 1; c < 256; c++) {
        if (c != '\n') {
            odd[k++] = (char)c;
        }
    }
    k += (size_t)snprintf(odd + k, sizeof odd - k, "\nname = \xce\x9a\xce\xb9\xce\xbd\xce\xb7\xce\xbc\xce\xb1\t \n");
    odd[k] = '\0';
    char want[700];
    snprintf(want, sizeof want, "%s%s", odd, HUB_LINES_24);
    TEST_ASSERT_EQUAL_MEMORY(want, edited(odd, &a24), strlen(want));
    TEST_ASSERT_EQUAL_STRING(odd, edited(want, NULL));

    /* Too small an output: false, and the length it needs. */
    char small[16];
    size_t n = 0;
    TEST_ASSERT_FALSE(sf_hub_addr_edit(plain, strlen(plain), &a24, small, sizeof small, &n));
    TEST_ASSERT_EQUAL_UINT(strlen(plain) + strlen(HUB_LINES_24), n);
}

static void parse_card(hub_storage_venue_t *v)
{
    static char text[SF_CONTROL_MAX_BYTES + 1];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_control_read(CARD, text, sizeof text, &n));
    sf_parse_venue(text, n, v);
}

static void test_hub_addr_write(void)
{
    const char *base = "[control]\npin = 123456\n\n[venue]\nwifi_name = Kino\nmulticast_rate = 12\n\n[direct]\non = true\n";
    const hub_storage_hub_addr_t a = hub_addr("192.168.50.10", "255.255.255.0", "192.168.50.1", HUB_STORAGE_HUB_DHCP_FIRST, 15);
    hub_storage_hub_key_t bad = HUB_STORAGE_HUB_KEY_DHCP;
    hub_storage_venue_t v;
    char pin[HUB_STORAGE_PIN_MAX + 1];
    int line = 0;

    /* Round trip: write, read back as the next mount does; the PIN and the other keys stay. */
    fresh_card();
    put(CARD "/control.ini", base);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, &a, true, &bad));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEYS, bad);
    parse_card(&v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
    TEST_ASSERT_EQUAL_HEX32(a.ip, v.hub_ip);
    TEST_ASSERT_EQUAL_HEX32(a.netmask, v.hub_netmask);
    TEST_ASSERT_EQUAL_HEX32(a.gw, v.hub_gw);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_FIRST, v.hub_dhcp);
    TEST_ASSERT_EQUAL_UINT8(15, v.hub_dhcp_wait_s);
    TEST_ASSERT_EQUAL_STRING("Kino", v.wifi_name);
    TEST_ASSERT_EQUAL_UINT8(12, v.multicast_rate);
    const char *text = get(CARD "/control.ini");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(text, strlen(text), pin, sizeof pin, &line));
    TEST_ASSERT_EQUAL_STRING("123456", pin);
    TEST_ASSERT_EQUAL_STRING("[control]\npin = 123456\n\n[venue]\nwifi_name = Kino\nmulticast_rate = 12\n"
                             "hub_address = 192.168.50.10\nhub_netmask = 255.255.255.0\nhub_gateway = 192.168.50.1\n"
                             "hub_dhcp = first\nhub_dhcp_wait = 15\n\n[direct]\non = true\n",
                             text);
    TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
    TEST_ASSERT_FALSE(exists(CARD "/control.new"));

    /* Set twice: the second call writes nothing (the card sees no write). */
    fake_card_in(0, 0, NULL);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, &a, true, NULL));
    TEST_ASSERT_EQUAL_INT(0, fake.calls);
    fake_card_out();

    /* Another value replaces it; then clearing gives the original file back, byte for byte. */
    hub_storage_hub_addr_t b = hub_addr("10.0.0.2", "255.0.0.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 99);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, &b, true, NULL));
    parse_card(&v);
    TEST_ASSERT_EQUAL_HEX32(ip4(10, 0, 0, 2), v.hub_ip);
    TEST_ASSERT_EQUAL_UINT8(HUB_STORAGE_HUB_DHCP_OFF, v.hub_dhcp);
    TEST_ASSERT_NULL(strstr(get(CARD "/control.ini"), "hub_dhcp_wait")); /* not written with off */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, NULL, true, NULL));
    TEST_ASSERT_EQUAL_STRING(base, get(CARD "/control.ini"));
    parse_card(&v);
    assert_hub_not_set(&v, HUB_STORAGE_VENUE_DEFAULT, "cleared");

    /* No control.ini: a new one with [venue]; clearing without a file creates none. */
    fresh_card();
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, NULL, true, NULL));
    TEST_ASSERT_FALSE(exists(CARD "/control.ini"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, &b, true, NULL));
    TEST_ASSERT_EQUAL_STRING("[venue]\nhub_address = 10.0.0.2\nhub_netmask = 255.0.0.0\nhub_gateway = 0.0.0.0\n"
                             "hub_dhcp = off\n",
                             get(CARD "/control.ini"));

    /* On air: refused before the card is touched (not even read). */
    fresh_card();
    put(CARD "/control.ini", base);
    fake_card_in(0, 0, NULL);
    bad = HUB_STORAGE_HUB_KEY_DHCP;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_ON_AIR, sf_hub_addr_write(CARD, &a, false, &bad));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_KEYS, bad);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_ON_AIR, sf_hub_addr_write(CARD, NULL, false, &bad));
    TEST_ASSERT_EQUAL_INT(0, fake.calls);
    TEST_ASSERT_EQUAL_STRING(base, get(CARD "/control.ini"));

    /* Invalid values: the key, nothing written. */
    const struct {
        hub_storage_hub_addr_t a;
        hub_storage_hub_key_t key;
    } wrong[] = {
        {hub_addr("127.0.0.1", "255.0.0.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0), HUB_STORAGE_HUB_KEY_ADDRESS},
        {hub_addr("192.168.50.255", "255.255.255.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0), HUB_STORAGE_HUB_KEY_ADDRESS},
        {hub_addr("192.168.50.10", "255.255.0.255", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0), HUB_STORAGE_HUB_KEY_NETMASK},
        {hub_addr("192.168.50.10", "0.0.0.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0), HUB_STORAGE_HUB_KEY_NETMASK},
        {hub_addr("192.168.50.10", "255.255.255.0", "192.168.1.1", HUB_STORAGE_HUB_DHCP_OFF, 0), HUB_STORAGE_HUB_KEY_GATEWAY},
        {hub_addr("192.168.50.10", "255.255.255.0", "0.0.0.0", 7, 0), HUB_STORAGE_HUB_KEY_DHCP},
        {hub_addr("192.168.50.10", "255.255.255.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_FIRST, 0), HUB_STORAGE_HUB_KEY_DHCP_WAIT},
        {hub_addr("192.168.50.10", "255.255.255.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_FIRST, 121), HUB_STORAGE_HUB_KEY_DHCP_WAIT},
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_INVALID, sf_hub_addr_write(CARD, &wrong[i].a, true, &bad));
        TEST_ASSERT_EQUAL_INT(wrong[i].key, bad);
    }
    TEST_ASSERT_EQUAL_INT(0, fake.calls);
    TEST_ASSERT_EQUAL_STRING(base, get(CARD "/control.ini"));
    fake_card_out();

    /* The 4 KB rule: a file over it is not touched; nor is one the new lines would take over it. */
    put_n(CARD "/control.ini", ';', SF_CONTROL_MAX_BYTES + 1);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_TOO_LARGE, sf_hub_addr_write(CARD, &a, true, NULL));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_TOO_LARGE, sf_hub_addr_write(CARD, NULL, true, NULL));
    static char near[SF_CONTROL_MAX_BYTES + 1];
    memset(near, ';', SF_CONTROL_MAX_BYTES - 40);
    memcpy(near, "[venue]\n", 8);
    near[SF_CONTROL_MAX_BYTES - 41] = '\n';
    near[SF_CONTROL_MAX_BYTES - 40] = '\0';
    put(CARD "/control.ini", near);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_TOO_LARGE, sf_hub_addr_write(CARD, &a, true, NULL));
    TEST_ASSERT_EQUAL_STRING(near, get(CARD "/control.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
    /* ... while a result of exactly 4 KB is written. */
    const size_t lines = strlen(HUB_LINES_24);
    memset(near, ';', SF_CONTROL_MAX_BYTES - lines);
    memcpy(near, "[venue]\n", 8);
    near[SF_CONTROL_MAX_BYTES - lines - 1] = '\n';
    near[SF_CONTROL_MAX_BYTES - lines] = '\0';
    put(CARD "/control.ini", near);
    const hub_storage_hub_addr_t a24 = hub_addr("192.168.50.10", "255.255.255.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_OK, sf_hub_addr_write(CARD, &a24, true, NULL));
    TEST_ASSERT_EQUAL_UINT(SF_CONTROL_MAX_BYTES, strlen(get(CARD "/control.ini")));
    parse_card(&v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);

    /* A card that already failed a write this boot: READ_ONLY at once, the card is not touched. */
    fresh_card();
    put(CARD "/control.ini", base);
    fake_card_in(1, EIO, NULL);
    TEST_ASSERT_FALSE(sf_make_dir(CARD "/logs"));
    const int calls = fake.calls;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_READ_ONLY, sf_hub_addr_write(CARD, &a, true, NULL));
    TEST_ASSERT_EQUAL_INT(calls, fake.calls);
    TEST_ASSERT_EQUAL_STRING(base, get(CARD "/control.ini"));
    fake_card_out();

    /* A full card (not a card error): IO, the old file stays, the card is not marked read-only. */
    fake_card_in(1, ENOSPC, "write");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_IO, sf_hub_addr_write(CARD, &a, true, NULL));
    TEST_ASSERT_FALSE(sf_read_only());
    fake_card_out();
    TEST_ASSERT_EQUAL_STRING(base, get(CARD "/control.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
}

/* A power cut or a failing card at every step of the write: the next mount reads the old file or the whole
 * new one (also before its recovery), never a broken one, and the recovery leaves control.ini only. */
static void test_hub_addr_crash_safe(void)
{
    const char *old = "[control]\npin = 654321\n[venue]\nname = Old\n";
    const hub_storage_hub_addr_t a = hub_addr("172.16.0.5", "255.255.0.0", "0.0.0.0", HUB_STORAGE_HUB_DHCP_OFF, 0);
    hub_storage_venue_t v;
    char pin[HUB_STORAGE_PIN_MAX + 1];
    int line = 0;
    static char text[SF_CONTROL_MAX_BYTES + 1];
    size_t n = 0;

    /* The cut after step 3 (control.ini deleted, control.new complete): the mount reads control.new. */
    fresh_card();
    put(CARD "/control.new", "[control]\npin = 654321\n[venue]\nhub_address = 172.16.0.5\n");
    parse_card(&v);
    TEST_ASSERT_EQUAL_HEX32(a.ip, v.hub_ip);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_control_read(CARD, text, sizeof text, &n));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(text, n, pin, sizeof pin, &line));
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "control"));
    TEST_ASSERT_TRUE(exists(CARD "/control.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/control.new"));
    /* control.ini wins over a leftover control.new until the recovery runs; no file at all = NOT_FOUND. */
    put(CARD "/control.new", "[venue]\nname = New\n");
    parse_card(&v);
    TEST_ASSERT_EQUAL_HEX32(a.ip, v.hub_ip);
    fresh_card();
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_control_read(CARD, text, sizeof text, &n));
    put(CARD "/control.tmp", "[venue]\nhub_address = 172.16");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_control_read(CARD, text, sizeof text, &n)); /* never .tmp */

    /* The card fails the n-th write of the replace (EIO: then read-only), for every n. */
    bool finished = false;
    for (int at = 1; at <= 16 && !finished; at++) {
        fake_card_out();
        fresh_card();
        put(CARD "/control.ini", old);
        fake_card_in(at, EIO, NULL);
        hub_storage_hub_addr_err_t r = sf_hub_addr_write(CARD, &a, true, NULL);
        if (r == HUB_STORAGE_HUB_ADDR_OK) {
            finished = true;
            break;
        }
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_READ_ONLY, r);
        TEST_ASSERT_EQUAL_INT_MESSAGE(at, fake.calls, "no write after the failed one");
        fake_card_out();
        /* The next mount reads first ... */
        parse_card(&v);
        TEST_ASSERT_TRUE(v.hub_addr_src == HUB_STORAGE_VENUE_DEFAULT || v.hub_ip == a.ip);
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_control_read(CARD, text, sizeof text, &n));
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(text, n, pin, sizeof pin, &line));
        TEST_ASSERT_EQUAL_STRING("654321", pin);
        /* ... then recovers: the old text or the whole new one under the real name. */
        sf_recover(CARD, "control");
        const char *now = get(CARD "/control.ini");
        TEST_ASSERT_TRUE_MESSAGE(strcmp(now, old) == 0 || strstr(now, "hub_address = 172.16.0.5\n") != NULL, now);
        TEST_ASSERT_TRUE(strncmp(now, "[control]\npin = 654321\n[venue]\nname = Old\n", strlen(old)) == 0);
        TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
        TEST_ASSERT_FALSE(exists(CARD "/control.new"));
    }
    TEST_ASSERT_TRUE(finished);

    /* A failure between the temp write and the rename (not a card error): IO, the old file, no leftovers. */
    fresh_card();
    put(CARD "/control.ini", old);
    fake_card_in(1, EACCES, "rename");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_IO, sf_hub_addr_write(CARD, &a, true, NULL));
    fake_card_out();
    TEST_ASSERT_EQUAL_STRING(old, get(CARD "/control.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
    TEST_ASSERT_FALSE(exists(CARD "/control.new"));
    /* The same with the card failing (EIO): READ_ONLY; control.tmp may stay until the recovery removes it. */
    fake_card_in(1, EIO, "rename");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_HUB_ADDR_READ_ONLY, sf_hub_addr_write(CARD, &a, true, NULL));
    fake_card_out();
    TEST_ASSERT_EQUAL_STRING(old, get(CARD "/control.ini"));
    sf_recover(CARD, "control");
    TEST_ASSERT_FALSE(exists(CARD "/control.tmp"));
    TEST_ASSERT_EQUAL_STRING(old, get(CARD "/control.ini"));
}

static void test_venue_parse(void)
{
    hub_storage_venue_t v;

    /* Defaults: no text, no section, the keys elsewhere, other spellings, empty values. */
    const char *none[] = {
        "",
        "[control]\npin = 123456\n",
        "wifi_name = X\nname = Y\n",
        "[show]\nwifi_name = X\n",
        "[Venue]\nname = Y\n",
        "[venue]\nName = Y\nWIFI_NAME = X\n",
        "[venue]\n; name = Y\n# url = http://x\n",
        "[venue]\nwifi_name =\nname = \t\nurl=\n",
        "[venue]\nssid = X\nwifi = X\nname Y\n",
    };
    for (size_t i = 0; i < sizeof none / sizeof none[0]; i++) {
        memset(&v, 0x5a, sizeof v);
        sf_parse_venue(none[i], strlen(none[i]), &v);
        assert_default_venue(&v);
        for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_DEFAULT, v.src[f], none[i]);
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, v.line[f], none[i]);
        }
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(HUB_STORAGE_VENUE_RATE_DEFAULT, v.multicast_rate, none[i]);
    }
    sf_venue_defaults(&v);
    TEST_ASSERT_EQUAL_UINT8(6, v.multicast_rate);

    /* Windows Notepad: BOM, CRLF, comments, spaces and tabs around '=', [control] beside it, a Greek name. */
    const char *win = "\xEF\xBB\xBF; kit settings\r\n[control]\r\npin = 123456\r\n\r\n[ venue ]\r\n"
                      "# the audience network\r\n  wifi_name\t=  \xce\xa3\xce\xb9\xce\xbd\xce\xb5\xce\xbc\xce\xac Wi-Fi \t\r\n"
                      "name = Solar Cinema Athens\r\nurl = https://ecoframes.gr/solar-cinema\r\nlater = 1\r\n";
    sf_parse_venue(win, strlen(win), &v);
    TEST_ASSERT_EQUAL_STRING("\xce\xa3\xce\xb9\xce\xbd\xce\xb5\xce\xbc\xce\xac Wi-Fi", v.wifi_name);
    TEST_ASSERT_EQUAL_STRING("Solar Cinema Athens", v.name);
    TEST_ASSERT_EQUAL_STRING("https://ecoframes.gr/solar-cinema", v.url);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[f]);
    }
    TEST_ASSERT_EQUAL_INT(7, v.line[HUB_STORAGE_VENUE_WIFI_NAME]);
    TEST_ASSERT_EQUAL_INT(8, v.line[HUB_STORAGE_VENUE_NAME]);
    TEST_ASSERT_EQUAL_INT(9, v.line[HUB_STORAGE_VENUE_URL]);
    /* The PIN in the same file is still read as before. */
    char pin[HUB_STORAGE_PIN_MAX + 1];
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(win, strlen(win), pin, sizeof pin, NULL));
    TEST_ASSERT_EQUAL_STRING("123456", pin);

    /* No comment after a value and no quotes: they are part of it. */
    const char *raw = "[venue]\nname = \"EcoFrames\" ; ours\nwifi_name = 'Cinema'\n";
    sf_parse_venue(raw, strlen(raw), &v);
    TEST_ASSERT_EQUAL_STRING("\"EcoFrames\" ; ours", v.name);
    TEST_ASSERT_EQUAL_STRING("'Cinema'", v.wifi_name);

    /* The last line without a newline; a section after [venue] ends it. */
    const char *tail = "[venue]\nname = A\n[other]\nwifi_name = B\n[venue]\nurl = http://a";
    sf_parse_venue(tail, strlen(tail), &v);
    TEST_ASSERT_EQUAL_STRING("A", v.name);
    TEST_ASSERT_EQUAL_STRING("Cinema Wi-Fi", v.wifi_name);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_DEFAULT, v.src[HUB_STORAGE_VENUE_WIFI_NAME]);
    TEST_ASSERT_EQUAL_STRING("http://a", v.url);
    TEST_ASSERT_EQUAL_INT(6, v.line[HUB_STORAGE_VENUE_URL]);

    /* Refused: the key's default with the line; the others are still read. */
    const struct {
        const char *text;
        int field;
        int line;
    } invalid[] = {
        {"[venue]\nwifi_name = 123456789012345678901234567890123\nname = N\n", HUB_STORAGE_VENUE_WIFI_NAME, 2},
        {"[venue]\nname = N\nwifi_name = a\x01" "b\n", HUB_STORAGE_VENUE_WIFI_NAME, 3},
        {"[venue]\nname = N\nwifi_name = \xc3\x28\n", HUB_STORAGE_VENUE_WIFI_NAME, 3},
        {"[venue]\nname = N\nwifi_name = A\n\nwifi_name = A\n", HUB_STORAGE_VENUE_WIFI_NAME, 5},
        {"[venue]\nname = N\nwifi_name =\nwifi_name = A\n", HUB_STORAGE_VENUE_WIFI_NAME, 4},
        {"[venue]\nname = N\nwifi_name = a\tb\n", HUB_STORAGE_VENUE_WIFI_NAME, 3},
        {"[venue]\nname = N\nurl = javascript:alert(1)\n", HUB_STORAGE_VENUE_URL, 3},
        {"[venue]\nname = N\nurl = HTTP://ecoframes.gr\n", HUB_STORAGE_VENUE_URL, 3},
        {"[venue]\nname = N\nurl = ecoframes.gr\n", HUB_STORAGE_VENUE_URL, 3},
        {"[venue]\nname = N\nurl = http://eco frames.gr\n", HUB_STORAGE_VENUE_URL, 3},
        {"[venue]\nname = N\nurl = x\nurl = http://a\nurl = http://b\n", HUB_STORAGE_VENUE_URL, 3},
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        const char *t = invalid[i].text;
        sf_parse_venue(t, strlen(t), &v);
        int f = invalid[i].field;
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_INVALID, v.src[f], t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(invalid[i].line, v.line[f], t);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("N", v.name, t);
        TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_VENUE_SET, v.src[HUB_STORAGE_VENUE_NAME], t);
    }
    sf_parse_venue(invalid[0].text, strlen(invalid[0].text), &v);
    TEST_ASSERT_EQUAL_STRING("Cinema Wi-Fi", v.wifi_name);
    sf_parse_venue(invalid[6].text, strlen(invalid[6].text), &v);
    TEST_ASSERT_EQUAL_STRING("http://ecoframes.gr", v.url);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_DEFAULT, v.src[HUB_STORAGE_VENUE_WIFI_NAME]);

    /* A file over 4 KB: all three defaults, INVALID, line 0; exactly 4 KB is read. */
    static char big[SF_CONTROL_MAX_BYTES + 2];
    memset(big, '\n', sizeof big - 1);
    memcpy(big, "[venue]\nname = Big\n", 19);
    sf_parse_venue(big, sizeof big - 1, &v);
    assert_default_venue(&v);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_INVALID, v.src[f]);
        TEST_ASSERT_EQUAL_INT(0, v.line[f]);
    }
    sf_parse_venue(big, SF_CONTROL_MAX_BYTES, &v);
    TEST_ASSERT_EQUAL_STRING("Big", v.name);

    /* The longest values fit their buffers. */
    char w[33] = "", n[65] = "", u[122] = "", longest[400];
    memset(w, 'w', 32);
    memset(n, 'n', 64);
    memset(u, 'u', 121);
    snprintf(longest, sizeof longest, "[venue]\nwifi_name = %s\nname = %s\nurl = http://%s\n", w, n, u);
    sf_parse_venue(longest, strlen(longest), &v);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[f]);
    }
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_VENUE_WIFI_MAX, strlen(v.wifi_name));
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_VENUE_NAME_MAX, strlen(v.name));
    TEST_ASSERT_EQUAL_size_t(HUB_STORAGE_VENUE_URL_MAX, strlen(v.url));

    sf_venue_defaults(&v);
    assert_default_venue(&v);
    TEST_ASSERT_EQUAL_STRING("wifi_name", sf_venue_key(HUB_STORAGE_VENUE_WIFI_NAME));
    TEST_ASSERT_EQUAL_STRING("name", sf_venue_key(HUB_STORAGE_VENUE_NAME));
    TEST_ASSERT_EQUAL_STRING("url", sf_venue_key(HUB_STORAGE_VENUE_URL));
}

/* ---- control.ini: direct copies ---- */

static void direct_of(const char *text, hub_storage_direct_t *d)
{
    sf_parse_direct(text, strlen(text), 100, d);
}

static void assert_direct(const hub_storage_direct_t *d, bool on, unsigned copies, unsigned frames)
{
    TEST_ASSERT_EQUAL_INT(on, d->on);
    TEST_ASSERT_EQUAL_UINT(copies, d->max_copies);
    TEST_ASSERT_EQUAL_UINT(frames, d->frames);
}

static void assert_direct_src(const hub_storage_direct_t *d, int on, int copies, int frames)
{
    TEST_ASSERT_EQUAL_INT(on, d->src[HUB_STORAGE_DIRECT_KEY_ON]);
    TEST_ASSERT_EQUAL_INT(copies, d->src[HUB_STORAGE_DIRECT_KEY_MAX_COPIES]);
    TEST_ASSERT_EQUAL_INT(frames, d->src[HUB_STORAGE_DIRECT_KEY_FRAMES]);
}

static void test_direct_parse(void)
{
    enum { DEF = HUB_STORAGE_VENUE_DEFAULT, SET = HUB_STORAGE_VENUE_SET, BAD = HUB_STORAGE_VENUE_INVALID };
    hub_storage_direct_t d;
    char text[160];

    /* Nothing set: no text, no section, the keys in another section, empty values. */
    const char *unset[] = {"", "[control]\npin = 123456\n", "[venue]\non = true\nframes = 2\n", "on = true\n",
                           "[direct]\n", "[direct]\non =\nmax_copies =   \nframes=\n", "[direct]\n; on = true\n# frames = 2\n"};
    for (size_t i = 0; i < sizeof unset / sizeof unset[0]; i++) {
        memset(&d, 0xff, sizeof d);
        direct_of(unset[i], &d);
        assert_direct(&d, false, 0, 0);
        assert_direct_src(&d, DEF, DEF, DEF);
        for (int k = 0; k < HUB_STORAGE_DIRECT_KEYS; k++) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, d.line[k], unset[i]);
        }
    }

    /* The whole setting, as Notepad saves it, after the other sections. */
    direct_of("\xEF\xBB\xBF; kit\r\n[venue]\r\nname = X\r\n[direct]\r\non = true\r\n  max_copies\t=\t 60 \r\nframes = 2\r\n", &d);
    assert_direct(&d, true, 60, 2);
    assert_direct_src(&d, SET, SET, SET);
    TEST_ASSERT_EQUAL_INT(5, d.line[HUB_STORAGE_DIRECT_KEY_ON]);
    TEST_ASSERT_EQUAL_INT(6, d.line[HUB_STORAGE_DIRECT_KEY_MAX_COPIES]);
    TEST_ASSERT_EQUAL_INT(7, d.line[HUB_STORAGE_DIRECT_KEY_FRAMES]);

    /* on: show_profile's words, lowercase. */
    const char *yes[] = {"true", "yes", "on", "1"};
    const char *no[] = {"false", "no", "off", "0"};
    for (size_t i = 0; i < 4; i++) {
        snprintf(text, sizeof text, "[direct]\non = %s\n", yes[i]);
        direct_of(text, &d);
        TEST_ASSERT_TRUE_MESSAGE(d.on, text);
        assert_direct_src(&d, SET, DEF, DEF);
        snprintf(text, sizeof text, "[direct]\non=%s", no[i]); /* no spaces, no line end */
        direct_of(text, &d);
        TEST_ASSERT_FALSE_MESSAGE(d.on, text);
        assert_direct_src(&d, SET, DEF, DEF);
        TEST_ASSERT_EQUAL_INT(2, d.line[HUB_STORAGE_DIRECT_KEY_ON]);
    }
    const char *bad_on[] = {"True", "ON", "2", "enabled", "tru e", "yes ; comment", "-1", "\"true\"", "01"};
    for (size_t i = 0; i < sizeof bad_on / sizeof bad_on[0]; i++) {
        snprintf(text, sizeof text, "[direct]\non = %s\nframes = 3\n", bad_on[i]);
        direct_of(text, &d);
        assert_direct(&d, false, 0, 3); /* a refused key leaves the others */
        assert_direct_src(&d, BAD, DEF, SET);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, d.line[HUB_STORAGE_DIRECT_KEY_ON], text);
    }

    /* max_copies: 1 to the build's cap (100 here), plain digits. */
    const struct {
        const char *value;
        unsigned want; /* 0 = refused */
    } copies[] = {{"1", 1},   {"100", 100}, {"007", 7}, {"0", 0},   {"101", 0},  {"500", 0},  {"-5", 0},
                  {"+5", 0},  {"0x10", 0},  {"12a", 0}, {"1 0", 0}, {"1.0", 0},  {"65537", 0},
                  {"4294967297", 0}, {"99999999999999999999", 0}};
    for (size_t i = 0; i < sizeof copies / sizeof copies[0]; i++) {
        snprintf(text, sizeof text, "[direct]\nmax_copies = %s\n", copies[i].value);
        direct_of(text, &d);
        assert_direct(&d, false, copies[i].want, 0);
        assert_direct_src(&d, DEF, copies[i].want ? SET : BAD, DEF);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, d.line[HUB_STORAGE_DIRECT_KEY_MAX_COPIES], text);
    }
    /* Another build's cap; no build goes above HUB_STORAGE_DIRECT_COPIES_MAX. */
    sf_parse_direct("[direct]\nmax_copies = 400\n", 27, 400, &d);
    assert_direct(&d, false, 400, 0);
    sf_parse_direct("[direct]\nmax_copies = 401\n", 27, 400, &d);
    assert_direct_src(&d, DEF, BAD, DEF);
    sf_parse_direct("[direct]\nmax_copies = 500\n", 27, 65535, &d);
    assert_direct(&d, false, HUB_STORAGE_DIRECT_COPIES_MAX, 0);
    sf_parse_direct("[direct]\nmax_copies = 501\n", 27, 65535, &d);
    assert_direct(&d, false, 0, 0);
    assert_direct_src(&d, DEF, BAD, DEF);

    /* frames: 1 to 3. */
    const struct {
        const char *value;
        unsigned want;
    } frames[] = {{"1", 1}, {"2", 2}, {"3", 3}, {"0", 0}, {"4", 0}, {"1.5", 0}, {"two", 0}};
    for (size_t i = 0; i < sizeof frames / sizeof frames[0]; i++) {
        snprintf(text, sizeof text, "[direct]\non = yes\nframes = %s\n", frames[i].value);
        direct_of(text, &d);
        assert_direct(&d, true, 0, frames[i].want);
        assert_direct_src(&d, SET, DEF, frames[i].want ? SET : BAD);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3, d.line[HUB_STORAGE_DIRECT_KEY_FRAMES], text);
    }

    /* A key set twice: refused at its second line (also after an empty first one), the value gone;
     * a third line changes nothing. */
    direct_of("[direct]\non = true\nframes = 2\non = true\non = false\n", &d);
    assert_direct(&d, false, 0, 2);
    assert_direct_src(&d, BAD, DEF, SET);
    TEST_ASSERT_EQUAL_INT(4, d.line[HUB_STORAGE_DIRECT_KEY_ON]);
    direct_of("[direct]\nframes =\nframes = 2\n", &d);
    assert_direct(&d, false, 0, 0);
    assert_direct_src(&d, DEF, DEF, BAD);
    TEST_ASSERT_EQUAL_INT(3, d.line[HUB_STORAGE_DIRECT_KEY_FRAMES]);
    direct_of("[direct]\non = maybe\non = true\n", &d); /* the first refused line is the one reported */
    assert_direct(&d, false, 0, 0);
    TEST_ASSERT_EQUAL_INT(2, d.line[HUB_STORAGE_DIRECT_KEY_ON]);
    /* The section twice is one section. */
    direct_of("[direct]\non = true\n[venue]\nname = X\n[direct]\nframes = 3\n", &d);
    assert_direct(&d, true, 0, 3);

    /* Spellings: lowercase names; blanks inside the brackets are fine; other keys are ignored. */
    direct_of("[Direct]\non = true\n", &d);
    assert_direct_src(&d, DEF, DEF, DEF);
    direct_of("[direct\non = true\n", &d);
    assert_direct_src(&d, DEF, DEF, DEF);
    direct_of("[ direct ]\nOn = true\ncopies = 5\nport = 5000\njust words\n on = true\n", &d);
    assert_direct(&d, true, 0, 0);
    TEST_ASSERT_EQUAL_INT(6, d.line[HUB_STORAGE_DIRECT_KEY_ON]);

    /* A file over 4 KB is not read: all three refused, line 0. */
    static char big[SF_CONTROL_MAX_BYTES + 2];
    memset(big, '\n', sizeof big - 1);
    memcpy(big, "[direct]\non = true\n", 19);
    sf_parse_direct(big, SF_CONTROL_MAX_BYTES, 100, &d);
    assert_direct(&d, true, 0, 0);
    sf_parse_direct(big, SF_CONTROL_MAX_BYTES + 1, 100, &d);
    assert_direct(&d, false, 0, 0);
    assert_direct_src(&d, BAD, BAD, BAD);
    TEST_ASSERT_EQUAL_INT(0, d.line[HUB_STORAGE_DIRECT_KEY_ON]);

    memset(&d, 0xff, sizeof d);
    sf_direct_defaults(&d);
    assert_direct(&d, false, 0, 0);
    assert_direct_src(&d, DEF, DEF, DEF);
    TEST_ASSERT_EQUAL_STRING("on", sf_direct_key(HUB_STORAGE_DIRECT_KEY_ON));
    TEST_ASSERT_EQUAL_STRING("max_copies", sf_direct_key(HUB_STORAGE_DIRECT_KEY_MAX_COPIES));
    TEST_ASSERT_EQUAL_STRING("frames", sf_direct_key(HUB_STORAGE_DIRECT_KEY_FRAMES));
    TEST_ASSERT_EQUAL_STRING("?", sf_direct_key(HUB_STORAGE_DIRECT_KEYS));
}

/* control.example.ini (the operator's template) parses to the defaults, as set values, with no PIN. */
static void test_control_example(void)
{
    static char text[SF_CONTROL_MAX_BYTES + 1];
    char path[512];
    snprintf(path, sizeof path, "%s/fw-p4-hub/components/hub_storage/control.example.ini", HUB_STORAGE_REPO_DIR);
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT_MESSAGE(HUB_STORAGE_OK, sf_read(path, text, sizeof text, &n), path);
    TEST_ASSERT_TRUE(show_utf8_valid(text, n));

    hub_storage_venue_t v;
    sf_parse_venue(text, n, &v);
    assert_default_venue(&v);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.src[f]);
    }
    char pin[HUB_STORAGE_PIN_MAX + 1];
    int line = -1;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_NONE, sf_parse_pin(text, n, pin, sizeof pin, &line));
    TEST_ASSERT_EQUAL_INT(0, line);
    TEST_ASSERT_NOT_NULL(strstr(text, "; pin = <your 6 to 12 digits>"));

    /* Direct copies: the section is there, its three lines commented out (off by default). */
    hub_storage_direct_t d;
    sf_parse_direct(text, n, 100, &d);
    assert_direct(&d, false, 0, 0);
    for (int k = 0; k < HUB_STORAGE_DIRECT_KEYS; k++) {
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_DEFAULT, d.src[k]);
        TEST_ASSERT_EQUAL_INT(0, d.line[k]);
    }
    TEST_ASSERT_NOT_NULL(strstr(text, "\n[direct]\n"));
    TEST_ASSERT_NOT_NULL(strstr(text, "\n; on = true\n"));
    TEST_ASSERT_NOT_NULL(strstr(text, "\n; max_copies = 100\n"));
    TEST_ASSERT_NOT_NULL(strstr(text, "\n; frames = 1\n"));

    /* The hub's address: commented out (the build's way), and the lines parse once the ; is removed. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_DEFAULT, v.hub_addr_src);
    TEST_ASSERT_EQUAL_HEX32(0, v.hub_ip);
    const char *k[] = {"\n; hub_address = 192.168.50.10\n", "\n; hub_netmask = 255.255.255.0\n",
                       "\n; hub_gateway = 0.0.0.0\n", "\n; hub_dhcp = off\n"};
    static char lines[256];
    size_t at = (size_t)snprintf(lines, sizeof lines, "[venue]\n");
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, k[i]), k[i]);
        at += (size_t)snprintf(lines + at, sizeof lines - at, "%s", k[i] + 3);
    }
    sf_parse_venue(lines, strlen(lines), &v);
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_VENUE_SET, v.hub_addr_src);
}

/* ---- a card that cannot be written (docs/storage.md) ---- */

#define RO_LINE(what, err) \
    "microSD card cannot be written (faulty card?): " what " failed (errno " err "); nothing more is written this " \
    "boot: no black-box log, no journal, no profile saves"

/* The kit's faulty card of 2026-09-29: it mounts and reads, the first write fails. The mount's
 * writes in hub_storage_start()'s order: the card sees one write, not sixteen. */
static void test_card_cannot_write(void)
{
    char line[SF_READ_ONLY_TEXT_MAX];
    fresh_card();
    put(CARD "/control.ini", "[control]\npin = 123456\n");
    put(CARD "/profile.ini", k_valid);
    put(CARD "/profile.new", "half a replace");
    put(LIB "/keep.ini", "keep");
    MKDIR(CARD "/logs");
    put(CARD "/logs/boot.cnt", "41\n");

    fake_card_in(1, EIO, NULL);
    TEST_ASSERT_FALSE(sf_read_only());
    TEST_ASSERT_EQUAL_size_t(0, sf_read_only_text(line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("", line);

    TEST_ASSERT_FALSE(sf_make_dir(CARD "/journal")); /* the first write: the card fails it */
    TEST_ASSERT_EQUAL_INT(EIO, errno);
    TEST_ASSERT_TRUE(sf_read_only());
    TEST_ASSERT_EQUAL_INT(1, fake.calls);

    errno = 0;
    TEST_ASSERT_FALSE(sf_make_dir(CARD "/logs")); /* even one that exists: nothing is asked of the card */
    TEST_ASSERT_EQUAL_INT(EROFS, errno);
    TEST_ASSERT_FALSE(sf_make_dir(LIB));
    TEST_ASSERT_EQUAL_INT(0, sf_recover(CARD, "profile"));
    TEST_ASSERT_EQUAL_INT(0, sf_recover(LIB, NULL));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/logs/boot.cnt", "42\n", 3));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/profile.example.ini", "x", 1));
    sf_out_t csv, jnl;
    TEST_ASSERT_FALSE(sf_out_open(&csv, CARD "/logs/00042.csv", "header"));
    TEST_ASSERT_EQUAL_INT(EROFS, errno);
    TEST_ASSERT_FALSE(sf_out_open(&jnl, CARD "/journal/00042.txt", "header"));
    TEST_ASSERT_NULL(csv.f);
    TEST_ASSERT_FALSE(sf_out_line(&csv, "1,2", 0));
    TEST_ASSERT_TRUE(sf_out_sync(&csv)); /* nothing to flush */
    /* The profile library answers IO at once. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(LIB, "new.ini", k_valid, strlen(k_valid)));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(CARD, "profile.ini", "other", 5));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_remove(LIB "/keep.ini"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_remove(LIB "/missing.ini"));

    TEST_ASSERT_EQUAL_INT_MESSAGE(1, fake.calls, "after the first failed write the card is not written again");

    /* One line for the log; it fits the log tap's message (255 bytes). */
    size_t n = sf_read_only_text(line, sizeof line);
    TEST_ASSERT_EQUAL_STRING(RO_LINE("mkdir " CARD "/journal", "5"), line);
    TEST_ASSERT_EQUAL_size_t(strlen(line), n);
    TEST_ASSERT_TRUE(n <= 255);
    char small[32];
    TEST_ASSERT_EQUAL_size_t(31, sf_read_only_text(small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("microSD card cannot be written ", small);
    TEST_ASSERT_EQUAL_size_t(0, sf_read_only_text(small, 0));

    /* Nothing changed on the card, and it is still read. */
    TEST_ASSERT_FALSE(exists(CARD "/journal"));
    TEST_ASSERT_FALSE(exists(CARD "/profile.example.ini"));
    TEST_ASSERT_FALSE(exists(CARD "/logs/00042.csv"));
    TEST_ASSERT_FALSE(exists(LIB "/new.ini"));
    TEST_ASSERT_FALSE(exists(LIB "/new.tmp"));
    TEST_ASSERT_TRUE(exists(CARD "/profile.new"));
    TEST_ASSERT_EQUAL_STRING(k_valid, get(CARD "/profile.ini"));
    TEST_ASSERT_EQUAL_STRING("keep", get(LIB "/keep.ini"));
    TEST_ASSERT_EQUAL_UINT32(41, sf_boot_counter_read(CARD "/logs/boot.cnt"));
    char pin[HUB_STORAGE_PIN_MAX + 1];
    int pin_line = 0;
    const char *ini = get(CARD "/control.ini");
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_PIN_SET, sf_parse_pin(ini, strlen(ini), pin, sizeof pin, &pin_line));
    hub_storage_profile_info_t out[4];
    int total = 0;
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_list(LIB, out, 4, &total));
    TEST_ASSERT_EQUAL_INT(1, total);

    /* A later failure does not replace the first one's report. */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/x", "x", 1));
    sf_read_only_text(line, sizeof line);
    TEST_ASSERT_EQUAL_STRING(RO_LINE("mkdir " CARD "/journal", "5"), line);

    /* The next start (a new mount) tries again: nothing was marked. */
    fake_card_out();
    TEST_ASSERT_FALSE(sf_read_only());
    TEST_ASSERT_EQUAL_size_t(0, sf_read_only_text(line, sizeof line));
    TEST_ASSERT_TRUE(sf_make_dir(CARD "/journal"));
    TEST_ASSERT_TRUE(sf_make_dir(CARD "/journal")); /* it is there: fine */
    TEST_ASSERT_EQUAL_INT(1, sf_recover(CARD, "profile"));
    TEST_ASSERT_EQUAL_STRING("half a replace", get(CARD "/profile.ini"));
}

/* Which errors make the card read-only: the card's own, not a full card or a missing folder. */
static void test_card_errors_and_others(void)
{
    const int card[] = {EIO, ENODEV, ENXIO, EROFS};
    const int other[] = {0, ENOSPC, EACCES, ENOENT, EEXIST, EINVAL, ENOMEM, EBUSY, ENAMETOOLONG};
    for (size_t i = 0; i < sizeof card / sizeof card[0]; i++) {
        TEST_ASSERT_TRUE(sf_card_error(card[i]));
        fresh_card();
        fake_card_in(1, card[i], NULL);
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/a.txt", "a", 1));
        TEST_ASSERT_EQUAL_INT(card[i], errno);
        TEST_ASSERT_TRUE(sf_read_only());
        TEST_ASSERT_FALSE(sf_make_dir(CARD "/d"));
        TEST_ASSERT_EQUAL_INT(1, fake.calls);
    }
    for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        TEST_ASSERT_FALSE(sf_card_error(other[i]));
    }

    /* A full card (ENOSPC), a refused name (EACCES): each write fails by itself and the next is tried. */
    const int soft[] = {ENOSPC, EACCES};
    for (size_t i = 0; i < 2; i++) {
        fresh_card();
        put(LIB "/a.ini", "old");
        fake_card_in(1, soft[i], NULL);
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/a.txt", "a", 1));
        TEST_ASSERT_EQUAL_INT(soft[i], errno);
        TEST_ASSERT_FALSE(sf_make_dir(CARD "/d"));
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(LIB, "a.ini", "new", 3));
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_remove(LIB "/a.ini"));
        sf_out_t o;
        TEST_ASSERT_FALSE(sf_out_open(&o, CARD "/log.csv", "h"));
        TEST_ASSERT_FALSE(sf_read_only());
        TEST_ASSERT_TRUE(fake.calls >= 5); /* every write was tried */
        TEST_ASSERT_EQUAL_STRING("old", get(LIB "/a.ini"));
        char line[SF_READ_ONLY_TEXT_MAX];
        TEST_ASSERT_EQUAL_size_t(0, sf_read_only_text(line, sizeof line));
    }

    /* Real failures that are not the card's: a missing folder. */
    fake_card_out();
    fresh_card();
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_write_file(CARD "/missing/a.txt", "a", 1));
    TEST_ASSERT_FALSE(sf_make_dir(CARD "/missing/d"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(CARD "/missing", "a.ini", "x", 1));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_NOT_FOUND, sf_remove(LIB "/a.ini"));
    sf_out_t o;
    TEST_ASSERT_FALSE(sf_out_open(&o, CARD "/missing/log.csv", "h"));
    TEST_ASSERT_FALSE(sf_read_only());

    /* sf_make_dir and sf_write_file on a good card. */
    TEST_ASSERT_TRUE(sf_make_dir(CARD "/logs"));
    TEST_ASSERT_TRUE(sf_make_dir(CARD "/logs"));
    TEST_ASSERT_EQUAL_UINT32(0, sf_boot_counter_read(CARD "/logs/boot.cnt")); /* no file yet */
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_write_file(CARD "/logs/boot.cnt", "41\n", 3));
    TEST_ASSERT_EQUAL_UINT32(41, sf_boot_counter_read(CARD "/logs/boot.cnt"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_write_file(CARD "/logs/boot.cnt", "00042\n", 6)); /* replaced, not appended */
    TEST_ASSERT_EQUAL_UINT32(42, sf_boot_counter_read(CARD "/logs/boot.cnt"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_write_file(CARD "/logs/boot.cnt", "soup", 4));
    TEST_ASSERT_EQUAL_UINT32(0, sf_boot_counter_read(CARD "/logs/boot.cnt"));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_OK, sf_write_file(CARD "/logs/empty", "", 0));
    TEST_ASSERT_TRUE(exists(CARD "/logs/empty"));
}

/* The atomic replace on a card that dies at any of its writes: the old text or the whole new one,
 * and the card is not written after the write that failed. */
static void test_replace_on_failing_card(void)
{
    bool finished = false;
    for (int at = 1; at <= 16 && !finished; at++) {
        fake_card_out();
        fresh_card();
        put(LIB "/a.ini", "old");
        fake_card_in(at, EIO, NULL);
        hub_storage_err_t r = sf_replace(LIB, "a.ini", "new text", 8);
        if (r == HUB_STORAGE_OK) {
            TEST_ASSERT_FALSE(sf_read_only());
            TEST_ASSERT_EQUAL_INT(at - 1, fake.calls); /* every write of a replace was failed once above */
            TEST_ASSERT_EQUAL_STRING("new text", get(LIB "/a.ini"));
            finished = true;
            break;
        }
        TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, r);
        TEST_ASSERT_TRUE(sf_read_only());
        TEST_ASSERT_EQUAL_INT_MESSAGE(at, fake.calls, "no write after the failed one");
        /* The next mount's recovery on a card that writes again. */
        fake_card_out();
        sf_recover(LIB, NULL);
        const char *now = get(LIB "/a.ini");
        TEST_ASSERT_TRUE_MESSAGE(strcmp(now, "old") == 0 || strcmp(now, "new text") == 0, now);
        TEST_ASSERT_FALSE(exists(LIB "/a.tmp"));
        TEST_ASSERT_FALSE(exists(LIB "/a.new"));
    }
    TEST_ASSERT_TRUE(finished);
    fake_card_out();
}

/* The log writer's files: the CSV and the journal. */
static void test_out_files(void)
{
    fake_card_out();
    fresh_card();
    MKDIR(CARD "/logs");
    sf_out_t o;
    TEST_ASSERT_TRUE(sf_out_open(&o, CARD "/logs/00001.csv", "uptime_s,usb_state"));
    TEST_ASSERT_EQUAL_UINT(1, o.pending); /* the header waits for the first flush */
    TEST_ASSERT_TRUE(sf_out_line(&o, "5,1", 0));
    TEST_ASSERT_TRUE(sf_out_line(&o, "20,1", 2)); /* two lines did not fit the queue */
    TEST_ASSERT_TRUE(sf_out_line(&o, "25,1", 2));
    TEST_ASSERT_EQUAL_UINT(4, o.pending);
    TEST_ASSERT_TRUE(sf_out_sync(&o));
    TEST_ASSERT_EQUAL_UINT(0, o.pending);
    TEST_ASSERT_TRUE(sf_out_sync(&o)); /* nothing new */
    TEST_ASSERT_EQUAL_STRING("uptime_s,usb_state\n5,1\n# 2 line(s) dropped\n20,1\n25,1\n", get_text(CARD "/logs/00001.csv"));
    sf_out_close(&o);
    TEST_ASSERT_NULL(o.f);
    /* An existing file is appended to, without a second header. */
    TEST_ASSERT_TRUE(sf_out_open(&o, CARD "/logs/00001.csv", "uptime_s,usb_state"));
    TEST_ASSERT_EQUAL_UINT(0, o.pending);
    TEST_ASSERT_TRUE(sf_out_line(&o, "30,1", 0));
    TEST_ASSERT_TRUE(sf_out_sync(&o));
    sf_out_close(&o);
    TEST_ASSERT_EQUAL_STRING("uptime_s,usb_state\n5,1\n# 2 line(s) dropped\n20,1\n25,1\n30,1\n", get_text(CARD "/logs/00001.csv"));
    sf_out_close(&o); /* twice is fine */

    /* The card dies during a show: the CSV's flush fails. That file is closed, the card is read-only,
     * and the journal stops at its next line without the card seeing another write. */
    sf_out_t csv, jnl;
    fake_card_in(0, EIO, "sync");
    TEST_ASSERT_TRUE(sf_out_open(&csv, CARD "/logs/00002.csv", "h"));
    TEST_ASSERT_TRUE(sf_out_open(&jnl, CARD "/logs/00002.txt", "# journal"));
    TEST_ASSERT_TRUE(sf_out_sync(&csv));
    TEST_ASSERT_TRUE(sf_out_sync(&jnl));
    fake.fail_from = fake.calls + 1;
    TEST_ASSERT_TRUE(sf_out_line(&csv, "5,1", 0)); /* into the buffer */
    errno = 0;
    TEST_ASSERT_FALSE(sf_out_sync(&csv));
    TEST_ASSERT_EQUAL_INT(EIO, errno);
    TEST_ASSERT_NULL(csv.f);
    TEST_ASSERT_TRUE(sf_read_only());
    int calls = fake.calls;
    TEST_ASSERT_FALSE(sf_out_line(&jnl, "15234 touch start -> OK", 0));
    TEST_ASSERT_EQUAL_INT(EROFS, errno);
    TEST_ASSERT_NULL(jnl.f);
    TEST_ASSERT_FALSE(sf_out_line(&csv, "10,1", 0));
    TEST_ASSERT_TRUE(sf_out_sync(&csv));
    TEST_ASSERT_TRUE(sf_out_sync(&jnl));
    TEST_ASSERT_EQUAL_INT(HUB_STORAGE_ERR_IO, sf_replace(CARD, "profile.ini", "x", 1));
    TEST_ASSERT_EQUAL_INT(calls, fake.calls);
    char line[SF_READ_ONLY_TEXT_MAX];
    sf_read_only_text(line, sizeof line);
    TEST_ASSERT_EQUAL_STRING(RO_LINE("sync " CARD "/logs/00002.csv", "5"), line);

    /* A full card: the file that could not be flushed stops, the other goes on. */
    fake_card_in(0, ENOSPC, "sync");
    TEST_ASSERT_TRUE(sf_out_open(&csv, CARD "/logs/00003.csv", "h"));
    TEST_ASSERT_TRUE(sf_out_open(&jnl, CARD "/logs/00003.txt", "# journal"));
    fake.fail_from = fake.calls + 1;
    TEST_ASSERT_FALSE(sf_out_sync(&csv));
    TEST_ASSERT_EQUAL_INT(ENOSPC, errno);
    TEST_ASSERT_NULL(csv.f);
    TEST_ASSERT_FALSE(sf_read_only());
    fake.fail_from = 0;
    TEST_ASSERT_TRUE(sf_out_line(&jnl, "1 entry", 0));
    TEST_ASSERT_TRUE(sf_out_sync(&jnl));
    sf_out_close(&jnl);
    TEST_ASSERT_EQUAL_STRING("# journal\n1 entry\n", get_text(CARD "/logs/00003.txt"));
    fake_card_out();
}

/* ---- journal ---- */

static void test_journal_line(void)
{
    char out[256];
    TEST_ASSERT_EQUAL_size_t(23, sf_journal_format(out, sizeof out, 15234, "touch start -> OK"));
    TEST_ASSERT_EQUAL_STRING("15234 touch start -> OK", out);

    /* One entry is always one line. */
    sf_journal_format(out, sizeof out, 0, "a\nb\r\tc\x7f" "d");
    TEST_ASSERT_EQUAL_STRING("0 a b  c d", out);

    TEST_ASSERT_EQUAL_size_t(2, sf_journal_format(out, sizeof out, 7, NULL));
    TEST_ASSERT_EQUAL_STRING("7 ", out);

    /* Cut at 240 bytes of text. */
    char long_text[400];
    memset(long_text, 'x', sizeof long_text - 1);
    long_text[sizeof long_text - 1] = '\0';
    size_t n = sf_journal_format(out, sizeof out, 4294967295u, long_text);
    TEST_ASSERT_EQUAL_size_t(11 + HUB_STORAGE_JOURNAL_TEXT_MAX, n);
    TEST_ASSERT_EQUAL_size_t(n, strlen(out));

    /* Greek (2 bytes a letter) after one ASCII byte: the cut backs off to a character boundary. */
    char greek[400] = "x";
    for (int i = 0; i < 150; i++) {
        strcat(greek, "\xce\xb1");
    }
    n = sf_journal_format(out, sizeof out, 1, greek);
    TEST_ASSERT_EQUAL_size_t(2 + HUB_STORAGE_JOURNAL_TEXT_MAX - 1, n);
    TEST_ASSERT_TRUE(show_utf8_valid(out, n));

    /* A small buffer: cut, still valid, NUL-terminated. */
    n = sf_journal_format(out, 8, 1, greek);
    TEST_ASSERT_EQUAL_STRING("1 x\xce\xb1\xce\xb1", out);
    TEST_ASSERT_EQUAL_size_t(7, n);
    TEST_ASSERT_EQUAL_size_t(0, sf_journal_format(out, 3, 12345, "x"));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_size_t(0, sf_journal_format(out, 0, 1, "x"));

    char head[160];
    sf_journal_header(head, sizeof head, 42);
    TEST_ASSERT_EQUAL_STRING("# auracast-cinema journal v1, boot 00042: <ms since boot> <entry> per line (docs/storage.md)", head);
}

/* ---- docs/storage.md quotes the code ---- */

static void test_doc_matches_code(void)
{
    static char doc[64 * 1024];
    char path[512];
    snprintf(path, sizeof path, "%s/docs/storage.md", HUB_STORAGE_REPO_DIR);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(doc, 1, sizeof doc - 1, f);
    fclose(f);
    doc[n] = '\0';

    char head[160];
    sf_journal_header(head, sizeof head, 42);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, head), "storage.md shows the journal header as the code writes it");

    const char *codes[] = {"HUB_STORAGE_OK",          "HUB_STORAGE_ERR_NO_CARD", "HUB_STORAGE_ERR_BAD_NAME",
                           "HUB_STORAGE_ERR_NOT_FOUND", "HUB_STORAGE_ERR_TOO_LARGE", "HUB_STORAGE_ERR_INVALID",
                           "HUB_STORAGE_ERR_IO",      "HUB_STORAGE_ERR_BUSY"};
    char want[64];
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        snprintf(want, sizeof want, "| `%s` |", codes[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), codes[i]);
    }
    TEST_ASSERT_NOT_NULL(strstr(doc, "`[A-Za-z0-9_-]{1,32}.ini`"));
    TEST_ASSERT_NOT_NULL(strstr(doc, "**6 to 12 digits**"));

    /* The venue table: keys, limits and defaults as the code has them. */
    const struct {
        const char *key;
        int max;
        const char *def;
    } venue[] = {
        {"wifi_name", HUB_STORAGE_VENUE_WIFI_MAX, HUB_STORAGE_VENUE_WIFI_DEFAULT},
        {"name", HUB_STORAGE_VENUE_NAME_MAX, HUB_STORAGE_VENUE_NAME_DEFAULT},
        {"url", HUB_STORAGE_VENUE_URL_MAX, HUB_STORAGE_VENUE_URL_DEFAULT},
    };
    char row[160];
    for (size_t i = 0; i < sizeof venue / sizeof venue[0]; i++) {
        TEST_ASSERT_EQUAL_STRING(venue[i].key, sf_venue_key((hub_storage_venue_field_t)i));
        snprintf(row, sizeof row, "| `%s` |", venue[i].key);
        const char *at = strstr(doc, row);
        TEST_ASSERT_NOT_NULL_MESSAGE(at, row);
        const char *eol = strchr(at, '\n');
        snprintf(row, sizeof row, "| 1 to %d bytes | `%s` |", venue[i].max, venue[i].def);
        const char *cell = strstr(at, row);
        TEST_ASSERT_TRUE_MESSAGE(cell != NULL && cell < eol, row);
    }
    snprintf(row, sizeof row, "| `%s` |", HUB_STORAGE_VENUE_RATE_KEY);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    snprintf(row, sizeof row, "| `%d` | `HUB_STORAGE_VENUE_RATE_DEFAULT`", HUB_STORAGE_VENUE_RATE_DEFAULT);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    const char *srcs[] = {"HUB_STORAGE_VENUE_DEFAULT", "HUB_STORAGE_VENUE_SET", "HUB_STORAGE_VENUE_INVALID"};
    for (size_t i = 0; i < sizeof srcs / sizeof srcs[0]; i++) {
        snprintf(want, sizeof want, "| `%s` |", srcs[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), srcs[i]);
    }

    /* The hub's address: the five keys, the defaults, the result codes and the macro, as the code has them. */
    for (int k = 0; k < HUB_STORAGE_HUB_KEYS; k++) {
        snprintf(row, sizeof row, "| `%s` |", hub_storage_hub_key_name((hub_storage_hub_key_t)k));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    }
    snprintf(row, sizeof row, "`%d` to `%d`, plain digits | `%d` |", HUB_STORAGE_HUB_DHCP_WAIT_MIN,
             HUB_STORAGE_HUB_DHCP_WAIT_MAX, HUB_STORAGE_HUB_DHCP_WAIT_DEFAULT);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    for (int e = 0; e <= HUB_STORAGE_HUB_ADDR_BUSY; e++) {
        snprintf(row, sizeof row, "| `HUB_STORAGE_HUB_ADDR_%s` |", hub_storage_hub_addr_err_name((hub_storage_hub_addr_err_t)e));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    }
    TEST_ASSERT_NOT_NULL(strstr(doc, "\n### The hub's address\n"));
    TEST_ASSERT_NOT_NULL(strstr(doc, "`control.tmp`, `control.new`, `control.ini`"));
    TEST_ASSERT_NOT_NULL(strstr(doc, "`hub_storage_set_hub_address(addr, no_film_playing, &bad_key)`"));
    {
        static char hdr[16 * 1024]; /* hub_storage.h is not compiled on the host: read its text */
        char hp[512];
        snprintf(hp, sizeof hp, "%s/fw-p4-hub/components/hub_storage/include/hub_storage.h", HUB_STORAGE_REPO_DIR);
        FILE *hf = fopen(hp, "rb");
        TEST_ASSERT_NOT_NULL_MESSAGE(hf, hp);
        size_t hn = fread(hdr, 1, sizeof hdr - 1, hf);
        fclose(hf);
        hdr[hn] = 0;
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(hdr, "#define HUB_STORAGE_VENUE_HUB_ADDRESS 1"), "the macro p4-core tests");
        TEST_ASSERT_NOT_NULL(strstr(hdr, "hub_storage_hub_addr_err_t hub_storage_set_hub_address("));
    }

    /* The direct-copies table: keys and limits as the code has them. */
    for (int k = 0; k < HUB_STORAGE_DIRECT_KEYS; k++) {
        snprintf(row, sizeof row, "| `%s` |", sf_direct_key((hub_storage_direct_key_t)k));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    }
    snprintf(row, sizeof row, "never above %d", HUB_STORAGE_DIRECT_COPIES_MAX);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    snprintf(row, sizeof row, "| 1 to %d |", HUB_STORAGE_DIRECT_FRAMES_MAX);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);

    /* kit.ini: the size limit and the files of its atomic write, as the code has them. */
    snprintf(row, sizeof row, "`HUB_STORAGE_KIT_MAX_BYTES` (%d)", HUB_STORAGE_KIT_MAX_BYTES);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, row), row);
    TEST_ASSERT_NOT_NULL(strstr(doc, "`kit.tmp` then `kit.new` then `kit.ini`"));

    /* The line for a card that cannot be written, as the hub logs it for the kit's faulty card. */
    char line[SF_READ_ONLY_TEXT_MAX];
    fake_card_in(1, EIO, NULL);
    TEST_ASSERT_FALSE(sf_make_dir("/sdcard/logs"));
    sf_read_only_text(line, sizeof line);
    fake_card_out();
    TEST_ASSERT_EQUAL_STRING(RO_LINE("mkdir /sdcard/logs", "5"), line);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, line), line);
    TEST_ASSERT_EQUAL_INT_MESSAGE(5, EIO, "storage.md says errno 5 for EIO");

    /* The line for a card that is not FAT32, and the section that says how to get FAT32. */
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, "hub_storage: " SF_NO_FAT32_TEXT "\n"), SF_NO_FAT32_TEXT);
    TEST_ASSERT_TRUE(strlen(SF_NO_FAT32_TEXT) <= 255); /* one log tap message */
    TEST_ASSERT_NOT_NULL(strstr(doc, "\n## The card: FAT32 only\n"));
    TEST_ASSERT_NOT_NULL(strstr(doc, "\n### FAT32 on a card over 32 GB\n"));
    TEST_ASSERT_NULL_MESSAGE(strstr(doc, "FAT32 or exFAT"), "the hub cannot read exFAT");
}

void run_hub_storage_tests(void)
{
    RUN_TEST(test_name_rule);
    RUN_TEST(test_err_names);
    RUN_TEST(test_list_sorted_and_bounded);
    RUN_TEST(test_read_limits);
    RUN_TEST(test_check_profile);
    RUN_TEST(test_example_profile);
    RUN_TEST(test_replace);
    RUN_TEST(test_remove);
    RUN_TEST(test_kit_read_write);
    RUN_TEST(test_kit_round_trip);
    RUN_TEST(test_kit_recover);
    RUN_TEST(test_kit_on_failing_card);
    RUN_TEST(test_recover);
    RUN_TEST(test_pin);
    RUN_TEST(test_venue_value_rules);
    RUN_TEST(test_venue_parse);
    RUN_TEST(test_venue_rate);
    RUN_TEST(test_hub_addr_rules);
    RUN_TEST(test_hub_addr_parse);
    RUN_TEST(test_hub_addr_edit);
    RUN_TEST(test_hub_addr_write);
    RUN_TEST(test_hub_addr_crash_safe);
    RUN_TEST(test_direct_parse);
    RUN_TEST(test_control_example);
    RUN_TEST(test_card_cannot_write);
    RUN_TEST(test_card_errors_and_others);
    RUN_TEST(test_replace_on_failing_card);
    RUN_TEST(test_out_files);
    RUN_TEST(test_journal_line);
    RUN_TEST(test_doc_matches_code);
    wipe_dir(CARD);
    RMDIR(CARD);
}
