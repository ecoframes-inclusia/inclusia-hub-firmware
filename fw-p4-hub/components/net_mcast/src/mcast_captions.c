/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Captions on phones (ADR-0026): the caption sessions, the carousel, the timeline and live cues of net_mcast as plain
 * C (mcast_captions.h; docs/multicast.md "The hub's side: captions"). */
#include "mcast_captions.h"

#include <stdio.h>
#include <string.h>

void mcast_cc_init(mcast_cc_t *c, uint32_t seq0)
{
    memset(c, 0, sizeof *c);
    c->seq = seq0;
}

static bool lang_ok(const char *l)
{
    if (l == NULL || strlen(l) != 3) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (l[i] < 'a' || l[i] > 'z') {
            return false;
        }
    }
    return true;
}

void mcast_cc_label(const char *in, uint8_t kind, const char *lang, char out[NP_CAPTION_LABEL_MAX + 1])
{
    char t[NP_TITLE_MAX + 1];
    int n = np_title_clean(in, in != NULL ? strlen(in) : 0, t, sizeof t);
    if (n > NP_CAPTION_LABEL_MAX) {
        n = NP_CAPTION_LABEL_MAX;
        while (n > 0 && ((unsigned char)t[n] & 0xC0u) == 0x80u) {
            n--; /* t[n] continues a character that does not fit: cut before its first byte */
        }
        while (n > 0 && t[n - 1] == ' ') {
            n--;
        }
    }
    if (n > 0) {
        memcpy(out, t, (size_t)n);
        out[n] = '\0';
        return;
    }
    const char *tag = lang_ok(lang) ? np_lang_bcp47(lang) : NULL;
    char up[4] = "";
    const char *src = tag != NULL ? tag : lang_ok(lang) ? lang : "";
    size_t k = 0;
    for (; src[k] != '\0' && k < 3; k++) {
        up[k] = (char)(src[k] >= 'a' && src[k] <= 'z' ? src[k] - 'a' + 'A' : src[k]);
    }
    up[k] = '\0';
    const char *what = kind == NP_CAPTION_KIND_SDH    ? "SDH"
                       : kind == NP_CAPTION_KIND_LIVE ? "live"
                       : kind == NP_CAPTION_KIND_AD   ? "AD" /* added 2026-10-29 */
                                                      : "subtitles";
    snprintf(out, NP_CAPTION_LABEL_MAX + 1, "%s%s%s", up, up[0] != '\0' ? " " : "", what);
}

static mcast_cc_session_t *sess(mcast_cc_t *c, uint8_t session)
{
    return session >= 1 && session <= MCAST_CC_SESSIONS ? &c->s[session - 1] : NULL;
}

int mcast_cc_set(mcast_cc_t *c, uint8_t session, const char *label, const uint8_t *list, size_t len,
                 np_caption_list_t *info, const uint8_t **old)
{
    *old = NULL;
    mcast_cc_session_t *s = sess(c, session);
    if (s == NULL) {
        memset(info, 0, sizeof *info);
        return NP_ERR_INVALID;
    }
    if (np_caption_list_check(list, len, info) != 0) {
        return NP_ERR_MALFORMED;
    }
    char lab[NP_CAPTION_LABEL_MAX + 1];
    mcast_cc_label(label, info->kind, info->lang, lab);
    if (s->on && s->list != NULL && s->hash == info->hash && s->size == info->size) {
        *old = s->list != list ? s->list : NULL; /* the same list again: keep the carousel's place, the newer buffer */
        s->list = list;
        if (strcmp(s->label, lab) != 0) {
            memcpy(s->label, lab, sizeof lab);
            s->version++;
            s->announce_now = true;
        }
        return 0;
    }
    *old = s->list;
    s->list = list;
    s->on = true;
    s->kind = info->kind;
    memcpy(s->lang, info->lang, sizeof s->lang);
    memcpy(s->label, lab, sizeof lab);
    s->size = info->size;
    s->film = info->film;
    s->count = info->count;
    s->hash = info->hash;
    s->pieces = info->pieces;
    s->next = 0;
    s->version++;
    s->announce_now = true;
    s->deletes = 0;
    return 0;
}

void mcast_cc_end(mcast_cc_t *c, uint8_t session, const uint8_t **old)
{
    *old = NULL;
    mcast_cc_session_t *s = sess(c, session);
    if (s == NULL || !s->on) {
        return;
    }
    *old = s->list;
    s->list = NULL;
    s->on = false;
    s->announce_now = false;
    s->deletes = MCAST_CC_DELETES;
    s->live_sends = 0;
}

int mcast_cc_live(mcast_cc_t *c, const char *lang, const char *label, const np_caption_cue_t *cue, uint32_t show_ms,
                  bool clear, uint32_t now_ms)
{
    if (!lang_ok(lang) || cue == NULL) {
        return NP_ERR_INVALID;
    }
    uint32_t id = c->live_id + 1 != 0 ? c->live_id + 1 : 1;
    np_caption_msg_t m = {.type = NP_CAPTION_LIVE, .session = 1, .id = id, .show_ms = show_ms,
                          .flags = clear ? NP_CAPTION_FLAG_CLEAR : 0, .cue = *cue};
    if (clear) {
        m.cue.speaker_len = m.cue.line1_len = m.cue.line2_len = 0;
    }
    uint8_t probe[NP_CAPTION_LIVE_MAX_LEN];
    if (np_caption_msg_build(&m, probe, sizeof probe) <= 0) {
        return NP_ERR_INVALID; /* the text or a field the rules refuse: nothing changes */
    }
    uint8_t targets = 0;
    for (int i = 0; i < MCAST_CC_SESSIONS; i++) {
        if (c->s[i].on && strcmp(c->s[i].lang, lang) == 0) {
            targets |= (uint8_t)(1u << i);
        }
    }
    if (targets == 0) {
        for (int i = 0; i < MCAST_CC_SESSIONS && targets == 0; i++) {
            mcast_cc_session_t *s = &c->s[i];
            if (!s->on && s->deletes == 0) { /* a free slot: a live session for this language */
                s->on = true;
                s->kind = NP_CAPTION_KIND_LIVE;
                memcpy(s->lang, lang, sizeof s->lang);
                mcast_cc_label(label, NP_CAPTION_KIND_LIVE, lang, s->label);
                s->list = NULL;
                s->size = s->film = s->count = 0;
                s->hash = 0;
                s->pieces = s->next = 0;
                s->version++;
                s->announce_now = true;
                targets = (uint8_t)(1u << i);
            }
        }
        if (targets == 0) {
            return 0;
        }
    }
    c->live_id = id;
    int first = 0;
    for (int i = 0; i < MCAST_CC_SESSIONS; i++) {
        if (!(targets & (1u << i))) {
            continue;
        }
        mcast_cc_session_t *s = &c->s[i];
        m.session = (uint8_t)(i + 1);
        int n = np_caption_msg_build(&m, s->live_msg, sizeof s->live_msg);
        s->live_len = n > 0 ? (uint16_t)n : 0;
        s->live_sends = n > 0 ? NP_CAPTION_SENDS : 0;
        s->live_next_ms = now_ms;
        s->live_ms = now_ms;
        if (first == 0) {
            first = i + 1;
        }
    }
    return first;
}

uint8_t mcast_cc_live_due(mcast_cc_t *c, uint32_t now_ms, const uint8_t **msg, size_t *len)
{
    for (int i = 0; i < MCAST_CC_SESSIONS; i++) {
        mcast_cc_session_t *s = &c->s[i];
        if (s->on && s->live_sends > 0 && (int32_t)(now_ms - s->live_next_ms) >= 0) {
            s->live_sends--;
            s->live_next_ms += NP_CAPTION_REPEAT_MS;
            *msg = s->live_msg;
            *len = s->live_len;
            return (uint8_t)(i + 1);
        }
    }
    return 0;
}

uint8_t mcast_cc_tick(mcast_cc_t *c, uint32_t now_ms)
{
    uint8_t ended = 0;
    for (int i = 0; i < MCAST_CC_SESSIONS; i++) {
        mcast_cc_session_t *s = &c->s[i];
        if (s->on && s->kind == NP_CAPTION_KIND_LIVE && now_ms - s->live_ms > NP_CAPTION_LIVE_SHOW_MAX_MS) {
            const uint8_t *old;
            mcast_cc_end(c, (uint8_t)(i + 1), &old);
            ended |= (uint8_t)(1u << i);
        }
    }
    return ended;
}

uint8_t mcast_cc_mask(const mcast_cc_t *c)
{
    uint8_t m = 0;
    for (int i = 0; i < MCAST_CC_SESSIONS; i++) {
        m |= (uint8_t)((c->s[i].on ? 1u : 0u) << i);
    }
    return m;
}

int mcast_cc_sdp(const mcast_cc_t *c, uint8_t session, uint32_t origin, uint16_t direct_port, char *out, size_t cap)
{
    if (session < 1 || session > MCAST_CC_SESSIONS || c->s[session - 1].version == 0) {
        return NP_ERR_INVALID;
    }
    const mcast_cc_session_t *s = &c->s[session - 1];
    const bool live = s->kind == NP_CAPTION_KIND_LIVE;
    np_caption_sdp_params_t p = {.session = session, .session_version = s->version, .origin_ip = origin,
                                 .label = s->label, .group = np_default_caption_sessions[session - 1].group, .ttl = 1,
                                 .port = np_default_caption_sessions[session - 1].port, .direct_port = direct_port,
                                 .kind = s->kind, .lang = s->lang, .film = live ? 0 : s->film,
                                 .hash = live ? 0 : s->hash, .size = live ? 0 : s->size};
    return np_caption_sdp_build(&p, out, cap);
}

bool mcast_cc_sap(mcast_cc_t *c, uint8_t session, bool tick, bool *is_delete)
{
    mcast_cc_session_t *s = sess(c, session);
    *is_delete = false;
    if (s == NULL) {
        return false;
    }
    if (s->on) {
        bool now = s->announce_now || tick;
        s->announce_now = false;
        return now;
    }
    if (s->deletes > 0 && (s->deletes == MCAST_CC_DELETES || tick)) {
        s->deletes--;
        *is_delete = true;
        return true;
    }
    return false;
}

unsigned mcast_cc_pieces_due(mcast_cc_t *c, uint32_t elapsed_us, unsigned per_s)
{
    uint64_t credit = (uint64_t)c->credit + (uint64_t)per_s * elapsed_us;
    const uint64_t cap = (uint64_t)MCAST_CC_BURST * MCAST_CC_CREDIT;
    if (credit > cap) {
        credit = cap;
    }
    unsigned n = (unsigned)(credit / MCAST_CC_CREDIT);
    c->credit = (uint32_t)(credit - (uint64_t)n * MCAST_CC_CREDIT);
    return n;
}

static void piece_msg(const mcast_cc_session_t *s, uint8_t session, uint16_t index, np_caption_msg_t *m)
{
    size_t off = (size_t)index * NP_CAPTION_PIECE_DATA;
    size_t n = s->size - off < NP_CAPTION_PIECE_DATA ? s->size - off : NP_CAPTION_PIECE_DATA;
    *m = (np_caption_msg_t){.type = NP_CAPTION_PIECE, .session = session, .hash = s->hash, .size = s->size,
                            .index = index, .count = s->pieces, .data = s->list + off, .data_len = (uint16_t)n};
}

bool mcast_cc_next_piece(mcast_cc_t *c, np_caption_msg_t *m)
{
    for (unsigned k = 0; k < MCAST_CC_SESSIONS; k++) {
        unsigned i = (c->turn + k) % MCAST_CC_SESSIONS;
        mcast_cc_session_t *s = &c->s[i];
        if (!s->on || s->list == NULL || s->pieces == 0) {
            continue;
        }
        piece_msg(s, (uint8_t)(i + 1), s->next, m);
        s->next = (uint16_t)((s->next + 1u) % s->pieces);
        c->turn = (uint8_t)((i + 1) % MCAST_CC_SESSIONS);
        return true;
    }
    return false;
}

bool mcast_cc_piece(const mcast_cc_t *c, uint8_t session, uint16_t index, np_caption_msg_t *m)
{
    if (session < 1 || session > MCAST_CC_SESSIONS) {
        return false;
    }
    const mcast_cc_session_t *s = &c->s[session - 1];
    if (!s->on || s->list == NULL || s->pieces == 0) {
        return false;
    }
    piece_msg(s, session, (uint16_t)(index % s->pieces), m);
    return true;
}

uint32_t mcast_cc_push_interval(unsigned wanting, unsigned per_copy_s, unsigned all_s)
{
    const unsigned cycles_s = 50; /* 20 ms cycles a second */
    uint32_t own = per_copy_s > 0 ? (cycles_s + per_copy_s - 1) / per_copy_s : cycles_s;
    uint32_t shared = all_s > 0 ? (uint32_t)(((uint64_t)wanting * cycles_s + all_s - 1) / all_s) : UINT32_MAX;
    return own > shared ? own : shared;
}

bool mcast_cc_push_ok(uint32_t *last, uint32_t cycle, uint32_t interval, unsigned *budget)
{
    const uint32_t now = cycle + 1u; /* 0 stays "never" */
    if (*budget == 0 || (*last != 0 && now - *last < interval)) {
        return false;
    }
    *last = now;
    (*budget)--;
    return true;
}

void mcast_cc_report(mcast_cc_t *c, const mcast_cc_report_t *r, uint32_t idx, bool approx, uint32_t now_ms)
{
    mcast_cc_report_t n = *r;
    if (n.state > NP_CAPTION_PAUSED) {
        n.state = NP_CAPTION_STOPPED;
    }
    if (n.reason > NP_CAPTION_REASON_STOP) {
        n.reason = NP_CAPTION_REASON_TICK;
    }
    if (n.state == NP_CAPTION_STOPPED) {
        n.film = 0;
        n.position_ms = 0;
    }
    if (n.rate == 0) {
        n.rate = NP_CAPTION_RATE_ONE;
    } else if (n.rate > NP_CAPTION_RATE_MAX) {
        n.rate = NP_CAPTION_RATE_MAX;
    }
    const bool changed = !c->have || n.film != c->rep.film || n.state != c->rep.state;
    if (n.reason == NP_CAPTION_REASON_TICK && changed) { /* an event the player did not name */
        n.reason = n.state == NP_CAPTION_STOPPED                     ? NP_CAPTION_REASON_STOP
                   : !c->have || n.film != c->rep.film               ? NP_CAPTION_REASON_FILM
                   : n.state == NP_CAPTION_PAUSED                    ? NP_CAPTION_REASON_PAUSE
                                                                     : NP_CAPTION_REASON_PLAY;
    }
    c->rep = n;
    c->idx = idx;
    c->approx = approx;
    c->have = true;
    c->seq++;
    c->rep_ms = now_ms;
    c->stale = false;
    if (n.reason != NP_CAPTION_REASON_TICK) {
        c->sends = NP_CAPTION_SENDS;
        c->repeat_ms = now_ms;
    }
}

bool mcast_cc_timeline_due(mcast_cc_t *c, uint32_t now_ms)
{
    if (!c->have) {
        return false;
    }
    if (!c->stale && now_ms - c->rep_ms > NP_CAPTION_STALE_MS) {
        c->stale = true; /* the flag changes the message: a new timeline, sent now */
        c->seq++;
        c->next_ms = now_ms + NP_CAPTION_TIMELINE_MS;
        return true;
    }
    if (c->sends > 0 && (int32_t)(now_ms - c->repeat_ms) >= 0) {
        c->sends--;
        c->repeat_ms += NP_CAPTION_REPEAT_MS;
        c->next_ms = now_ms + NP_CAPTION_TIMELINE_MS;
        return true;
    }
    if ((int32_t)(now_ms - c->next_ms) >= 0) {
        c->next_ms = (int32_t)(now_ms - c->next_ms) < (int32_t)NP_CAPTION_TIMELINE_MS ? c->next_ms + NP_CAPTION_TIMELINE_MS
                                                                                     : now_ms + NP_CAPTION_TIMELINE_MS;
        return true;
    }
    return false;
}

int mcast_cc_timeline(const mcast_cc_t *c, uint8_t session, uint16_t sent, const uint32_t ts_off[NP_MAX_STREAMS],
                      uint32_t lookahead, uint8_t *out, size_t cap)
{
    np_caption_msg_t m = {.type = NP_CAPTION_TIMELINE, .session = session, .state = c->rep.state,
                          .flags = (uint8_t)((c->approx ? NP_CAPTION_FLAG_APPROX : 0u) |
                                             (c->stale ? NP_CAPTION_FLAG_STALE : 0u)),
                          .reason = c->rep.reason, .film = c->rep.film, .seq = c->seq,
                          .position_ms = c->rep.position_ms, .rate = c->rep.rate};
    if (c->rep.state != NP_CAPTION_STOPPED) {
        for (unsigned i = 0; i < NP_MAX_STREAMS; i++) {
            if (sent & (1u << i)) {
                m.stream[m.n] = (uint8_t)(i + 1);
                m.rtp_ts[m.n] = c->idx + ts_off[i] + lookahead;
                m.n++;
            }
        }
    }
    return np_caption_msg_build(&m, out, cap);
}

void mcast_cc_line(const mcast_cc_t *c, uint32_t now_ms, char *out, size_t cap)
{
    if (!c->have) {
        snprintf(out, cap, "no position report yet");
        return;
    }
    static const char *const st[] = {"stopped", "playing", "paused"};
    snprintf(out, cap, "film %lu at %lu.%lu s %s (%s), seq %lu, report %lu ms ago%s", (unsigned long)c->rep.film,
             (unsigned long)(c->rep.position_ms / 1000u), (unsigned long)(c->rep.position_ms % 1000u / 100u),
             st[c->rep.state], c->approx ? "approx" : "usb", (unsigned long)c->seq, (unsigned long)(now_ms - c->rep_ms),
             c->stale ? ", STALE" : "");
}
