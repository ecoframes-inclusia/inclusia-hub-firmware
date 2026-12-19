/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_slots - the laptop's packet slots on the USB audio OUT endpoint, counted without the handler's jitter, and
 * the concealment they still need (pure C, no ESP-IDF; host tests in test/test_usb_slots.c and, with the whole
 * input chain, fw-p4-hub/components/audio_hub/test/test_hub_sample_true.c).
 *
 * Why (2026-10-09, p4-audio/sample-true; docs/runbooks/p4-audio-usb-input.md section 10): on the 16-channel card
 * (a packet every 250 us) the kit lost about 3 packets a second (12 frames each) while usb_audio's gap fill never
 * filled one ("gap fill: 0 slots filled ... unfilled 215" in every bench log of the usb16 builds). The lost packets
 * are not the laptop's empty slots: a USB interrupt that runs 250 us or more late re-arms the OUT endpoint after
 * the next packet has come, so the controller drops that packet; the late handler of the packet before it then
 * stamps its (micro)frame number at about the lost packet's slot, and the next handler is on time: every step
 * between two handlers looks like one slot, nothing is overdue at any tick, and the loss is invisible to
 * usb_gap_tick() and usb_gap_packet(). The FIFO does not see it either: the feedback asks the laptop for 12 frames
 * more each time, so the level holds and the film's audio runs 12 frames (250 us) ahead per lost packet: -743 ppm
 * on the kit 2026-10-09 06:46-07:00 (743 ppm of the slots empty), exactly the drift our music test (-765 ppm)
 * and the Lab's markers (-812 ppm) measured.
 *
 * What it does: at every packet's handler, with the bus's (micro)frame number then (DSTS.SOFFN):
 *   - the slot of the packet is the (micro)frames since the last packet, rounded down to whole slots at the host's
 *     phase (the (micro)frame within its interval the laptop sends in, the most frequent one seen): a handler up to
 *     interval - 1 (micro)frames late still gets its own slot;
 *   - the slots so far minus the packets so far are the missing slots; a handler interval or more late counts one
 *     slot too many, so the missing count is confirmed as the smallest of the last USB_SLOTS_CONFIRM packets (a run
 *     of that many late handlers in a row would be needed to overcount);
 *   - the confirmed missing slots minus every slot concealed so far (usb_gap_tick()'s fills, passed in, and the ones
 *     asked for here) are concealed now: usb_slots_packet() returns how many slots to append to the FIFO (a copy of
 *     the last slot received, as usb_audio.c's gap_fill() does), right after the packet that showed them, so the
 *     film's timeline stays exact (the content is 12 frames out of place for 250-750 us around the loss);
 *   - more than max_fill slots at once is a pause (the laptop stopped sending, or a stall too long to hide): those
 *     slots are left to the FIFO (its underrun handling), counted in `paused`, never filled later.
 * A fill that turns out not to be needed (usb_gap_tick() filled a slot whose packet came after all) is a credit: the
 * next missing slots use it up before anything more is filled (`ahead` shows it).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USB_SLOTS_CONFIRM   3u  /* packets whose missing counts are compared (the smallest wins) */
#define USB_SLOTS_MAX_PHASE 8u  /* intervals up to 8 (micro)frames (1 ms at High Speed) */

typedef struct {
    bool on;
    uint32_t interval;          /* (micro)frames per packet: 2 (the 16-channel card), 8 (1 ms), 1 */
    uint32_t sof_mod;           /* the SOF counter's modulus: 16384 (High Speed), 2048 (Full Speed) */
    uint32_t max_fill;          /* slots concealed at once at most */
    /* the stream so far */
    uint32_t last_sof;          /* the last packet's handler (micro)frame */
    uint64_t uf;                /* (micro)frames from the first packet's handler to the last one's (unwrapped) */
    uint64_t slots;             /* slots from the first packet's to the last one's */
    uint64_t packets;           /* packets handled, the first one included */
    uint16_t votes[USB_SLOTS_MAX_PHASE]; /* handler (micro)frames by phase (uf % interval), halved now and then */
    uint32_t phase;             /* the host's phase: the most frequent one */
    int64_t recent[USB_SLOTS_CONFIRM];   /* missing counts of the last packets (newest at [0]) */
    /* counters since start */
    uint64_t concealed;         /* slots concealed: the tick's fills (as last passed in) + filled + paused */
    uint32_t tick_fills;        /* the tick's fills as last passed in */
    uint32_t missing;           /* slots confirmed missing (the laptop's empty slots and the packets lost here) */
    uint32_t filled;            /* slots usb_slots_packet() asked to conceal */
    uint32_t paused;            /* slots left unfilled: more than max_fill at once */
    uint32_t pauses;            /* such pauses */
    uint32_t ahead;             /* slots concealed beyond the missing count now (a credit), 0 normally */
    uint32_t rebases;           /* the first packet's slot was counted one too far (its handler was late) */
} usb_slots_t;

/**
 * A stream opens: interval = (micro)frames per packet, sof_mod = the SOF counter's modulus, max_fill = slots
 * concealed at once at most (8 ms: 32 for 250 us slots, 8 for 1 ms).
 */
void usb_slots_start(usb_slots_t *s, uint32_t interval, uint32_t sof_mod, uint32_t max_fill);

/**
 * A packet's handler at (micro)frame sof_now; tick_fills = the slots usb_gap_tick() has filled since the stream
 * opened (usb_gap_fill_t.fills; 0 without the tick). Returns the slots to conceal now, after this packet.
 */
uint32_t usb_slots_packet(usb_slots_t *s, uint32_t sof_now, uint32_t tick_fills);

#ifdef __cplusplus
}
#endif
