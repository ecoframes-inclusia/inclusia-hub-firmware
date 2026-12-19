/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_np - now playing: the Show Player's report (hub_api.h, docs/control-api.md "Now playing",
 * ADR-0017). Pure C: parsing and checking the fields, the senders' rate, the last report with its
 * as-run journal lines, status.now_playing at a given time, the timecode, the film title for the phones.
 * The texts here are the ones tools/api_sim writes: keep both in step.
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"

static const char *const STATE_NAMES[HUB_API_NP_STATES] = {
    [HUB_API_NP_OFF] = "off",         [HUB_API_NP_PLAYING] = "playing", [HUB_API_NP_PAUSED] = "paused",
    [HUB_API_NP_STOPPED] = "stopped", [HUB_API_NP_HOLDING] = "holding", [HUB_API_NP_BLACKOUT] = "blackout",
    [HUB_API_NP_ARMED] = "armed",
};

const char *hub_api_np_state_name(int state)
{
    return state >= 0 && state < HUB_API_NP_STATES ? STATE_NAMES[state] : "?";
}

/* ------------------------------------------------------------------------- */
/* Texts                                                                      */
/* ------------------------------------------------------------------------- */

bool hub_api_utf8_cut(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return false;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return true;
    }
    const size_t len = strlen(src);
    if (!show_utf8_valid(src, len)) {
        return false;
    }
    size_t n = len < cap - 1 ? len : cap - 1;
    if (n < len) {
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
            n--; /* src[n] continues a character: cut before that character starts */
        }
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)src[i];
        dst[i] = (c < 0x20u || c == 0x7Fu) ? ' ' : (char)c;
    }
    dst[n] = '\0';
    return true;
}

/* ------------------------------------------------------------------------- */
/* Parsing the fields                                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    hub_api_np_field_fn get;
    void *ctx;
    const char **field;
    char *msg;
    size_t len;
} parse_t;

static hub_api_err_t bad(parse_t *p, const char *field, const char *rule)
{
    if (p->field != NULL) {
        *p->field = field;
    }
    if (p->msg != NULL && p->len > 0) {
        snprintf(p->msg, p->len, "%s: %s", field, rule);
    }
    return HUB_API_ERR_BAD_ARG;
}

/* The field's value, NULL when it was not sent or is empty (its default then applies). */
static const char *value(parse_t *p, const char *key)
{
    const char *v = p->get(p->ctx, key);
    return v != NULL && v[0] != '\0' ? v : NULL;
}

/* A whole number in [lo, hi], digits only (a '-' first when lo < 0). */
static bool to_int(const char *s, long long lo, long long hi, long long *out)
{
    bool neg = false;
    if (*s == '-' && lo < 0) {
        neg = true;
        s++;
    }
    if (*s == '\0') {
        return false;
    }
    long long v = 0;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9' || v > 100000000000LL) {
            return false;
        }
        v = v * 10 + (*s - '0');
    }
    v = neg ? -v : v;
    if (v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

static hub_api_err_t int_field(parse_t *p, const char *key, long long lo, long long hi, const char *rule,
                               long long *out)
{
    const char *v = value(p, key);
    *out = 0;
    if (v != NULL && !to_int(v, lo, hi, out)) {
        return bad(p, key, rule);
    }
    return HUB_API_OK;
}

static hub_api_err_t text_field(parse_t *p, const char *key, char *dst, size_t cap)
{
    if (!hub_api_utf8_cut(dst, cap, value(p, key))) {
        return bad(p, key, "UTF-8 text");
    }
    return HUB_API_OK;
}

/* fps: "25", "23.976", "29.97": 0, or 1..HUB_API_NP_FPS_MAX with up to 3 decimals, as thousandths. */
static bool to_fps(const char *s, uint32_t *out)
{
    uint32_t whole = 0, frac = 0;
    int digits = 0, decimals = 0;
    for (; *s >= '0' && *s <= '9'; s++, digits++) {
        if (digits >= 3) {
            return false;
        }
        whole = whole * 10u + (uint32_t)(*s - '0');
    }
    if (digits == 0) {
        return false;
    }
    if (*s == '.') {
        for (s++; *s >= '0' && *s <= '9'; s++, decimals++) {
            if (decimals >= 3) {
                return false;
            }
            frac = frac * 10u + (uint32_t)(*s - '0');
        }
        if (decimals == 0) {
            return false;
        }
    }
    if (*s != '\0') {
        return false;
    }
    for (; decimals < 3; decimals++) {
        frac *= 10u;
    }
    const uint32_t milli = whole * 1000u + frac;
    if (milli != 0 && (milli < 1000u || milli > HUB_API_NP_FPS_MAX * 1000u)) {
        return false;
    }
    *out = milli;
    return true;
}

static bool two_digits(const char *s, int max, int *out)
{
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') {
        return false;
    }
    *out = (s[0] - '0') * 10 + (s[1] - '0');
    return *out <= max;
}

/* "HH:MM" or "HH:MM:SS", 24 h. */
static bool is_hhmm(const char *s)
{
    int v;
    const size_t n = strlen(s);
    if (n != 5 && n != 8) {
        return false;
    }
    if (!two_digits(s, 23, &v) || s[2] != ':' || !two_digits(s + 3, 59, &v)) {
        return false;
    }
    return n == 5 || (s[5] == ':' && two_digits(s + 6, 59, &v));
}

/* "YYYY-MM-DDTHH:MM:SS" with optional ".f" .. ".fff". */
static bool is_clock(const char *s)
{
    int v;
    const size_t n = strlen(s);
    if (n < 19 || n > HUB_API_NP_CLOCK_MAX || n == 20) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    if (s[4] != '-' || !two_digits(s + 5, 12, &v) || v == 0 || s[7] != '-' || !two_digits(s + 8, 31, &v) ||
        v == 0 || s[10] != 'T' || !two_digits(s + 11, 23, &v) || s[13] != ':' || !two_digits(s + 14, 59, &v) ||
        s[16] != ':' || !two_digits(s + 17, 59, &v)) {
        return false;
    }
    if (n > 19) {
        if (s[19] != '.') {
            return false;
        }
        for (size_t i = 20; i < n; i++) {
            if (s[i] < '0' || s[i] > '9') {
                return false;
            }
        }
    }
    return true;
}

static bool is_item_id(const char *s)
{
    const size_t n = strlen(s);
    if (n == 0 || n > HUB_API_NP_ID_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

hub_api_err_t hub_api_np_parse(hub_api_np_report_t *out, hub_api_np_field_fn get, void *ctx, const char **field,
                               char *msg, size_t len)
{
    parse_t p = {get, ctx, field, msg, len};
    hub_api_err_t e;
    long long v;
    memset(out, 0, sizeof *out);
    if (field != NULL) {
        *field = NULL;
    }
    if (msg != NULL && len > 0) {
        msg[0] = '\0';
    }

    const char *s = value(&p, "state");
    int state = -1;
    for (int i = 0; s != NULL && i < HUB_API_NP_STATES; i++) {
        if (strcmp(s, STATE_NAMES[i]) == 0) {
            state = i;
        }
    }
    if (state < 0) {
        return bad(&p, "state", "playing, paused, stopped, holding, blackout, armed or off");
    }
    out->state = (uint8_t)state;

    s = value(&p, "running");
    if (s != NULL && strcmp(s, "0") != 0 && strcmp(s, "1") != 0) {
        return bad(&p, "running", "0 or 1");
    }
    out->running = state == HUB_API_NP_PLAYING || (state == HUB_API_NP_BLACKOUT && s != NULL && s[0] == '1');

    if ((e = text_field(&p, "show", out->show, sizeof out->show)) != HUB_API_OK) {
        return e;
    }
    s = value(&p, "item_id");
    if (s != NULL) {
        if (!is_item_id(s)) {
            return bad(&p, "item_id", "1..40 of A-Z a-z 0-9 _ -");
        }
        strcpy(out->item_id, s);
    }
    if ((e = text_field(&p, "title", out->title, sizeof out->title)) != HUB_API_OK) {
        return e;
    }
    if ((e = int_field(&p, "items", 0, HUB_API_NP_ITEMS_MAX, "0..999", &v)) != HUB_API_OK) {
        return e;
    }
    out->items = (uint16_t)v;
    if ((e = int_field(&p, "item", 0, out->items, "0..items", &v)) != HUB_API_OK) {
        return e;
    }
    out->item = (uint16_t)v;

    static const char *const MS_KEYS[3] = {"position_ms", "duration_ms", "out_ms"};
    uint32_t *const ms[3] = {&out->position_ms, &out->duration_ms, &out->out_ms};
    for (int i = 0; i < 3; i++) {
        if ((e = int_field(&p, MS_KEYS[i], 0, HUB_API_NP_TIME_MAX_MS, "0..86400000", &v)) != HUB_API_OK) {
            return e;
        }
        *ms[i] = (uint32_t)v;
    }

    s = value(&p, "fps");
    if (s != NULL && !to_fps(s, &out->fps_milli)) {
        return bad(&p, "fps", "0, or 1..300 with up to 3 decimals");
    }
    if ((e = int_field(&p, "countdown_ms", -(long long)HUB_API_NP_TIME_MAX_MS, HUB_API_NP_TIME_MAX_MS,
                       "-86400000..86400000", &v)) != HUB_API_OK) {
        return e;
    }
    out->countdown_ms = state == HUB_API_NP_ARMED ? (int32_t)v : 0;

    if ((e = text_field(&p, "next_title", out->next_title, sizeof out->next_title)) != HUB_API_OK) {
        return e;
    }
    s = value(&p, "next_at");
    if (s != NULL) {
        if (!is_hhmm(s)) {
            return bad(&p, "next_at", "HH:MM or HH:MM:SS");
        }
        strcpy(out->next_at, s);
    }
    if ((e = text_field(&p, "alarm", out->alarm, sizeof out->alarm)) != HUB_API_OK) {
        return e;
    }
    s = value(&p, "clock");
    if (s != NULL) {
        if (!is_clock(s)) {
            return bad(&p, "clock", "YYYY-MM-DDTHH:MM:SS[.fff]");
        }
        strcpy(out->clock, s);
    }

    /* The film position for captions (2026-10-07, ADR-0026; control-api.md "The film position"). */
    if ((e = int_field(&p, "film", 1, 4294967295LL, "1..4294967295", &v)) != HUB_API_OK) {
        return e;
    }
    out->film = (uint32_t)v;
    if ((e = int_field(&p, "epoch", 1, 4294967295LL, "1..4294967295", &v)) != HUB_API_OK) {
        return e;
    }
    out->epoch = (uint32_t)v;
    if ((e = int_field(&p, "usb_pos", 0, (long long)HUB_API_CC_USB_POS_MAX, "0..999999999999", &v)) != HUB_API_OK) {
        return e;
    }
    if (value(&p, "usb_pos") != NULL && out->epoch == 0) {
        return bad(&p, "usb_pos", "needs epoch");
    }
    out->usb_pos = (uint64_t)v;
    out->rate = HUB_API_CC_RATE_ONE;
    if (value(&p, "rate") != NULL) {
        if ((e = int_field(&p, "rate", 0, HUB_API_CC_RATE_MAX, "0..524288", &v)) != HUB_API_OK) {
            return e;
        }
        out->rate = (uint32_t)v;
    }
    s = value(&p, "reason");
    out->reason = HUB_API_CC_TICK;
    if (s != NULL) {
        int r = -1;
        for (int i = HUB_API_CC_TICK; i <= HUB_API_CC_STOP; i++) {
            if (strcmp(s, hub_api_cc_reason_name(i)) == 0) {
                r = i;
            }
        }
        if (r < 0) {
            return bad(&p, "reason", "tick, seek, pause, play, film, play_now or stop");
        }
        out->reason = (uint8_t)r;
    }
    return HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* Times                                                                      */
/* ------------------------------------------------------------------------- */

const char *hub_api_np_hms(uint32_t ms, char *buf, size_t len)
{
    const uint32_t s = ms / 1000u;
    snprintf(buf, len, "%lu:%02lu:%02lu", (unsigned long)(s / 3600u), (unsigned long)(s / 60u % 60u),
             (unsigned long)(s % 60u));
    return buf;
}

const char *hub_api_np_timecode(uint32_t position_ms, uint32_t fps_milli, char *buf, size_t len)
{
    if (fps_milli == 0) {
        const uint32_t s = position_ms / 1000u;
        snprintf(buf, len, "%02lu:%02lu:%02lu", (unsigned long)(s / 3600u), (unsigned long)(s / 60u % 60u),
                 (unsigned long)(s % 60u));
        return buf;
    }
    /* The exact rate num/den frames a second: the 1000/1001 rates for 23.976, 29.97, 59.94 (within
     * 0.01 fps, the player's FrameRate.fromFps()), else fps_milli / 1000. */
    const uint32_t nominal = (fps_milli + 500u) / 1000u;
    uint64_t num = fps_milli, den = 1000u;
    const uint64_t ntsc_milli = (uint64_t)nominal * 1000000u / 1001u; /* 23976 for 24 */
    if (fps_milli != nominal * 1000u && fps_milli + 10u >= ntsc_milli && fps_milli <= ntsc_milli + 10u) {
        num = (uint64_t)nominal * 1000u;
        den = 1001u;
    }
    /* frame = floor(position_ms / 1000 * num / den + 0.001) */
    const uint64_t frame = ((uint64_t)position_ms * num + den) / (den * 1000u);
    const uint64_t ff = frame % nominal, total_s = frame / nominal;
    snprintf(buf, len, "%02lu:%02lu:%02lu:%02lu", (unsigned long)(total_s / 3600u),
             (unsigned long)(total_s / 60u % 60u), (unsigned long)(total_s % 60u), (unsigned long)ff);
    return buf;
}

/* ------------------------------------------------------------------------- */
/* The last report, the senders, the journal                                  */
/* ------------------------------------------------------------------------- */

void hub_api_np_init(hub_api_np_t *np)
{
    memset(np, 0, sizeof *np);
}

static uint32_t origin_key(const char *s)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    for (; s != NULL && *s != '\0'; s++) {
        h = (h ^ (unsigned char)*s) * 16777619u;
    }
    return h != 0 ? h : 1u;
}

/* The sender's token bucket: true when it may send now (one report taken from it). */
static bool rate_ok(hub_api_np_t *np, const char *origin, uint64_t now_ms, uint32_t *retry_after_ms)
{
    const uint32_t key = origin_key(origin);
    const uint32_t full = HUB_API_NP_BURST * 1000u;
    hub_api_np_sender_t *s = NULL;
    for (int i = 0; i < HUB_API_NP_SENDERS && s == NULL; i++) {
        if (np->senders[i].key == key) {
            s = &np->senders[i];
        }
    }
    if (s == NULL) { /* a new sender: a free entry, else the least recent one is forgotten */
        s = &np->senders[0];
        for (int i = 1; i < HUB_API_NP_SENDERS && s->key != 0; i++) {
            if (np->senders[i].key == 0 || np->senders[i].last_ms < s->last_ms) {
                s = &np->senders[i];
            }
        }
        *s = (hub_api_np_sender_t){key, full, now_ms};
    }
    const uint64_t elapsed = now_ms > s->last_ms ? now_ms - s->last_ms : 0;
    const uint64_t tokens = s->tokens + elapsed * HUB_API_NP_RATE_PER_S; /* thousandths per ms */
    s->tokens = (uint32_t)(tokens < full ? tokens : full);
    s->last_ms = now_ms;
    if (s->tokens < 1000u) {
        if (retry_after_ms != NULL) {
            *retry_after_ms = (1000u - s->tokens + HUB_API_NP_RATE_PER_S - 1u) / HUB_API_NP_RATE_PER_S;
        }
        return false;
    }
    s->tokens -= 1000u;
    return true;
}

static uint64_t age_of(const hub_api_np_t *np, uint64_t now_ms)
{
    return now_ms > np->at_ms ? now_ms - np->at_ms : 0;
}

/* The position the hub reckons at now_ms (status.now_playing.position_ms). */
static uint32_t position_at(const hub_api_np_t *np, uint64_t now_ms)
{
    const hub_api_np_report_t *r = &np->r;
    if (!r->running) {
        return r->position_ms;
    }
    const uint64_t age = age_of(np, now_ms);
    uint64_t pos = r->position_ms + (age < HUB_API_NP_STALE_MS ? age : HUB_API_NP_STALE_MS);
    const uint32_t end = r->out_ms != 0 ? r->out_ms : r->duration_ms;
    if (end != 0 && pos > end) {
        pos = r->position_ms > end ? r->position_ms : end; /* never past the end, never backwards */
    }
    return (uint32_t)(pos < HUB_API_NP_TIME_MAX_MS ? pos : HUB_API_NP_TIME_MAX_MS);
}

typedef struct {
    hub_api_np_journal_t *jl;
} lines_t;

static char *new_line(lines_t *l)
{
    if (l->jl == NULL || l->jl->n >= 2) {
        return NULL;
    }
    char *b = l->jl->line[l->jl->n++];
    b[0] = '\0';
    return b;
}

/* " 1/5 opening" (the item as the journal names it) or "". */
static void put_item(char *b, size_t len, uint16_t item, uint16_t items, const char *id)
{
    if (id[0] != '\0') {
        const size_t n = strlen(b);
        snprintf(b + n, len - n, " %u/%u %s", (unsigned)item, (unsigned)items, id);
    }
}

static void put_at(char *b, size_t len, uint32_t ms)
{
    char hms[16];
    const size_t n = strlen(b);
    snprintf(b + n, len - n, " at %s", hub_api_np_hms(ms, hms, sizeof hms));
}

/* The title for the journal: 60 bytes at most, cut on a character boundary, '"' as '\''. */
static void put_title(char *b, size_t len, const char *title)
{
    char t[61];
    hub_api_utf8_cut(t, sizeof t, title);
    for (char *c = t; *c != '\0'; c++) {
        if (*c == '"') {
            *c = '\'';
        }
    }
    const size_t n = strlen(b);
    snprintf(b + n, len - n, " \"%s\"", t);
}

static const char *state_words(const hub_api_np_report_t *r)
{
    return r->state == HUB_API_NP_BLACKOUT && r->running ? "blackout (sound on)" : hub_api_np_state_name(r->state);
}

static bool shows_position(const hub_api_np_report_t *r)
{
    return r->item_id[0] != '\0' &&
           (r->state == HUB_API_NP_PLAYING || r->state == HUB_API_NP_PAUSED || r->state == HUB_API_NP_BLACKOUT);
}

hub_api_err_t hub_api_np_report(hub_api_np_t *np, const char *origin, const hub_api_np_report_t *rep,
                                uint64_t now_ms, bool *changed, uint32_t *retry_after_ms, hub_api_np_journal_t *jl)
{
    if (changed != NULL) {
        *changed = false;
    }
    if (retry_after_ms != NULL) {
        *retry_after_ms = 0;
    }
    if (jl != NULL) {
        jl->n = 0;
    }
    if (origin == NULL) {
        origin = "";
    }
    if (!rate_ok(np, origin, now_ms, retry_after_ms)) {
        return HUB_API_ERR_BUSY;
    }
    np->reports++;
    lines_t l = {jl};
    const hub_api_np_report_t *old = np->have ? &np->r : NULL;
    const bool was_stale = old != NULL && age_of(np, now_ms) > HUB_API_NP_STALE_MS;
    const bool other_fresh =
        np->other[0] != '\0' && now_ms >= np->other_ms && now_ms - np->other_ms <= HUB_API_NP_STALE_MS;
    const bool new_sender = old != NULL && strcmp(np->origin, origin) != 0;
    const bool sender_change = new_sender && !other_fresh; /* not while two senders alternate */
    if (was_stale && !np->stale_noted) {
        np->changes++; /* hub_api_np_view() counted the stale spell already: keep its count */
    }

    /* end: the item that started is left */
    if (np->started[0] != '\0' &&
        (strcmp(rep->item_id, np->started) != 0 || rep->state == HUB_API_NP_STOPPED ||
         rep->state == HUB_API_NP_HOLDING || rep->state == HUB_API_NP_OFF)) {
        char *b = new_line(&l);
        if (b != NULL) {
            snprintf(b, HUB_API_NP_JOURNAL_LEN, "now_playing %s: end", origin);
            put_item(b, HUB_API_NP_JOURNAL_LEN, old != NULL ? old->item : 0, old != NULL ? old->items : 0,
                     np->started);
            put_at(b, HUB_API_NP_JOURNAL_LEN, old != NULL ? position_at(np, now_ms) : 0);
        }
        np->started[0] = '\0';
    }

    bool change = old == NULL || was_stale || sender_change || rep->state == HUB_API_NP_OFF;
    if (old != NULL) {
        change = change || old->state != rep->state || old->running != rep->running ||
                 strcmp(old->item_id, rep->item_id) != 0 || strcmp(old->alarm, rep->alarm) != 0 ||
                 strcmp(old->next_title, rep->next_title) != 0 || strcmp(old->next_at, rep->next_at) != 0 ||
                 strcmp(old->show, rep->show) != 0;
    }
    const bool state_change = old == NULL || was_stale || sender_change || old->state != rep->state ||
                              old->running != rep->running || strcmp(old->item_id, rep->item_id) != 0;
    const char *again = was_stale ? "reporting again: " : "";

    if (rep->state == HUB_API_NP_OFF) {
        char *b = new_line(&l);
        if (b != NULL) {
            snprintf(b, HUB_API_NP_JOURNAL_LEN, "now_playing %s: %soff", origin, again);
        }
        const uint32_t reports = np->reports, changes = np->changes + 1u;
        hub_api_np_sender_t senders[HUB_API_NP_SENDERS];
        memcpy(senders, np->senders, sizeof senders);
        hub_api_np_init(np); /* nothing held: status.now_playing is null */
        np->reports = reports;
        np->changes = changes;
        memcpy(np->senders, senders, sizeof senders);
        if (changed != NULL) {
            *changed = true;
        }
        return HUB_API_OK;
    }

    if (np->started[0] == '\0' && rep->running && rep->item_id[0] != '\0') {
        char *b = new_line(&l); /* start */
        if (b != NULL) {
            snprintf(b, HUB_API_NP_JOURNAL_LEN, "now_playing %s: %sstart", origin, again);
            put_item(b, HUB_API_NP_JOURNAL_LEN, rep->item, rep->items, rep->item_id);
            put_title(b, HUB_API_NP_JOURNAL_LEN, rep->title);
            put_at(b, HUB_API_NP_JOURNAL_LEN, rep->position_ms);
        }
        strcpy(np->started, rep->item_id);
    } else if (state_change) {
        char *b = new_line(&l);
        if (b != NULL) {
            snprintf(b, HUB_API_NP_JOURNAL_LEN, "now_playing %s: %s%s", origin, again, state_words(rep));
            put_item(b, HUB_API_NP_JOURNAL_LEN, rep->item, rep->items, rep->item_id);
            if (shows_position(rep)) {
                put_at(b, HUB_API_NP_JOURNAL_LEN, rep->position_ms);
            }
        }
    }

    if (new_sender) {
        snprintf(np->other, sizeof np->other, "%s", np->origin);
        np->other_ms = np->at_ms;
    }
    np->have = true;
    np->stale_noted = false;
    np->r = *rep;
    np->at_ms = now_ms;
    snprintf(np->origin, sizeof np->origin, "%s", origin);
    if (change) {
        np->changes++;
    }
    if (changed != NULL) {
        *changed = change;
    }
    return HUB_API_OK;
}

bool hub_api_np_tick(hub_api_np_t *np, uint64_t now_ms, hub_api_np_journal_t *jl)
{
    if (jl != NULL) {
        jl->n = 0;
    }
    if (!np->have || np->stale_noted || age_of(np, now_ms) <= HUB_API_NP_STALE_MS) {
        return false;
    }
    np->stale_noted = true;
    np->changes++;
    lines_t l = {jl};
    char *b = new_line(&l);
    if (b != NULL) {
        snprintf(b, HUB_API_NP_JOURNAL_LEN, "now_playing %s: not reporting (no report for %u s)", np->origin,
                 (unsigned)(HUB_API_NP_STALE_MS / 1000u));
    }
    return true;
}

bool hub_api_np_view(const hub_api_np_t *np, uint64_t now_ms, hub_api_np_view_t *out)
{
    memset(out, 0, sizeof *out);
    const uint64_t age = age_of(np, now_ms);
    const bool stale = np->have && age > HUB_API_NP_STALE_MS;
    out->reports = np->reports;
    out->changes = np->changes + (stale && !np->stale_noted ? 1u : 0u);
    if (!np->have) {
        return false;
    }
    out->r = np->r;
    snprintf(out->origin, sizeof out->origin, "%s", np->origin);
    if (np->other[0] != '\0' && strcmp(np->other, np->origin) != 0 && now_ms >= np->other_ms &&
        now_ms - np->other_ms <= HUB_API_NP_STALE_MS) {
        snprintf(out->other_origin, sizeof out->other_origin, "%s", np->other);
    }
    out->age_ms = (uint32_t)(age < UINT32_MAX ? age : UINT32_MAX);
    out->stale = stale;
    out->r.position_ms = position_at(np, now_ms);
    if (np->r.state == HUB_API_NP_ARMED) {
        const int64_t c = (int64_t)np->r.countdown_ms - (int64_t)(age < HUB_API_NP_STALE_MS ? age : HUB_API_NP_STALE_MS);
        out->r.countdown_ms = (int32_t)(c > -(int64_t)HUB_API_NP_TIME_MAX_MS ? c : -(int64_t)HUB_API_NP_TIME_MAX_MS);
    }
    const uint32_t end = np->r.out_ms != 0 ? np->r.out_ms : np->r.duration_ms;
    if (np->r.item_id[0] != '\0' && end != 0) {
        out->remaining_known = true;
        out->remaining_ms = end > out->r.position_ms ? end - out->r.position_ms : 0;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* The film title on phones (control-api.md "The film title on phones")       */
/* ------------------------------------------------------------------------- */

/* The states in which the audience is in a film (or about to start one): the item keeps its name. */
static bool names_film(uint8_t state)
{
    return state == HUB_API_NP_PLAYING || state == HUB_API_NP_PAUSED || state == HUB_API_NP_BLACKOUT ||
           state == HUB_API_NP_ARMED;
}

const char *hub_api_np_phone_title(const hub_api_np_t *np, uint64_t now_ms)
{
    if (!np->have || age_of(np, now_ms) > HUB_API_NP_TITLE_KEEP_MS || !names_film(np->r.state) ||
        np->r.item_id[0] == '\0') {
        return "";
    }
    return np->r.title;
}

bool hub_api_np_title_follow(hub_api_np_title_t *t, const hub_api_np_t *np, uint64_t now_ms)
{
    const char *want = hub_api_np_phone_title(np, now_ms);
    if (strcmp(want, t->title) == 0) {
        return false;
    }
    snprintf(t->title, sizeof t->title, "%s", want);
    return true;
}
