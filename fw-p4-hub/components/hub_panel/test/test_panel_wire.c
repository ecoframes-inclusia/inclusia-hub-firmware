/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of panel_wire: T1 on a fake jumper, T2 between two instances on fake wires with the time stepped by hand,
 * with damage on the wire. What they cannot show is the wire itself: that is the bench's T1 and T2.
 */
#include <stdio.h>
#include <string.h>

#include "panel_wire.h"
#include "unity.h"

#define WIRE_BYTES 400000u

/* One direction of a wire: bytes reach the reader only when both ends are at the same baud (otherwise garbage). */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t read;
} wire_t;

typedef struct side {
    panel_wire_t w;
    wire_t *out;
    wire_t *in;
    uint32_t baud;
    bool tx;
    unsigned connects;
    unsigned drove_before_heard;
    char lines[40][PANEL_WIRE_LINE_MAX];
    unsigned n_lines;
    long corrupt_at; /* the byte of this side's output that gets one bit flipped, -1 = none */
    long total_out;
    long drop_out_from; /* from this byte on, this side's output is lost, -1 = never */
    uint32_t bad_above_baud; /* above this baud one byte in 5000 of this side's output is damaged, 0 = never */
    unsigned drop_frames;    /* this many of this side's next data frames vanish whole: nothing is bad, only missing */
    uint32_t *other_baud;
} side_t;

static uint8_t a_to_b[WIRE_BYTES], b_to_a[WIRE_BYTES];
static wire_t wire_ab, wire_ba;
static side_t a, b;

static void io_set_baud(void *arg, uint32_t baud)
{
    ((side_t *)arg)->baud = baud;
}

static uint32_t io_get_baud(void *arg)
{
    return ((side_t *)arg)->baud;
}

static void io_connect(void *arg)
{
    side_t *s = arg;
    s->tx = true;
    s->connects++;
}

static void io_flush(void *arg)
{
    side_t *s = arg;
    s->in->read = s->in->len;
}

static void io_write(void *arg, const uint8_t *data, size_t len)
{
    side_t *s = arg;
    if (!s->tx) {
        s->drove_before_heard++;
        return;
    }
    /* Wrap the fake wire once it has been read. */
    if (s->out->read == s->out->len && s->out->len > WIRE_BYTES / 2u) {
        s->out->read = 0;
        s->out->len = 0;
    }
    TEST_ASSERT_TRUE(s->out->len + len <= WIRE_BYTES);
    if (s->drop_frames > 0 && len > 200u) {
        s->drop_frames--;
        s->total_out += (long)len;
        return;
    }
    for (size_t i = 0; i < len; i++) {
        uint8_t byte = data[i];
        if (s->total_out == s->corrupt_at ||
            (s->bad_above_baud != 0 && s->baud > s->bad_above_baud && s->total_out % 5000 == 0)) {
            byte ^= 0x10u;
        }
        const bool dropped = s->drop_out_from >= 0 && s->total_out >= s->drop_out_from;
        s->total_out++;
        if (dropped) {
            continue;
        }
        /* The other end at another baud hears nothing useful: here, nothing at all. */
        if (s->other_baud == NULL || *s->other_baud == s->baud) {
            s->out->data[s->out->len++] = byte;
        }
    }
}

static void io_print(void *arg, const char *line)
{
    side_t *s = arg;
    if (s->n_lines < 40u) {
        strncpy(s->lines[s->n_lines], line, PANEL_WIRE_LINE_MAX - 1u);
        s->lines[s->n_lines][PANEL_WIRE_LINE_MAX - 1u] = '\0';
        s->n_lines++;
    }
}

static void pump(side_t *s)
{
    if (s->in->read < s->in->len) {
        panel_wire_rx(&s->w, &s->in->data[s->in->read], s->in->len - s->in->read);
        s->in->read = s->in->len;
    }
}

static void rig_side(side_t *s, wire_t *out, wire_t *in, const panel_wire_cfg_t *cfg, uint32_t *other_baud)
{
    memset(s, 0, sizeof *s);
    s->out = out;
    s->in = in;
    s->corrupt_at = -1;
    s->drop_out_from = -1;
    s->other_baud = other_baud;
    s->tx = cfg->tx_connected;
    const panel_wire_io_t io = {io_set_baud, io_get_baud, io_connect, io_flush, io_write, io_print, s};
    panel_wire_init(&s->w, cfg, &io, 1000u);
}

static void rig_wires(void)
{
    wire_ab = (wire_t){a_to_b, 0, 0};
    wire_ba = (wire_t){b_to_a, 0, 0};
}

static void rig_loop(uint32_t seconds)
{
    rig_wires();
    const panel_wire_cfg_t cfg = {PANEL_WIRE_LOOP, seconds, 0, true};
    rig_side(&a, &wire_ab, &wire_ab, &cfg, NULL);
}

static void rig_pair(uint32_t seconds, uint32_t gap_ms)
{
    rig_wires();
    const panel_wire_cfg_t lead = {PANEL_WIRE_LEADER, seconds, gap_ms, true};
    const panel_wire_cfg_t follow = {PANEL_WIRE_FOLLOWER, 1u, gap_ms, false};
    rig_side(&a, &wire_ab, &wire_ba, &lead, &b.baud);
    rig_side(&b, &wire_ba, &wire_ab, &follow, &a.baud);
}

static void run_loop(uint32_t until_ms)
{
    for (uint32_t t = 1000u; t < until_ms && !panel_wire_done(&a.w); t++) {
        panel_wire_step(&a.w, t);
        pump(&a);
    }
}

static void run_pair(uint32_t until_ms)
{
    for (uint32_t t = 1000u; t < until_ms && !(panel_wire_done(&a.w) && panel_wire_done(&b.w)); t++) {
        panel_wire_step(&a.w, t);
        pump(&b);
        panel_wire_step(&b.w, t);
        pump(&a);
    }
}

static const char *find_line(const side_t *s, const char *part)
{
    for (unsigned i = 0; i < s->n_lines; i++) {
        if (strstr(s->lines[i], part) != NULL) {
            return s->lines[i];
        }
    }
    return NULL;
}

static void expect_line(const side_t *s, const char *part)
{
    if (find_line(s, part) == NULL) {
        for (unsigned i = 0; i < s->n_lines; i++) {
            printf("  %s\n", s->lines[i]);
        }
        TEST_FAIL_MESSAGE(part);
    }
}

/* ---------------------------------------------------------------- T1, one jumper */

static void test_t1_clean_wire_passes_every_speed(void)
{
    rig_loop(1u);
    run_loop(20000u);
    TEST_ASSERT_TRUE(panel_wire_done(&a.w));
    for (unsigned i = 0; i < PANEL_WIRE_SPEEDS; i++) {
        TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, i));
    }
    expect_line(&a, "PANELWIRE T1 921600 PASS");
    expect_line(&a, "PANELWIRE T1 2000000 PASS");
    expect_line(&a, "PANELWIRE T1 4000000 PASS");
    expect_line(&a, "PANELWIRE T1 RESULT PASS: 921600 PASS, 2000000 PASS, 4000000 PASS");
}

static void test_t1_one_flipped_bit_fails_that_speed_only(void)
{
    rig_loop(1u);
    a.corrupt_at = 5000; /* in the first speed's frames */
    run_loop(20000u);
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, 1));
    expect_line(&a, "PANELWIRE T1 921600 FAIL");
    expect_line(&a, "here bad:");
    expect_line(&a, "PANELWIRE T1 RESULT FAIL");
}

static void test_t1_no_wire_at_all_fails(void)
{
    rig_loop(1u);
    a.drop_out_from = 0;
    run_loop(20000u);
    expect_line(&a, "PANELWIRE T1 921600 FAIL: sent");
    expect_line(&a, "good 0");
    expect_line(&a, "PANELWIRE T1 RESULT FAIL");
}

static void test_t1_a_frame_lost_at_the_very_end_fails(void)
{
    /* The counter shows no gap, because nothing follows the lost frames: only sent against good can see it. */
    rig_loop(1u);
    uint32_t t = 1000u;
    for (; a.w.here.sent < 900u && t < 5000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&a);
    }
    a.drop_out_from = a.total_out;
    for (; panel_wire_result(&a.w, 0) == 0 && t < 10000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&a);
    }
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    TEST_ASSERT_EQUAL_UINT(0, a.w.lost_gaps);
    expect_line(&a, "PANELWIRE T1 921600 FAIL");
}

static void test_t1_uart_error_event_fails_and_names_the_cause(void)
{
    rig_loop(1u);
    for (uint32_t t = 1000u; t < 1800u; t++) {
        panel_wire_step(&a.w, t);
        pump(&a);
    }
    panel_wire_uart_error(&a.w, PANEL_WIRE_UART_FIFO_OVF);
    for (uint32_t t = 1800u; t < 20000u && !panel_wire_done(&a.w); t++) {
        panel_wire_step(&a.w, t);
        pump(&a);
    }
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    expect_line(&a, "fifo overflow 1");
}

static void test_uart_errors_before_a_speed_is_measured_do_not_count(void)
{
    rig_loop(1u);
    panel_wire_uart_error(&a.w, PANEL_WIRE_UART_BREAK); /* before counting starts: a board starting up */
    run_loop(20000u);
    TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, 0));
}

static uint32_t off_baud(void *arg)
{
    const uint32_t baud = ((side_t *)arg)->baud;
    return baud + baud / 33u; /* 3 % off */
}

static void test_a_baud_the_divider_cannot_give_fails(void)
{
    rig_loop(1u);
    a.w.io.get_baud = off_baud;
    run_loop(20000u);
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    expect_line(&a, "baud read back");
}

/* ---------------------------------------------------------------- T2, two boards */

static void test_t2_clean_wires_pass_and_recommend_one_step_below(void)
{
    rig_pair(1u, 0);
    run_pair(60000u);
    TEST_ASSERT_TRUE(panel_wire_done(&a.w));
    TEST_ASSERT_TRUE(panel_wire_done(&b.w));
    for (unsigned i = 0; i < PANEL_WIRE_SPEEDS; i++) {
        TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, i));
        TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&b.w, i));
    }
    expect_line(&a, "PANELWIRE T2 921600 PASS");
    expect_line(&b, "PANELWIRE T2 921600 PASS");
    expect_line(&a, "PANELWIRE T2 RESULT PASS: 921600 PASS, 2000000 PASS, 4000000 PASS; use 2000000");
    expect_line(&b, "PANELWIRE T2 RESULT PASS: 921600 PASS, 2000000 PASS, 4000000 PASS; use 2000000");
}

static void test_t2_follower_never_drives_until_it_has_heard(void)
{
    rig_pair(1u, 0);
    /* The leader's wire to the follower is cut: the follower must stay silent for good. */
    a.drop_out_from = 0;
    run_pair(15000u);
    TEST_ASSERT_EQUAL_UINT(0, b.connects);
    TEST_ASSERT_EQUAL_UINT(0, b.drove_before_heard);
    TEST_ASSERT_FALSE(b.tx);
    TEST_ASSERT_EQUAL_UINT(0, b.total_out);
    expect_line(&a, "no answer yet");
    expect_line(&b, "TX pin an input");
    TEST_ASSERT_FALSE(panel_wire_done(&a.w));
}

static void test_t2_follower_connects_once_on_the_first_valid_frame(void)
{
    rig_pair(1u, 0);
    run_pair(60000u);
    TEST_ASSERT_EQUAL_UINT(1u, b.connects);
    TEST_ASSERT_EQUAL_UINT(0, b.drove_before_heard);
    expect_line(&b, "TX pin connected");
}

static void test_t2_noise_alone_does_not_connect_the_follower(void)
{
    rig_pair(1u, 0);
    static const uint8_t noise[] = {0x11, 0x22, 0x00, 0x7F, 0x03, 0xAA, 0x00, 0xFF, 0x00};
    for (unsigned i = 0; i < 200u; i++) {
        panel_wire_rx(&b.w, noise, sizeof noise);
    }
    TEST_ASSERT_EQUAL_UINT(0, b.connects);
}

static void test_t2_the_follower_takes_the_leaders_seconds(void)
{
    rig_pair(2u, 0);
    run_pair(60000u);
    expect_line(&b, "; 2 s, baud read back");
}

static void test_t2_damage_in_one_direction_fails_on_both_boards(void)
{
    rig_pair(1u, 0);
    b.corrupt_at = 20000; /* the follower's output during the first speed */
    run_pair(60000u);
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&b.w, 0));
    TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, 1));
    TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&b.w, 1));
    expect_line(&a, "PANELWIRE T2 921600 FAIL");
    expect_line(&b, "PANELWIRE T2 921600 FAIL");
}

static void test_t2_frames_lost_whole_fail_though_nothing_is_bad(void)
{
    rig_pair(1u, 0);
    uint32_t t = 1000u;
    for (; a.w.here.sent < 500u && t < 20000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&b);
        panel_wire_step(&b.w, t);
        pump(&a);
    }
    a.drop_frames = 3u;
    for (; panel_wire_result(&a.w, 0) == 0 && t < 40000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&b);
        panel_wire_step(&b.w, t);
        pump(&a);
    }
    TEST_ASSERT_EQUAL_UINT32(0, b.w.here.bad);
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    expect_line(&a, "PANELWIRE T2 921600 FAIL");
    expect_line(&a, "; other got ");
}

static void test_t2_fastest_2m_says_use_the_floor(void)
{
    rig_pair(1u, 0);
    a.bad_above_baud = 2000000u;
    run_pair(60000u);
    expect_line(&a, "RESULT PASS: 921600 PASS, 2000000 PASS, 4000000 FAIL; use 921600");
    expect_line(&b, "RESULT PASS: 921600 PASS, 2000000 PASS, 4000000 FAIL; use 921600");
}

static void test_t2_only_the_floor_passes_says_use_the_floor(void)
{
    rig_pair(1u, 0);
    b.bad_above_baud = 921600u;
    run_pair(60000u);
    expect_line(&a, "RESULT PASS: 921600 PASS, 2000000 FAIL, 4000000 FAIL; use 921600");
}

static void test_t2_nothing_passes_names_no_speed(void)
{
    rig_pair(1u, 0);
    a.bad_above_baud = 1u;
    run_pair(60000u);
    expect_line(&a, "RESULT FAIL: 921600 FAIL, 2000000 FAIL, 4000000 FAIL; use 0");
    expect_line(&b, "RESULT FAIL: 921600 FAIL, 2000000 FAIL, 4000000 FAIL; use 0");
}

static void test_t2_leader_times_out_without_counts_and_goes_on(void)
{
    rig_pair(1u, 0);
    /* The first speed runs, then the follower is cut off just as it would report. */
    uint32_t t = 1000u;
    for (; !(a.w.here.good > 0 && !a.w.counting) && t < 20000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&b);
        panel_wire_step(&b.w, t);
        pump(&a);
    }
    b.drop_out_from = b.total_out;
    for (; panel_wire_result(&a.w, 0) == 0 && t < 40000u; t++) {
        panel_wire_step(&a.w, t);
        pump(&b);
        panel_wire_step(&b.w, t);
        pump(&a);
    }
    TEST_ASSERT_EQUAL_UINT(2u, panel_wire_result(&a.w, 0));
    expect_line(&a, "no counts from the other board");
}

static void test_t2_a_gap_between_frames_slows_the_sending(void)
{
    rig_pair(1u, 10u);
    run_pair(60000u);
    TEST_ASSERT_EQUAL_UINT(1u, panel_wire_result(&a.w, 0));
    /* Under 1 s at one frame per 10 ms, not one per step. */
    TEST_ASSERT_TRUE(a.total_out < 3 * 110 * 260 + 2000);
}

void run_panel_wire_tests(void)
{
    RUN_TEST(test_t1_clean_wire_passes_every_speed);
    RUN_TEST(test_t1_one_flipped_bit_fails_that_speed_only);
    RUN_TEST(test_t1_no_wire_at_all_fails);
    RUN_TEST(test_t1_a_frame_lost_at_the_very_end_fails);
    RUN_TEST(test_t1_uart_error_event_fails_and_names_the_cause);
    RUN_TEST(test_uart_errors_before_a_speed_is_measured_do_not_count);
    RUN_TEST(test_a_baud_the_divider_cannot_give_fails);
    RUN_TEST(test_t2_clean_wires_pass_and_recommend_one_step_below);
    RUN_TEST(test_t2_follower_never_drives_until_it_has_heard);
    RUN_TEST(test_t2_follower_connects_once_on_the_first_valid_frame);
    RUN_TEST(test_t2_noise_alone_does_not_connect_the_follower);
    RUN_TEST(test_t2_the_follower_takes_the_leaders_seconds);
    RUN_TEST(test_t2_damage_in_one_direction_fails_on_both_boards);
    RUN_TEST(test_t2_frames_lost_whole_fail_though_nothing_is_bad);
    RUN_TEST(test_t2_fastest_2m_says_use_the_floor);
    RUN_TEST(test_t2_only_the_floor_passes_says_use_the_floor);
    RUN_TEST(test_t2_nothing_passes_names_no_speed);
    RUN_TEST(test_t2_leader_times_out_without_counts_and_goes_on);
    RUN_TEST(test_t2_a_gap_between_frames_slows_the_sending);
}
