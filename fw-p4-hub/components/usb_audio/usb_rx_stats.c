/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "usb_rx_stats.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define RATE_HZ 48000u

/* A High-Speed packet slot of n microframes, for the log: the 1 ms card (8), the 16-channel card (2). */
static const char *hs_slot(uint32_t microframes)
{
    switch (microframes) {
    case 2:
        return "250 us";
    case 4:
        return "500 us";
    case 8:
        return "1 ms";
    default:
        return "packet";
    }
}

void usb_rx_stats_init(usb_rx_stats_t *st, uint32_t frame_bytes, bool high_speed, uint32_t sofs_per_packet)
{
    memset(st, 0, sizeof *st);
    st->frame_bytes = frame_bytes ? frame_bytes : 1;
    st->sof_per_s = high_speed ? 8000u : 1000u;
    st->sofs_per_packet = sofs_per_packet ? sofs_per_packet : 1;
    st->nominal_frames = RATE_HZ / st->sof_per_s * st->sofs_per_packet;
    st->sof_mod = high_speed ? 16384u : 2048u;
    st->late_us = 2u * st->sofs_per_packet * 1000000u / st->sof_per_s;
}

uint32_t usb_rx_stats_packet(usb_rx_stats_t *st, uint32_t bytes, uint32_t sof, int64_t t_us, uint32_t flags)
{
    sof %= st->sof_mod;
    const int64_t us_per_sof = (int64_t)(1000000u / st->sof_per_s);
    if (st->have_prev && (sof + st->sof_mod - st->prev_sof) % st->sof_mod > st->sof_mod / 2u &&
        t_us - st->prev_t_us < (int64_t)(st->sof_mod / 2u) * us_per_sof) {
        /* read before the last packet's number (usb_rx_stats.h): the last one plus the hub's time since */
        const int64_t dt = t_us > st->prev_t_us ? t_us - st->prev_t_us : 0;
        sof = (st->prev_sof + (uint32_t)((dt + us_per_sof / 2) / us_per_sof)) % st->sof_mod;
        st->read_back++;
    }
    st->packets++;
    const uint32_t n = bytes / st->frame_bytes;
    st->frames += n;
    if (bytes % st->frame_bytes) {
        st->partial++;
    } else if (n == 0) {
        st->empty++;
    } else if (n == st->nominal_frames) {
        st->size_nominal++;
    } else if (n == st->nominal_frames + 1) {
        st->size_more++;
    } else if (n + 1 == st->nominal_frames) {
        st->size_less++;
    } else {
        st->size_other++;
    }
    if (flags & USB_RX_FLAG_RXFIFO_DROP) {
        st->rxfifo_drops++;
    }
    if (flags & USB_RX_FLAG_INCOMPLETE) {
        st->incomplete++;
    }
    if (st->have_prev) {
        const uint32_t step = (sof + st->sof_mod - st->prev_sof) % st->sof_mod;
        st->steps++;
        st->step_frames += n;
        st->sof_elapsed += step;
        if (step > st->gap_max) {
            st->gap_max = step;
        }
        if (step == 0) {
            st->caught_up++;
        }
        const int64_t dt = t_us - st->prev_t_us;
        st->span_us += dt;
        if (dt > (int64_t)st->isr_gap_max_us) {
            st->isr_gap_max_us = dt > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)dt;
        }
        if (dt > (int64_t)st->late_us) {
            st->isr_late++;
        }
    }
    st->have_prev = true;
    st->prev_sof = sof;
    st->prev_t_us = t_us;
    return sof;
}

void usb_rx_stats_feedback(usb_rx_stats_t *st, bool read)
{
    if (read) {
        st->fb_read++;
    } else {
        st->fb_unread++;
    }
}

void usb_rx_stats_take(usb_rx_stats_t *st, usb_rx_stats_t *out)
{
    *out = *st;
    const usb_rx_stats_t keep = *st;
    usb_rx_stats_init(st, keep.frame_bytes, keep.sof_per_s == 8000u, keep.sofs_per_packet);
    st->have_prev = keep.have_prev;
    st->prev_sof = keep.prev_sof;
    st->prev_t_us = keep.prev_t_us;
}

uint32_t usb_rx_stats_missed(const usb_rx_stats_t *w)
{
    const uint32_t slots = w->sof_elapsed / w->sofs_per_packet;
    return slots > w->steps ? slots - w->steps : 0;
}

double usb_rx_stats_rate_bus(const usb_rx_stats_t *w)
{
    if (w->sof_elapsed < w->sof_per_s / 10u) {
        return 0.0; /* under 0.1 s */
    }
    return (double)w->step_frames * (double)w->sof_per_s / (double)w->sof_elapsed;
}

double usb_rx_stats_rate_hub(const usb_rx_stats_t *w)
{
    if (w->span_us < 100000) {
        return 0.0;
    }
    return (double)w->step_frames * 1e6 / (double)w->span_us;
}

static long ppm(double hz)
{
    const double p = (hz / (double)RATE_HZ - 1.0) * 1e6;
    return (long)(p < 0 ? p - 0.5 : p + 0.5);
}

int usb_rx_stats_format(const usb_rx_stats_t *w, double fb_hz, char *buf, size_t n)
{
    const double hub = usb_rx_stats_rate_hub(w);
    const double bus = usb_rx_stats_rate_bus(w);
    char uf[16];
    if (w->sofs_per_packet > 1u) {
        snprintf(uf, sizeof uf, "%s slots", hs_slot(w->sofs_per_packet));
    } else {
        snprintf(uf, sizeof uf, "%s", w->sof_per_s == 8000u ? "microframes" : "frames");
    }
    const unsigned nom = (unsigned)w->nominal_frames;
    char back[32] = ""; /* only when it happened: the line keeps its shape otherwise */
    if (w->read_back) {
        snprintf(back, sizeof back, ", read back %" PRIu32, w->read_back);
    }
    return snprintf(buf, n,
                    "USB in %.1f s: %.1f Hz (%+ld ppm), by the bus %.1f Hz (%+ld ppm); %" PRIu32 " packets of %u/%u/%u "
                    "frames: %" PRIu32 "/%" PRIu32 "/%" PRIu32 ", other %" PRIu32 ", empty %" PRIu32 ", partial %" PRIu32
                    "; %" PRIu32 " of %" PRIu32 " %s without a packet (longest step %" PRIu32 ", caught up %" PRIu32
                    "%s); handler gap max %" PRIu32 " us (late %" PRIu32 "); RxFIFO drops %" PRIu32 ", incomplete %" PRIu32
                    "; feedback read %" PRIu32 ", unread %" PRIu32 " (%.3f Hz)",
                    (double)w->span_us / 1e6, hub, hub > 0 ? ppm(hub) : 0L, bus, bus > 0 ? ppm(bus) : 0L, w->packets,
                    nom - 1, nom, nom + 1, w->size_less, w->size_nominal, w->size_more, w->size_other, w->empty,
                    w->partial, usb_rx_stats_missed(w), w->sof_elapsed / w->sofs_per_packet, uf, w->gap_max, w->caught_up,
                    back, w->isr_gap_max_us, w->isr_late, w->rxfifo_drops, w->incomplete, w->fb_read, w->fb_unread, fb_hz);
}

void usb_iso_lock_start(usb_iso_lock_t *l, uint32_t sof_now, uint32_t interval, uint32_t sof_mod,
                        unsigned armed_parity)
{
    memset(l, 0, sizeof *l);
    l->on = true;
    l->parity = (uint8_t)(armed_parity & 1u);
    l->sof_mod = sof_mod ? sof_mod : 16384u;
    l->interval = interval ? interval : 1u;
    l->long_limit = 16u * l->interval;
    l->last_sof = sof_now % l->sof_mod;
    l->last_act_sof = l->last_sof;
    l->phase = -1;
}

static uint32_t since(const usb_iso_lock_t *l, uint32_t from, uint32_t now)
{
    const uint32_t d = (now + l->sof_mod - from) % l->sof_mod;
    return d > l->sof_mod / 2u ? 0u : d; /* read before the reference: not later */
}

static void end_stall(usb_iso_lock_t *l)
{
    if (!l->in_stall) {
        return;
    }
    l->in_stall = false;
    if (l->stall_seen & USB_ISO_EP_DROPPED) {
        l->stalls_dropped++; /* the host sent, the controller dropped: the parity */
    } else if ((l->stall_seen & USB_ISO_EP_TOKEN) || !(l->stall_seen & USB_ISO_EP_ENABLED)) {
        l->stalls_off++; /* the endpoint was not armed */
    } else {
        l->stalls_quiet++; /* armed, nothing dropped: nothing reached the endpoint */
    }
}

unsigned usb_iso_lock_packet(usb_iso_lock_t *l, uint32_t sof_now)
{
    sof_now %= l->sof_mod;
    const int32_t phase = (int32_t)(sof_now % l->interval);
    if (l->phase >= 0 && phase != l->phase) {
        l->phase_changes++;
    }
    l->phase = phase;
    l->locked = true;
    l->last_sof = sof_now;
    end_stall(l);
    return l->parity;
}

usb_iso_action_t usb_iso_lock_tick(usb_iso_lock_t *l, uint32_t sof_now, uint32_t ep)
{
    if (!l->on || (ep & USB_ISO_EP_BUSY)) {
        return USB_ISO_NONE;
    }
    sof_now %= l->sof_mod;
    const uint32_t quiet = since(l, l->last_sof, sof_now);
    const uint32_t from_act = l->acted ? since(l, l->last_act_sof, sof_now) : UINT32_MAX;
    if (quiet > l->interval + 1u) { /* a packet is overdue */
        if (!l->in_stall) {
            l->in_stall = true;
            l->stall_seen = 0;
            l->stalls++;
        }
        l->stall_seen |= ep;
    }
    if (!(ep & USB_ISO_EP_ENABLED)) {
        if (quiet > 2u * l->interval && from_act > l->interval) {
            l->rearms++;
            l->acted = true;
            l->last_act_sof = sof_now;
            return USB_ISO_REARM;
        }
        return USB_ISO_NONE;
    }
    if ((ep & USB_ISO_EP_DROPPED) && from_act >= l->interval) {
        l->parity ^= 1u;
        l->locked = false;
        l->flips_dropped++;
        l->acted = true;
        l->last_act_sof = sof_now;
        return USB_ISO_FLIP;
    }
    if (quiet > l->long_limit && from_act > l->long_limit) {
        l->parity ^= 1u;
        l->locked = false;
        l->flips_timeout++;
        l->acted = true;
        l->last_act_sof = sof_now;
        return USB_ISO_FLIP;
    }
    return USB_ISO_NONE;
}

void usb_gap_start(usb_gap_fill_t *g, uint32_t sof_now, uint32_t interval, uint32_t sof_mod)
{
    memset(g, 0, sizeof *g);
    g->on = true;
    g->interval = interval ? interval : 1u;
    g->sof_mod = sof_mod ? sof_mod : 16384u;
    /* under one slot, or the last slot of a gap would be due after the packet that ends it: 1 microframe
     * with 250 us slots (a packet still in the RxFIFO shows as busy, so a late handler is no gap) */
    g->margin = g->interval > USB_GAP_MARGIN ? USB_GAP_MARGIN : g->interval - 1u;
    /* USB_GAP_MAX_FILL 1 ms slots: the same 8 ms with shorter slots (32 of the 16-channel card's 250 us) */
    g->max_fill = g->interval < 8u ? USB_GAP_MAX_FILL * (8u / g->interval) : USB_GAP_MAX_FILL;
    g->last_sof = sof_now % g->sof_mod;
}

static uint32_t gap_since(const usb_gap_fill_t *g, uint32_t from, uint32_t now)
{
    const uint32_t d = (now + g->sof_mod - from) % g->sof_mod;
    return d > g->sof_mod / 2u ? 0u : d; /* read before the reference: not later */
}

uint32_t usb_gap_tick(usb_gap_fill_t *g, uint32_t sof_now, bool busy)
{
    if (!g->on || busy || g->packets < 2u) {
        return 0;
    }
    const uint32_t quiet = gap_since(g, g->last_sof, sof_now % g->sof_mod);
    if (quiet < g->interval + g->margin) {
        return 0;
    }
    uint32_t due = (quiet - g->margin) / g->interval;
    if (due > g->max_fill) {
        if (!g->over) {
            g->over = true;
            g->capped++; /* once per gap: the slots after max_fill are left to the FIFO */
        }
        due = g->max_fill;
    }
    if (due <= g->filled_now) {
        return 0;
    }
    const uint32_t n = due - g->filled_now;
    if (g->filled_now == 0) {
        g->gaps++;
    }
    g->filled_now = due;
    g->fills += n;
    return n;
}

void usb_gap_packet(usb_gap_fill_t *g, uint32_t sof_now)
{
    sof_now %= g->sof_mod;
    if (g->on && g->packets > 0) {
        const uint32_t step = gap_since(g, g->last_sof, sof_now);
        /* rounded: either handler may have run a few microframes late, so a step of 12-19 is 2 slots */
        const uint32_t slots = (step + g->interval / 2u) / g->interval;
        const uint32_t missing = slots > 0 ? slots - 1u : 0u;
        if (g->filled_now > missing) {
            g->extra += g->filled_now - missing;
        } else {
            g->unfilled += missing - g->filled_now;
        }
    }
    g->filled_now = 0;
    g->over = false;
    g->last_sof = sof_now;
    g->packets++;
}

int usb_gap_format(const usb_gap_fill_t *now, const usb_gap_fill_t *prev, char *buf, size_t n)
{
#define D(f) (now->f - prev->f)
    return snprintf(buf, n,
                    "; gap fill: %" PRIu32 " slots filled in %" PRIu32 " gaps (extra %" PRIu32 ", over %" PRIu32
                    " slots %" PRIu32 ")",
                    D(fills), D(gaps), D(extra), now->max_fill, D(capped));
#undef D
}

int usb_slots_format(const usb_slots_t *now, const usb_slots_t *prev, bool conceal, char *buf, size_t n)
{
#define D(f) (now->f - prev->f)
    if (!conceal) {
        return snprintf(buf, n, "; slots missing %" PRIu32 " (counted only: gap fill off)", D(missing));
    }
    return snprintf(buf, n,
                    "; slots missing %" PRIu32 " (concealed after the next packets %" PRIu32 ", left in pauses %" PRIu32
                    ")",
                    D(missing), D(filled), D(paused));
#undef D
}

void usb_ring_tail(const uint8_t *buf, uint32_t depth, uint32_t wr_ptr, uint8_t *dst, uint32_t n)
{
    if (depth == 0 || n > depth) {
        return;
    }
    wr_ptr %= depth;
    const uint32_t start = (wr_ptr + depth - n) % depth;
    const uint32_t first = depth - start < n ? depth - start : n;
    memcpy(dst, buf + start, first);
    memcpy(dst + first, buf, n - first);
}

int usb_iso_lock_format(const usb_iso_lock_t *now, const usb_iso_lock_t *prev, char *buf, size_t n)
{
#define D(f) (now->f - prev->f)
    return snprintf(buf, n,
                    "; %s parity %s %u: stalls %" PRIu32 " (dropped %" PRIu32 ", endpoint off %" PRIu32 ", quiet %" PRIu32
                    "), flips %" PRIu32 " on a drop + %" PRIu32 " on silence, re-arms %" PRIu32 ", host phase %" PRId32
                    " (changes %" PRIu32 ")",
                    hs_slot(now->interval), now->locked ? "locked" : "searching", (unsigned)now->parity, D(stalls), D(stalls_dropped),
                    D(stalls_off), D(stalls_quiet), D(flips_dropped), D(flips_timeout), D(rearms), now->phase,
                    D(phase_changes));
#undef D
}

void usb_rx_fn_start(usb_rx_fn_t *f)
{
    memset(f, 0, sizeof *f);
}

uint32_t usb_rx_fn_packet(usb_rx_fn_t *f, uint32_t sof, int32_t fn, uint32_t interval, uint32_t sof_mod,
                          uint32_t max_slots)
{
    if (sof_mod == 0 || interval == 0) {
        return 0;
    }
    sof %= sof_mod;
    f->packets++;
    const bool known = fn >= 0 && fn <= 15;
    uint32_t uf = sof;
    uint32_t delay = 0;
    if (known) {
        delay = (sof - (uint32_t)fn) & 15u;
        uf = (sof + sof_mod - delay) % sof_mod;
        f->delay_hist[delay == 0 ? 0 : delay == 1 ? 1 : delay < 4 ? 2 : 3]++;
        if (delay > f->delay_max) {
            f->delay_max = delay;
        }
    } else {
        f->no_fn++;
    }
    uint32_t missing = 0;
    if (f->have_prev) {
        const uint32_t step = (uf + sof_mod - f->prev_uf) % sof_mod;
        const uint32_t slots = (step + interval / 2u) / interval;
        if (slots > 1u) {
            missing = slots - 1u;
            if (missing > max_slots) {
                f->pauses++;
                missing = 0;
            } else if (!known || !f->prev_known) {
                f->slots_unknown += missing;
            } else if (f->prev_delay >= interval) {
                f->slots_late += missing;
            } else {
                f->slots_empty += missing;
            }
        }
    }
    f->have_prev = true;
    f->prev_uf = uf;
    f->prev_delay = delay;
    f->prev_known = known;
    return missing;
}

int usb_rx_fn_format(const usb_rx_fn_t *now, const usb_rx_fn_t *prev, char *buf, size_t n)
{
#define D(f) (now->f - prev->f)
    return snprintf(buf, n,
                    "; receive frame: empty slots %" PRIu32 " left by the laptop + %" PRIu32
                    " behind our late handler (+ %" PRIu32 " unknown, pauses %" PRIu32 "), handler delay max %" PRIu32
                    " uframes since open, 0/1/2-3/4+: %" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 " (FN unknown %" PRIu32 ")",
                    D(slots_empty), D(slots_late), D(slots_unknown), D(pauses), now->delay_max, D(delay_hist[0]),
                    D(delay_hist[1]), D(delay_hist[2]), D(delay_hist[3]), D(no_fn));
#undef D
}
