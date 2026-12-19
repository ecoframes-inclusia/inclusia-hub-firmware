/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_conceal - a lost USB audio packet's slot filled where it was lost (usb_audio.c, CONFIG_HUB_USB_CONCEAL_BRIDGE):
 * the USB interrupt opens the hole and bridges it at once (a cubic), the reader replaces the bridge with a
 * waveform-matched patch before it reads those frames (CONFIG_HUB_USB_CONCEAL_LPC). Pure C, no ESP-IDF: host tests
 * in test/test_usb_conceal.c.
 *
 * Why (2026-10-27: clicks on the phone streams and on Auracast; bench 1027 and our tone captures):
 * every slot usb_slots.h finds missing was concealed after the packet that showed it, with copies of that packet
 * (gap_fill()). usb_slots confirms a loss over the last packets, so the FIFO held A, B, C, D, D' for A, [lost], B,
 * C, D: B to D 12 frames early (250 us), then D again. On a tone that is a 12-sample jump forward at the hole and
 * one back at the copy, a step up to twice the amplitude: a 1 ms click after Opus and LC3 on every output at once
 * (0.8 clicks per empty slot, r = 0.94 with the empty slots). The count of samples was right (the
 * sample-true fix of 2026-10-09); only their order was not.
 *
 * Round 1 (6a4a0a75, the interrupt). It keeps the last USB_CONCEAL_HIST packets' places in TinyUSB's receive FIFO
 * (a byte ring) and the slots missing before each one (usb_rx_fn_t's exact count from the controller's receive
 * (micro)frame, or the handler's (micro)frame step). When usb_slots asks for n slots, the caller appends n slots of
 * bytes as before (same count, same FIFO level), then usb_conceal_place():
 *   - finds the packet the hole lies before (the oldest one in the history still owed a slot; the newest if none),
 *   - moves that packet and the ones after it to the end, so the n slots open up where the audio was lost,
 *   - fills them per channel with a cubic Hermite bridge from the two frames before the hole to the two after it.
 * Bench 10-27: the bridged holes are silent at 400/1000 Hz, but at 1900 Hz the bridge itself clicks: 12 frames are
 * about half a period there, and a cubic through 4 samples cannot follow it (peak error 0.23 of the amplitude).
 *
 * Round 2 (the reader, the waveform). usb_conceal_place() also queues the hole (USB_CONCEAL_PEND at most). The
 * reader (usb_audio.c, the audio task, before it moves or reads TinyUSB's frames) takes the oldest hole with
 * usb_conceal_job(), computes a patch outside any lock with usb_conceal_synth() and writes it with
 * usb_conceal_commit() if nothing moved in between (a generation count). The patch, per channel: a linear
 * predictor (order up to USB_CONCEAL_ORDER, least squares forward and backward) fitted to up to USB_CONCEAL_LEFT
 * frames before the hole and USB_CONCEAL_RIGHT after it; the past run forward through the hole and the future run
 * backward through it with the same predictor (a stationary model's backward predictor is its forward one
 * reversed); the two cross-faded with a raised cosine; the fit's residual added as a noise that fades in and out,
 * so noise and music keep their level. A tone continues in phase from both sides (no 250 us repeat or move), so the
 * two halves agree and the cross-fade cannot cancel them. Host (2026-10-27, peak error / amplitude, 1-2 lost slots
 * across the FIFO's wrap): 400/1000/1900/4000/8000 Hz 0.0003/0.0000/0.0005/0.0000/0.0000; the cubic, 2 slots,
 * 0.002/0.25/0.89/2.99/2.93 (research usb_device_uac.md 7.11). The patch costs the audio task, not the interrupt
 * (in flash, estimated 0.1 ms of core 0 per 250 us hole for 16 channels), with about 41 KB of PSRAM scratch
 * (usb_conceal_work_t).
 *
 * It leaves the appended copies (the old order) when it cannot open the hole safely: the reader took part of the
 * packets to move already (round 2: usb_audio.c leaves the newest 2 ms in TinyUSB's FIFO, so this is rare), the
 * history does not end at the FIFO's write position (a tick fill, a flush, an overflow), or the sample format is
 * not 16 or 32 bit. A hole the reader reaches before its patch keeps the cubic. Each case is counted.
 *
 * Concurrency: usb_conceal_packet/place/flush only from the USB interrupt (the writer); job and commit by the
 * reader under the same lock as the interrupt's calls (usb_audio.c's s_rx_lock; same core). usb_conceal_synth()
 * runs unlocked on bytes the interrupt does not write until the commit's generation check says so: the hole and
 * the packets after it move only in usb_conceal_place() (it bumps gen), and usb_conceal_job() keeps an eighth of
 * the FIFO between the writer and the oldest context byte it reads.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USB_CONCEAL_HIST       8u  /* packets remembered: usb_slots confirms over 3, a hole of 32 slots at most */
#define USB_CONCEAL_SLOPE_MAX 24u  /* frames: longer bridges scale their end slopes by this / length */
#define USB_CONCEAL_CH_MAX    16u  /* channels bridged at most (the 16-channel card) */
#define USB_CONCEAL_PEND       8u  /* holes waiting for the reader's patch */
#define USB_CONCEAL_ORDER     16u  /* the predictor's order at most (8 partials exactly; a tone needs 2) */
#define USB_CONCEAL_LEFT      96u  /* frames before a hole the predictor learns from and starts at (2 ms) */
#define USB_CONCEAL_RIGHT     24u  /* frames after it (0.5 ms) */
#define USB_CONCEAL_RIGHT_MIN  8u  /* a hole with fewer frames after it waits for more (the order is <= these) */
#define USB_CONCEAL_PATCH_MAX 384u /* frames: 32 slots of 12 (8 ms), the most usb_slots asks at once */

typedef struct {
    uint8_t *buf;     /* the FIFO's bytes (TinyUSB: tu_fifo_t.buffer) */
    uint32_t depth;   /* bytes */
    uint32_t wr_off;  /* where the next byte goes, 0 .. depth - 1 */
    uint32_t count;   /* bytes written and not yet read */
} usb_conceal_fifo_t;

typedef struct {
    uint32_t channels;
    uint32_t sample_bytes; /* 2 (16 bit) or 4 (24 bit in the top of 32): others are never bridged */
    uint32_t slot_frames;  /* frames per slot: 12 (250 us at 48 kHz), 48 (1 ms) */
} usb_conceal_fmt_t;

typedef struct {
    uint32_t off;   /* the packet's first byte in the FIFO */
    uint32_t bytes;
    uint32_t owed;  /* slots missing just before it, not concealed yet */
} usb_conceal_pkt_t;

typedef struct {
    uint32_t off;    /* the hole's first byte in the FIFO */
    uint32_t frames;
    uint32_t before; /* bytes of this stream in the FIFO before it when it was opened (the context's limit) */
} usb_conceal_hole_t;

typedef struct {
    usb_conceal_pkt_t pkt[USB_CONCEAL_HIST]; /* oldest first */
    uint32_t n;
    usb_conceal_hole_t pend[USB_CONCEAL_PEND]; /* holes bridged, waiting for the patch; oldest first */
    uint32_t n_pend;
    uint32_t gen;          /* bumped whenever bytes already in the FIFO move (usb_conceal_place, flush) */
    uint32_t written;      /* bytes of packets written since the reset or flush (saturates) */
    usb_conceal_fmt_t fmt; /* of the holes queued */
    /* counters since the stream opened */
    uint32_t holes;        /* holes bridged in place */
    uint32_t slots;        /* slots bridged in place */
    uint32_t moved_max;    /* the most bytes moved for one hole */
    uint32_t old_reader;   /* left as copies: the reader had taken part of the packets to move */
    uint32_t old_history;  /* left as copies: the history did not end at the write position */
    uint32_t old_format;   /* left as copies: no bridge for this sample format */
    uint32_t patched;      /* holes whose bridge the reader replaced with the waveform patch */
    uint32_t cubic;        /* holes that kept the bridge: read, flushed or dropped from the queue before a patch */
    uint32_t retried;      /* patches computed again: a hole moved while its patch was computed */
} usb_conceal_t;

/* The reader's scratch for one patch (about 41 KB: PSRAM in the firmware). */
typedef struct {
    uint8_t raw[(USB_CONCEAL_LEFT + USB_CONCEAL_RIGHT) * USB_CONCEAL_CH_MAX * 4u];
    uint8_t patch[USB_CONCEAL_PATCH_MAX * USB_CONCEAL_CH_MAX * 4u]; /* the hole's bytes as they go in the FIFO */
    float x[USB_CONCEAL_LEFT + USB_CONCEAL_PATCH_MAX + USB_CONCEAL_RIGHT]; /* one channel: left, hole, right */
    float yf[USB_CONCEAL_PATCH_MAX]; /* the forward run */
    float wf[USB_CONCEAL_PATCH_MAX]; /* its weight in the cross-fade */
    float r[USB_CONCEAL_ORDER + 1u][USB_CONCEAL_ORDER + 1u]; /* the fit: sums, normal equations, Cholesky */
    float q[USB_CONCEAL_ORDER + 1u][USB_CONCEAL_ORDER + 1u];
    float l[USB_CONCEAL_ORDER][USB_CONCEAL_ORDER];
    float y[USB_CONCEAL_ORDER];
    float a[USB_CONCEAL_ORDER + 1u]; /* the error filter */
} usb_conceal_work_t;

/* One patch to compute: usb_conceal_job() fills it, usb_conceal_synth() and usb_conceal_commit() use it. */
typedef struct {
    uint32_t off, frames;  /* the hole */
    uint32_t left, right;  /* context frames before and after it */
    uint32_t gen;          /* usb_conceal_t.gen when taken */
    usb_conceal_fmt_t fmt;
} usb_conceal_job_t;

void usb_conceal_reset(usb_conceal_t *c);

/** The FIFO was cleared (TinyUSB's tu_fifo_clear: its indices start again): history and queued holes go. */
void usb_conceal_flush(usb_conceal_t *c);

/** A packet of `bytes` was written into the FIFO (f: after it), with `owed` slots missing just before it (0 when
 *  unknown). A packet that does not follow the last one in the FIFO starts a new history. */
void usb_conceal_packet(usb_conceal_t *c, const usb_conceal_fifo_t *f, uint32_t bytes, uint32_t owed);

/** The caller has just appended n_slots slots (n_slots x slot_frames frames, any content: the old order's copies)
 *  after the newest packet; f is the FIFO after that. Moves the packets from the hole on behind the new slots,
 *  bridges the hole and queues it for the patch. Returns true when it did; false leaves the appended bytes as they
 *  are (counted). */
bool usb_conceal_place(usb_conceal_t *c, const usb_conceal_fifo_t *f, const usb_conceal_fmt_t *fmt,
                       uint32_t n_slots);

/** The hole of `frames` frames at byte offset off of a byte ring: a cubic Hermite bridge per channel from the two
 *  frames before it to the two after it. Returns false (nothing written) for a format it cannot bridge. */
bool usb_conceal_bridge(uint8_t *buf, uint32_t depth, uint32_t off, uint32_t frames, const usb_conceal_fmt_t *fmt);

/** The reader, under the writer's lock: the oldest queued hole that is still unread and has at least
 *  USB_CONCEAL_RIGHT_MIN frames after it. Holes the reader passed already are dropped (counted cubic). Returns
 *  false when there is none to patch now. */
bool usb_conceal_job(usb_conceal_t *c, const usb_conceal_fifo_t *f, usb_conceal_job_t *job);

/** The patch of job, from the FIFO's bytes (no lock: see Concurrency), into w->patch. Pure computation. */
void usb_conceal_synth(const uint8_t *buf, uint32_t depth, const usb_conceal_job_t *job, usb_conceal_work_t *w);

/** The reader, under the writer's lock: writes w->patch into the hole when nothing moved since the job was taken
 *  and the hole is still unread. Returns true when it did (the hole leaves the queue). */
bool usb_conceal_commit(usb_conceal_t *c, const usb_conceal_fifo_t *f, const usb_conceal_job_t *job,
                        const usb_conceal_work_t *w);

/** The counters since prev as the tail of the "USB in" line: "; in place H holes S slots (moved max M B, waveform
 *  P, cubic C), old order R reader + O history + F format". Returns the length snprintf() would write. */
int usb_conceal_format(const usb_conceal_t *now, const usb_conceal_t *prev, char *buf, size_t n);

#ifdef __cplusplus
}
#endif
