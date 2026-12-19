/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_link_core: see panel_link_core.h. */
#include "panel_link_core.h"

#include <string.h>

#include "link_session.h"

static const char *const LINES[] = {
    [PANEL_LINK_STATUS] = "GET /api/v1/status",
    [PANEL_LINK_INFO] = "GET /api/v1/info",
    [PANEL_LINK_LISTENERS] = "GET /api/v1/listeners?n=0",
};

void panel_link_core_init(panel_link_core_t *c, char *buf, size_t cap, const link_hello_t *hello, uint32_t now_ms)
{
    memset(c, 0, sizeof *c);
    c->buf = buf;
    c->cap = cap;
    c->hello = *hello;
    c->next_id = 1;
    c->next_ticket = 1;
    c->t_levels = now_ms;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

/* The status in the answer line's envelope ({"status":200,"body":...}, console_api writes it %03d), or -1. */
static int answer_status(const char *t, size_t n)
{
    static const char KEY[] = "\"status\"";
    size_t i = 0;
    while (i < n && (t[i] == ' ' || t[i] == '\t')) {
        i++;
    }
    if (i >= n || t[i++] != '{') {
        return -1;
    }
    while (i < n && t[i] == ' ') {
        i++;
    }
    if (n - i < sizeof KEY - 1 || memcmp(t + i, KEY, sizeof KEY - 1) != 0) {
        return -1;
    }
    i += sizeof KEY - 1;
    while (i < n && t[i] == ' ') {
        i++;
    }
    if (i >= n || t[i++] != ':') {
        return -1;
    }
    while (i < n && t[i] == ' ') {
        i++;
    }
    int v = 0, digits = 0;
    for (; i < n && t[i] >= '0' && t[i] <= '9' && digits < 4; i++, digits++) {
        v = v * 10 + (t[i] - '0');
    }
    return digits > 0 ? v : -1;
}

static panel_link_action_t *action_of(panel_link_core_t *c, uint32_t ticket)
{
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        if (c->act[k].used && c->act[k].ticket == ticket) {
            return &c->act[k];
        }
    }
    return NULL;
}

/* The oldest action that waits; sent: also one already out. */
static panel_link_action_t *oldest_action(panel_link_core_t *c, bool sent)
{
    panel_link_action_t *best = NULL;
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        panel_link_action_t *a = &c->act[k];
        if (a->used && (sent || !a->sent) && (best == NULL || (int32_t)(a->ticket - best->ticket) < 0)) {
            best = a;
        }
    }
    return best;
}

static void action_failed(panel_link_core_t *c, panel_link_action_t *a, panel_link_result_t *res)
{
    memset(res, 0, sizeof *res);
    res->kind = PANEL_LINK_ACTION;
    res->ticket = a->ticket;
    res->text = "";
    a->used = false;
    c->stats.actions_failed++;
}

static void push(panel_link_core_t *c, uint8_t type, const uint8_t *payload, int len)
{
    if (len < 0 || c->out_n >= sizeof c->out / sizeof c->out[0]) {
        return;
    }
    panel_link_out_t *o = &c->out[c->out_n++];
    o->type = type;
    o->len = (uint8_t)len;
    memcpy(o->payload, payload, (size_t)len);
}

static void send_request(panel_link_core_t *c, panel_link_kind_t kind, const char *line, size_t n, uint32_t now_ms)
{
    link_panel_request_t rq = {.id = c->next_id++, .len = (uint8_t)n};
    if (c->next_id == 0) {
        c->next_id = 1;
    }
    memcpy(rq.line, line, n);
    rq.line[n] = '\0';
    uint8_t p[LINK_MAX_PAYLOAD];
    push(c, LINK_MSG_PANEL_REQUEST, p, link_pack_panel_request(&rq, p, sizeof p));
    c->busy = true;
    c->complete = c->lost = false;
    c->kind = kind;
    c->id = rq.id;
    c->next_piece = 0;
    c->len = 0;
    c->t_sent = now_ms;
    c->sent_change = c->levels.change;
    c->sent_pending = c->levels.pending_id;
    c->stats.requests[kind]++;
    if (kind != PANEL_LINK_ACTION) {
        c->t_last_read = now_ms;
    }
}

void panel_link_core_frame(panel_link_core_t *c, const link_header_t *hdr, const uint8_t *payload, size_t len,
                           uint32_t now_ms)
{
    switch (hdr->type) {
        case LINK_MSG_HELLO_ACK: {
            link_hello_ack_t ack;
            if (hdr->proto_ver != LINK_PROTO_VERSION) {
                c->version_mismatch = true; /* the receiver rules deliver it so that this can be shown; nothing starts */
                c->stats.version_mismatch++;
                return;
            }
            if (!link_unpack_hello_ack(payload, len, &ack) || ack.board_role != LINK_ROLE_HUB) {
                return;
            }
            c->stats.hello_acks++;
            c->version_mismatch = false;
            if (!c->hub_known) {
                c->status_once = false; /* back after a silence: the status at once */
            }
            if (ack.git_hash != c->hub.git_hash || memcmp(ack.fw_version, c->hub.fw_version, sizeof ack.fw_version) != 0) {
                c->info_once = false; /* another firmware: its info too */
            }
            c->hub = ack;
            c->hub_known = true;
            return;
        }
        case LINK_MSG_PANEL_LEVELS: {
            link_panel_levels_t lv;
            if (!link_unpack_panel_levels(payload, len, &lv)) {
                c->stats.levels_bad++;
                return;
            }
            c->levels = lv;
            c->have_levels = c->levels_new = true;
            c->levels_stale = false;
            c->t_levels = now_ms;
            c->stats.levels++;
            return;
        }
        case LINK_MSG_PANEL_ANSWER: {
            link_panel_answer_t a;
            if (!link_unpack_panel_answer(payload, len, &a)) {
                return;
            }
            if (!c->busy || c->complete || c->lost || a.id != c->id) {
                c->stats.foreign_pieces++; /* an answer replaced, or one that came too late */
                return;
            }
            if (a.piece != c->next_piece) {
                c->stats.gaps++;
                c->lost = true;
                return;
            }
            if (c->len + a.len + 1u > c->cap) {
                c->stats.too_long++;
                c->lost = true;
                return;
            }
            memcpy(c->buf + c->len, a.data, a.len);
            c->len += a.len;
            c->next_piece++;
            if (a.flags & LINK_PANEL_ANSWER_LAST) {
                c->buf[c->len] = '\0';
                c->complete = true;
                if (c->kind != PANEL_LINK_ACTION && now_ms - c->t_sent > c->stats.answer_ms_max) {
                    c->stats.answer_ms_max = now_ms - c->t_sent;
                }
            }
            return;
        }
        default:
            return; /* PONG and the rest: link_session's */
    }
}

void panel_link_core_event(panel_link_core_t *c, uint32_t actions)
{
    if (!(actions & LINK_ACT_LINK_DOWN)) {
        return;
    }
    c->stats.links_down++;
    c->hub_known = false;
    c->hello_sent = false;
    if (c->busy) {
        if (c->kind == PANEL_LINK_ACTION) {
            c->lost = true; /* never sent again: tick says "hub not answering" */
            c->complete = false;
        } else {
            c->busy = false;
        }
    }
}

uint32_t panel_link_core_action(panel_link_core_t *c, const char *line, size_t len, uint32_t now_ms)
{
    if (!c->hub_known || len == 0 || len > LINK_PANEL_REQUEST_MAX) {
        c->stats.actions_refused++;
        return 0;
    }
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        panel_link_action_t *a = &c->act[k];
        if (!a->used) {
            a->used = true;
            a->sent = false;
            a->ticket = c->next_ticket++;
            if (c->next_ticket == 0) {
                c->next_ticket = 1;
            }
            a->t_tap = now_ms;
            a->len = (uint8_t)len;
            memcpy(a->line, line, len);
            return a->ticket;
        }
    }
    c->stats.actions_refused++;
    return 0;
}

void panel_link_core_want_listeners(panel_link_core_t *c, uint32_t now_ms)
{
    c->t_lsn_wanted = now_ms;
    c->lsn_wanted_once = true;
}

static bool status_due(const panel_link_core_t *c, uint32_t now_ms)
{
    if (!c->status_once || now_ms - c->t_status >= PANEL_LINK_STATUS_EVERY_MS) {
        return true;
    }
    /* "Different", never "greater": the counter starts again at 1 after the hub restarts (0: a hub without one). */
    return c->have_levels && ((c->levels.change != 0 && c->levels.change != c->status_change) ||
                              c->levels.pending_id != c->status_pending);
}

static bool listeners_due(const panel_link_core_t *c, uint32_t now_ms)
{
    return c->lsn_wanted_once && now_ms - c->t_lsn_wanted < PANEL_LINK_LSN_WANTED_MS &&
           (c->stats.answers[PANEL_LINK_LISTENERS] == 0 || now_ms - c->t_lsn >= PANEL_LINK_LSN_EVERY_MS);
}

static bool finish(panel_link_core_t *c, uint32_t now_ms, panel_link_result_t *res)
{
    const panel_link_kind_t kind = c->kind;
    c->busy = c->complete = false;
    memset(res, 0, sizeof *res);
    res->kind = kind;
    res->ok = true;
    res->text = c->buf;
    res->len = c->len;
    c->stats.answers[kind]++;
    if (kind == PANEL_LINK_ACTION) {
        panel_link_action_t *a = action_of(c, c->action_ticket);
        res->ticket = c->action_ticket;
        if (a != NULL) {
            a->used = false;
        }
        return true;
    }
    if (answer_status(c->buf, c->len) != 200) {
        c->t_fail = now_ms; /* refused (busy, say): the same read again after a pause, nothing marked fresh */
        c->failed_once = true;
        return true;
    }
    switch (kind) {
        case PANEL_LINK_STATUS:
            c->status_once = true;
            c->t_status = now_ms;
            c->status_change = c->sent_change;
            c->status_pending = c->sent_pending;
            break;
        case PANEL_LINK_INFO:
            c->info_once = true;
            c->t_info = now_ms;
            break;
        default:
            c->t_lsn = now_ms;
            break;
    }
    return true;
}

bool panel_link_core_tick(panel_link_core_t *c, uint32_t now_ms, panel_link_result_t *res)
{
    c->out_n = 0;

    /* What the last frames finished or broke. */
    if (c->busy && c->complete) {
        return finish(c, now_ms, res);
    }
    if (c->busy && c->lost) {
        c->busy = c->lost = false;
        if (c->kind == PANEL_LINK_ACTION) {
            panel_link_action_t *a = action_of(c, c->action_ticket);
            if (a != NULL) {
                action_failed(c, a, res);
                return true;
            }
        } else {
            c->t_fail = now_ms;
            c->failed_once = true;
        }
    }
    if (c->busy && c->kind == PANEL_LINK_ACTION) {
        panel_link_action_t *a = action_of(c, c->action_ticket);
        if (a == NULL || now_ms - a->t_tap >= PANEL_LINK_ACTION_MS) {
            c->busy = false; /* its pieces, if any still come, are foreign now */
            if (a != NULL) {
                action_failed(c, a, res);
                return true;
            }
        }
    } else if (c->busy && now_ms - c->t_sent >= PANEL_LINK_READ_MS) {
        c->busy = false;
        c->stats.read_timeouts++;
        c->t_fail = now_ms;
        c->failed_once = true;
    }
    /* An action not sent within its second (the hub went away before its turn) fails unsent. */
    for (unsigned k = 0; k < PANEL_LINK_ACTIONS; k++) {
        panel_link_action_t *a = &c->act[k];
        if (a->used && !a->sent && now_ms - a->t_tap >= PANEL_LINK_ACTION_MS) {
            action_failed(c, a, res);
            return true;
        }
    }

    /* The hello rule: until the hub answered it, the hello is all this side sends (link_uart adds its heartbeat). */
    if (!c->hub_known) {
        if (!c->hello_sent || now_ms - c->t_hello >= PANEL_LINK_HELLO_MS) {
            uint8_t p[LINK_HELLO_SIZE];
            push(c, LINK_MSG_HELLO, p, link_pack_hello(&c->hello, p, sizeof p));
            c->hello_sent = true;
            c->t_hello = now_ms;
            c->stats.hellos++;
        }
        return false;
    }

    /* An action goes at once, in place of a read going out (the hub replaces that answer: docs/link-protocol.md). */
    panel_link_action_t *a = oldest_action(c, false);
    if (a != NULL && (!c->busy || c->kind != PANEL_LINK_ACTION)) {
        if (c->busy) {
            c->stats.replaced++;
            c->busy = false;
        }
        a->sent = true;
        c->action_ticket = a->ticket;
        send_request(c, PANEL_LINK_ACTION, a->line, a->len, now_ms);
        return false;
    }
    if (c->busy || now_ms - c->t_last_read < PANEL_LINK_GAP_MS ||
        (c->failed_once && now_ms - c->t_fail < PANEL_LINK_RETRY_MS)) {
        return false;
    }
    panel_link_kind_t kind = PANEL_LINK_KINDS;
    if (!c->status_once) {
        kind = PANEL_LINK_STATUS;
    } else if (!c->info_once) {
        kind = PANEL_LINK_INFO;
    } else if (status_due(c, now_ms)) {
        kind = PANEL_LINK_STATUS;
    } else if (listeners_due(c, now_ms)) {
        kind = PANEL_LINK_LISTENERS;
    } else if (now_ms - c->t_info >= PANEL_LINK_INFO_EVERY_MS) {
        kind = PANEL_LINK_INFO;
    }
    if (kind != PANEL_LINK_KINDS) {
        send_request(c, kind, LINES[kind], strlen(LINES[kind]), now_ms);
    }
    return false;
}

bool panel_link_core_levels(panel_link_core_t *c, uint32_t now_ms, link_panel_levels_t *out, bool *stale)
{
    *stale = false;
    if (c->levels_new) {
        c->levels_new = false;
        *out = c->levels;
        return true;
    }
    if (c->have_levels && !c->levels_stale && now_ms - c->t_levels >= PANEL_LINK_LEVELS_STALE_MS) {
        c->levels_stale = true;
        *stale = true;
        return true;
    }
    return false;
}

/* ---- The meters, delayed to what the audience hears ---- */

void panel_levels_delay_reset(panel_levels_delay_t *d)
{
    d->head = 0;
    d->count = 0;
}

void panel_levels_delay_push(panel_levels_delay_t *d, const link_panel_levels_t *lv, uint32_t now_ms)
{
    if (d->count == PANEL_LEVELS_DELAY_SLOTS) { /* full: the oldest goes */
        d->head = (d->head + 1u) % PANEL_LEVELS_DELAY_SLOTS;
        d->count--;
    }
    panel_levels_slot_t *s = &d->slot[(d->head + d->count) % PANEL_LEVELS_DELAY_SLOTS];
    s->lv = *lv;
    s->t = now_ms;
    d->count++;
}

bool panel_levels_delay_due(panel_levels_delay_t *d, uint32_t now_ms, uint32_t delay_ms, link_panel_levels_t *out)
{
    bool got = false;
    while (d->count > 0) {
        const panel_levels_slot_t *s = &d->slot[d->head];
        if ((int32_t)(now_ms - (s->t + delay_ms)) < 0) {
            break; /* this one and every newer one are not due yet */
        }
        *out = s->lv;
        got = true;
        d->head = (d->head + 1u) % PANEL_LEVELS_DELAY_SLOTS;
        d->count--;
    }
    return got;
}
