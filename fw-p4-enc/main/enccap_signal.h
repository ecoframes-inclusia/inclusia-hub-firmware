/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * enccap_signal: the capacity bench's test sound, made by code (no recording in the image). Pure C, no ESP calls.
 *
 * Speech-like syllables (a pitch glide with harmonics under three moving resonances, plus fricative noise and short
 * pauses) over a slow four-chord pad with a soft noise floor: an Opus encoder finds tones, transients, noise and
 * near-silence in it, as in a film's sound. The same samples on every run and every chip of one build.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fills pcm with n mono samples at `rate` Hz (s16). The peak stays below full scale (about -3 dBFS). */
void enccap_signal_fill(int16_t *pcm, size_t n, uint32_t rate);

#ifdef __cplusplus
}
#endif
