/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_pattern — bit-exact check of the USB stream against the H4 test pattern
 * (docs/runbooks/p4-usb-h4.md; CONFIG_HUB_USB_PATTERN_CHECK).
 *
 * Pattern: frame n, channel c (0-based, 0..7) carries the 16-bit word (c << 13) | (n & 0x1FFF).
 * The top 3 bits name the channel (channels 4..7 are negative, so the sign bit is exercised too);
 * the low 13 bits count frames (period 8192 frames = 170.7 ms). Any change on the way breaks it:
 * a swapped or remapped channel, a downmix, an LFE low-pass or bass management on USB 3+4, a volume
 * other than unity, dither, resampling, and a lost or repeated frame.
 *
 * Pure C (no ESP-IDF): test/test_usb_pattern.c runs it on the PC. One writer: the caller serialises.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USB_PATTERN_MAX_CH     8
#define USB_PATTERN_ID_SHIFT   13
#define USB_PATTERN_COUNT_MASK 0x1FFFu

typedef struct {
    uint8_t channels;
    uint8_t valid;           /* bit c: last[c] holds channel c's previous count */
    uint16_t last[USB_PATTERN_MAX_CH];
    uint32_t ok_frames;      /* every channel carries its own word and follows the previous frame */
    uint32_t bad_frames;     /* at least one channel carries a wrong word (silence excluded) */
    uint32_t near_frames;    /* bad frames whose wrong words are all within 2 LSB of the right one:
                                a float/integer scaling or dither on the laptop, not a remap or filter */
    uint32_t jumps;          /* every channel right, but all skipped together: frames lost or repeated */
    uint32_t silent_frames;  /* every channel zero (player not started, paused or stopped) */
    uint8_t bad_mask;        /* bit c: channel c (USB channel c + 1) was wrong at least once */
} usb_pattern_t;

/** The word channel ch carries in frame n (for generators and tests). */
static inline int16_t usb_pattern_word(unsigned ch, uint32_t n)
{
    return (int16_t)(uint16_t)((ch << USB_PATTERN_ID_SHIFT) | (n & USB_PATTERN_COUNT_MASK));
}

/** Clear all counters. channels: 1..USB_PATTERN_MAX_CH (larger values are clamped). */
void usb_pattern_init(usb_pattern_t *p, uint8_t channels);

/** Forget the previous frame (a new stream, a flush): the next frame is not compared with it. */
void usb_pattern_restart(usb_pattern_t *p);

/** Check n_frames interleaved frames of p->channels samples each. */
void usb_pattern_feed(usb_pattern_t *p, const int16_t *frames, size_t n_frames);

/*
 * The 24-bit pattern of the 16-channel card (ADR-0020 bench experiment 2, CONFIG_HUB_USB_CARD16), checked
 * on the raw USB data: 4-byte subslots, the 24-bit sample in the top 3 bytes, the low byte padding.
 * Frame n, channel c (0..15) carries the 24-bit word (c << 20) | (n & 0xFFFFF): the top 4 bits name the
 * channel (8..15 negative), the low 20 bits count frames (period 1 048 576 frames = 21.85 s). Every bit
 * of the 24 changes within a period, the lowest 8 every frame, so a path cut to 16 bits, a byte swap, a
 * remap, a volume, dither or resampling all show. Counted as for the 16-bit pattern, plus:
 *   trunc16 - bad frames whose every channel has its own id and a zero low byte (bits 7..0 of the 24), as
 *             had the frame before: the stream went through 16 bits somewhere (a 16-bit source file, a
 *             16-bit mixer format);
 *   padded  - frames with a non-zero padding byte in some channel (not an error of the 24 bits: a 32-bit
 *             source or a float path with dither; the experiment expects 0);
 *   bad_ch  - wrong samples per channel (USB channel c + 1).
 */
#define USB_PATTERN24_MAX_CH     16
#define USB_PATTERN24_ID_SHIFT   20
#define USB_PATTERN24_COUNT_MASK 0xFFFFFu

typedef struct {
    uint8_t channels;
    uint16_t valid;          /* bit c: last[c] holds channel c's previous count */
    bool prev_low_zero;      /* the previous frame had every id right and a zero low byte */
    uint32_t last[USB_PATTERN24_MAX_CH];
    uint32_t ok_frames;
    uint32_t bad_frames;
    uint32_t near_frames;    /* bad frames whose wrong words are all within 2 LSB (of 24 bits) */
    uint32_t trunc16_frames; /* bad frames that look cut to 16 bits (see above) */
    uint32_t jumps;
    uint32_t silent_frames;
    uint32_t padded_frames;
    uint16_t bad_mask;       /* bit c: channel c was wrong at least once */
    uint32_t bad_ch[USB_PATTERN24_MAX_CH];
} usb_pattern24_t;

/** The 4-byte subslot channel ch carries in frame n (for generators and tests). */
static inline int32_t usb_pattern24_word(unsigned ch, uint32_t n)
{
    return (int32_t)((((uint32_t)ch << USB_PATTERN24_ID_SHIFT) | (n & USB_PATTERN24_COUNT_MASK)) << 8);
}

/** Clear all counters. channels: 1..USB_PATTERN24_MAX_CH (larger values are clamped). */
void usb_pattern24_init(usb_pattern24_t *p, uint8_t channels);

/** Forget the previous frame (a new stream, a flush). */
void usb_pattern24_restart(usb_pattern24_t *p);

/** Check n_frames interleaved frames of p->channels 4-byte subslots each (as they came over USB). */
void usb_pattern24_feed(usb_pattern24_t *p, const int32_t *frames, size_t n_frames);

/** The hub's view of the 16-channel card (CONFIG_HUB_USB_CARD16): the first out_ch of in_ch channels, the
 *  top 16 bits of each 4-byte subslot (truncated, no dither: the experiment's stand-in for p4-audio's
 *  32-bit path). */
static inline void usb_pcm_top16(const int32_t *in, size_t n_frames, unsigned in_ch, int16_t *out, unsigned out_ch)
{
    for (size_t i = 0; i < n_frames; i++, in += in_ch, out += out_ch) {
        for (unsigned c = 0; c < out_ch; c++) {
            out[c] = (int16_t)(uint16_t)((uint32_t)in[c] >> 16);
        }
    }
}

#ifdef __cplusplus
}
#endif
