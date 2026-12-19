/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "usb_conceal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define BRIDGE_FRAMES_MAX 512u /* the weights below stay in range up to here (8 ms is 384 frames) */
#define LEFT_MIN 8u            /* frames of context before a hole the patch needs (at a stream's start) */

/* Offsets in a ring of depth bytes; off < depth. A division only for steps of a whole ring or more: these run per
 * sample in the USB interrupt. */
static uint32_t ring_add(uint32_t off, uint32_t bytes, uint32_t depth)
{
    if (bytes >= depth) {
        bytes %= depth;
    }
    const uint32_t r = off + bytes;
    return r >= depth ? r - depth : r;
}

static uint32_t ring_sub(uint32_t off, uint32_t bytes, uint32_t depth)
{
    if (bytes >= depth) {
        bytes %= depth;
    }
    return off >= bytes ? off - bytes : off + depth - bytes;
}

/* Bytes from `from` forward to `to`. */
static uint32_t ring_dist(uint32_t from, uint32_t to, uint32_t depth)
{
    return to >= from ? to - from : to + depth - from;
}

static void ring_read(const uint8_t *buf, uint32_t depth, uint32_t off, uint32_t len, uint8_t *dst)
{
    const uint32_t first = len < depth - off ? len : depth - off;
    memcpy(dst, buf + off, first);
    memcpy(dst + first, buf, len - first);
}

static void ring_write(uint8_t *buf, uint32_t depth, uint32_t off, const uint8_t *src, uint32_t len)
{
    const uint32_t first = len < depth - off ? len : depth - off;
    memcpy(buf + off, src, first);
    memcpy(buf, src + first, len - first);
}

void usb_conceal_reset(usb_conceal_t *c)
{
    memset(c, 0, sizeof *c);
}

void usb_conceal_flush(usb_conceal_t *c)
{
    c->n = 0;
    c->cubic += c->n_pend;
    c->n_pend = 0;
    c->written = 0;
    c->gen++;
}

/* The history forgets everything before index k. */
static void drop_before(usb_conceal_t *c, uint32_t k)
{
    if (k == 0) {
        return;
    }
    if (k >= c->n) {
        c->n = 0;
        return;
    }
    memmove(&c->pkt[0], &c->pkt[k], (c->n - k) * sizeof c->pkt[0]);
    c->n -= k;
}

static void pend_drop_first(usb_conceal_t *c)
{
    memmove(&c->pend[0], &c->pend[1], (c->n_pend - 1u) * sizeof c->pend[0]);
    c->n_pend--;
}

void usb_conceal_packet(usb_conceal_t *c, const usb_conceal_fifo_t *f, uint32_t bytes, uint32_t owed)
{
    if (f->depth == 0 || bytes == 0 || bytes > f->depth) {
        c->n = 0;
        return;
    }
    c->written = c->written + bytes < c->written ? UINT32_MAX : c->written + bytes;
    const uint32_t off = ring_sub(f->wr_off, bytes, f->depth);
    if (c->n > 0) {
        const usb_conceal_pkt_t *last = &c->pkt[c->n - 1];
        if (ring_add(last->off, last->bytes, f->depth) != off) {
            c->n = 0; /* something else was written in between (a tick fill) or the FIFO was cleared */
        }
    }
    if (c->n == USB_CONCEAL_HIST) {
        drop_before(c, 1);
    }
    c->pkt[c->n++] = (usb_conceal_pkt_t){.off = off, .bytes = bytes, .owed = owed};
}

/* len bytes at off move up by d bytes in a ring of depth bytes (len + d <= depth), the last ones first, in pieces
 * that are linear at both ends. */
static void ring_move_up(uint8_t *buf, uint32_t depth, uint32_t off, uint32_t len, uint32_t d)
{
    uint32_t left = len;
    while (left > 0) {
        uint32_t s_end = ring_add(off, left, depth);
        uint32_t d_end = ring_add(off, left + d, depth);
        if (s_end == 0) {
            s_end = depth;
        }
        if (d_end == 0) {
            d_end = depth;
        }
        uint32_t piece = left;
        if (piece > s_end) {
            piece = s_end;
        }
        if (piece > d_end) {
            piece = d_end;
        }
        memmove(buf + d_end - piece, buf + s_end - piece, piece);
        left -= piece;
    }
}

/* One sample of the ring as a signed value: 16 bit, or the top 24 bits of 32. */
static int32_t get_sample(const uint8_t *buf, uint32_t depth, uint32_t off, uint32_t sb)
{
    uint32_t u = 0;
    for (uint32_t i = 0; i < sb; i++) {
        u |= (uint32_t)buf[ring_add(off, i, depth)] << (8u * i);
    }
    if (sb == 2) {
        return (int16_t)(uint16_t)u;
    }
    return (int32_t)u / 256; /* the top 24 bits; the low byte (padding) is dropped */
}

static void put_sample(uint8_t *buf, uint32_t depth, uint32_t off, uint32_t sb, int64_t v)
{
    const int64_t lim = sb == 2 ? 32767 : 8388607;
    if (v > lim) {
        v = lim;
    } else if (v < -lim - 1) {
        v = -lim - 1;
    }
    const uint32_t u = sb == 2 ? (uint32_t)(uint16_t)(int16_t)v : (uint32_t)(int32_t)v << 8;
    for (uint32_t i = 0; i < sb; i++) {
        buf[ring_add(off, i, depth)] = (uint8_t)(u >> (8u * i));
    }
}

bool usb_conceal_bridge(uint8_t *buf, uint32_t depth, uint32_t off, uint32_t frames, const usb_conceal_fmt_t *fmt)
{
    const uint32_t sb = fmt->sample_bytes;
    const uint32_t fb = fmt->channels * sb;
    if ((sb != 2 && sb != 4) || fmt->channels == 0 || fmt->channels > USB_CONCEAL_CH_MAX || frames == 0 ||
        frames > BRIDGE_FRAMES_MAX || (uint64_t)(frames + 4u) * fb > depth) {
        return false;
    }
    const uint32_t a1_off = ring_sub(off, 2u * fb, depth);
    const uint32_t a0_off = ring_sub(off, fb, depth);
    const uint32_t b0_off = ring_add(off, frames * fb, depth);
    const uint32_t b1_off = ring_add(b0_off, fb, depth);
    /* Cubic Hermite on t = u / h (u = 1 .. L the hole's samples, h = L + 1: a0 at t = 0, b0 at t = 1), the end
     * slopes in t taken as h x (slope per sample) x c / L, c = min(L, USB_CONCEAL_SLOPE_MAX):
     *   y = a0 + M0 t + (3 (b0 - a0) - 2 M0 - M1) t^2 + (2 (a0 - b0) + M0 + M1) t^3,
     * evaluated per channel as a0 + k1 u + k2 u^2 + k3 u^3 with the k in Q24. One channel at a time and no arrays:
     * this runs on the USB interrupt's stack, which at level 3 it shares with the level-1 interrupt it preempted
     * (round 1's four arrays of 16 x int64 made a 656-byte frame). |M| < 2^30, the k's numerators < 2^56, every
     * term < 2^56 for u <= h. */
    const int64_t L = frames;
    const int64_t h = L + 1;
    const int64_t c = L < USB_CONCEAL_SLOPE_MAX ? L : USB_CONCEAL_SLOPE_MAX;
    const int64_t q = (int64_t)1 << 24;
    for (uint32_t ch = 0; ch < fmt->channels; ch++) {
        const uint32_t s = ch * sb;
        const int64_t a0 = get_sample(buf, depth, ring_add(a0_off, s, depth), sb);
        const int64_t b0 = get_sample(buf, depth, ring_add(b0_off, s, depth), sb);
        const int64_t m0 = a0 - get_sample(buf, depth, ring_add(a1_off, s, depth), sb);
        const int64_t m1 = get_sample(buf, depth, ring_add(b1_off, s, depth), sb) - b0;
        const int64_t M0 = m0 * c * h / L;
        const int64_t M1 = m1 * c * h / L;
        const int64_t k1 = m0 * c * q / L;
        const int64_t k2 = (3 * (b0 - a0) - 2 * M0 - M1) * q / (h * h);
        const int64_t k3 = (2 * (a0 - b0) + M0 + M1) * q / (h * h * h);
        uint32_t at = ring_add(off, s, depth);
        for (int64_t u = 1; u <= L; u++) {
            put_sample(buf, depth, at, sb, a0 + ((k1 * u + k2 * u * u + k3 * u * u * u + q / 2) >> 24));
            at = ring_add(at, fb, depth);
        }
    }
    return true;
}

bool usb_conceal_place(usb_conceal_t *c, const usb_conceal_fifo_t *f, const usb_conceal_fmt_t *fmt,
                       uint32_t n_slots)
{
    const uint32_t fb = fmt->channels * fmt->sample_bytes;
    const uint32_t hole = n_slots * fmt->slot_frames * fb;
    if (n_slots == 0 || hole == 0) {
        return false;
    }
    if ((fmt->sample_bytes != 2 && fmt->sample_bytes != 4) || f->depth == 0) {
        c->old_format++;
        c->n = 0;
        return false;
    }
    /* The newest packet must end where the appended slots begin. */
    if (c->n == 0 || ring_add(c->pkt[c->n - 1].off, c->pkt[c->n - 1].bytes, f->depth) !=
                         ring_sub(f->wr_off, hole, f->depth)) {
        c->old_history++;
        c->n = 0;
        return false;
    }
    /* The hole lies before the oldest packet still owed a slot; the newest when none is. */
    uint32_t k = c->n - 1;
    for (uint32_t i = 0; i < c->n; i++) {
        if (c->pkt[i].owed > 0) {
            k = i;
            break;
        }
    }
    uint32_t tail = 0;
    for (uint32_t i = k; i < c->n; i++) {
        tail += c->pkt[i].bytes;
    }
    if ((uint64_t)tail + hole > f->count) {
        c->old_reader++; /* the reader has taken some of it: leave the copies */
        c->n = 0;
        return false;
    }
    if ((uint64_t)tail + hole + 2u * fb > f->depth || n_slots * fmt->slot_frames > BRIDGE_FRAMES_MAX) {
        c->old_history++;
        c->n = 0;
        return false;
    }
    const uint32_t at = c->pkt[k].off;
    ring_move_up(f->buf, f->depth, at, tail, hole);
    if (!usb_conceal_bridge(f->buf, f->depth, at, n_slots * fmt->slot_frames, fmt)) {
        c->old_format++; /* not reached: the format was checked above */
    }
    uint32_t rest = n_slots;
    for (uint32_t i = k; i < c->n; i++) {
        c->pkt[i].off = ring_add(c->pkt[i].off, hole, f->depth);
        const uint32_t t = c->pkt[i].owed < rest ? c->pkt[i].owed : rest;
        c->pkt[i].owed -= t;
        rest -= t;
    }
    drop_before(c, k); /* the packets before the hole are done with; the chain from pkt[0] stays unbroken */
    c->holes++;
    c->slots += n_slots;
    if (tail > c->moved_max) {
        c->moved_max = tail;
    }

    /* The queue for the reader's patch: holes in the bytes just moved move with them; a hole right behind the last
     * one queued joins it (one patch, with real audio on both sides). */
    c->gen++;
    if (c->n_pend > 0 && c->fmt.channels * c->fmt.sample_bytes != fb) {
        c->cubic += c->n_pend; /* not expected: one format per stream */
        c->n_pend = 0;
    }
    c->fmt = *fmt;
    for (uint32_t i = 0; i < c->n_pend; i++) {
        if (ring_dist(at, c->pend[i].off, f->depth) < tail) {
            c->pend[i].off = ring_add(c->pend[i].off, hole, f->depth);
        }
    }
    const uint32_t frames = n_slots * fmt->slot_frames;
    usb_conceal_hole_t *last = c->n_pend > 0 ? &c->pend[c->n_pend - 1] : NULL;
    if (last != NULL && ring_add(last->off, last->frames * fb, f->depth) == at &&
        last->frames + frames <= USB_CONCEAL_PATCH_MAX) {
        last->frames += frames;
        return true;
    }
    if (c->n_pend == USB_CONCEAL_PEND) {
        pend_drop_first(c);
        c->cubic++;
    }
    c->pend[c->n_pend++] = (usb_conceal_hole_t){
        .off = at, .frames = frames, .before = c->written > tail ? c->written - tail : 0};
    return true;
}

bool usb_conceal_job(usb_conceal_t *c, const usb_conceal_fifo_t *f, usb_conceal_job_t *job)
{
    const uint32_t fb = c->fmt.channels * c->fmt.sample_bytes;
    while (c->n_pend > 0) {
        const usb_conceal_hole_t *h = &c->pend[0];
        const uint32_t hb = h->frames * fb;
        const uint32_t d = f->depth ? ring_dist(h->off, f->wr_off, f->depth) : 0; /* the hole's start to the writer */
        if (f->depth == 0 || fb == 0 || d < hb || d > f->count || h->frames > USB_CONCEAL_PATCH_MAX) {
            pend_drop_first(c); /* the reader got there first (or the FIFO was cleared): the bridge stays */
            c->cubic++;
            continue;
        }
        uint32_t right = (d - hb) / fb;
        if (c->n_pend > 1) { /* real audio only: up to the next hole */
            const uint32_t nd = ring_dist(h->off, c->pend[1].off, f->depth);
            if (nd >= hb && (nd - hb) / fb < right) {
                right = (nd - hb) / fb;
            }
        }
        if (right > USB_CONCEAL_RIGHT) {
            right = USB_CONCEAL_RIGHT;
        }
        if (right < USB_CONCEAL_RIGHT_MIN) {
            return false; /* the packets after it are still on their way */
        }
        uint32_t left = h->before / fb;
        if (left > USB_CONCEAL_LEFT) {
            left = USB_CONCEAL_LEFT;
        }
        /* The context must stay clear of the writer while the patch is computed (0.1-0.3 ms): an eighth of the FIFO
         * (1.3 ms of the 16-channel card's packets) between the writer and the oldest byte read. */
        const uint32_t room = f->depth - f->depth / 8u;
        if (d >= room) {
            left = 0;
        } else if (left * fb > room - d) {
            left = (room - d) / fb;
        }
        if (left < LEFT_MIN) {
            pend_drop_first(c);
            c->cubic++;
            continue;
        }
        *job = (usb_conceal_job_t){.off = h->off, .frames = h->frames, .left = left, .right = right, .gen = c->gen,
                                   .fmt = c->fmt};
        return true;
    }
    return false;
}

bool usb_conceal_commit(usb_conceal_t *c, const usb_conceal_fifo_t *f, const usb_conceal_job_t *job,
                        const usb_conceal_work_t *w)
{
    if (c->n_pend == 0 || c->gen != job->gen || c->pend[0].off != job->off || c->pend[0].frames != job->frames) {
        c->retried++; /* something moved: usb_conceal_job() takes it again */
        return false;
    }
    const uint32_t hb = job->frames * job->fmt.channels * job->fmt.sample_bytes;
    const uint32_t d = f->depth ? ring_dist(job->off, f->wr_off, f->depth) : 0;
    pend_drop_first(c);
    if (f->depth == 0 || d < hb || d > f->count) {
        c->cubic++;
        return false;
    }
    ring_write(f->buf, f->depth, job->off, w->patch, hb);
    c->patched++;
    return true;
}

/* ---- the patch (the reader's task, floating point) ---- */

static float raw_sample(const uint8_t *p, uint32_t sb)
{
    if (sb == 2) {
        return (float)(int16_t)(uint16_t)(p[0] | (uint32_t)p[1] << 8);
    }
    const uint32_t u = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return (float)((int32_t)u / 256);
}

static void raw_put(uint8_t *p, uint32_t sb, float v)
{
    const float lim = sb == 2 ? 32767.0f : 8388607.0f;
    if (v > lim) {
        v = lim;
    } else if (v < -lim - 1.0f) {
        v = -lim - 1.0f;
    }
    const int32_t i = (int32_t)lrintf(v);
    const uint32_t u = sb == 2 ? (uint32_t)(uint16_t)(int16_t)i : (uint32_t)i << 8;
    for (uint32_t b = 0; b < sb; b++) {
        p[b] = (uint8_t)(u >> (8u * b));
    }
}

/* x[i] x[j] summed over a segment's rows: R(i, j) = sum over n in [s + p, e) of x[n - i] x[n - j], stored for
 * i <= j. */
static float rget(const usb_conceal_work_t *w, uint32_t i, uint32_t j)
{
    return i <= j ? w->r[i][j] : w->r[j][i];
}

/* The predictor of order p that fits both segments of x best, forward and backward (the modified covariance
 * method: least squares over every sample with p samples before it in its segment, and the same reversed). Unlike
 * Burg's method it has no frequency bias on a short tone: a sinusoid satisfies x[n] = 2 cos(w) x[n - 1] - x[n - 2]
 * exactly, and the fit finds that from a few periods' samples (Burg's first reflection coefficient misses it by
 * about 1/(N sin w): 9 % of a 1900 Hz tone's amplitude after 12 samples, measured). A ridge of 1e-5 of the
 * signal's power on the diagonal keeps a pure tone's system (rank 2 at order 16) solvable in float and steers it
 * to the smallest predictor, whose extra zeros lie inside the unit circle. w->a[0..p] the error filter (a[0] = 1);
 * the matrices in w too (2.6 KB: never on the reader's stack). Returns the residual power per sample, negative
 * when there is nothing to fit or the system is not positive. */
static float fit(const float *x, const uint32_t seg[2][2], uint32_t p, usb_conceal_work_t *w)
{
    float(*const r)[USB_CONCEAL_ORDER + 1u] = w->r;
    float(*const q)[USB_CONCEAL_ORDER + 1u] = w->q;
    float(*const l)[USB_CONCEAL_ORDER] = w->l;
    float *const y = w->y;
    float *const a = w->a;
    memset(w->r, 0, sizeof w->r);
    uint32_t rows = 0;
    for (int s = 0; s < 2; s++) {
        const uint32_t s0 = seg[s][0] + p;
        const uint32_t e = seg[s][1];
        if (e <= s0) {
            continue;
        }
        rows += e - s0;
        /* row 0 by sums, the rest along each diagonal: R(i + 1, j + 1) = R(i, j) + the row the window gains at
         * its start - the one it loses at its end */
        for (uint32_t d = 0; d <= p; d++) {
            float v = 0.0f;
            for (uint32_t n = s0; n < e; n++) {
                v += x[n] * x[n - d];
            }
            r[0][d] += v;
            for (uint32_t i = 0; i + d < p; i++) {
                v += x[s0 - 1u - i] * x[s0 - 1u - i - d] - x[e - 1u - i] * x[e - 1u - i - d];
                r[i + 1u][i + 1u + d] += v;
            }
        }
    }
    if (rows == 0) {
        return -1.0f;
    }
    /* forward + backward: Q(i, j) = R(i, j) + R(p - i, p - j); the normal equations Q[1..p][1..p] a = -Q[1..p][0]
     * by Cholesky, in place in q */
    for (uint32_t i = 0; i <= p; i++) {
        for (uint32_t j = 0; j <= p; j++) {
            q[i][j] = rget(w, i, j) + rget(w, p - i, p - j);
        }
    }
    const float ridge = 1e-5f * q[0][0];
    for (uint32_t i = 0; i < p; i++) {
        for (uint32_t j = 0; j <= i; j++) {
            float sum = q[i + 1u][j + 1u] + (i == j ? ridge : 0.0f);
            for (uint32_t k = 0; k < j; k++) {
                sum -= l[i][k] * l[j][k];
            }
            if (i == j) {
                if (!(sum > 0.0f)) {
                    return -1.0f;
                }
                l[i][i] = sqrtf(sum);
            } else {
                l[i][j] = sum / l[j][j];
            }
        }
    }
    for (uint32_t i = 0; i < p; i++) { /* L y = -q */
        float sum = -q[i + 1u][0];
        for (uint32_t k = 0; k < i; k++) {
            sum -= l[i][k] * y[k];
        }
        y[i] = sum / l[i][i];
    }
    for (uint32_t i = p; i-- > 0;) { /* L^T a = y */
        float sum = y[i];
        for (uint32_t k = i + 1u; k < p; k++) {
            sum -= l[k][i] * a[k + 1u];
        }
        a[i + 1u] = sum / l[i][i];
    }
    a[0] = 1.0f;
    float err = 0.0f; /* a^T Q a over both directions' rows */
    for (uint32_t i = 0; i <= p; i++) {
        for (uint32_t j = 0; j <= p; j++) {
            err += a[i] * q[i][j] * a[j];
        }
    }
    return err > 0.0f ? err / (float)(2u * rows) : 0.0f;
}

/* A small uniform noise in [-1, 1): the predictor's residual added back, so noise and music keep their level. */
static float noise(uint32_t *st)
{
    *st = *st * 1664525u + 1013904223u;
    return (float)(int32_t)*st * (1.0f / 2147483648.0f);
}

/* Both runs through the hole x[nl, nl + L) with the error filter a of order p: the past forward (into yf), the
 * future backward with the same predictor reversed (into x). The residual's noise, g, fades in and out over the
 * hole (a parabola: none at its ends, so neither end steps). Returns the largest |value| either run reached. */
static float extend(float *x, float *yf, uint32_t nl, uint32_t L, uint32_t p, const float *a, float g, uint32_t seed)
{
    uint32_t st = seed;
    float top = 0.0f;
    const float inv = 1.0f / (float)(L + 1u);
    for (uint32_t n = nl; n < nl + L; n++) { /* x[n] = -sum a[i] x[n - i] + residual */
        const float t = (float)(n - nl + 1u) * inv;
        float y = 4.0f * t * (1.0f - t) * g * noise(&st);
        for (uint32_t i = 1; i <= p; i++) {
            y -= a[i] * x[n - i];
        }
        x[n] = y;
        top = fabsf(y) > top ? fabsf(y) : top;
    }
    memcpy(yf, x + nl, L * sizeof x[0]);
    for (uint32_t n = nl + L; n-- > nl;) { /* x[n] = -sum a[i] x[n + i] + residual */
        const float t = (float)(n - nl + 1u) * inv;
        float y = 4.0f * t * (1.0f - t) * g * noise(&st);
        for (uint32_t i = 1; i <= p; i++) {
            y -= a[i] * x[n + i];
        }
        x[n] = y;
        top = fabsf(y) > top ? fabsf(y) : top;
    }
    return top;
}

void usb_conceal_synth(const uint8_t *buf, uint32_t depth, const usb_conceal_job_t *job, usb_conceal_work_t *w)
{
    const uint32_t sb = job->fmt.sample_bytes;
    const uint32_t nch = job->fmt.channels;
    const uint32_t fb = nch * sb;
    const uint32_t L = job->frames;
    const uint32_t nl = job->left;
    const uint32_t nr = job->right;
    ring_read(buf, depth, ring_sub(job->off, nl * fb, depth), nl * fb, w->raw);
    ring_read(buf, depth, ring_add(job->off, L * fb, depth), nr * fb, w->raw + nl * fb);
    ring_read(buf, depth, job->off, L * fb, w->patch); /* the bridge: what a channel keeps if its fit fails */
    uint32_t p = USB_CONCEAL_ORDER;
    p = p < nr ? p : nr;                      /* the backward run starts from p frames after the hole */
    p = p < nl / 3u ? p : (nl / 3u > 2u ? nl / 3u : 2u); /* and the fit has 2 rows per coefficient at least */
    float *const x = w->x; /* left [0, nl), the hole [nl, nl + L), right [nl + L, nl + L + nr) */
    const uint32_t seg[2][2] = {{0, nl}, {nl + L, nl + L + nr}};
    /* the cross-fade: a raised cosine, all forward at the hole's start, all backward at its end */
    for (uint32_t i = 0; i < L; i++) {
        w->wf[i] = 0.5f + 0.5f * cosf(3.14159265f * (float)(i + 1u) / (float)(L + 1u));
    }
    for (uint32_t ch = 0; ch < nch; ch++) {
        float peak = 0.0f;
        for (uint32_t i = 0; i < nl + nr; i++) {
            const float v = raw_sample(w->raw + i * fb + ch * sb, sb);
            x[i < nl ? i : i + L] = v;
            peak = fabsf(v) > peak ? fabsf(v) : peak;
        }
        float *const a = w->a;
        const float err = p > 0 ? fit(x, seg, p, w) : -1.0f;
        if (err < 0.0f) {
            continue; /* silence or too little context: the bridge stays */
        }
        const float g = sqrtf(3.0f * err); /* a uniform noise of the residual's power */
        const float lim = 1.5f * peak + 1.0f;
        const uint32_t seed = 0x9E3779B9u ^ (job->off + 977u * ch);
        if (extend(x, w->yf, nl, L, p, a, g, seed) > lim) {
            /* It grew: a fit with a zero outside the unit circle (least squares, unlike Burg's method, does not rule
             * that out; the host tests' 8 ms hole in the vibrato voice does it). Once more with its poles pulled in
             * (a[i] x gamma^i), then the bridge stays. */
            const float gamma = 1.0f - 4.0f / (float)(L + 8u);
            float gi = 1.0f;
            for (uint32_t i = 1; i <= p; i++) {
                gi *= gamma;
                a[i] *= gi;
            }
            if (extend(x, w->yf, nl, L, p, a, g, seed) > lim) {
                continue;
            }
        }
        /* The two cross-faded, within half again the context's peak. */
        for (uint32_t i = 0; i < L; i++) {
            float y = w->wf[i] * w->yf[i] + (1.0f - w->wf[i]) * x[nl + i];
            y = y > lim ? lim : y < -lim ? -lim : y;
            raw_put(w->patch + i * fb + ch * sb, sb, y);
        }
    }
}

int usb_conceal_format(const usb_conceal_t *now, const usb_conceal_t *prev, char *buf, size_t n)
{
    return snprintf(buf, n,
                    "; in place %" PRIu32 " holes %" PRIu32 " slots (moved max %" PRIu32 " B), old order %" PRIu32
                    " reader + %" PRIu32 " history + %" PRIu32 " format; waveform %" PRIu32 ", cubic %" PRIu32
                    " (retried %" PRIu32 ")",
                    now->holes - prev->holes, now->slots - prev->slots, now->moved_max,
                    now->old_reader - prev->old_reader, now->old_history - prev->old_history,
                    now->old_format - prev->old_format, now->patched - prev->patched, now->cubic - prev->cubic,
                    now->retried - prev->retried);
}
