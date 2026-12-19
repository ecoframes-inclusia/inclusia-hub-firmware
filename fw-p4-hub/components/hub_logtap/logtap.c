/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_logtap core (docs/storage.md "Log tap"): parses what the log prints into lines and keeps them
 * in two regions of one memory block:
 *   - the head: the first lines of the boot, kept until the next boot (never overwritten);
 *   - the ring: every line, the oldest dropped when a new one needs room.
 * A line is one record [seq u32][ms u32][level u8][tag length u8][msg length u16][tag][msg], padded to
 * 4 bytes, never split at the end of the ring (a PAD marker sends the reader back to the start). A
 * checkpoint every CP_EVERY lines lets a reader find a line by seq in at most CP_EVERY steps, so every
 * critical section stays short: one record copy plus a few header reads.
 *
 * Plain C: the same file runs in the firmware (lock = a critical section) and in the host tests
 * (lock = a mutex, so ThreadSanitizer sees it).
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "hub_logtap.h"
#include "logtap_core.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOCK()   portENTER_CRITICAL_SAFE(&s_mux)
#define UNLOCK() portEXIT_CRITICAL_SAFE(&s_mux)
#else
#include <pthread.h>
static pthread_mutex_t s_mux = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&s_mux)
#define UNLOCK() pthread_mutex_unlock(&s_mux)
#endif

#define REC_HDR  12u
#define REC_MAX  ((REC_HDR + HUB_LOGTAP_TAG_MAX + HUB_LOGTAP_MSG_MAX + 3u) & ~3u)
#define CP_EVERY 32u
#define PAD_SEQ  0xFFFFFFFFu

_Static_assert(LOGTAP_RING_MIN >= 2 * REC_MAX, "a ring must hold two of the longest records");
_Static_assert(LOGTAP_FMT_BUFS <= 32, "one bit per format buffer");

typedef struct {
    uint8_t *buf;
    uint32_t cap;         /* bytes, a multiple of 4 */
    uint64_t wr, rd;      /* virtual byte positions (buf[pos % cap]): next write, oldest record */
    uint32_t first, next; /* the records held are seq first..next-1 */
    uint64_t *cp;         /* cp[(seq / CP_EVERY) % n_cp] = position of line seq, seq % CP_EVERY == 0 */
    uint32_t n_cp;
    bool ring;            /* false: the head, which stops taking lines when full */
    bool full;
} region_t;

typedef struct {
    uint32_t ms;
    char level;
    const char *tag;
    uint32_t tl;
    const char *msg;
    uint32_t ml;
} rec_in_t;

static struct {
    region_t head, ring;
    uint32_t dropped, cut;
    uint32_t (*now_ms)(void);
} s;

static atomic_bool s_ready;
static atomic_uint s_busy; /* one bit per format buffer */
static char s_fmt[LOGTAP_FMT_BUFS][LOGTAP_FMT_LEN];

/* ---- memory ---- */

static uint32_t cp_count(uint32_t cap)
{
    return cap / (REC_HDR * CP_EVERY) + 2u;
}

size_t logtap_mem_size(uint32_t ring_bytes, uint32_t head_bytes)
{
    ring_bytes &= ~3u;
    head_bytes &= ~3u;
    return (size_t)(cp_count(ring_bytes) + cp_count(head_bytes)) * sizeof(uint64_t) + ring_bytes + head_bytes;
}

static uint32_t clock_zero(void)
{
    return 0;
}

bool logtap_init(void *mem, uint32_t ring_bytes, uint32_t head_bytes)
{
    ring_bytes &= ~3u;
    head_bytes &= ~3u;
    if (mem == NULL || ring_bytes < LOGTAP_RING_MIN) {
        return false;
    }
    atomic_store(&s_ready, false);
    LOCK();
    uint64_t *cps = mem;
    s.ring = (region_t){.cp = cps, .n_cp = cp_count(ring_bytes), .cap = ring_bytes, .ring = true};
    s.head = (region_t){.cp = cps + s.ring.n_cp, .n_cp = cp_count(head_bytes), .cap = head_bytes};
    s.ring.buf = (uint8_t *)(s.head.cp + s.head.n_cp);
    s.head.buf = s.ring.buf + ring_bytes;
    s.head.full = head_bytes == 0;
    s.dropped = 0;
    s.cut = 0;
    if (s.now_ms == NULL) {
        s.now_ms = clock_zero;
    }
    UNLOCK();
    atomic_store(&s_ready, true);
    return true;
}

void logtap_reset(void)
{
    atomic_store(&s_ready, false);
    LOCK();
    s.head = (region_t){0};
    s.ring = (region_t){0};
    s.dropped = 0;
    s.cut = 0;
    UNLOCK();
}

void logtap_set_clock(uint32_t (*now_ms)(void))
{
    LOCK();
    s.now_ms = now_ms != NULL ? now_ms : clock_zero;
    UNLOCK();
}

/* ---- records ---- */

static uint32_t rec_len(uint32_t tl, uint32_t ml)
{
    return (REC_HDR + tl + ml + 3u) & ~3u;
}

static uint8_t *at(const region_t *r, uint64_t pos)
{
    return r->buf + (size_t)(pos % r->cap);
}

static uint32_t seq_at(const region_t *r, uint64_t pos)
{
    uint32_t v;
    memcpy(&v, at(r, pos), sizeof v);
    return v;
}

static uint32_t len_at(const region_t *r, uint64_t pos)
{
    const uint8_t *p = at(r, pos);
    uint16_t ml;
    memcpy(&ml, p + 10, sizeof ml);
    return rec_len(p[9], ml);
}

static void drop_oldest(region_t *r)
{
    if (seq_at(r, r->rd) == PAD_SEQ) {
        r->rd += r->cap - r->rd % r->cap;
        return;
    }
    r->rd += len_at(r, r->rd);
    r->first++;
}

/* Called with the lock held. Returns false when the head is full. */
static bool region_put(region_t *r, const rec_in_t *in)
{
    uint32_t len = rec_len(in->tl, in->ml);
    if (!r->ring) {
        if (r->full || r->wr + len > r->cap) {
            r->full = true;
            return false;
        }
    } else {
        uint32_t room = r->cap - (uint32_t)(r->wr % r->cap);
        uint32_t pad = room < len ? room : 0;
        while (r->wr + pad + len - r->rd > r->cap) {
            drop_oldest(r);
        }
        if (pad != 0) {
            uint32_t marker = PAD_SEQ;
            memcpy(at(r, r->wr), &marker, sizeof marker);
            r->wr += pad;
        }
    }
    if (r->next % CP_EVERY == 0) {
        r->cp[(r->next / CP_EVERY) % r->n_cp] = r->wr;
    }
    uint8_t *p = at(r, r->wr);
    uint16_t ml = (uint16_t)in->ml;
    memcpy(p, &r->next, 4);
    memcpy(p + 4, &in->ms, 4);
    p[8] = (uint8_t)in->level;
    p[9] = (uint8_t)in->tl;
    memcpy(p + 10, &ml, 2);
    memcpy(p + REC_HDR, in->tag, in->tl);
    memcpy(p + REC_HDR + in->tl, in->msg, in->ml);
    r->wr += len;
    r->next++;
    return true;
}

/* Position of line seq, first <= seq < next; lock held. */
static uint64_t region_find(const region_t *r, uint32_t seq)
{
    uint32_t n = seq - seq % CP_EVERY;
    uint64_t pos = r->rd;
    if (n >= r->first) {
        pos = r->cp[(n / CP_EVERY) % r->n_cp];
    } else {
        n = r->first;
    }
    for (;;) {
        if (seq_at(r, pos) == PAD_SEQ) {
            pos += r->cap - pos % r->cap;
            continue;
        }
        if (n == seq) {
            return pos;
        }
        pos += len_at(r, pos);
        n++;
    }
}

static void rec_load(const region_t *r, uint64_t pos, hub_logtap_line_t *out)
{
    const uint8_t *p = at(r, pos);
    uint16_t ml;
    memcpy(&out->seq, p, 4);
    memcpy(&out->ms, p + 4, 4);
    memcpy(&ml, p + 10, 2);
    out->level = (char)p[8];
    memcpy(out->tag, p + REC_HDR, p[9]);
    out->tag[p[9]] = '\0';
    memcpy(out->msg, p + REC_HDR + p[9], ml);
    out->msg[ml] = '\0';
}

/* ---- parsing what the log prints ---- */

/* Length of str[0..n) cut to at most max bytes without splitting a UTF-8 character. */
static size_t utf8_cut(const char *str, size_t n, size_t max)
{
    if (n <= max) {
        return n;
    }
    size_t k = max;
    while (k > 0 && ((unsigned char)str[k] & 0xC0u) == 0x80u) {
        k--;
    }
    return k;
}

/* Length of str[0..n) without an incomplete UTF-8 character at its end (a truncated output). */
static size_t utf8_whole(const char *str, size_t n)
{
    for (size_t back = 1; back <= 4 && back <= n; back++) {
        unsigned char c = (unsigned char)str[n - back];
        if ((c & 0xC0u) == 0x80u) {
            continue; /* a continuation byte: look further back for its lead byte */
        }
        size_t need = c >= 0xF0u ? 4 : c >= 0xE0u ? 3 : c >= 0xC0u ? 2 : 1;
        return need > back ? n - back : n;
    }
    return n;
}

/* In place: drop ANSI escape sequences (colours), control characters become spaces, no trailing
 * spaces. Returns the new length. */
static size_t clean_line(char *p, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == 0x1B && i + 1 < n && p[i + 1] == '[') {
            i += 2;
            while (i < n && !((unsigned char)p[i] >= 0x40 && (unsigned char)p[i] <= 0x7E)) {
                i++;
            }
            continue; /* i is on the final byte, skipped by the loop */
        }
        p[o++] = (char)(c < 0x20 || c == 0x7F ? ' ' : c);
    }
    while (o > 0 && p[o - 1] == ' ') {
        o--;
    }
    return o;
}

/* "L (1234) tag: msg": ESP-IDF's log v1 format. The "(...)" may hold a clock time
 * (CONFIG_LOG_TIMESTAMP_SOURCE_SYSTEM); then the line gets the tap's clock. */
static bool parse_line(const char *p, size_t n, rec_in_t *out)
{
    if (n < 5 || strchr("EWIDV", p[0]) == NULL || p[0] == '\0' || p[1] != ' ' || p[2] != '(') {
        return false;
    }
    size_t i = 3;
    uint64_t v = 0;
    bool digits = true;
    while (i < n && p[i] != ')' && i < 3 + 24) {
        if (p[i] >= '0' && p[i] <= '9') {
            v = v * 10u + (uint64_t)(p[i] - '0');
        } else {
            digits = false;
        }
        i++;
    }
    if (i == 3 || i + 1 >= n || p[i] != ')' || p[i + 1] != ' ') {
        return false;
    }
    size_t t = i + 2;
    size_t e = t;
    while (e < n && !(p[e] == ':' && (e + 1 == n || p[e + 1] == ' '))) {
        e++;
    }
    if (e >= n) {
        return false;
    }
    out->level = p[0];
    out->ms = digits && i - 3 <= 10 && v <= UINT32_MAX ? (uint32_t)v : s.now_ms();
    out->tag = p + t;
    out->tl = (uint32_t)utf8_cut(p + t, e - t, HUB_LOGTAP_TAG_MAX);
    size_t m = e + 1 < n ? e + 2 : n;
    out->msg = p + m;
    out->ml = (uint32_t)(n - m);
    return true;
}

/* One log output (one or more lines) in t[0..n), which may be changed. */
static void take_output(char *t, size_t n, bool truncated)
{
    rec_in_t cur = {.level = 'I', .tag = "", .tl = 0, .ms = s.now_ms()};
    char *p = t;
    char *end = t + n;
    while (p < end) {
        char *nl = memchr(p, '\n', (size_t)(end - p));
        char *le = nl != NULL ? nl : end;
        size_t ll = (size_t)(le - p);
        bool cut = false;
        if (nl == NULL && truncated) {
            ll = utf8_whole(p, ll);
            cut = true;
        }
        ll = clean_line(p, ll);
        if (ll > 0) {
            rec_in_t rec;
            if (parse_line(p, ll, &rec)) {
                cur = rec; /* the lines after it in the same output inherit its level, ms and tag */
            } else {
                rec = cur;
                rec.msg = p;
                rec.ml = (uint32_t)ll;
            }
            if (rec.ml > HUB_LOGTAP_MSG_MAX) {
                rec.ml = (uint32_t)utf8_cut(rec.msg, rec.ml, HUB_LOGTAP_MSG_MAX);
                cut = true;
            }
            LOCK();
            if (s.ring.buf != NULL) {
                (void)region_put(&s.head, &rec);
                (void)region_put(&s.ring, &rec);
                s.cut += cut ? 1u : 0u;
            }
            UNLOCK();
        }
        p = le + 1;
    }
}

int logtap_fmt_claim(void)
{
    unsigned busy = atomic_load(&s_busy);
    for (;;) {
        int b = 0;
        while (b < LOGTAP_FMT_BUFS && (busy & (1u << b)) != 0) {
            b++;
        }
        if (b == LOGTAP_FMT_BUFS) {
            return -1;
        }
        if (atomic_compare_exchange_weak(&s_busy, &busy, busy | (1u << b))) {
            return b;
        }
    }
}

void logtap_fmt_release(int buf)
{
    atomic_fetch_and(&s_busy, ~(1u << buf));
}

void logtap_vwrite(const char *fmt, va_list ap)
{
    if (!atomic_load(&s_ready)) {
        return;
    }
    int b = logtap_fmt_claim();
    if (b < 0) {
        LOCK();
        s.dropped++;
        UNLOCK();
        return;
    }
    int n = vsnprintf(s_fmt[b], LOGTAP_FMT_LEN, fmt, ap);
    if (n > 0) {
        bool truncated = n >= LOGTAP_FMT_LEN;
        take_output(s_fmt[b], truncated ? LOGTAP_FMT_LEN - 1 : (size_t)n, truncated);
    }
    logtap_fmt_release(b);
}

/* ---- public reading side (hub_logtap.h) ---- */

bool hub_logtap_started(void)
{
    return atomic_load(&s_ready);
}

uint32_t hub_logtap_end_seq(void)
{
    LOCK();
    uint32_t end = s.ring.next;
    UNLOCK();
    return end;
}

uint32_t hub_logtap_tail_seq(uint32_t n)
{
    LOCK();
    uint32_t end = s.ring.next;
    uint32_t start = end > n ? end - n : 0;
    if (start < s.ring.first) {
        start = s.ring.first;
    }
    UNLOCK();
    return start;
}

bool hub_logtap_read(uint32_t *cursor, hub_logtap_line_t *out)
{
    uint32_t seq = *cursor;
    uint32_t lost = 0;
    LOCK();
    if (s.ring.buf == NULL || seq >= s.ring.next) {
        UNLOCK();
        return false;
    }
    const region_t *r = &s.ring;
    if (seq < s.ring.first) {
        if (seq < s.head.next) {
            r = &s.head;
        } else {
            lost = s.ring.first - seq;
            seq = s.ring.first;
        }
    }
    rec_load(r, region_find(r, seq), out);
    UNLOCK();
    out->lost = lost;
    *cursor = out->seq + 1;
    return true;
}

size_t hub_logtap_line_text(const hub_logtap_line_t *line, char *buf, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    size_t n = 0;
    int w;
    if (line->lost != 0) {
        w = snprintf(buf, cap, "# %lu line(s) not kept: the hub keeps the first and the last lines of a boot\n",
                     (unsigned long)line->lost);
        n = w < 0 ? 0 : (size_t)w < cap ? (size_t)w : cap - 1;
    }
    if (line->tag[0] != '\0') {
        w = snprintf(buf + n, cap - n, "%c (%lu) %s: %s\n", line->level, (unsigned long)line->ms, line->tag, line->msg);
    } else {
        w = snprintf(buf + n, cap - n, "%s\n", line->msg);
    }
    n += w < 0 ? 0 : (size_t)w < cap - n ? (size_t)w : cap - n - 1;
    return n;
}

void hub_logtap_get_stats(hub_logtap_stats_t *out)
{
    LOCK();
    *out = (hub_logtap_stats_t){
        .started = s.ring.buf != NULL,
        .lines = s.ring.next,
        .first_kept = s.ring.first,
        .head_lines = s.head.next,
        .dropped = s.dropped,
        .cut = s.cut,
        .ring_bytes = s.ring.cap,
        .head_bytes = s.head.cap,
    };
    UNLOCK();
}
