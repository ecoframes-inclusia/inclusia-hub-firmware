/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_wire - see include/panel_wire.h. Pure C.
 *
 * One speed on two boards, all times from the moment the leader hears the follower's ACK (t0):
 *
 *   leader    GO every 100 ms -> ACK -> quiet -> t0 + 400 new baud -> + 200 count -> + 300 send for `seconds`
 *   follower  first GO (at most a few 100 ms before t0) -> + 500 new baud -> + 200 count -> + 300 send for `seconds`
 *
 * Both are quiet until both are counting, whichever switched first. After `seconds` each stops, keeps counting for
 * DRAIN_MS, goes back to 921600 and sends its counts every 100 ms until the other has them.
 */
#include "panel_wire.h"

#include <stdio.h>
#include <string.h>

#define CTRL_EVERY_MS     100u
#define LEADER_SWITCH_MS  400u
#define FOLLOW_SWITCH_MS  500u
#define ARM_AFTER_MS      200u  /* after the new baud: the other side has switched too, and the line is quiet */
#define SEND_AFTER_MS     300u  /* after counting starts */
#define DRAIN_MS          1000u /* the other side's clock may run a little later */
#define REPORT_TIMEOUT_MS 5000u
#define END_SEND_MS       1000u
#define PROGRESS_MS       10000u
#define WAITING_MS        5000u
#define RESULT_AGAIN_MS   60000u
#define DATA_LEN          LINK_MAX_PAYLOAD
#define DATA_HDR          5u /* speed index, counter */
#define BAUD_TOLERANCE    100u /* 1 in 100 */

enum { CTRL_GO = 1, CTRL_ACK = 2, CTRL_REPORT = 3 };
#define CTRL_GO_LEN     4u  /* kind, speed, seconds u16 */
#define CTRL_ACK_LEN    2u  /* kind, speed */
#define CTRL_REPORT_LEN 19u /* kind, speed, has yours, sent, good, bad, uart */

enum { ST_LISTEN, ST_GO, ST_SWITCH, ST_ARM, ST_BEFORE_SEND, ST_SEND, ST_DRAIN, ST_REPORT, ST_END, ST_DONE };

static const uint32_t SPEEDS[PANEL_WIRE_SPEEDS] = {921600u, 2000000u, 4000000u};

uint32_t panel_wire_speed(unsigned i)
{
    return i < PANEL_WIRE_SPEEDS ? SPEEDS[i] : 0;
}

static bool reached(uint32_t now, uint32_t t)
{
    return (int32_t)(now - t) >= 0;
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Every fourth frame is 0x55, the most edges 8N1 can have; the others look random, with zero bytes for COBS. */
static void fill_pattern(uint32_t counter, uint8_t *p, size_t n)
{
    if ((counter & 3u) == 0) {
        memset(p, 0x55, n);
        return;
    }
    uint32_t x = counter * 2654435761u + 1u;
    for (size_t i = 0; i < n; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p[i] = (uint8_t)x;
    }
}

static const char *test_name(const panel_wire_t *w)
{
    return w->cfg.mode == PANEL_WIRE_LOOP ? "T1" : "T2";
}

static void say(panel_wire_t *w)
{
    w->io.print(w->io.arg, w->line);
}

static uint32_t rx_errors(const link_rx_t *rx)
{
    const link_rx_stats_t *s = &rx->stats;
    return s->err_cobs + s->err_crc + s->err_overflow + s->err_short + s->err_length + s->err_version;
}

static uint32_t bad_now(const panel_wire_t *w)
{
    return rx_errors(&w->rx) + w->bad_pattern + w->bad_order;
}

static uint32_t uart_now(const panel_wire_t *w)
{
    uint32_t n = 0;
    for (unsigned k = 0; k < PANEL_WIRE_UART_KINDS; k++) {
        n += w->uart_kind[k];
    }
    return n;
}

static void send_frame(panel_wire_t *w, uint8_t type, const uint8_t *payload, size_t len)
{
    const size_t n = link_encode(w->frame, sizeof w->frame, type, w->seq++, 0, payload, len);
    if (n > 0) {
        w->io.write(w->io.arg, w->frame, n);
    }
}

static void send_go(panel_wire_t *w)
{
    const uint8_t p[CTRL_GO_LEN] = {CTRL_GO, (uint8_t)w->speed, (uint8_t)w->cfg.seconds, (uint8_t)(w->cfg.seconds >> 8)};
    send_frame(w, PANEL_WIRE_MSG_CTRL, p, sizeof p);
    w->t_ctrl = w->now_ms;
}

static void send_report(panel_wire_t *w)
{
    uint8_t p[CTRL_REPORT_LEN] = {CTRL_REPORT, (uint8_t)w->speed, w->have_other ? 1u : 0u};
    put_u32(&p[3], w->here.sent);
    put_u32(&p[7], w->here.good);
    put_u32(&p[11], w->here.bad);
    put_u32(&p[15], w->here.uart);
    send_frame(w, PANEL_WIRE_MSG_CTRL, p, sizeof p);
    w->t_ctrl = w->now_ms;
}

static void begin_speed(panel_wire_t *w, uint32_t speed, uint32_t switch_after_ms)
{
    w->speed = speed;
    w->state = ST_SWITCH;
    w->t_next = w->now_ms + switch_after_ms;
    memset(&w->here, 0, sizeof w->here);
    memset(&w->other, 0, sizeof w->other);
    w->have_other = false;
    w->other_has_mine = false;
    w->verdict_done = false;
}

static bool baud_ok(const panel_wire_t *w)
{
    const uint32_t want = SPEEDS[w->speed];
    const uint32_t diff = w->real_baud > want ? w->real_baud - want : want - w->real_baud;
    return diff <= want / BAUD_TOLERANCE;
}

static void verdict(panel_wire_t *w, bool no_report)
{
    const uint32_t baud = SPEEDS[w->speed];
    const panel_wire_counts_t *h = &w->here;
    if (w->verdict_done) {
        return;
    }
    w->verdict_done = true;
    bool ok;
    if (w->cfg.mode == PANEL_WIRE_LOOP) {
        ok = h->sent > 0 && h->good == h->sent && h->bad == 0 && h->uart == 0 && baud_ok(w);
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu %s: sent %lu good %lu lost %lu bad %lu uart %lu, %lu s, baud read back %lu",
                 test_name(w), (unsigned long)baud, ok ? "PASS" : "FAIL", (unsigned long)h->sent,
                 (unsigned long)h->good, (unsigned long)(h->sent > h->good ? h->sent - h->good : 0),
                 (unsigned long)h->bad, (unsigned long)h->uart, (unsigned long)w->cfg.seconds,
                 (unsigned long)w->real_baud);
    } else if (no_report) {
        ok = false;
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu FAIL: no counts from the other board; here sent %lu good %lu bad %lu uart %lu",
                 test_name(w), (unsigned long)baud, (unsigned long)h->sent, (unsigned long)h->good,
                 (unsigned long)h->bad, (unsigned long)h->uart);
    } else {
        const panel_wire_counts_t *o = &w->other;
        const uint32_t lost_here = o->sent > h->good ? o->sent - h->good : 0;
        const uint32_t lost_there = h->sent > o->good ? h->sent - o->good : 0;
        ok = h->sent > 0 && o->sent > 0 && h->good == o->sent && o->good == h->sent && h->bad == 0 && o->bad == 0 &&
             h->uart == 0 && o->uart == 0 && baud_ok(w);
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu %s: here got %lu of %lu lost %lu bad %lu uart %lu; other got %lu of %lu lost %lu "
                 "bad %lu uart %lu; %lu s, baud read back %lu",
                 test_name(w), (unsigned long)baud, ok ? "PASS" : "FAIL", (unsigned long)h->good,
                 (unsigned long)o->sent, (unsigned long)lost_here, (unsigned long)h->bad, (unsigned long)h->uart,
                 (unsigned long)o->good, (unsigned long)h->sent, (unsigned long)lost_there, (unsigned long)o->bad,
                 (unsigned long)o->uart, (unsigned long)w->cfg.seconds, (unsigned long)w->real_baud);
    }
    say(w);
    if (uart_now(w) > 0) {
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu here: fifo overflow %lu, ring full %lu (the CPU was late); frame %lu, parity %lu, "
                 "break %lu (the wire)",
                 test_name(w), (unsigned long)baud, (unsigned long)w->uart_kind[PANEL_WIRE_UART_FIFO_OVF],
                 (unsigned long)w->uart_kind[PANEL_WIRE_UART_RING_FULL],
                 (unsigned long)w->uart_kind[PANEL_WIRE_UART_FRAME],
                 (unsigned long)w->uart_kind[PANEL_WIRE_UART_PARITY],
                 (unsigned long)w->uart_kind[PANEL_WIRE_UART_BREAK]);
        say(w);
    }
    if (h->bad > 0) {
        const link_rx_stats_t *s = &w->measured;
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu here bad: crc %lu cobs %lu short %lu length %lu overflow %lu version %lu pattern "
                 "%lu order %lu",
                 test_name(w), (unsigned long)baud, (unsigned long)s->err_crc, (unsigned long)s->err_cobs,
                 (unsigned long)s->err_short, (unsigned long)s->err_length, (unsigned long)s->err_overflow,
                 (unsigned long)s->err_version, (unsigned long)w->bad_pattern, (unsigned long)w->bad_order);
        say(w);
    }
    w->result[w->speed] = ok ? 1u : 2u;
}

static const char *result_word(unsigned r)
{
    return r == 1u ? "PASS" : r == 2u ? "FAIL" : "not run";
}

/* The plan's rules. T1: zero bad frames at 921600 and 2 M. T2: one step below the fastest speed that passes. */
static void result_line(panel_wire_t *w)
{
    if (w->cfg.mode == PANEL_WIRE_LOOP) {
        const bool ok = w->result[0] == 1u && w->result[1] == 1u;
        snprintf(w->line, sizeof w->line, "PANELWIRE T1 RESULT %s: 921600 %s, 2000000 %s, 4000000 %s",
                 ok ? "PASS" : "FAIL", result_word(w->result[0]), result_word(w->result[1]),
                 result_word(w->result[2]));
    } else {
        int fastest = -1;
        for (int i = (int)PANEL_WIRE_SPEEDS - 1; i >= 0 && fastest < 0; i--) {
            if (w->result[i] == 1u) {
                fastest = i;
            }
        }
        const uint32_t use = fastest < 0 ? 0 : SPEEDS[fastest > 0 ? fastest - 1 : 0];
        snprintf(w->line, sizeof w->line, "PANELWIRE T2 RESULT %s: 921600 %s, 2000000 %s, 4000000 %s; use %lu",
                 fastest >= 0 ? "PASS" : "FAIL", result_word(w->result[0]), result_word(w->result[1]),
                 result_word(w->result[2]), (unsigned long)use);
    }
    say(w);
}

static void finish(panel_wire_t *w)
{
    w->state = ST_DONE;
    w->done = true;
    w->t_next = w->now_ms + RESULT_AGAIN_MS;
    result_line(w);
}

static void take_counts(panel_wire_t *w)
{
    w->here.good = w->good;
    w->here.bad = bad_now(w);
    w->here.uart = uart_now(w);
}

static void on_data(panel_wire_t *w, const uint8_t *p, size_t len)
{
    if (!w->counting) {
        return;
    }
    uint8_t want[DATA_LEN];
    if (len != DATA_LEN) {
        w->bad_pattern++;
        return;
    }
    const uint32_t counter = get_u32(&p[1]);
    fill_pattern(counter, want, len - DATA_HDR);
    if (p[0] != (uint8_t)w->speed || memcmp(&p[DATA_HDR], want, len - DATA_HDR) != 0) {
        w->bad_pattern++;
        return;
    }
    if (counter < w->next_counter) {
        w->bad_order++;
        return;
    }
    w->lost_gaps += counter - w->next_counter;
    w->next_counter = counter + 1u;
    w->good++;
}

static void on_ctrl(panel_wire_t *w, const uint8_t *p, size_t len)
{
    if (len < 2u) {
        return;
    }
    const uint32_t speed = p[1];
    if (p[0] == CTRL_GO && len >= CTRL_GO_LEN && w->cfg.mode == PANEL_WIRE_FOLLOWER) {
        if (speed > PANEL_WIRE_SPEEDS) {
            return;
        }
        if (w->state == ST_REPORT || w->state == ST_LISTEN) {
            if (w->state == ST_REPORT && speed != w->speed) {
                verdict(w, !w->have_other);
            }
            if (speed == PANEL_WIRE_SPEEDS) {
                finish(w);
                return;
            }
            w->cfg.seconds = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
            begin_speed(w, speed, FOLLOW_SWITCH_MS);
        }
        if (w->state == ST_SWITCH && speed == w->speed) {
            const uint8_t ack[CTRL_ACK_LEN] = {CTRL_ACK, (uint8_t)speed};
            send_frame(w, PANEL_WIRE_MSG_CTRL, ack, sizeof ack);
        }
    } else if (p[0] == CTRL_ACK && w->cfg.mode == PANEL_WIRE_LEADER) {
        if (w->state == ST_GO && speed == w->speed) {
            begin_speed(w, speed, LEADER_SWITCH_MS);
        }
    } else if (p[0] == CTRL_REPORT && len >= CTRL_REPORT_LEN && w->state == ST_REPORT && speed == w->speed) {
        w->other.sent = get_u32(&p[3]);
        w->other.good = get_u32(&p[7]);
        w->other.bad = get_u32(&p[11]);
        w->other.uart = get_u32(&p[15]);
        w->have_other = true;
        w->other_has_mine = p[2] != 0;
        verdict(w, false);
    }
}

static void on_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    panel_wire_t *w = ctx;
    if (!w->tx_on && w->cfg.mode == PANEL_WIRE_FOLLOWER) {
        w->io.connect_tx(w->io.arg);
        w->tx_on = true;
        snprintf(w->line, sizeof w->line, "PANELWIRE heard the other board: TX pin connected");
        say(w);
    }
    if (hdr->type == PANEL_WIRE_MSG_DATA) {
        on_data(w, payload, len);
    } else if (hdr->type == PANEL_WIRE_MSG_CTRL) {
        on_ctrl(w, payload, len);
    }
}

void panel_wire_init(panel_wire_t *w, const panel_wire_cfg_t *cfg, const panel_wire_io_t *io, uint32_t now_ms)
{
    memset(w, 0, sizeof *w);
    w->cfg = *cfg;
    w->io = *io;
    w->now_ms = now_ms;
    w->t_ctrl = now_ms - CTRL_EVERY_MS;
    w->t_waiting = now_ms;
    link_rx_init(&w->rx);
    w->tx_on = cfg->tx_connected;
    if (cfg->mode == PANEL_WIRE_LOOP) {
        begin_speed(w, 0, 0);
        return;
    }
    w->state = cfg->mode == PANEL_WIRE_LEADER ? ST_GO : ST_LISTEN;
    w->io.set_baud(w->io.arg, PANEL_WIRE_BASE);
}

void panel_wire_rx(panel_wire_t *w, const uint8_t *data, size_t len)
{
    link_rx_feed(&w->rx, data, len, on_frame, w);
}

void panel_wire_uart_error(panel_wire_t *w, panel_wire_uart_err_t kind)
{
    if (w->counting && kind < PANEL_WIRE_UART_KINDS) {
        w->uart_kind[kind]++;
    }
}

static void next_speed(panel_wire_t *w)
{
    const uint32_t next = w->speed + 1u;
    if (w->cfg.mode == PANEL_WIRE_LOOP) {
        if (next >= PANEL_WIRE_SPEEDS) {
            finish(w);
        } else {
            begin_speed(w, next, 0);
        }
        return;
    }
    /* The leader. */
    w->speed = next;
    if (next >= PANEL_WIRE_SPEEDS) {
        w->state = ST_END;
        w->t_next = w->now_ms + END_SEND_MS;
    } else {
        w->state = ST_GO;
    }
    w->t_ctrl = w->now_ms - CTRL_EVERY_MS;
    w->t_waiting = w->now_ms;
}

static void waiting_line(panel_wire_t *w, const char *what)
{
    if (reached(w->now_ms, w->t_waiting + WAITING_MS)) {
        w->t_waiting = w->now_ms;
        snprintf(w->line, sizeof w->line, "PANELWIRE %s %s", test_name(w), what);
        say(w);
    }
}

static bool step_send(panel_wire_t *w)
{
    if (reached(w->now_ms, w->t_next)) {
        w->state = ST_DRAIN;
        w->t_next = w->now_ms + DRAIN_MS;
        return false;
    }
    if (reached(w->now_ms, w->t_progress)) {
        w->t_progress = w->now_ms + PROGRESS_MS;
        snprintf(w->line, sizeof w->line,
                 "PANELWIRE %s %lu running %lu of %lu s: sent %lu got %lu missing %lu bad %lu uart %lu", test_name(w),
                 (unsigned long)SPEEDS[w->speed], (unsigned long)((w->now_ms - w->t_data) / 1000u),
                 (unsigned long)w->cfg.seconds, (unsigned long)w->here.sent, (unsigned long)w->good,
                 (unsigned long)w->lost_gaps, (unsigned long)bad_now(w), (unsigned long)uart_now(w));
        say(w);
    }
    if (w->cfg.gap_ms > 0 && !reached(w->now_ms, w->t_frame + w->cfg.gap_ms)) {
        return false;
    }
    uint8_t p[DATA_LEN];
    const uint32_t counter = w->here.sent;
    p[0] = (uint8_t)w->speed;
    put_u32(&p[1], counter);
    fill_pattern(counter, &p[DATA_HDR], DATA_LEN - DATA_HDR);
    send_frame(w, PANEL_WIRE_MSG_DATA, p, DATA_LEN);
    w->here.sent = counter + 1u;
    w->t_frame = w->now_ms;
    return true;
}

bool panel_wire_step(panel_wire_t *w, uint32_t now_ms)
{
    w->now_ms = now_ms;
    switch (w->state) {
    case ST_LISTEN:
        waiting_line(w, "listening at 921600, TX pin an input: nothing heard from the other board yet");
        break;
    case ST_GO:
        if (reached(now_ms, w->t_ctrl + CTRL_EVERY_MS)) {
            send_go(w);
        }
        waiting_line(w, "calling the other board at 921600: no answer yet");
        break;
    case ST_SWITCH:
        if (reached(now_ms, w->t_next)) {
            w->io.set_baud(w->io.arg, SPEEDS[w->speed]);
            w->real_baud = w->io.get_baud(w->io.arg);
            w->state = ST_ARM;
            w->t_next = now_ms + ARM_AFTER_MS;
        }
        break;
    case ST_ARM:
        if (reached(now_ms, w->t_next)) {
            w->io.flush_rx(w->io.arg);
            link_rx_init(&w->rx);
            memset(w->uart_kind, 0, sizeof w->uart_kind);
            w->bad_pattern = 0;
            w->bad_order = 0;
            w->lost_gaps = 0;
            w->next_counter = 0;
            w->good = 0;
            w->counting = true;
            w->state = ST_BEFORE_SEND;
            w->t_next = now_ms + SEND_AFTER_MS;
        }
        break;
    case ST_BEFORE_SEND:
        if (reached(now_ms, w->t_next)) {
            w->state = ST_SEND;
            w->t_data = now_ms;
            w->t_next = now_ms + w->cfg.seconds * 1000u;
            w->t_progress = now_ms + PROGRESS_MS;
            w->t_frame = now_ms - w->cfg.gap_ms;
        }
        break;
    case ST_SEND:
        return step_send(w);
    case ST_DRAIN:
        if (reached(now_ms, w->t_next)) {
            w->counting = false;
            w->measured = w->rx.stats;
            take_counts(w);
            if (w->cfg.mode == PANEL_WIRE_LOOP) {
                verdict(w, false);
                next_speed(w);
                break;
            }
            w->io.set_baud(w->io.arg, PANEL_WIRE_BASE);
            w->io.flush_rx(w->io.arg);
            link_rx_init(&w->rx);
            w->state = ST_REPORT;
            w->t_next = now_ms + REPORT_TIMEOUT_MS;
            w->t_ctrl = now_ms - CTRL_EVERY_MS;
        }
        break;
    case ST_REPORT:
        if (reached(now_ms, w->t_ctrl + CTRL_EVERY_MS)) {
            send_report(w);
        }
        if (w->cfg.mode == PANEL_WIRE_LEADER) {
            if (w->have_other && w->other_has_mine) {
                next_speed(w);
            } else if (reached(now_ms, w->t_next)) {
                verdict(w, !w->have_other);
                next_speed(w);
            }
        }
        break;
    case ST_END:
        if (reached(now_ms, w->t_ctrl + CTRL_EVERY_MS)) {
            send_go(w);
        }
        if (reached(now_ms, w->t_next)) {
            finish(w);
        }
        break;
    case ST_DONE:
        if (reached(now_ms, w->t_next)) {
            w->t_next = now_ms + RESULT_AGAIN_MS;
            result_line(w);
        }
        break;
    default:
        break;
    }
    return false;
}

bool panel_wire_done(const panel_wire_t *w)
{
    return w->done;
}

unsigned panel_wire_result(const panel_wire_t *w, unsigned i)
{
    return i < PANEL_WIRE_SPEEDS ? w->result[i] : 0;
}
