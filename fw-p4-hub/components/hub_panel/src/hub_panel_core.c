/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_panel_core - see include/hub_panel_core.h. Pure C.
 */
#include "hub_panel_core.h"

#include <string.h>

#define READ_CHUNK     128u
#define WINDOW_MS      1000u

static bool reached(uint32_t now, uint32_t t)
{
    return (int32_t)(now - t) >= 0;
}

static uint32_t now_of(const hub_panel_core_t *c)
{
    return c->io.now_ms(c->io.arg);
}

static uint32_t bad_total(const hub_panel_core_t *c)
{
    const link_rx_stats_t *s = &c->rx.stats;
    return s->err_cobs + s->err_crc + s->err_short + s->err_length + s->err_overflow;
}

static bool send_frame(hub_panel_core_t *c, uint8_t type, uint8_t flags, const uint8_t *payload, size_t len)
{
    if (!c->tx_on) {
        c->stats.frames_dropped++;
        return false;
    }
    const size_t n = link_encode(c->frame, sizeof c->frame, type, c->seq, flags, payload, len);
    if (n == 0 || !c->io.write(c->io.arg, c->frame, n)) {
        c->stats.frames_dropped++;
        return false;
    }
    c->seq++;
    c->stats.frames_sent++;
    return true;
}

static void send_hello_ack(hub_panel_core_t *c)
{
    link_hello_ack_t m;
    memset(&m, 0, sizeof m);
    c->io.hello_ack(c->io.arg, &m);
    m.proto_ver = LINK_PROTO_VERSION;
    m.board_role = LINK_ROLE_HUB;
    m.slot_count = 0;
    memset(m.bd_addr, 0, sizeof m.bd_addr);
    uint8_t payload[LINK_HELLO_ACK_SIZE];
    const int n = link_pack_hello_ack(&m, payload, sizeof payload);
    if (n > 0) {
        send_frame(c, LINK_MSG_HELLO_ACK, LINK_FLAG_RESPONSE, payload, (size_t)n);
    }
}

static void take_request(hub_panel_core_t *c, const uint8_t *payload, size_t len)
{
    if (c->window_requests >= HUB_PANEL_REQUESTS_PER_S || !link_unpack_panel_request(payload, len, &c->waiting)) {
        c->stats.requests_dropped++;
        return;
    }
    c->window_requests++;
    c->has_waiting = true;
    c->stats.requests++;
    if (c->answering && !c->aborted) {
        c->aborted = true;
        c->stats.replaced++;
    }
}

static void on_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    hub_panel_core_t *c = ctx;
    c->t_heard = now_of(c);
    if (!c->tx_on) {
        c->io.connect_tx(c->io.arg);
        c->tx_on = true;
        c->stats.tx_connects++;
    }
    if (!link_header_version_ok(hdr)) {
        /* Only a HELLO or HELLO_ACK comes through with a foreign version: the panel can show the mismatch. */
        if (hdr->type == LINK_MSG_HELLO) {
            c->stats.foreign_hellos++;
            send_hello_ack(c);
        }
        return;
    }
    if (!c->session) {
        c->session = true;
        c->t_levels = c->t_heard;
    }
    switch (hdr->type) {
    case LINK_MSG_HELLO:
        send_hello_ack(c);
        break;
    case LINK_MSG_PING:
        send_frame(c, LINK_MSG_PONG, LINK_FLAG_RESPONSE, payload, len);
        break;
    case LINK_MSG_PANEL_REQUEST:
        take_request(c, payload, len);
        break;
    default:
        break; /* no other type on this link; nothing uses ACK_REQUESTED */
    }
}

static void read_arrived(hub_panel_core_t *c)
{
    uint8_t chunk[READ_CHUNK];
    while (!c->rx_is_off) {
        const size_t n = c->io.read(c->io.arg, chunk, sizeof chunk);
        if (n == 0) {
            return;
        }
        c->window_bytes += (uint32_t)n;
        link_rx_feed(&c->rx, chunk, n, on_frame, c);
        /* Inside the loop: a flood must not keep this loop going. */
        if (c->window_bytes > LINK_PANEL_RX_BYTES_MAX || bad_total(c) - c->window_bad_start > LINK_PANEL_BAD_FRAMES_MAX) {
            c->io.rx_off(c->io.arg);
            c->rx_is_off = true;
            c->t_rx_on = now_of(c) + LINK_PANEL_RX_OFF_MS;
            c->stats.rx_offs++;
        }
    }
}

static void new_window(hub_panel_core_t *c, uint32_t now)
{
    c->t_window = now;
    c->window_bytes = 0;
    c->window_bad_start = bad_total(c);
    c->window_requests = 0;
}

static void send_levels(hub_panel_core_t *c, uint32_t now)
{
    link_panel_levels_t m;
    uint8_t payload[LINK_PANEL_LEVELS_SIZE(LINK_PANEL_MAX_STREAMS, LINK_PANEL_MAX_INPUTS)];
    const uint32_t late = now - c->t_levels;
    if (late > c->stats.levels_late_ms_max) {
        c->stats.levels_late_ms_max = late;
    }
    /* Late by more than a period (a JSON build): the next one comes a full period from now. */
    c->t_levels = late >= LINK_PANEL_LEVELS_MS ? now + LINK_PANEL_LEVELS_MS : c->t_levels + LINK_PANEL_LEVELS_MS;
    memset(&m, 0, sizeof m);
    c->io.levels(c->io.arg, &m);
    const int n = link_pack_panel_levels(&m, payload, sizeof payload);
    if (n > 0 && send_frame(c, LINK_MSG_PANEL_LEVELS, 0, payload, (size_t)n)) {
        c->stats.levels++;
    }
}

/* The wire rules; the same before every frame of an answer and between answers. */
static void wire_rules(hub_panel_core_t *c)
{
    read_arrived(c);
    const uint32_t now = now_of(c);
    if (c->rx_is_off && reached(now, c->t_rx_on)) {
        c->rx.enc_len = 0;
        c->rx.discarding = false;
        c->rx_is_off = false;
        new_window(c, now);
        c->io.rx_on(c->io.arg);
    }
    if (reached(now, c->t_window + WINDOW_MS)) {
        new_window(c, now);
    }
    if (c->tx_on && reached(now, c->t_heard + LINK_PANEL_SILENCE_MS)) {
        c->io.release_tx(c->io.arg);
        c->tx_on = false;
        c->session = false;
        c->has_waiting = false;
        c->stats.tx_releases++;
        if (c->answering) {
            c->aborted = true;
        }
        return;
    }
    if (c->session && c->tx_on && reached(now, c->t_levels)) {
        send_levels(c, now);
    }
}

static void send_piece(hub_panel_core_t *c, uint8_t flags)
{
    uint8_t payload[LINK_MAX_PAYLOAD];
    const link_panel_answer_t a = {c->answer_id, c->piece, flags, c->piece_len, c->piece_buf};
    const int n = link_pack_panel_answer(&a, payload, sizeof payload);
    if (n < 0 || !send_frame(c, LINK_MSG_PANEL_ANSWER, LINK_FLAG_RESPONSE, payload, (size_t)n)) {
        c->aborted = true; /* the panel would drop the rest at the gap: a read asks again, an action says so */
        return;
    }
    c->piece++;
    c->piece_len = 0;
}

bool hub_panel_core_answer_write(hub_panel_core_t *c, const char *data, size_t len)
{
    if (!c->first_byte && len > 0) {
        c->first_byte = true;
        const uint32_t build = now_of(c) - c->t_request;
        if (build > c->stats.build_ms_max) {
            c->stats.build_ms_max = build;
        }
    }
    while (len > 0 && !c->aborted) {
        /* A full piece goes only when more follows: the last piece carries LAST, and is empty only in an empty answer. */
        if (c->piece_len == LINK_PANEL_ANSWER_MAX) {
            wire_rules(c);
            if (c->aborted) {
                break;
            }
            send_piece(c, 0);
            continue;
        }
        size_t take = LINK_PANEL_ANSWER_MAX - c->piece_len;
        if (take > len) {
            take = len;
        }
        memcpy(&c->piece_buf[c->piece_len], data, take);
        c->piece_len = (uint8_t)(c->piece_len + take);
        data += take;
        len -= take;
    }
    return !c->aborted;
}

static void answer_waiting(hub_panel_core_t *c)
{
    memcpy(c->line, c->waiting.line, (size_t)c->waiting.len + 1u);
    c->answer_id = c->waiting.id;
    c->has_waiting = false;
    c->answering = true;
    c->aborted = false;
    c->first_byte = false;
    c->piece = 0;
    c->piece_len = 0;
    c->t_request = now_of(c);
    c->io.answer(c->io.arg, c->line);
    if (!c->aborted) {
        wire_rules(c);
    }
    if (!c->aborted) {
        send_piece(c, LINK_PANEL_ANSWER_LAST);
    }
    if (!c->aborted) {
        c->stats.answers++;
        const uint32_t took = now_of(c) - c->t_request;
        if (took > c->stats.answer_ms_max) {
            c->stats.answer_ms_max = took;
        }
    }
    c->answering = false;
}

void hub_panel_core_init(hub_panel_core_t *c, const hub_panel_io_t *io)
{
    memset(c, 0, sizeof *c);
    c->io = *io;
    link_rx_init(&c->rx);
    new_window(c, now_of(c));
}

void hub_panel_core_poll(hub_panel_core_t *c)
{
    wire_rules(c);
    /* A newer request that came during this answer is answered straight after it. */
    while (c->has_waiting && c->session && c->tx_on) {
        answer_waiting(c);
        wire_rules(c);
    }
}

static uint32_t until(uint32_t now, uint32_t t)
{
    return reached(now, t) ? 0u : t - now;
}

uint32_t hub_panel_core_wait_ms(const hub_panel_core_t *c, uint32_t now, uint32_t cap_ms)
{
    if (c->has_waiting && c->session && c->tx_on) {
        return 0u;
    }
    uint32_t w = cap_ms;
    /* The flood window starts again on time, as with the 10-ms poll, so bytes after a quiet spell never count against a
     * window that should have ended: one wake a second at most. */
    if (!c->rx_is_off && until(now, c->t_window + WINDOW_MS) < w) {
        w = until(now, c->t_window + WINDOW_MS);
    }
    if (c->rx_is_off && until(now, c->t_rx_on) < w) {
        w = until(now, c->t_rx_on);
    }
    if (c->tx_on) {
        if (until(now, c->t_heard + LINK_PANEL_SILENCE_MS) < w) {
            w = until(now, c->t_heard + LINK_PANEL_SILENCE_MS);
        }
        if (c->session && until(now, c->t_levels) < w) {
            w = until(now, c->t_levels);
        }
    }
    return w;
}

/* ------------------------------------------------------------------------------------------------- the meters */

static uint8_t level_code(bool on, float dbfs)
{
    if (!on) {
        return LINK_PANEL_LEVEL_NONE;
    }
    if (!(dbfs > -60.0f)) { /* also NaN and -inf */
        return 0;
    }
    if (dbfs > 0.0f) {
        return LINK_PANEL_LEVEL_MAX;
    }
    return link_panel_level_from_x10((int)(dbfs * 10.0f - 0.5f));
}

static void fill_side(link_panel_level_t *out, uint16_t *clip, uint16_t *silent, const hub_panel_meter_t *in, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        out[i].rms = level_code(in[i].on, in[i].rms_dbfs);
        out[i].peak = level_code(in[i].on, in[i].peak_dbfs);
        if (in[i].on && in[i].clipping) {
            *clip = (uint16_t)(*clip | (1u << i));
        }
        if (in[i].on && in[i].silent) {
            *silent = (uint16_t)(*silent | (1u << i));
        }
    }
}

void hub_panel_levels_fill(link_panel_levels_t *out, const hub_panel_meter_t *streams, unsigned stream_count,
                           const hub_panel_meter_t *inputs, unsigned input_count, uint32_t change, uint32_t pending_id)
{
    memset(out, 0, sizeof *out);
    out->change = change;
    out->pending_id = pending_id;
    out->stream_count = (uint8_t)(stream_count > LINK_PANEL_MAX_STREAMS ? LINK_PANEL_MAX_STREAMS : stream_count);
    out->input_count = (uint8_t)(input_count > LINK_PANEL_MAX_INPUTS ? LINK_PANEL_MAX_INPUTS : input_count);
    fill_side(out->stream, &out->stream_clip, &out->stream_silent, streams, out->stream_count);
    fill_side(out->input, &out->input_clip, &out->input_silent, inputs, out->input_count);
}
