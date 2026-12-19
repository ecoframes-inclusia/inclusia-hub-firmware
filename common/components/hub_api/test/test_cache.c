/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's answer cache (hub_api.h "The answer cache"; docs/control-api.md "How fresh the answers
 * are", 2026-10-26): the age and generation rule, the same bytes within the age, a new build after it, a change made
 * through hub_ctl at once, the build without the lock, what is not kept, and the bytes of a copy equal to a build of
 * the same state. A last test runs four threads against one cache (the WSL --tsan run checks it).
 */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "unity.h"

/* A status-like answer of a state: what console_api would write for it. */
typedef struct {
    uint32_t uptime_ms;
    int on_air;
    uint32_t packets;
    int status;   /* the answer's status (200, or e.g. 503) */
    unsigned pad; /* extra bytes, to make the answer long */
} state_t;

typedef struct {
    state_t st;
    unsigned calls;
    int lock_depth;     /* the fake lock: how deep it is held now */
    int max_depth_seen; /* by the builder */
    unsigned locks, unlocks;
} fake_t;

static size_t write_answer(const state_t *s, char *out, size_t cap)
{
    int n = snprintf(out, cap, "{\"status\":%03d,\"body\":{\"uptime_ms\":%lu,\"on_air\":%s,\"packets\":%lu,\"pad\":\"",
                     s->status, (unsigned long)s->uptime_ms, s->on_air ? "true" : "false", (unsigned long)s->packets);
    if (n < 0 || (size_t)n >= cap) {
        return 0;
    }
    size_t len = (size_t)n;
    for (unsigned i = 0; i < s->pad && len + 1 < cap; i++) {
        out[len++] = (char)('a' + i % 26u);
    }
    n = snprintf(out + len, cap - len, "\"}}");
    if (n < 0 || len + (size_t)n >= cap) {
        return 0;
    }
    return len + (size_t)n;
}

static size_t build(void *ctx, char *out, size_t cap, int *status)
{
    fake_t *f = ctx;
    f->calls++;
    if (f->lock_depth > f->max_depth_seen) {
        f->max_depth_seen = f->lock_depth;
    }
    *status = f->st.status;
    return write_answer(&f->st, out, cap);
}

static void fake_lock(void *arg)
{
    fake_t *f = arg;
    f->lock_depth++;
    f->locks++;
}

static void fake_unlock(void *arg)
{
    fake_t *f = arg;
    f->lock_depth--;
    f->unlocks++;
}

static char kept[4096];
static char out[4096];
static char direct[4096];

static void init(hub_api_cache_t *c, fake_t *f)
{
    memset(f, 0, sizeof *f);
    f->st = (state_t){.uptime_ms = 1000, .on_air = 1, .packets = 7, .status = 200, .pad = 100};
    const hub_api_cache_lock_t lk = {fake_lock, fake_unlock, f};
    hub_api_cache_init(c, kept, sizeof kept, &lk);
}

static void test_cache_fresh_rule(void)
{
    TEST_ASSERT_EQUAL_UINT32(250, hub_api_cache_max_age_ms(HUB_API_CACHE_STATUS));
    TEST_ASSERT_EQUAL_UINT32(1000, hub_api_cache_max_age_ms(HUB_API_CACHE_INFO));
    TEST_ASSERT_EQUAL_UINT32(0, hub_api_cache_max_age_ms(HUB_API_CACHES));
    TEST_ASSERT_TRUE(hub_api_cache_fresh(1000, 3, 1000, 3, 250));
    TEST_ASSERT_TRUE(hub_api_cache_fresh(1000, 3, 1249, 3, 250));
    TEST_ASSERT_FALSE(hub_api_cache_fresh(1000, 3, 1250, 3, 250)); /* its age reached */
    TEST_ASSERT_FALSE(hub_api_cache_fresh(1000, 3, 1001, 4, 250)); /* a change through hub_ctl */
    TEST_ASSERT_FALSE(hub_api_cache_fresh(1000, 3, 1000, 3, 0));   /* no cache */
    TEST_ASSERT_FALSE(hub_api_cache_fresh(1001, 3, 1000, 3, 250)); /* kept by a task that read the clock later */
}

static void test_cache_wrap(void)
{
    /* 0xFFFFFFF0 -> 0x00000010 is 32 ms */
    TEST_ASSERT_TRUE(hub_api_cache_fresh(0xFFFFFFF0u, 1, 0x00000010u, 1, 250));
    TEST_ASSERT_FALSE(hub_api_cache_fresh(0xFFFFFFF0u, 1, 0x00000100u, 1, 250)); /* 272 ms */
}

static void test_cache_same_bytes_within_age(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    int status = 0;
    bool hit = true;
    const size_t n1 = hub_api_cache_answer(&c, 1000, 5, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_EQUAL_INT(200, status);
    TEST_ASSERT_EQUAL_UINT(1, f.calls);
    char first[sizeof out];
    memcpy(first, out, n1 + 1);

    /* the hub's counters move, nothing through hub_ctl: the polls within 250 ms copy the first answer */
    f.st.uptime_ms = 1100;
    f.st.packets = 99;
    for (uint32_t t = 1000; t < 1250; t += 10) {
        memset(out, 'x', sizeof out);
        status = 0;
        const size_t n = hub_api_cache_answer(&c, t, 5, 250, build, &f, out, sizeof out, &status, &hit);
        TEST_ASSERT_TRUE(hit);
        TEST_ASSERT_EQUAL_INT(200, status);
        TEST_ASSERT_EQUAL_UINT(n1, n);
        TEST_ASSERT_EQUAL_MEMORY(first, out, n1 + 1); /* with its NUL */
    }
    TEST_ASSERT_EQUAL_UINT(1, f.calls);
    TEST_ASSERT_EQUAL_UINT32(25, c.hits);
    TEST_ASSERT_EQUAL_UINT32(1, c.builds);
}

static void test_cache_fresh_after_age(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    int status;
    bool hit;
    hub_api_cache_answer(&c, 1000, 5, 250, build, &f, out, sizeof out, &status, &hit);
    f.st.packets = 1234;
    const size_t n = hub_api_cache_answer(&c, 1250, 5, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_EQUAL_UINT(2, f.calls);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"packets\":1234"));
    /* and that one is kept from 1250 on */
    hub_api_cache_answer(&c, 1499, 5, 250, build, &f, direct, sizeof direct, &status, &hit);
    TEST_ASSERT_TRUE(hit);
    TEST_ASSERT_EQUAL_MEMORY(out, direct, n + 1);
}

static void test_cache_change_shows_at_once(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    int status;
    bool hit;
    hub_api_cache_answer(&c, 1000, 5, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"on_air\":true"));
    /* STOP through hub_ctl: the generation moves, the next answer (1 ms later) is built anew */
    f.st.on_air = 0;
    hub_api_cache_answer(&c, 1001, 6, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"on_air\":false"));
    TEST_ASSERT_EQUAL_UINT(2, f.calls);
    /* and a change no generation counts shows within the age at the latest */
    f.st.packets = 4242;
    hub_api_cache_answer(&c, 1250, 6, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_TRUE(hit); /* 249 ms: the kept one */
    hub_api_cache_answer(&c, 1251, 6, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"packets\":4242"));
    /* drop: built again */
    hub_api_cache_drop(&c);
    hub_api_cache_answer(&c, 1252, 6, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
}

static void test_cache_build_without_lock(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    int status;
    for (uint32_t t = 0; t < 2000; t += 100) {
        hub_api_cache_answer(&c, t, t / 700u, 250, build, &f, out, sizeof out, &status, NULL);
    }
    TEST_ASSERT_TRUE(f.calls > 1);
    TEST_ASSERT_EQUAL_INT(0, f.max_depth_seen); /* no build ran with the cache's lock held */
    TEST_ASSERT_EQUAL_INT(0, f.lock_depth);
    TEST_ASSERT_EQUAL_UINT(f.locks, f.unlocks);
    TEST_ASSERT_TRUE(f.locks >= 20);
}

static void test_cache_not_kept(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    int status;
    bool hit;
    /* not 200: passed on, never kept */
    f.st.status = 503;
    hub_api_cache_answer(&c, 1000, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_EQUAL_INT(503, status);
    hub_api_cache_answer(&c, 1001, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_EQUAL_UINT(2, f.calls);
    TEST_ASSERT_EQUAL_UINT32(2, c.not_kept);

    /* longer than the cache's buffer: answered, not kept */
    f.st.status = 200;
    hub_api_cache_t small;
    static char tiny[64];
    const hub_api_cache_lock_t lk = {fake_lock, fake_unlock, &f};
    hub_api_cache_init(&small, tiny, sizeof tiny, &lk);
    const size_t n = hub_api_cache_answer(&small, 1000, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_TRUE(n > sizeof tiny);
    hub_api_cache_answer(&small, 1001, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);

    /* a kept answer longer than this caller's buffer: that caller builds (its own too-long answer, as today) */
    hub_api_cache_answer(&c, 2000, 1, 250, build, &f, out, sizeof out, &status, &hit);
    const unsigned calls = f.calls;
    char shortbuf[32];
    hub_api_cache_answer(&c, 2001, 1, 250, build, &f, shortbuf, sizeof shortbuf, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_EQUAL_UINT(calls + 1, f.calls);
    hub_api_cache_answer(&c, 2002, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_TRUE(hit); /* the kept one stayed */

    /* no buffer at all: every answer built */
    hub_api_cache_t none;
    hub_api_cache_init(&none, NULL, 0, NULL);
    hub_api_cache_answer(&none, 1000, 1, 250, build, &f, out, sizeof out, &status, &hit);
    hub_api_cache_answer(&none, 1001, 1, 250, build, &f, out, sizeof out, &status, &hit);
    TEST_ASSERT_FALSE(hit);
    TEST_ASSERT_EQUAL_INT(200, status);
}

/* A build that started earlier and ends later than another one's does not replace the newer answer. */
static size_t build_nested(void *ctx, char *o, size_t cap, int *status);
static hub_api_cache_t nested_c;
static fake_t nested_f;

static size_t build_nested(void *ctx, char *o, size_t cap, int *status)
{
    (void)ctx;
    /* while this (older, at 1000) build runs, another task builds and keeps the state of 1100 */
    static char other[4096];
    state_t old = nested_f.st;
    nested_f.st.packets = 2;
    int st2;
    bool hit2;
    hub_api_cache_answer(&nested_c, 1100, 1, 250, build, &nested_f, other, sizeof other, &st2, &hit2);
    TEST_ASSERT_FALSE(hit2);
    *status = 200;
    return write_answer(&old, o, cap);
}

static void test_cache_newer_stays(void)
{
    init(&nested_c, &nested_f);
    nested_f.st.packets = 1;
    int status;
    bool hit;
    hub_api_cache_answer(&nested_c, 1000, 1, 250, build_nested, NULL, out, sizeof out, &status, &hit);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"packets\":1,")); /* this caller gets its own build */
    hub_api_cache_answer(&nested_c, 1200, 1, 250, build, &nested_f, out, sizeof out, &status, &hit);
    TEST_ASSERT_TRUE(hit);
    TEST_ASSERT_NOT_NULL(strstr(out, "\"packets\":2,")); /* the newer one was kept */
    TEST_ASSERT_EQUAL_UINT32(1, nested_c.not_kept);
}

/* The bytes of a copy equal those of a direct build of the same state (what console_api writes today). */
static void test_cache_bit_identical(void)
{
    hub_api_cache_t c;
    fake_t f;
    init(&c, &f);
    for (unsigned pad = 0; pad < 3000; pad += 250) {
        f.st.pad = pad;
        f.st.packets = pad * 7u;
        int status;
        bool hit;
        const uint32_t t = 10000u + pad * 10u; /* 2.5 s apart: a build each */
        const size_t nb = hub_api_cache_answer(&c, t, 1, 250, build, &f, out, sizeof out, &status, &hit);
        TEST_ASSERT_FALSE(hit);
        const size_t nd = write_answer(&f.st, direct, sizeof direct);
        TEST_ASSERT_EQUAL_UINT(nd, nb);
        TEST_ASSERT_EQUAL_MEMORY(direct, out, nd + 1);
        memset(out, 0, sizeof out);
        const size_t nc = hub_api_cache_answer(&c, t + 1, 1, 250, build, &f, out, sizeof out, &status, &hit);
        TEST_ASSERT_TRUE(hit);
        TEST_ASSERT_EQUAL_UINT(nd, nc);
        TEST_ASSERT_EQUAL_MEMORY(direct, out, nd + 1);
    }
}

/* Four tasks poll one cache under a real mutex while the state moves: every answer is whole (one build's bytes). */
typedef struct {
    pthread_mutex_t mu;
    hub_api_cache_t c;
    char buf[4096];
    volatile uint32_t clock_ms; /* the test's clock, moved by the threads */
    pthread_mutex_t st_mu;
    unsigned seq;
} shared_t;

static shared_t sh;

static void mu_lock(void *arg)
{
    pthread_mutex_lock(arg);
}

static void mu_unlock(void *arg)
{
    pthread_mutex_unlock(arg);
}

static size_t build_shared(void *ctx, char *o, size_t cap, int *status)
{
    (void)ctx;
    pthread_mutex_lock(&sh.st_mu);
    const unsigned v = ++sh.seq;
    pthread_mutex_unlock(&sh.st_mu);
    *status = 200;
    /* "v" twice, with a long pad between: a torn copy would show two different numbers */
    const state_t s = {.uptime_ms = v, .on_air = 1, .packets = v, .status = 200, .pad = 900};
    return write_answer(&s, o, cap);
}

static void *poller(void *arg)
{
    (void)arg;
    char mine[4096];
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(&sh.st_mu);
        const uint32_t now = sh.clock_ms++;
        pthread_mutex_unlock(&sh.st_mu);
        int status = 0;
        const size_t n = hub_api_cache_answer(&sh.c, now, 1, 25, build_shared, NULL, mine, sizeof mine, &status, NULL);
        unsigned long a = 0, b = 0;
        if (n == 0 || status != 200 ||
            sscanf(mine, "{\"status\":200,\"body\":{\"uptime_ms\":%lu,\"on_air\":true,\"packets\":%lu", &a, &b) != 2 ||
            a != b || strlen(mine) != n) {
            return (void *)1;
        }
    }
    return NULL;
}

static void test_cache_threads(void)
{
    memset(&sh, 0, sizeof sh);
    pthread_mutex_init(&sh.mu, NULL);
    pthread_mutex_init(&sh.st_mu, NULL);
    const hub_api_cache_lock_t lk = {mu_lock, mu_unlock, &sh.mu};
    hub_api_cache_init(&sh.c, sh.buf, sizeof sh.buf, &lk);
    pthread_t t[4];
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&t[i], NULL, poller, NULL));
    }
    int bad = 0;
    for (int i = 0; i < 4; i++) {
        void *r = NULL;
        pthread_join(t[i], &r);
        bad += r != NULL;
    }
    TEST_ASSERT_EQUAL_INT(0, bad);
    TEST_ASSERT_TRUE(sh.c.hits > 0);
    TEST_ASSERT_TRUE(sh.c.builds > 0);
    pthread_mutex_destroy(&sh.mu);
    pthread_mutex_destroy(&sh.st_mu);
}

void run_cache_tests(void)
{
    RUN_TEST(test_cache_fresh_rule);
    RUN_TEST(test_cache_wrap);
    RUN_TEST(test_cache_same_bytes_within_age);
    RUN_TEST(test_cache_fresh_after_age);
    RUN_TEST(test_cache_change_shows_at_once);
    RUN_TEST(test_cache_build_without_lock);
    RUN_TEST(test_cache_not_kept);
    RUN_TEST(test_cache_newer_stays);
    RUN_TEST(test_cache_bit_identical);
    RUN_TEST(test_cache_threads);
}
