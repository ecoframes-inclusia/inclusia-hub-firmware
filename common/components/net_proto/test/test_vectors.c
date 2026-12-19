/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * vectors/vectors.json must be exactly what net_proto writes today (np_vectors_json). A change of the
 * wire format shows up here; after an intended, additive change run vectors/regen.ps1 (or regen.sh)
 * and commit the file together with the code and docs/multicast.md.
 */
#include "np_vectors.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* vectors/vectors.json next to this file's folder (CMake passes absolute source paths). */
static void vectors_path(char *out, size_t cap)
{
    const char *f = __FILE__;
    const char *slash = strrchr(f, '/');
    const char *bslash = strrchr(f, '\\');
    if (bslash != NULL && (slash == NULL || bslash > slash)) {
        slash = bslash;
    }
    size_t dir = slash != NULL ? (size_t)(slash - f) + 1 : 0;
    snprintf(out, cap, "%.*s../vectors/vectors.json", (int)dir, f);
}

/* The whole file with CR bytes removed (a CRLF checkout compares like the LF original). */
static char *read_text(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    size_t cap = 1 << 16, n = 0;
    char *p = malloc(cap);
    int c;
    while (p != NULL && (c = fgetc(fp)) != EOF) {
        if (c == '\r') {
            continue;
        }
        if (n + 1 >= cap) {
            char *q = realloc(p, cap *= 2);
            if (q == NULL) {
                free(p);
                p = NULL;
                break;
            }
            p = q;
        }
        p[n++] = (char)c;
    }
    fclose(fp);
    if (p != NULL) {
        p[n] = '\0';
        *len = n;
    }
    return p;
}

static void test_vectors_file_is_current(void)
{
    char path[1024];
    size_t want_len = 0, have_len = 0;
    vectors_path(path, sizeof path);
    char *want = np_vectors_json(&want_len);
    TEST_ASSERT_NOT_NULL_MESSAGE(want, "np_vectors_json failed (a net_proto call the vectors need failed)");
    char *have = read_text(path, &have_len);
    if (have == NULL) {
        free(want);
        TEST_FAIL_MESSAGE("cannot read common/components/net_proto/vectors/vectors.json");
    }
    size_t i = 0, line = 1;
    while (i < want_len && i < have_len && want[i] == have[i]) {
        line += want[i] == '\n';
        i++;
    }
    if (i != want_len || i != have_len) {
        char msg[200];
        snprintf(msg, sizeof msg,
                 "vectors.json differs from net_proto's output at line %u: an intended change needs "
                 "vectors/regen.ps1 and a note in docs/multicast.md", (unsigned)line);
        free(want);
        free(have);
        TEST_FAIL_MESSAGE(msg);
    }
    free(want);
    free(have);
}

static void test_vectors_hold_the_study_example(void)
{
    char *v = np_vectors_json(NULL);
    TEST_ASSERT_NOT_NULL(v);
    /* The study p.35 SDP as one JSON string, and the RTP header of the net_proto test. */
    TEST_ASSERT_NOT_NULL(strstr(v, "\"text\": \"v=0\\r\\no=- 1002 1 IN IP4 192.168.50.10\\r\\ns=«Χώρος» EL\\r\\n"
                                   "i=Ελληνική μεταγλώττιση\\r\\nc=IN IP4 239.255.10.2/1\\r\\nt=0 0\\r\\n"
                                   "a=recvonly\\r\\na=lang:el\\r\\nm=audio 5006 RTP/AVP 96\\r\\n"
                                   "a=rtpmap:96 opus/48000/2\\r\\na=fmtp:96 sprop-stereo=0; cbr=1\\r\\n"
                                   "a=ptime:20\\r\\n\""));
    TEST_ASSERT_NOT_NULL(strstr(v, "\"hex\": \"80e0abcd01020304deadbeef\""));
    TEST_ASSERT_NOT_NULL(strstr(v, "\"hash\": 10673")); /* 0x29B1 */
    free(v);
}

void run_net_proto_vector_tests(void)
{
    RUN_TEST(test_vectors_file_is_current);
    RUN_TEST(test_vectors_hold_the_study_example);
}
