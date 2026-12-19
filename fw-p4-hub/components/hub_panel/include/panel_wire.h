/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_wire - the bench test of the panel's wires (ADR-0041, plan tests T1 and T2): frames with a counter and a CRC
 * out of one pin and into another at 921600, 2 M and 4 M, and one clear PASS or FAIL line per speed.
 *
 * T1 (PANEL_WIRE_LOOP): one jumper on one board. T2: two boards, both directions at once; the panel's side leads
 * (PANEL_WIRE_LEADER) and the hub's side follows (PANEL_WIRE_FOLLOWER), which keeps its TX pin an input until it has
 * heard a valid frame, as the real link does. The two agree each speed at 921600, send for the same time, go back to
 * 921600 and exchange their counts, so a frame lost at the very end of a run counts too.
 *
 * Pure C with no ESP-IDF, host-tested in test/test_panel_wire.c; panel_wire_esp.c puts it on a UART. Frames are
 * link_proto's, the framing the real link uses, with types of their own that only this test ever sends.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PANEL_WIRE_SPEEDS   3u
#define PANEL_WIRE_BASE     921600u /* the speed both sides agree at (T2) */
#define PANEL_WIRE_MSG_DATA 0x7Au   /* outside every family in link-protocol.md; never on a show's link */
#define PANEL_WIRE_MSG_CTRL 0x7Bu
#define PANEL_WIRE_LINE_MAX 240u

typedef enum { PANEL_WIRE_LOOP = 0, PANEL_WIRE_LEADER, PANEL_WIRE_FOLLOWER } panel_wire_mode_t;

typedef enum {
    PANEL_WIRE_UART_FIFO_OVF = 0, /* the CPU was late: the UART's FIFO overflowed */
    PANEL_WIRE_UART_RING_FULL,    /* the CPU was late: the driver's ring was full */
    PANEL_WIRE_UART_FRAME,        /* the wire: no stop bit where one belongs */
    PANEL_WIRE_UART_PARITY,
    PANEL_WIRE_UART_BREAK,
    PANEL_WIRE_UART_KINDS
} panel_wire_uart_err_t;

/* What the test needs from its UART; every call comes from the task that calls panel_wire_step(). */
typedef struct {
    void (*set_baud)(void *arg, uint32_t baud);
    uint32_t (*get_baud)(void *arg); /* the baud the divider really gives */
    void (*connect_tx)(void *arg);   /* the first drive of the TX pin */
    void (*flush_rx)(void *arg);
    void (*write)(void *arg, const uint8_t *data, size_t len); /* may block for the length of the frame */
    void (*print)(void *arg, const char *line);                /* one line, no newline */
    void *arg;
} panel_wire_io_t;

typedef struct {
    panel_wire_mode_t mode;
    uint32_t seconds;  /* per speed, at most 65535; the follower takes the leader's */
    uint32_t gap_ms;   /* between data frames; 0 = back to back */
    bool tx_connected; /* the caller has already connected the TX pin (leader, loop) */
} panel_wire_cfg_t;

/* One side's counts for one speed. */
typedef struct {
    uint32_t sent;
    uint32_t good;
    uint32_t bad;  /* CRC, COBS, short, length, overflow, version, wrong pattern, wrong order */
    uint32_t uart; /* the UART's own error events */
} panel_wire_counts_t;

typedef struct {
    panel_wire_cfg_t cfg;
    panel_wire_io_t io;
    int state;
    uint32_t speed;      /* index into the speed list; PANEL_WIRE_SPEEDS = the end */
    uint32_t now_ms;
    uint32_t t_next;     /* the state's next deadline */
    uint32_t t_ctrl;     /* the last control frame */
    uint32_t t_frame;    /* the last data frame */
    uint32_t t_progress;
    uint32_t t_data;     /* when this speed's data started */
    uint32_t t_waiting;
    uint32_t real_baud;
    bool tx_on;
    bool counting;
    uint32_t next_counter;
    uint32_t good;
    uint8_t seq;
    panel_wire_counts_t here;
    panel_wire_counts_t other;
    bool have_other;
    bool other_has_mine;
    bool verdict_done;
    uint32_t bad_pattern;
    uint32_t bad_order;
    uint32_t lost_gaps; /* frames missing from the counter so far (shown while running) */
    uint32_t uart_kind[PANEL_WIRE_UART_KINDS];
    uint8_t result[PANEL_WIRE_SPEEDS]; /* 0 = not run, 1 = passed, 2 = failed */
    bool done;
    link_rx_t rx;
    link_rx_stats_t measured; /* the decoder's counts when this speed ended */
    uint8_t frame[LINK_MAX_ENCODED];
    char line[PANEL_WIRE_LINE_MAX];
} panel_wire_t;

/** The three speeds, slowest first. */
uint32_t panel_wire_speed(unsigned i);

void panel_wire_init(panel_wire_t *w, const panel_wire_cfg_t *cfg, const panel_wire_io_t *io, uint32_t now_ms);

/** Bytes from the UART. */
void panel_wire_rx(panel_wire_t *w, const uint8_t *data, size_t len);

/** An error event from the UART driver; counted only while a speed is being measured. */
void panel_wire_uart_error(panel_wire_t *w, panel_wire_uart_err_t kind);

/**
 * Run the test up to now_ms: changes state, sends at most one frame.
 * @return true when it wrote a data frame, so the caller goes round again at once; false when it can wait a tick
 */
bool panel_wire_step(panel_wire_t *w, uint32_t now_ms);

/** All speeds are over and the RESULT line is out. */
bool panel_wire_done(const panel_wire_t *w);

/** Result of speed i: 0 = not run, 1 = passed, 2 = failed. */
unsigned panel_wire_result(const panel_wire_t *w, unsigned i);

#ifdef __cplusplus
}
#endif
