/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_pattern - the laptop's 24-bit test pattern checked on the router's 32-bit outputs (bench only, 2026-10-15,
 * Kconfig AUDIO_HUB_PATTERN24, variant hubpattern24; pure C, host-tested in test/test_hub_pattern.c;
 * docs/runbooks/p4-audio-pattern24.md).
 *
 * Why: we plan DAC boards for analog outputs, which is why the hub takes 24 bits (ADR-0020). The bench
 * proved the 24 bits at the hub's USB input (2026-10-05, usb_pattern.c of p4-usb, variant usbcheck); this checks
 * them where a DAC would take them: after the router, on the wide path's 32-bit outputs, before any 16-bit cut.
 *
 * The route: output k plays USB channel k + 1 alone at unity (hub_pattern_map()): k 0..3 are the four broadcasts
 * (bus 0 L, bus 0 R, bus 1 L, bus 1 R), k 4..15 the phone feeds 1..12. So output k carries pattern channel k, and
 * the outputs gathered in that order are exactly the frames p4-usb's checker reads at the USB input
 * (usb_pattern24_feed(), used as it is): frame n, channel c carries (c << 20) | (n & 0xFFFFF) in the top 24 bits,
 * the low byte 0. Its counts (ok, bad, near, trunc16, jumps, silent, padded = "low byte" here, bad_mask, bad_ch)
 * then say the same of the router's outputs; mask bit k = output k.
 *
 * Nothing here blocks or allocates; one writer (the audio task).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "router.h"
#include "usb_pattern.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_PATTERN_OUTPUTS USB_PATTERN24_MAX_CH /* 16: the four broadcasts and the twelve phone feeds */
#define HUB_PATTERN_CHUNK   16                   /* frames gathered per call of the checker */

_Static_assert(ROUTER_FEEDS_ALL == HUB_PATTERN_OUTPUTS, "one checked output per router feed");

typedef struct {
    usb_pattern24_t chk;       /* p4-usb's checker on the gathered outputs */
    uint8_t outputs;           /* outputs checked: 0 .. outputs - 1 */
    uint8_t phone_feeds;       /* the width of the router's phone block */
    uint32_t restarts;         /* hub_pattern_restart() calls (new streams) */
    int32_t frame[HUB_PATTERN_CHUNK * HUB_PATTERN_OUTPUTS];
} hub_pattern_t;

/**
 * Set up for a router of in_channels inputs and phone_feeds phone feeds (its cfg.phone_feeds resolved). Returns the
 * outputs checked: min(in_channels, ROUTER_OUTPUTS + phone_feeds, 16); 16 on the 16-channel card's wide path.
 */
unsigned hub_pattern_init(hub_pattern_t *p, unsigned in_channels, unsigned phone_feeds);

/** The identity route for `outputs` checked outputs: output k plays USB channel k alone (no mix, no override); the
 *  outputs past them are silent, phone feeds past them off. */
void hub_pattern_map(router_map_t *m, unsigned outputs);

/** A new stream: the next frame is not compared with the last one. */
void hub_pattern_restart(hub_pattern_t *p);

/**
 * Check one block of the router's outputs as router_process_feeds() wrote them in ROUTER_FMT_S32: bus0 and bus1
 * stereo interleaved (frames * 2), phone interleaved with p->phone_feeds per frame (NULL when outputs <= 4).
 */
void hub_pattern_feed(hub_pattern_t *p, const int32_t *bus0, const int32_t *bus1, const int32_t *phone,
                      size_t frames);

#ifdef __cplusplus
}
#endif
