/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_link_core - the rules of the panel's side of the panel link (docs/link-protocol.md "The panel link", ADR-0041;
 * docs/panel.md "The link"): nothing but the hello (and link_uart's heartbeat) until the hub has answered it; one
 * PANEL_REQUEST at a time, each with a new id; the answer's pieces joined in order; reads retried, actions never; the
 * meters and the change counter from PANEL_LEVELS.
 *
 * Pure C with no ESP-IDF and no lock, host-tested in test/test_panel_link.c (also against hub_panel_core, the hub's side,
 * when the tree has it). panel_link.c gives it link_uart, a task and the store, and holds a lock around every call. It never
 * sends anything itself: what is due goes into the outbox, which the caller sends after it let go of its lock (so the
 * link's own lock is never taken under this one).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The numbers (docs/link-protocol.md "PANEL_ANSWER"'s suggested timeouts, control-api.md "The change counter"). */
#define PANEL_LINK_HELLO_MS        1000u  /* HELLO this often until a HELLO_ACK came */
#define PANEL_LINK_ACTION_MS       1000u  /* an action: answered within this from the tap, else "hub not answering" */
#define PANEL_LINK_READ_MS         2000u  /* a read: answered within this from its request, else sent again */
#define PANEL_LINK_STATUS_EVERY_MS 5000u  /* status at least this often; else when the change counter moves */
#define PANEL_LINK_INFO_EVERY_MS   30000u /* info: at connect, then this often */
/* Listeners, while a page wants them: at most every 5 s (2026-11-12). hub_ui's slow tick asks every second on every page
 * (ui_ov.c's chips), and at 1 s the hub built that answer about once a second through a whole show (bench 2026-11-11 step
 * f: 3172 requests in 45 min); 5 s cuts the panel's reads by about two thirds. A faster rate only on PHONES or a details
 * sheet needs hub_ui to say which page shows. */
#define PANEL_LINK_LSN_EVERY_MS    5000u
#define PANEL_LINK_LSN_WANTED_MS   2000u  /* a page that asked for the listeners within this wants them */
#define PANEL_LINK_GAP_MS          120u   /* between two reads: under hub_panel's 10 requests a second */
#define PANEL_LINK_RETRY_MS        250u   /* after a read failed (refused, cut, gap): before the next read */
#define PANEL_LINK_LEVELS_STALE_MS 2000u  /* no LEVELS for this long: the meters go to the floor */
#define PANEL_LINK_ACTIONS         4u     /* actions waiting at once; one more is refused at once */
#define PANEL_LINK_NO_ANSWER       "hub not answering"

typedef enum {
    PANEL_LINK_STATUS = 0, /* GET /api/v1/status */
    PANEL_LINK_INFO,       /* GET /api/v1/info */
    PANEL_LINK_LISTENERS,  /* GET /api/v1/listeners?n=0 */
    PANEL_LINK_ACTION,     /* an operator's POST /api/v1/action/... */
    PANEL_LINK_KINDS
} panel_link_kind_t;

/* What one call to panel_link_core_tick() hands back. */
typedef struct {
    panel_link_kind_t kind;
    bool ok;          /* a whole answer is in text (any HTTP status: panel_model reads it); false: no answer */
    uint32_t ticket;  /* PANEL_LINK_ACTION: panel_link_core_action()'s */
    const char *text; /* the answer line {"status":N,"body":...}, NUL-terminated; valid until the next call into the core */
    size_t len;
} panel_link_result_t;

/* A frame to send: PANEL_REQUEST or HELLO, unacknowledged (link_uart_send()). */
typedef struct {
    uint8_t type;
    uint8_t len;
    uint8_t payload[LINK_MAX_PAYLOAD];
} panel_link_out_t;

typedef struct {
    uint32_t hellos;
    uint32_t hello_acks;
    uint32_t version_mismatch; /* a HELLO_ACK of another proto_ver: nothing starts */
    uint32_t requests[PANEL_LINK_KINDS];
    uint32_t answers[PANEL_LINK_KINDS];
    uint32_t read_timeouts;
    uint32_t replaced;         /* a read given up for an action */
    uint32_t gaps;             /* a piece missing: the answer dropped */
    uint32_t too_long;         /* an answer over the buffer: dropped */
    uint32_t foreign_pieces;   /* pieces of an id nobody waits for */
    uint32_t actions_failed;   /* "hub not answering" */
    uint32_t actions_refused;  /* the line too long, or PANEL_LINK_ACTIONS waiting */
    uint32_t levels;
    uint32_t levels_bad;
    uint32_t links_down;
    uint32_t answer_ms_max;    /* request to LAST piece, any read */
} panel_link_stats_t;

typedef struct {
    bool used;
    bool sent;
    uint32_t ticket;
    uint32_t t_tap;
    uint8_t len;
    char line[LINK_PANEL_REQUEST_MAX];
} panel_link_action_t;

typedef struct {
    /* The hub. */
    bool hub_known;         /* a HELLO_ACK of this proto_ver from LINK_ROLE_HUB since the link last went down */
    bool version_mismatch;  /* the last HELLO_ACK had another proto_ver */
    link_hello_ack_t hub;   /* its firmware and chip, from that HELLO_ACK */
    link_hello_t hello;     /* ours */
    bool hello_sent;
    uint32_t t_hello;

    /* PANEL_LEVELS. */
    bool have_levels;
    bool levels_new;        /* not yet taken by panel_link_core_levels() */
    bool levels_stale;      /* panel_link_core_levels() said so once */
    uint32_t t_levels;
    link_panel_levels_t levels;

    /* What is due. */
    bool status_once, info_once;
    uint32_t status_change, status_pending; /* the LEVELS values when the last good status was asked */
    uint32_t t_status, t_info, t_lsn;       /* the last good answer of each */
    uint32_t t_lsn_wanted;
    bool lsn_wanted_once;
    uint32_t t_last_read, t_fail;
    bool failed_once;

    /* The request out. */
    bool busy;
    bool complete;          /* its LAST piece came: tick hands it back */
    bool lost;              /* a gap or too long: tick hands back the failure */
    panel_link_kind_t kind;
    uint16_t id, next_id, next_piece;
    uint32_t t_sent;
    uint32_t sent_change, sent_pending;
    uint32_t action_ticket;
    size_t len;

    panel_link_action_t act[PANEL_LINK_ACTIONS];
    uint32_t next_ticket;

    /* The outbox: at most a HELLO and a request per tick. */
    unsigned out_n;
    panel_link_out_t out[2];

    char *buf;              /* the answer joined: the caller's, cap bytes (32 KB answers + their envelope) */
    size_t cap;
    panel_link_stats_t stats;
} panel_link_core_t;

/** buf: where answers are joined (cap bytes, PSRAM on the board). hello: ours (proto_ver, firmware, git hash). */
void panel_link_core_init(panel_link_core_t *c, char *buf, size_t cap, const link_hello_t *hello, uint32_t now_ms);

/** A frame link_uart delivered (LINK_ACT_DELIVER): HELLO_ACK, PANEL_ANSWER, PANEL_LEVELS; anything else is ignored. */
void panel_link_core_frame(panel_link_core_t *c, const link_header_t *hdr, const uint8_t *payload, size_t len,
                           uint32_t now_ms);

/** link_uart's session events: LINK_ACT_LINK_DOWN forgets the hub (the hello starts again, an action out fails). */
void panel_link_core_event(panel_link_core_t *c, uint32_t actions);

/**
 * An operator's request line (panel_action_line()) to send as soon as nothing else is: it replaces a read going out. 0
 * when it cannot go: the hub has not answered the hello, the line is over LINK_PANEL_REQUEST_MAX, or PANEL_LINK_ACTIONS
 * wait already. Else its ticket: tick hands back its result within PANEL_LINK_ACTION_MS of now_ms.
 */
uint32_t panel_link_core_action(panel_link_core_t *c, const char *line, size_t len, uint32_t now_ms);

/** A page wants the listeners (hub_ui asked panel_ops for them): read them while it keeps asking. */
void panel_link_core_want_listeners(panel_link_core_t *c, uint32_t now_ms);

/**
 * Housekeeping: hands back an answer or a failure (true, *res filled), else fills the outbox with what is due (false).
 * Call it until it answers false, sending the outbox (out[0..out_n)) after each call.
 */
bool panel_link_core_tick(panel_link_core_t *c, uint32_t now_ms, panel_link_result_t *res);

/**
 * The meters: true with *out when a new PANEL_LEVELS came since the last call; true with *stale set (once) when none came
 * for PANEL_LINK_LEVELS_STALE_MS (the meters go to the floor); else false.
 */
bool panel_link_core_levels(panel_link_core_t *c, uint32_t now_ms, link_panel_levels_t *out, bool *stale);

/* ---- The meters, delayed to what the audience hears (2026-11-12) ----
 * The hub measures every meter when the sound arrives from the laptop, but with a presentation time T (ADR-0015) the
 * hall, Auracast and the phones play it T later (T 800: 0.8 s). So the panel holds each PANEL_LEVELS for T before it
 * shows it: the bars, the clip and silence lamps then move with the sound in the hall. With T off (0) nothing waits. The
 * change counter and pending id are read on arrival (panel_link_core_frame), so the panel's status reads are not late. */
#define PANEL_LEVELS_DELAY_SLOTS 32u /* 3.2 s of LEVELS at 10 Hz: T is at most 2000 ms */

typedef struct {
    link_panel_levels_t lv;
    uint32_t t; /* when it arrived */
} panel_levels_slot_t;

typedef struct {
    panel_levels_slot_t slot[PANEL_LEVELS_DELAY_SLOTS];
    unsigned head;  /* the oldest */
    unsigned count;
} panel_levels_delay_t;

void panel_levels_delay_reset(panel_levels_delay_t *d);

/** A PANEL_LEVELS that arrived at now_ms. When every slot is taken the oldest goes. */
void panel_levels_delay_push(panel_levels_delay_t *d, const link_panel_levels_t *lv, uint32_t now_ms);

/**
 * The newest frame that arrived at least delay_ms before now_ms, taken out together with every older one; false when none
 * is due yet. With delay_ms 0 that is the newest frame.
 */
bool panel_levels_delay_due(panel_levels_delay_t *d, uint32_t now_ms, uint32_t delay_ms, link_panel_levels_t *out);

#ifdef __cplusplus
}
#endif
