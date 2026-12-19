/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Multichannel s16 delay line with click-free delay changes.
 *
 * Used on the P4 to add a fixed, adjustable delay to the Auracast feed (e.g. to line it up with
 * the Wi-Fi multicast path, study p.35). A new delay is reached by a linear crossfade between
 * the old and the new read tap over xfade_frames; a change requested during a crossfade is
 * queued and started when the current one ends.
 *
 * Not thread-safe: call dsp_delay_set() from the thread that calls dsp_delay_process_s16().
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t *buf;           /* capacity * channels samples, caller-owned */
    uint32_t capacity;      /* frames; the maximum delay is capacity - 1 */
    uint32_t channels;
    uint32_t wpos;          /* frame index written next */
    uint32_t delay;         /* current (or fade-from) delay in frames */
    uint32_t target;        /* fade-to delay */
    uint32_t pending;       /* queued delay */
    uint32_t xfade_len;
    uint32_t xfade_pos;
    bool fading;
    bool has_pending;
} dsp_delay_t;

/** storage must hold capacity_frames * channels samples; it is cleared here. */
bool dsp_delay_init(dsp_delay_t *d, int16_t *storage, uint32_t capacity_frames, unsigned channels,
                    uint32_t initial_delay_frames, uint32_t xfade_frames);

/** Request a new delay (frames). Returns false if it does not fit in the storage. */
bool dsp_delay_set(dsp_delay_t *d, uint32_t delay_frames);

/** Delay that will be in effect once any fade completes. */
uint32_t dsp_delay_get(const dsp_delay_t *d);

/** Process interleaved frames; in and out may be the same buffer. */
void dsp_delay_process_s16(dsp_delay_t *d, const int16_t *in, int16_t *out, size_t frames);

#ifdef __cplusplus
}
#endif
