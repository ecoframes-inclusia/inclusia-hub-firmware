/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "link_session.h"

#include <string.h>

static bool elapsed(uint32_t now, uint32_t since, uint32_t ms)
{
    return (uint32_t)(now - since) >= ms;
}

void link_session_init(link_session_t *s, link_session_role_t role, link_tx_fn_t tx, void *tx_ctx, uint32_t now_ms)
{
    memset(s, 0, sizeof(*s));
    s->role = role;
    s->tx = tx;
    s->tx_ctx = tx_ctx;
    s->last_rx_ms = now_ms;
    /* Make the master's first heartbeat go out on the first tick. */
    s->last_ping_ms = now_ms - LINK_HEARTBEAT_MS;
}

static bool transmit(link_session_t *s, const uint8_t *frame, size_t len)
{
    if (s->tx == NULL || !s->tx(s->tx_ctx, frame, len)) {
        s->tx_errors++;
        return false;
    }
    s->tx_frames++;
    return true;
}

static int send_frame(link_session_t *s, uint8_t type, uint8_t flags, const uint8_t *payload, size_t len)
{
    uint8_t frame[LINK_MAX_ENCODED];
    uint8_t seq = s->next_seq;
    size_t n = link_encode(frame, sizeof frame, type, seq, flags, payload, len);
    if (n == 0) {
        return -1;
    }
    s->next_seq++;
    return transmit(s, frame, n) ? seq : -1;
}

int link_session_send(link_session_t *s, uint8_t type, const uint8_t *payload, size_t len)
{
    return send_frame(s, type, 0, payload, len);
}

int link_session_send_reliable(link_session_t *s, uint8_t type, const uint8_t *payload, size_t len, uint32_t now_ms)
{
    if (s->pending) {
        return -1;
    }
    uint8_t seq = s->next_seq;
    size_t n = link_encode(s->pending_frame, sizeof s->pending_frame, type, seq, LINK_FLAG_ACK_REQUESTED, payload, len);
    if (n == 0) {
        return -1;
    }
    s->next_seq++;
    s->pending = true;
    s->pending_seq = seq;
    s->pending_type = type;
    s->pending_len = n;
    s->pending_retries_left = LINK_ACK_RETRIES;
    s->pending_sent_ms = now_ms;
    /* A failed first transmission is retried by tick() like a lost frame. */
    (void)transmit(s, s->pending_frame, n);
    return seq;
}

int link_session_send_ack(link_session_t *s, const link_header_t *req, uint8_t result)
{
    link_ack_t ack = {.acked_seq = req->seq, .acked_type = req->type, .result = result};
    uint8_t payload[LINK_ACK_SIZE];
    int len = link_pack_ack(&ack, payload, sizeof payload);
    if (len < 0) {
        return -1;
    }
    return send_frame(s, LINK_MSG_ACK, LINK_FLAG_RESPONSE, payload, (size_t)len);
}

uint32_t link_session_on_rx(link_session_t *s, const link_header_t *hdr, const uint8_t *payload, size_t len,
                            uint32_t now_ms)
{
    uint32_t act = 0;

    if (!link_header_version_ok(hdr)) {
        /* Only HELLO/HELLO_ACK reach us with a foreign version: report, but never bring the link up. */
        s->peer_proto_ver = hdr->proto_ver;
        return LINK_ACT_VERSION_MISMATCH | LINK_ACT_DELIVER;
    }

    s->last_rx_ms = now_ms;
    if (!s->up) {
        s->up = true;
        act |= LINK_ACT_LINK_UP;
    }

    switch (hdr->type) {
        case LINK_MSG_PING: {
            /* Echo the payload back unchanged. */
            (void)send_frame(s, LINK_MSG_PONG, LINK_FLAG_RESPONSE, payload, len);
            break;
        }
        case LINK_MSG_PONG:
            break;
        case LINK_MSG_ACK: {
            link_ack_t ack;
            if (s->pending && link_unpack_ack(payload, len, &ack) && ack.acked_seq == s->pending_seq &&
                ack.acked_type == s->pending_type) {
                s->pending = false;
                s->last_ack_type = ack.acked_type;
                s->last_ack_result = ack.result;
                act |= LINK_ACT_ACK_DONE;
            }
            /* ACKs for anything else (late duplicates) are ignored. */
            break;
        }
        case LINK_MSG_HELLO:
        case LINK_MSG_HELLO_ACK:
            s->peer_proto_ver = hdr->proto_ver;
            act |= LINK_ACT_DELIVER;
            break;
        default:
            act |= LINK_ACT_DELIVER;
            break;
    }
    return act;
}

uint32_t link_session_tick(link_session_t *s, uint32_t now_ms)
{
    uint32_t act = 0;

    if (s->up && elapsed(now_ms, s->last_rx_ms, LINK_DOWN_TIMEOUT_MS)) {
        s->up = false;
        s->link_downs++;
        act |= LINK_ACT_LINK_DOWN;
    }

    if (s->role == LINK_SESSION_MASTER && elapsed(now_ms, s->last_ping_ms, LINK_HEARTBEAT_MS)) {
        link_ping_t ping = {.t_ms = now_ms};
        uint8_t payload[LINK_PING_SIZE];
        (void)link_pack_ping(&ping, payload, sizeof payload);
        s->last_ping_ms = now_ms;
        if (send_frame(s, LINK_MSG_PING, 0, payload, sizeof payload) >= 0) {
            act |= LINK_ACT_PING_SENT;
        }
    }

    if (s->pending && elapsed(now_ms, s->pending_sent_ms, LINK_ACK_TIMEOUT_MS)) {
        if (s->pending_retries_left == 0) {
            s->pending = false;
            s->ack_failures++;
            act |= LINK_ACT_ACK_FAILED;
        } else {
            s->pending_retries_left--;
            s->pending_sent_ms = now_ms;
            s->retransmits++;
            (void)transmit(s, s->pending_frame, s->pending_len);
            act |= LINK_ACT_RETRANSMIT;
        }
    }
    return act;
}
