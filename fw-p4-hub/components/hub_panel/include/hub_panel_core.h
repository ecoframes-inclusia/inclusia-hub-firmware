/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_panel_core - the rules of the hub's side of the panel link (docs/link-protocol.md "The panel link", ADR-0041):
 * nothing drives GPIO6 until the panel has spoken; back to an input after 2 s of silence; one frame at a time with the
 * meters between; a request replaces the answer going out; a ceiling for noise and floods.
 *
 * Pure C with no ESP-IDF, host-tested in test/test_hub_panel_core.c; hub_panel.c gives it a UART, the control API and
 * the meters. Every call comes from one task, and nothing here waits for the panel.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_PANEL_REQUESTS_PER_S 10u /* more than this in a second are dropped: a bug on the panel, not an operator */

typedef struct {
    void (*connect_tx)(void *arg); /* TX pin to the UART */
    void (*release_tx)(void *arg); /* TX pin back to an input */
    void (*rx_off)(void *arg);     /* every RX interrupt off */
    void (*rx_on)(void *arg);      /* RX flushed and its interrupts back on */
    bool (*write)(void *arg, const uint8_t *data, size_t len); /* one whole frame; false = dropped, never waits long */
    size_t (*read)(void *arg, uint8_t *data, size_t cap);      /* what has arrived; never waits */
    /* Answers the request line (parsed in place) through hub_panel_core_answer_write(), then returns. */
    void (*answer)(void *arg, char *line);
    void (*levels)(void *arg, link_panel_levels_t *out);
    void (*hello_ack)(void *arg, link_hello_ack_t *out); /* versions and chip; the core sets role and slot count */
    uint32_t (*now_ms)(void *arg);
    void *arg;
} hub_panel_io_t;

typedef struct {
    uint32_t frames_sent;
    uint32_t frames_dropped;
    uint32_t requests;         /* taken */
    uint32_t requests_dropped; /* over HUB_PANEL_REQUESTS_PER_S, or not a valid request */
    uint32_t replaced;         /* answers cut short by a newer request */
    uint32_t answers;          /* complete, LAST piece sent */
    uint32_t levels;
    uint32_t tx_connects;
    uint32_t tx_releases;
    uint32_t rx_offs;
    uint32_t foreign_hellos;
    uint32_t build_ms_max;  /* request to the answer's first byte: nothing is sent meanwhile (plan step 9) */
    uint32_t answer_ms_max; /* request to the LAST piece */
    uint32_t levels_late_ms_max;
} hub_panel_stats_t;

typedef struct {
    hub_panel_io_t io;
    hub_panel_stats_t stats;
    bool tx_on;
    bool session; /* heard a frame of this protocol version: LEVELS and requests */
    bool rx_is_off;
    uint32_t t_heard;
    uint32_t t_rx_on;
    uint32_t t_window;
    uint32_t t_levels;
    uint32_t window_bytes;
    uint32_t window_bad_start;
    uint32_t window_requests;
    uint8_t seq;
    /* The request waiting for its turn. */
    bool has_waiting;
    link_panel_request_t waiting;
    /* The answer going out. */
    bool answering;
    bool aborted;
    bool first_byte;
    uint16_t answer_id;
    uint16_t piece;
    uint8_t piece_len;
    uint32_t t_request;
    uint8_t piece_buf[LINK_PANEL_ANSWER_MAX];
    char line[LINK_PANEL_REQUEST_MAX + 1u];
    link_rx_t rx;
    uint8_t frame[LINK_MAX_ENCODED];
} hub_panel_core_t;

void hub_panel_core_init(hub_panel_core_t *c, const hub_panel_io_t *io);

/** Reads what has arrived, applies the wire rules, sends what is due, answers the waiting request. */
void hub_panel_core_poll(hub_panel_core_t *c);

/**
 * How long the task may sleep before poll() has something of its own to do: the next LEVELS (in a session with TX on),
 * RX back on (after a flood), the silence release (TX on) or the flood window's restart (RX on, once a second).
 * 0 when a request waits; never more than cap_ms.
 * Arriving bytes are not in it: the UART's event wakes the task for them.
 */
uint32_t hub_panel_core_wait_ms(const hub_panel_core_t *c, uint32_t now, uint32_t cap_ms);

/**
 * The next bytes of the answer, from io.answer. Sends full pieces, and before each one reads what has arrived and sends
 * the meters when they are due.
 * @return false when nobody wants the rest: a newer request, silence or a dropped frame
 */
bool hub_panel_core_answer_write(hub_panel_core_t *c, const char *data, size_t len);

/* ------------------------------------------------------------------------------------------------- the meters */

typedef struct {
    bool on; /* false: a stream that is off, code LINK_PANEL_LEVEL_NONE */
    float rms_dbfs;
    float peak_dbfs;
    bool clipping;
    bool silent;
} hub_panel_meter_t;

/** A PANEL_LEVELS from the status's meters: counts above LINK_PANEL_MAX_* are cut. NaN and -inf read as code 0. */
void hub_panel_levels_fill(link_panel_levels_t *out, const hub_panel_meter_t *streams, unsigned stream_count,
                           const hub_panel_meter_t *inputs, unsigned input_count, uint32_t change, uint32_t pending_id);

#ifdef __cplusplus
}
#endif
