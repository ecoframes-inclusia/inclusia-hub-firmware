/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_logtap (docs/storage.md "Log tap"): the log v1 line format, lines that are not in
 * it, cuts, the head and the ring, reading by seq with lost lines, the text of log.txt, a fifth task
 * logging at the same moment, and four writer threads with a reader (also under ThreadSanitizer).
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hub_logtap.h"
#include "logtap_core.h"
#include "unity.h"

static void *s_mem;
static uint32_t s_clock = 777;

static uint32_t fake_clock(void)
{
    return s_clock;
}

static void start_tap(uint32_t ring, uint32_t head)
{
    logtap_reset();
    free(s_mem);
    s_mem = malloc(logtap_mem_size(ring, head));
    TEST_ASSERT_NOT_NULL(s_mem);
    logtap_set_clock(fake_clock);
    TEST_ASSERT_TRUE(logtap_init(s_mem, ring, head));
}

static void stop_tap(void)
{
    logtap_reset();
    free(s_mem);
    s_mem = NULL;
}

/* What ESP_LOGx does with log v1: one vprintf of "L (%lu) %s: " format "\n". */
static void tap_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tap_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logtap_vwrite(fmt, ap);
    va_end(ap);
}

static hub_logtap_line_t read_at(uint32_t seq)
{
    hub_logtap_line_t l;
    uint32_t cur = seq;
    TEST_ASSERT_TRUE(hub_logtap_read(&cur, &l));
    return l;
}

/* ---- format ---- */

static void test_esp_format(void)
{
    start_tap(8192, 1024);
    tap_printf("I (%lu) %s: %s\n", 1234UL, "hub_ctl", "journal: touch start -> ok");
    tap_printf("W (%lu) %s: \n", 5UL, "board");
    tap_printf("\033[0;31mE (%lu) %s: card failed\033[0m\n", 99UL, "hub_storage");
    tap_printf("D (7) t: a\tb\r\n");

    hub_logtap_line_t l = read_at(0);
    TEST_ASSERT_EQUAL_UINT32(0, l.seq);
    TEST_ASSERT_EQUAL_UINT32(0, l.lost);
    TEST_ASSERT_EQUAL_UINT32(1234, l.ms);
    TEST_ASSERT_EQUAL_CHAR('I', l.level);
    TEST_ASSERT_EQUAL_STRING("hub_ctl", l.tag);
    TEST_ASSERT_EQUAL_STRING("journal: touch start -> ok", l.msg);

    l = read_at(1);
    TEST_ASSERT_EQUAL_CHAR('W', l.level);
    TEST_ASSERT_EQUAL_STRING("board", l.tag);
    TEST_ASSERT_EQUAL_STRING("", l.msg);

    l = read_at(2); /* colours are dropped */
    TEST_ASSERT_EQUAL_CHAR('E', l.level);
    TEST_ASSERT_EQUAL_UINT32(99, l.ms);
    TEST_ASSERT_EQUAL_STRING("hub_storage", l.tag);
    TEST_ASSERT_EQUAL_STRING("card failed", l.msg);

    l = read_at(3); /* control characters become spaces, CR and trailing spaces go */
    TEST_ASSERT_EQUAL_CHAR('D', l.level);
    TEST_ASSERT_EQUAL_STRING("a b", l.msg);
    TEST_ASSERT_EQUAL_UINT32(4, hub_logtap_end_seq());
    stop_tap();
}

static void test_other_lines(void)
{
    start_tap(8192, 1024);
    s_clock = 4321;
    tap_printf("plain text from esp_log_write\n");
    tap_printf("W (10) a: one\ntwo\n\n  \nthree"); /* the lines after the first inherit W, 10, a */
    tap_printf("I (12:34:56.789) sys: clock time\n");
    tap_printf("I (5)x: not the format\n");

    hub_logtap_line_t l = read_at(0);
    TEST_ASSERT_EQUAL_CHAR('I', l.level);
    TEST_ASSERT_EQUAL_STRING("", l.tag);
    TEST_ASSERT_EQUAL_UINT32(4321, l.ms);
    TEST_ASSERT_EQUAL_STRING("plain text from esp_log_write", l.msg);

    l = read_at(1);
    TEST_ASSERT_EQUAL_STRING("one", l.msg);
    l = read_at(2);
    TEST_ASSERT_EQUAL_CHAR('W', l.level);
    TEST_ASSERT_EQUAL_UINT32(10, l.ms);
    TEST_ASSERT_EQUAL_STRING("a", l.tag);
    TEST_ASSERT_EQUAL_STRING("two", l.msg);
    l = read_at(3); /* empty and blank lines are skipped; a last piece without "\n" counts */
    TEST_ASSERT_EQUAL_STRING("three", l.msg);

    l = read_at(4);
    TEST_ASSERT_EQUAL_STRING("sys", l.tag);
    TEST_ASSERT_EQUAL_UINT32(4321, l.ms);
    TEST_ASSERT_EQUAL_STRING("clock time", l.msg);

    l = read_at(5);
    TEST_ASSERT_EQUAL_STRING("", l.tag);
    TEST_ASSERT_EQUAL_STRING("I (5)x: not the format", l.msg);
    TEST_ASSERT_EQUAL_UINT32(6, hub_logtap_end_seq());
    s_clock = 777;
    stop_tap();
}

static void test_cuts(void)
{
    start_tap(8192, 0);
    char msg[300];
    memset(msg, 'x', sizeof msg - 1);
    msg[sizeof msg - 1] = '\0';
    tap_printf("I (1) t: %s\n", msg);
    hub_logtap_line_t l = read_at(0);
    TEST_ASSERT_EQUAL_size_t(HUB_LOGTAP_MSG_MAX, strlen(l.msg));

    /* "e" with an acute accent (2 bytes) across byte 255: cut before it */
    memset(msg, 'y', sizeof msg);
    msg[254] = (char)0xC3;
    msg[255] = (char)0xA9;
    msg[256] = '\0';
    tap_printf("I (2) t: %s\n", msg);
    l = read_at(1);
    TEST_ASSERT_EQUAL_size_t(254, strlen(l.msg));

    /* an output over LOGTAP_FMT_LEN (two lines) ends inside a 3-byte character: the partial one goes */
    char big[400];
    memset(big, 'z', sizeof big);
    int pre = snprintf(big, sizeof big, "I (3) t: ");
    memset(big + pre, 'a', 150);
    big[pre + 150] = '\n'; /* the second line starts at byte 160 */
    for (int i = 290; i < 330; i += 3) {
        big[i] = (char)0xE2;
        big[i + 1] = (char)0x82;
        big[i + 2] = (char)0xAC; /* the euro sign; the one at 317 is cut after 2 of its 3 bytes */
    }
    big[sizeof big - 1] = '\0';
    tap_printf("%s\n", big);
    l = read_at(2);
    TEST_ASSERT_EQUAL_size_t(150, strlen(l.msg));
    l = read_at(3);
    TEST_ASSERT_EQUAL_STRING("t", l.tag);
    TEST_ASSERT_EQUAL_size_t(317 - 160, strlen(l.msg));
    TEST_ASSERT_EQUAL_MEMORY("\xE2\x82\xAC", l.msg + strlen(l.msg) - 3, 3);

    char tag[64];
    memset(tag, 'T', sizeof tag - 1);
    tag[sizeof tag - 1] = '\0';
    tap_printf("I (4) %s: m\n", tag);
    l = read_at(4);
    TEST_ASSERT_EQUAL_size_t(HUB_LOGTAP_TAG_MAX, strlen(l.tag));
    TEST_ASSERT_EQUAL_STRING("m", l.msg);

    hub_logtap_stats_t st;
    hub_logtap_get_stats(&st);
    TEST_ASSERT_EQUAL_UINT32(3, st.cut);
    stop_tap();
}

/* ---- head, ring, reading ---- */

static void log_numbered(uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) {
        /* lengths vary, so records end at every offset and the ring pads at its end */
        tap_printf("I (%lu) t%lu: line %lu %.*s\n", (unsigned long)(i * 3), (unsigned long)(i % 7), (unsigned long)i,
                   (int)((i * 37) % 200), "................................................................"
                                          "................................................................"
                                          "................................................................"
                                          "................................");
    }
}

static void check_numbered(const hub_logtap_line_t *l)
{
    char want[32];
    snprintf(want, sizeof want, "line %lu", (unsigned long)l->seq);
    TEST_ASSERT_EQUAL_MEMORY(want, l->msg, strlen(want));
    TEST_ASSERT_EQUAL_UINT32(l->seq * 3, l->ms);
    TEST_ASSERT_EQUAL_size_t(strlen(want) + 1 + (l->seq * 37) % 200, strlen(l->msg) + ((l->seq * 37) % 200 == 0));
}

static void test_head_and_ring(void)
{
    start_tap(LOGTAP_RING_MIN * 4, 512);
    log_numbered(0, 500);

    hub_logtap_stats_t st;
    hub_logtap_get_stats(&st);
    TEST_ASSERT_TRUE(st.started);
    TEST_ASSERT_EQUAL_UINT32(500, st.lines);
    TEST_ASSERT_TRUE(st.head_lines > 2);
    TEST_ASSERT_TRUE(st.first_kept > st.head_lines);
    TEST_ASSERT_EQUAL_UINT32(0, st.dropped);

    /* the whole boot: the head, a gap, then the ring to the end */
    uint32_t cur = 0;
    uint32_t n = 0;
    uint32_t lost_total = 0;
    hub_logtap_line_t l;
    while (hub_logtap_read(&cur, &l)) {
        check_numbered(&l);
        if (l.seq < st.head_lines) {
            TEST_ASSERT_EQUAL_UINT32(n, l.seq);
            TEST_ASSERT_EQUAL_UINT32(0, l.lost);
        } else if (l.seq == st.first_kept) {
            TEST_ASSERT_EQUAL_UINT32(st.first_kept - st.head_lines, l.lost);
        } else {
            TEST_ASSERT_EQUAL_UINT32(0, l.lost);
        }
        lost_total += l.lost;
        n++;
    }
    TEST_ASSERT_EQUAL_UINT32(500, n + lost_total);
    TEST_ASSERT_EQUAL_UINT32(500, cur);

    /* any line the tap holds, found by seq (checkpoints and PAD markers) */
    for (uint32_t s = st.first_kept; s < 500; s += 3) {
        l = read_at(s);
        TEST_ASSERT_EQUAL_UINT32(s, l.seq);
        check_numbered(&l);
    }
    for (uint32_t s = 0; s < st.head_lines; s++) {
        l = read_at(s);
        TEST_ASSERT_EQUAL_UINT32(s, l.seq);
        check_numbered(&l);
    }

    /* the ring keeps turning over */
    log_numbered(500, 5000);
    hub_logtap_get_stats(&st);
    l = read_at(4999);
    check_numbered(&l);
    l = read_at(st.first_kept);
    check_numbered(&l);
    l = read_at(st.head_lines); /* in the gap: the oldest line held */
    TEST_ASSERT_EQUAL_UINT32(st.first_kept, l.seq);
    TEST_ASSERT_EQUAL_UINT32(st.first_kept - st.head_lines, l.lost);
    stop_tap();
}

static void test_smallest_ring(void)
{
    start_tap(LOGTAP_RING_MIN, 0); /* three of the longest records */
    char msg[HUB_LOGTAP_MSG_MAX + 1];
    for (uint32_t i = 0; i < 600; i++) {
        size_t len = i % 3 == 0 ? HUB_LOGTAP_MSG_MAX : i % 3 == 1 ? i % 17 : 100 + i % 50;
        memset(msg, 'a' + (int)(i % 26), len);
        msg[len] = '\0';
        tap_printf("I (%lu) tag_%lu: %s\n", (unsigned long)i, (unsigned long)(i % 1000), msg);
        hub_logtap_stats_t st;
        hub_logtap_get_stats(&st);
        TEST_ASSERT_EQUAL_UINT32(i + 1, st.lines);
        for (uint32_t s = st.first_kept; s <= i; s++) {
            hub_logtap_line_t l = read_at(s);
            TEST_ASSERT_EQUAL_UINT32(s, l.seq);
            TEST_ASSERT_EQUAL_UINT32(s, l.ms);
            size_t want = s % 3 == 0 ? HUB_LOGTAP_MSG_MAX : s % 3 == 1 ? s % 17 : 100 + s % 50;
            TEST_ASSERT_EQUAL_size_t(want, strlen(l.msg));
            TEST_ASSERT_TRUE(want == 0 || l.msg[0] == 'a' + (int)(s % 26));
        }
    }
    stop_tap();
}

static void test_tail(void)
{
    start_tap(64 * 1024, 0); /* holds the first 50 lines, not the first 2000 */
    TEST_ASSERT_EQUAL_UINT32(0, hub_logtap_tail_seq(HUB_LOGTAP_N_DEFAULT));
    uint32_t cur = 0;
    hub_logtap_line_t l;
    TEST_ASSERT_FALSE(hub_logtap_read(&cur, &l));

    log_numbered(0, 50);
    TEST_ASSERT_EQUAL_UINT32(40, hub_logtap_tail_seq(10));
    TEST_ASSERT_EQUAL_UINT32(0, hub_logtap_tail_seq(HUB_LOGTAP_N_MAX));

    log_numbered(50, 2000);
    hub_logtap_stats_t st;
    hub_logtap_get_stats(&st);
    TEST_ASSERT_EQUAL_UINT32(1990, hub_logtap_tail_seq(10));
    TEST_ASSERT_EQUAL_UINT32(st.first_kept, hub_logtap_tail_seq(HUB_LOGTAP_N_MAX)); /* not the gap */

    /* the last 10, oldest first, and nothing after the end */
    uint32_t end = hub_logtap_end_seq();
    cur = hub_logtap_tail_seq(10);
    uint32_t n = 0;
    while (cur < end && hub_logtap_read(&cur, &l)) {
        TEST_ASSERT_EQUAL_UINT32(1990 + n, l.seq);
        TEST_ASSERT_EQUAL_UINT32(0, l.lost);
        n++;
    }
    TEST_ASSERT_EQUAL_UINT32(10, n);
    TEST_ASSERT_FALSE(hub_logtap_read(&cur, &l));
    stop_tap();
}

static void test_line_text(void)
{
    hub_logtap_line_t l = {.seq = 9, .ms = 1234, .level = 'W', .tag = "hub_ctl", .msg = "journal: x"};
    char buf[HUB_LOGTAP_TEXT_MAX];
    TEST_ASSERT_EQUAL_size_t(29, hub_logtap_line_text(&l, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("W (1234) hub_ctl: journal: x\n", buf);

    l.lost = 42;
    hub_logtap_line_text(&l, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("# 42 line(s) not kept: the hub keeps the first and the last lines of a boot\n"
                             "W (1234) hub_ctl: journal: x\n",
                             buf);

    l.lost = 0;
    l.tag[0] = '\0';
    hub_logtap_line_text(&l, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("journal: x\n", buf);

    char small[6];
    TEST_ASSERT_EQUAL_size_t(5, hub_logtap_line_text(&l, small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("journ", small);

    /* the longest line with a comment fits HUB_LOGTAP_TEXT_MAX */
    memset(l.tag, 'T', HUB_LOGTAP_TAG_MAX);
    l.tag[HUB_LOGTAP_TAG_MAX] = '\0';
    memset(l.msg, 'm', HUB_LOGTAP_MSG_MAX);
    l.msg[HUB_LOGTAP_MSG_MAX] = '\0';
    l.ms = UINT32_MAX;
    l.lost = UINT32_MAX;
    size_t n = hub_logtap_line_text(&l, buf, sizeof buf);
    TEST_ASSERT_TRUE(n < sizeof buf - 1);
    TEST_ASSERT_EQUAL_CHAR('\n', buf[n - 1]);
}

static void test_busy_and_stopped(void)
{
    start_tap(LOGTAP_RING_MIN, 0);
    int held[LOGTAP_FMT_BUFS];
    for (int i = 0; i < LOGTAP_FMT_BUFS; i++) {
        held[i] = logtap_fmt_claim();
        TEST_ASSERT_TRUE(held[i] >= 0);
    }
    TEST_ASSERT_EQUAL_INT(-1, logtap_fmt_claim());
    tap_printf("I (1) t: a fifth task\n");
    hub_logtap_stats_t st;
    hub_logtap_get_stats(&st);
    TEST_ASSERT_EQUAL_UINT32(1, st.dropped);
    TEST_ASSERT_EQUAL_UINT32(0, st.lines);
    for (int i = 0; i < LOGTAP_FMT_BUFS; i++) {
        logtap_fmt_release(held[i]);
    }
    tap_printf("I (2) t: next\n");
    TEST_ASSERT_EQUAL_UINT32(1, hub_logtap_end_seq());

    TEST_ASSERT_FALSE(logtap_init(s_mem, LOGTAP_RING_MIN - 4, 0)); /* too small */
    stop_tap();
    TEST_ASSERT_FALSE(hub_logtap_started());
    tap_printf("I (3) t: not taken\n");
    uint32_t cur = 0;
    hub_logtap_line_t l;
    TEST_ASSERT_FALSE(hub_logtap_read(&cur, &l));
    TEST_ASSERT_EQUAL_UINT32(0, hub_logtap_end_seq());
    hub_logtap_get_stats(&st);
    TEST_ASSERT_FALSE(st.started);
}

/* ---- threads ---- */

#define WRITERS      4
#define PER_WRITER   4000

static volatile int s_writers_done;
static pthread_mutex_t s_done_mux = PTHREAD_MUTEX_INITIALIZER;

static void *writer(void *arg)
{
    int w = (int)(intptr_t)arg;
    for (int i = 0; i < PER_WRITER; i++) {
        tap_printf("I (%d) w%d: n%d %.*s\n", i, w, i, i % 90, "..........................................................................................");
    }
    pthread_mutex_lock(&s_done_mux);
    s_writers_done++;
    pthread_mutex_unlock(&s_done_mux);
    return NULL;
}

typedef struct {
    uint32_t read, bad, backwards;
} reader_result_t;

static void *reader(void *arg)
{
    reader_result_t *res = arg;
    int last[WRITERS] = {-1, -1, -1, -1};
    uint32_t cur = 0;
    for (;;) {
        pthread_mutex_lock(&s_done_mux);
        int done = s_writers_done;
        pthread_mutex_unlock(&s_done_mux);
        hub_logtap_line_t l;
        bool got = false;
        while (hub_logtap_read(&cur, &l)) {
            got = true;
            int w = -1;
            int n = -1;
            if (sscanf(l.tag, "w%d", &w) != 1 || sscanf(l.msg, "n%d", &n) != 1 || w < 0 || w >= WRITERS ||
                (int)l.ms != n || strlen(l.msg) != (size_t)snprintf(NULL, 0, "n%d", n) + (n % 90 ? 1u + (unsigned)(n % 90) : 0u)) {
                res->bad++;
                continue;
            }
            if (n <= last[w]) {
                res->backwards++;
            }
            last[w] = n;
            res->read++;
        }
        if (!got && done == WRITERS) {
            return NULL;
        }
    }
}

static void test_threads(void)
{
    start_tap(256 * 1024, 4096); /* about 3800 of the 16000 lines */
    s_writers_done = 0;
    pthread_t wt[WRITERS];
    pthread_t rt;
    reader_result_t res = {0};
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&rt, NULL, reader, &res));
    for (int i = 0; i < WRITERS; i++) {
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&wt[i], NULL, writer, (void *)(intptr_t)i));
    }
    for (int i = 0; i < WRITERS; i++) {
        pthread_join(wt[i], NULL);
    }
    pthread_join(rt, NULL);

    hub_logtap_stats_t st;
    hub_logtap_get_stats(&st);
    TEST_ASSERT_EQUAL_UINT32(WRITERS * PER_WRITER, st.lines + st.dropped);
    TEST_ASSERT_EQUAL_UINT32(0, res.bad);
    TEST_ASSERT_EQUAL_UINT32(0, res.backwards);
    TEST_ASSERT_TRUE(res.read > 0);

    /* every line still held reads back whole */
    uint32_t cur = hub_logtap_tail_seq(HUB_LOGTAP_N_MAX);
    hub_logtap_line_t l;
    uint32_t n = 0;
    while (hub_logtap_read(&cur, &l)) {
        TEST_ASSERT_EQUAL_CHAR('w', l.tag[0]);
        TEST_ASSERT_EQUAL_CHAR('n', l.msg[0]);
        n++;
    }
    TEST_ASSERT_EQUAL_UINT32(HUB_LOGTAP_N_MAX, n);
    stop_tap();
}

/* ---- docs/storage.md quotes the code ---- */

static void test_doc_matches_code(void)
{
    static char doc[64 * 1024];
    char path[512];
    snprintf(path, sizeof path, "%s/docs/storage.md", HUB_LOGTAP_REPO_DIR);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(doc, 1, sizeof doc - 1, f);
    fclose(f);
    doc[n] = '\0';

    const char *names[] = {"## Log tap",          "hub_logtap_start()",       "hub_logtap_started()",
                           "hub_logtap_end_seq()", "hub_logtap_tail_seq(n)",   "hub_logtap_read(&cursor, &line)",
                           "hub_logtap_line_text(", "hub_logtap_get_stats(",   "CONFIG_HUB_LOGTAP_RING_KB",
                           "CONFIG_HUB_LOGTAP_HEAD_KB"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, names[i]), names[i]);
    }
    char want[160];
    snprintf(want, sizeof want, "`HUB_LOGTAP_MSG_MAX` = %d bytes", HUB_LOGTAP_MSG_MAX);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), want);
    snprintf(want, sizeof want, "`HUB_LOGTAP_TAG_MAX` = %d", HUB_LOGTAP_TAG_MAX);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), want);
    snprintf(want, sizeof want, "`HUB_LOGTAP_N_MAX` = %d", HUB_LOGTAP_N_MAX);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), want);
    snprintf(want, sizeof want, "`HUB_LOGTAP_N_DEFAULT` = %d", HUB_LOGTAP_N_DEFAULT);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, want), want);

    hub_logtap_line_t l = {.lost = 42, .ms = 1234, .level = 'I', .tag = "hub_ctl", .msg = "journal: x"};
    char text[HUB_LOGTAP_TEXT_MAX];
    hub_logtap_line_text(&l, text, sizeof text);
    *strchr(text, '\n') = '\0';
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(doc, text), "storage.md shows the gap comment as the code writes it");
}

void run_hub_logtap_tests(void)
{
    RUN_TEST(test_esp_format);
    RUN_TEST(test_other_lines);
    RUN_TEST(test_cuts);
    RUN_TEST(test_head_and_ring);
    RUN_TEST(test_smallest_ring);
    RUN_TEST(test_tail);
    RUN_TEST(test_line_text);
    RUN_TEST(test_busy_and_stopped);
    RUN_TEST(test_threads);
    RUN_TEST(test_doc_matches_code);
}
