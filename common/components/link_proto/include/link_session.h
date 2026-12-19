/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * link_session — liveness and acknowledged requests on top of link_proto.
 *
 * Pure logic with injected time (milliseconds, uint32 wrap-safe) and an injected transmit
 * function, so it runs unchanged on the P4, the S31 and in host tests.
 *
 *  - The master (P4) sends PING every LINK_HEARTBEAT_MS; both roles answer PING with PONG.
 *  - The link is UP from the first valid frame and DOWN after LINK_DOWN_TIMEOUT_MS of silence.
 *  - One request with LINK_FLAG_ACK_REQUESTED may be pending at a time. It is retransmitted
 *    (same seq) every LINK_ACK_TIMEOUT_MS, at most LINK_ACK_RETRIES times, then reported failed.
 *  - Losing the link never changes any setting: each side keeps running with what it has.
 *
 * Typical use:
 *     link_rx_feed(&rx, bytes, n, on_frame, &sess);                // on_frame -> link_session_on_rx()
 *     uint32_t act = link_session_tick(&sess, now_ms);             // every 10..100 ms
 */
#pragma once

#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_HEARTBEAT_MS    1000u
#define LINK_DOWN_TIMEOUT_MS 3000u
#define LINK_ACK_TIMEOUT_MS  200u
#define LINK_ACK_RETRIES     3u

/* Action bits returned by link_session_on_rx() / link_session_tick(). */
#define LINK_ACT_LINK_UP          (1u << 0)
#define LINK_ACT_LINK_DOWN        (1u << 1)
#define LINK_ACT_ACK_DONE         (1u << 2) /* pending request acknowledged; see last_ack_result */
#define LINK_ACT_ACK_FAILED       (1u << 3) /* pending request gave up after all retries */
#define LINK_ACT_PING_SENT        (1u << 4)
#define LINK_ACT_RETRANSMIT       (1u << 5)
#define LINK_ACT_VERSION_MISMATCH (1u << 6) /* peer HELLO/HELLO_ACK with another proto_ver */
#define LINK_ACT_DELIVER          (1u << 7) /* on_rx: the application should handle this frame */

typedef enum { LINK_SESSION_MASTER = 0, LINK_SESSION_SLAVE = 1 } link_session_role_t;

/** Writes one encoded frame to the UART. Returns false if the bytes could not be queued. */
typedef bool (*link_tx_fn_t)(void *ctx, const uint8_t *frame, size_t len);

typedef struct {
    link_session_role_t role;
    link_tx_fn_t tx;
    void *tx_ctx;

    uint8_t next_seq;
    bool up;
    uint32_t last_rx_ms;
    uint32_t last_ping_ms;
    uint8_t peer_proto_ver; /* 0 until a HELLO/HELLO_ACK was seen */

    /* The one pending acknowledged request. */
    bool pending;
    uint8_t pending_seq;
    uint8_t pending_type;
    uint8_t pending_retries_left;
    uint32_t pending_sent_ms;
    size_t pending_len;
    uint8_t pending_frame[LINK_MAX_ENCODED];

    /* Result of the most recent acknowledged request. */
    uint8_t last_ack_type;
    uint8_t last_ack_result; /* link_ack_result_t */

    /* Counters for telemetry. */
    uint32_t tx_frames;
    uint32_t tx_errors;
    uint32_t retransmits;
    uint32_t ack_failures;
    uint32_t link_downs;
} link_session_t;

void link_session_init(link_session_t *s, link_session_role_t role, link_tx_fn_t tx, void *tx_ctx, uint32_t now_ms);

/** Send an unacknowledged message. Returns the seq used, or -1 if encoding or tx failed. */
int link_session_send(link_session_t *s, uint8_t type, const uint8_t *payload, size_t len);

/**
 * Send a message with LINK_FLAG_ACK_REQUESTED. Returns the seq used, -1 if another request is still
 * pending (caller retries later) or encoding/tx failed. A failed first tx still counts as an attempt.
 */
int link_session_send_reliable(link_session_t *s, uint8_t type, const uint8_t *payload, size_t len, uint32_t now_ms);

/** Answer a request that had LINK_FLAG_ACK_REQUESTED. Returns the seq used or -1. */
int link_session_send_ack(link_session_t *s, const link_header_t *req, uint8_t result);

/**
 * Process one frame delivered by link_rx_feed(). Handles PING (answers PONG), PONG and ACK
 * internally; returns LINK_ACT_DELIVER for frames the application must handle itself.
 */
uint32_t link_session_on_rx(link_session_t *s, const link_header_t *hdr, const uint8_t *payload, size_t len,
                            uint32_t now_ms);

/** Periodic housekeeping: heartbeat, link timeout, retransmission. */
uint32_t link_session_tick(link_session_t *s, uint32_t now_ms);

static inline bool link_session_is_up(const link_session_t *s)
{
    return s->up;
}

static inline bool link_session_busy(const link_session_t *s)
{
    return s->pending;
}

#ifdef __cplusplus
}
#endif
