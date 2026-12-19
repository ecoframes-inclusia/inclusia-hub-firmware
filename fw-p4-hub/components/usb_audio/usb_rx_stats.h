/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_rx_stats - what the laptop actually delivers on the USB audio OUT endpoint, counted packet by
 * packet in the USB interrupt (usb_audio.c), and how often it reads the feedback endpoint.
 *
 * Why (docs/research/usb_device_uac.md section 7.4, 2026-10-02): with the 8-channel card at High
 * Speed the hub's FIFO ran dry about 19 times a second at exactly matched clocks, and nothing in the
 * logs measured the USB side: "wire" in audio_hub's clock check is the I2S WS clock, not USB. These
 * counters give the USB arrival rate by the bus's own (micro)frame count and by the hub's clock, the
 * packet sizes (a host that follows a feedback above 48 kHz sends a 7th frame in some High-Speed
 * packets), the (micro)frames without a packet, how late the interrupt ran, the controller's own drop
 * flags, and the feedback reads. Pure C, no ESP-IDF: host tests in test/test_usb_rx_stats.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usb_slots.h" /* common/components/usb_fb (p4-audio): usb_slots_format() below */

#ifdef __cplusplus
extern "C" {
#endif

/* Flags for usb_rx_stats_packet(): the DWC2's GINTSTS bits seen (and cleared) in that interrupt. */
#define USB_RX_FLAG_RXFIFO_DROP 0x1u /* GINTSTS.isooutdrop: an iso OUT packet did not fit the RxFIFO */
#define USB_RX_FLAG_INCOMPLETE  0x2u /* GINTSTS.incompip: an armed iso OUT endpoint got no packet */

typedef struct {
    /* set by usb_rx_stats_init() */
    uint32_t frame_bytes;    /* bytes per audio frame (channels x bytes per sample) */
    uint32_t sofs_per_packet; /* (micro)frames per packet: the data endpoint's interval (1, or at High Speed
                                 8 = 1 ms, 2 = 250 us for the 16-channel card) */
    uint32_t nominal_frames; /* audio frames per packet at the nominal rate: 6 (High), 48 (Full Speed, 1 ms) */
    uint32_t sof_mod;        /* the SOF counter's modulus: 16384 microframes (High), 2048 frames (Full) */
    uint32_t sof_per_s;      /* 8000 (High) or 1000 (Full) */
    uint32_t late_us;        /* a handler interval above this is "late": two packet intervals */

    /* continuity across windows (the last packet seen) */
    bool have_prev;
    uint32_t prev_sof;
    int64_t prev_t_us;

    /* the current window, since the last usb_rx_stats_take() */
    uint32_t packets;
    uint32_t empty;           /* zero-length packets */
    uint32_t size_nominal;    /* nominal_frames per packet */
    uint32_t size_more;       /* nominal_frames + 1 (the host adds a frame: faster than 48 kHz) */
    uint32_t size_less;       /* nominal_frames - 1 */
    uint32_t size_other;      /* any other whole number of frames, but 0 */
    uint32_t partial;         /* not a whole number of frames */
    uint64_t frames;          /* audio frames received */
    /* Steps: packets that have a predecessor in the stream (the first packet of a stream has none). The
     * rates and the missed count use them, so a window holds whole packet intervals. */
    uint32_t steps;
    uint64_t step_frames;     /* audio frames of those packets */
    uint32_t sof_elapsed;     /* bus (micro)frames from the previous window's last packet to this one's */
    uint32_t gap_max;         /* the longest SOF step between two packets */
    uint32_t caught_up;       /* packets handled in the same (micro)frame as the one before */
    uint32_t read_back;       /* handlers that read a (micro)frame number before the last one: replaced (below) */
    int64_t span_us;          /* hub time from the previous window's last packet to this one's */
    uint32_t isr_gap_max_us;  /* the longest time between two packet handlers */
    uint32_t isr_late;        /* handler intervals above late_us */
    uint32_t rxfifo_drops;    /* interrupts that saw USB_RX_FLAG_RXFIFO_DROP */
    uint32_t incomplete;      /* interrupts that saw USB_RX_FLAG_INCOMPLETE */
    uint32_t fb_read;         /* feedback packets the host read */
    uint32_t fb_unread;       /* feedback packets given up unread (TinyUSB's retries ran out) */
} usb_rx_stats_t;

/** Start counting a stream: frame_bytes per audio frame, high_speed = the bus speed, sofs_per_packet = the
 *  data endpoint's interval in (micro)frames (1; 8 for one packet per 1 ms at High Speed). */
void usb_rx_stats_init(usb_rx_stats_t *st, uint32_t frame_bytes, bool high_speed, uint32_t sofs_per_packet);

/** One OUT packet of bytes, handled at (micro)frame sof (DSTS.SOFFN) and hub time t_us, with the
 *  USB_RX_FLAG_* seen in this interrupt. Returns the (micro)frame number the packet's other counters take (the
 *  iso lock, the gap fill, usb_slots): sof, or an estimate when sof reads before the last packet's.
 *  Why (bench 2026-10-25 step 2, a request of 2026-10-26): now and then a handler reads a number
 *  1-29 (micro)frames before the one the handler before it read ("longest step 16383" and "16355" in five bench
 *  logs since 10-22). Taken modulo the counter, that is a step of almost its whole 2.048 s: 8191 slots of 250 us,
 *  "USB slots missing 8241 (concealed 50, lost 2047.7 ms)" in audio_hub's line, -292 000 ppm "by the bus".
 *  A step over half the counter while the hub's clock says less than half its period passed is such a read: it
 *  is replaced by the last number plus the hub's time since then in (micro)frames, rounded (counted in
 *  read_back); a real pause that long keeps its step. Not simply the last number: usb_slots would take that step
 *  of 0 and the larger one after it for a slot missing and conceal one. */
uint32_t usb_rx_stats_packet(usb_rx_stats_t *st, uint32_t bytes, uint32_t sof, int64_t t_us, uint32_t flags);

/** One feedback packet done: read by the host (true) or given up (false). */
void usb_rx_stats_feedback(usb_rx_stats_t *st, bool read);

/** Copy the window into out and start the next one (the continuity fields carry over). */
void usb_rx_stats_take(usb_rx_stats_t *st, usb_rx_stats_t *out);

/** Packet slots of the window without a packet, assuming the host sends one in every slot of
 *  sofs_per_packet (micro)frames: sof_elapsed / sofs_per_packet - steps, 0 when negative. */
uint32_t usb_rx_stats_missed(const usb_rx_stats_t *w);

/** Audio frames per second: by the bus's (micro)frame count (the laptop's clock), and by the hub's
 *  clock (packet timestamps). 0 when the window is too short to tell. */
double usb_rx_stats_rate_bus(const usb_rx_stats_t *w);
double usb_rx_stats_rate_hub(const usb_rx_stats_t *w);

/** One log line for a window (no tag, no newline); fb_hz = the feedback value currently sent.
 *  Returns the length snprintf() would write. */
int usb_rx_stats_format(const usb_rx_stats_t *w, double fb_hz, char *buf, size_t n);

/* One audio packet per 1 ms at High Speed (CONFIG_HUB_USB_HS_PACKET_1MS, research section 7.4): the
 * OUT endpoint has bInterval 4, so the host sends in every 8th microframe, always of the same parity.
 * The DWC2 takes an iso OUT packet only in a microframe of the parity it is armed for, and TinyUSB 0.19
 * arms "the next microframe" after each packet: the opposite parity, so nothing would arrive. usb_audio.c
 * re-arms with the parity that worked (usb_iso_lock_packet()); at every feedback packet (about every
 * microframe) usb_iso_lock_tick() looks at the endpoint and decides:
 *   - the controller dropped a packet (DOEPINT.PktDrpSts: the host sent, the parity was wrong): flip now;
 *   - the endpoint is not armed (nothing pending) for 2 intervals: arm it again;
 *   - no packet and no evidence for long_limit: flip (the stream's start, or a flag that never comes);
 *   - otherwise wait: the host is silent, and flipping then would cost the packets after the pause.
 * Version 1 (bench 2026-10-02 B/B2/B3) flipped after 3 silent intervals: every short gap grew to 7-10
 * missed packets (two flips), the "longest step 56-81" of the bench logs.
 * It also classifies each stall (a missed interval) by what the endpoint showed during it.
 * The 16-channel card (CONFIG_HUB_USB_CARD16, bInterval 2) runs the same lock with interval 2: the host
 * sends in every other microframe, again always of one parity, and TinyUSB's "next microframe" is again
 * the other one. With the lock a handler that runs into the empty microframe after its packet still arms
 * the right parity, so it has until the next packet (250 us) instead of the end of its own microframe. */
#define USB_ISO_EP_ENABLED  0x1u /* DOEPCTL.EPEna: armed */
#define USB_ISO_EP_DROPPED  0x2u /* DOEPINT.PktDrpSts: an iso OUT packet was dropped */
#define USB_ISO_EP_TOKEN    0x4u /* DOEPINT.OUTTknEPdis: an OUT token came while the endpoint was off */
#define USB_ISO_EP_BUSY     0x8u /* a packet is being delivered (DOEPINT.XferCompl or GINTSTS.RxFLvl) */

typedef enum {
    USB_ISO_NONE = 0,
    USB_ISO_FLIP,  /* arm the endpoint with l->parity (flipped) */
    USB_ISO_REARM, /* start a new transfer, armed with l->parity */
} usb_iso_action_t;

typedef struct {
    bool on;
    uint8_t parity;          /* the parity the OUT endpoint is armed for: 0 even, 1 odd (micro)frame */
    bool locked;             /* a packet arrived with it */
    uint32_t sof_mod;
    uint32_t interval;       /* (micro)frames per packet: 8 */
    uint32_t long_limit;     /* (micro)frames without a packet and without evidence before a flip */
    uint32_t last_sof;       /* the last packet */
    uint32_t last_act_sof;   /* the last flip or re-arm (valid when acted) */
    bool acted;
    int32_t phase;           /* the host's (micro)frame within its interval (sof % interval); -1 = none yet */
    bool in_stall;
    uint32_t stall_seen;     /* USB_ISO_EP_* seen during the current stall (ENABLED: armed at some tick) */
    /* counters since start */
    uint32_t flips_dropped, flips_timeout, rearms;
    uint32_t stalls, stalls_dropped, stalls_off, stalls_quiet; /* how each stall ended up */
    uint32_t phase_changes;
} usb_iso_lock_t;

/** Stream open: the endpoint is armed for armed_parity (what TinyUSB chose) at (micro)frame sof_now;
 *  interval = (micro)frames per packet (8). */
void usb_iso_lock_start(usb_iso_lock_t *l, uint32_t sof_now, uint32_t interval, uint32_t sof_mod,
                        unsigned armed_parity);

/** A packet arrived (handled at sof_now), so the armed parity is the host's: returns the parity to
 *  arm the endpoint with. */
unsigned usb_iso_lock_packet(usb_iso_lock_t *l, uint32_t sof_now);

/** Called often (at every feedback packet) with the endpoint's USB_ISO_EP_* state; the caller clears
 *  DROPPED and TOKEN in the controller after reading them. Returns what to do (l->parity updated). */
usb_iso_action_t usb_iso_lock_tick(usb_iso_lock_t *l, uint32_t sof_now, uint32_t ep);

/** The lock's counters since prev (an earlier copy of the same stream's lock, or zeroed) as the tail of
 *  the "USB in" line. Returns the length snprintf() would write. */
int usb_iso_lock_format(const usb_iso_lock_t *now, const usb_iso_lock_t *prev, char *buf, size_t n);

/* Concealment of the 1 ms slots the laptop leaves empty (CONFIG_HUB_USB_GAP_FILL, on in usbauto
 * and usb8 since bench round 4, research sections 7.4.2-7.4.3). Bench round 3 (2026-10-02): under ordinary laptop load Windows enters a mode
 * where 5-14 % of its 1 ms slots carry no packet for minutes (runs of 1-6 slots, 50-110 a second), and
 * it never sends that audio later: the host drops it, its timeline moves on. Waiting (a cushion) or
 * asking for more (the feedback) cannot bring it back; the FIFO runs dry and each underrun costs ~10 ms
 * of silence. Instead usb_audio.c puts a copy of the last 1 ms received into the FIFO at the place of
 * each missing packet, as soon as the packet is overdue: the timeline stays exact (the host skipped that
 * 1 ms as well) and the FIFO keeps its level.
 *   usb_gap_tick()   at every feedback packet (about every microframe): how many slots to fill now. The
 *                    k-th slot of a gap is due margin (micro)frames after the k-th expected packet, and
 *                    only while no packet is pending (USB_ISO_EP_BUSY: a packet in the RxFIFO would
 *                    already show), at most max_fill slots per gap (a longer gap is a real pause or the
 *                    stream's end: the FIFO's underrun handling takes it as before).
 *   usb_gap_packet() at every packet: the gap's length from the (micro)frame numbers, against the fills
 *                    (extra = filled but the packet came after all, e.g. a host phase shift; unfilled =
 *                    missing slots the ticks did not fill, by a per-step rounding of the handlers' microframes:
 *                    a counter for the host tests only since 2026-10-09, not on the line: the handler's jitter
 *                    and the packets usb_slots conceals land there too; the line's "slots missing" tail
 *                    (usb_slots_format()) counts what is left unfilled, as "left in pauses"). */
typedef struct {
    bool on;
    uint32_t interval;     /* (micro)frames per packet: 8 */
    uint32_t sof_mod;
    uint32_t margin;       /* (micro)frames after an expected packet before its slot counts as empty */
    uint32_t max_fill;     /* slots filled per gap at most */
    uint32_t last_sof;     /* the last packet */
    uint32_t packets;      /* since start: a fill needs a whole 1 ms received behind it (2 packets) */
    uint32_t filled_now;   /* fills since the last packet */
    bool over;             /* this gap went past max_fill (counted once in capped) */
    /* counters since start */
    uint32_t gaps, fills, extra, unfilled, capped;
} usb_gap_fill_t;

#define USB_GAP_MARGIN   3u /* 375 us at High Speed: the handler's jitter on the kit is ~100-250 us;
                               1 microframe with 250 us slots (it must stay under one slot) */
#define USB_GAP_MAX_FILL 8u /* 1 ms slots; the longest run seen in round 3 was 6. usb_gap_start() keeps
                               the 8 ms for shorter slots (32 slots of 250 us, the 16-channel card) */

/** Stream open at (micro)frame sof_now; interval = (micro)frames per packet (8). */
void usb_gap_start(usb_gap_fill_t *g, uint32_t sof_now, uint32_t interval, uint32_t sof_mod);

/** At (micro)frame sof_now, busy = a packet is being delivered: the number of 1 ms slots to fill now. */
uint32_t usb_gap_tick(usb_gap_fill_t *g, uint32_t sof_now, bool busy);

/** A packet arrived (handled at sof_now). */
void usb_gap_packet(usb_gap_fill_t *g, uint32_t sof_now);

/** The counters since prev (an earlier copy of the same stream's state, or zeroed) as a tail of the
 *  "USB in" line. Returns the length snprintf() would write. */
int usb_gap_format(const usb_gap_fill_t *now, const usb_gap_fill_t *prev, char *buf, size_t n);

/** The packet slots of usb_slots.h (p4-audio, 2026-10-09: packets lost at the endpoint behind a late USB interrupt,
 *  which the tick and usb_gap_packet() cannot see) since prev, as a tail of the "USB in" line: "; slots missing M
 *  (concealed after the next packets R, left in pauses P)"; conceal = the gap fill is on (else "counted only").
 *  missing counts every slot without a packet, the laptop's own empty slots too (the tick fills those while they
 *  last: the gap fill's tail); R = the rest, filled once the next packets showed them; P = more than 8 ms at once,
 *  left to the FIFO. Returns the length snprintf() would write. */
int usb_slots_format(const usb_slots_t *now, const usb_slots_t *prev, bool conceal, char *buf, size_t n);

/** Copy the last n bytes written into a byte ring (TinyUSB's tu_fifo with item size 1: buffer of depth
 *  bytes, the next write at offset wr_ptr) to dst, n <= depth. */
void usb_ring_tail(const uint8_t *buf, uint32_t depth, uint32_t wr_ptr, uint8_t *dst, uint32_t n);

/* Each OUT packet's receive (micro)frame, from the controller (2026-10-27, bench 1027: 65-130 empty 250 us slots a
 * minute, clicks on every output). The DWC2 writes the 4 low bits of the (micro)frame a packet came in into its
 * receive status (GRXSTSR.FN); usb_audio.c's interrupt reads it before TinyUSB pops it. With the handler's own
 * (micro)frame (DSTS.SOFFN) that gives the exact receive (micro)frame (a handler less than 16 (micro)frames, 2 ms
 * at High Speed, late) and the handler's delay. The step between two packets' receive (micro)frames is then the
 * exact number of slots without a packet, with no handler jitter, and each such slot can be blamed:
 *   - "behind our handler" (late): the handler of the packet before the hole ran interval (micro)frames or more
 *     after that packet came, i.e. it re-armed the endpoint (one packet at a time, TinyUSB) after the next packet's
 *     (micro)frame had begun: the controller dropped that packet;
 *   - "left empty by the laptop" (empty): the endpoint was armed in time and nothing came.
 * Without FN (another packet's status on top, a SETUP) the handler's (micro)frame stands in and the slots count as
 * "unknown". More than max_slots at once is a pause (the stream stopped), counted apart. */
typedef struct {
    bool have_prev;
    uint32_t prev_uf;     /* the last packet's receive (micro)frame */
    uint32_t prev_delay;  /* its handler's delay in (micro)frames (0 when FN was unknown) */
    bool prev_known;
    /* counters since start */
    uint32_t packets, no_fn;
    uint32_t slots_late, slots_empty, slots_unknown, pauses;
    uint32_t delay_max;     /* (micro)frames */
    uint32_t delay_hist[4]; /* handlers 0, 1, 2-3, 4 or more (micro)frames after their packet */
} usb_rx_fn_t;

void usb_rx_fn_start(usb_rx_fn_t *f);

/** A packet handled at (micro)frame sof (usb_rx_stats_packet()'s), with fn = GRXSTSR.FN (0-15) or -1 when unknown;
 *  interval = (micro)frames per packet. Returns the slots without a packet just before this one (0 for the first,
 *  and for a pause over max_slots). */
uint32_t usb_rx_fn_packet(usb_rx_fn_t *f, uint32_t sof, int32_t fn, uint32_t interval, uint32_t sof_mod,
                          uint32_t max_slots);

/** "; receive frame: empty slots E left by the laptop + L behind our late handler (+ U unknown, pauses P), handler
 *  delay max D uframes since open, 0/1/2-3/4+: a/b/c/d (FN unknown N)" since prev. Returns the length snprintf() would write. */
int usb_rx_fn_format(const usb_rx_fn_t *now, const usb_rx_fn_t *prev, char *buf, size_t n);

#ifdef __cplusplus
}
#endif
