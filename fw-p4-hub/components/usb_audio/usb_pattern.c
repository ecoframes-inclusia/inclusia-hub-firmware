/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_pattern — see usb_pattern.h.
 */
#include "usb_pattern.h"

#include <string.h>

void usb_pattern_init(usb_pattern_t *p, uint8_t channels)
{
    memset(p, 0, sizeof *p);
    p->channels = channels > USB_PATTERN_MAX_CH ? USB_PATTERN_MAX_CH : channels;
}

void usb_pattern_restart(usb_pattern_t *p)
{
    p->valid = 0;
}

/* a - b on the 13-bit count circle, in -4096..4095. */
static int count_diff(unsigned a, unsigned b)
{
    int d = (int)((a - b) & USB_PATTERN_COUNT_MASK);
    return d >= 4096 ? d - 8192 : d;
}

static bool is_near(int d)
{
    return d >= -2 && d <= 2;
}

void usb_pattern_feed(usb_pattern_t *p, const int16_t *frames, size_t n_frames)
{
    const unsigned nch = p->channels;
    const uint8_t all = (uint8_t)((1u << nch) - 1u);
    for (size_t i = 0; i < n_frames; i++, frames += nch) {
        bool silent = true;
        for (unsigned c = 0; c < nch; c++) {
            silent &= frames[c] == 0;
        }
        if (silent) {
            p->silent_frames++;
            p->valid = 0; /* a pause: the next frame starts a new run */
            continue;
        }
        /* Which channels carry their own id, and the count of the first of them (the reference). */
        uint8_t id_err = 0;
        int ref = -1;
        for (unsigned c = 0; c < nch; c++) {
            uint16_t w = (uint16_t)frames[c];
            if ((w >> USB_PATTERN_ID_SHIFT) != c) {
                id_err |= (uint8_t)(1u << c);
            } else if (ref < 0) {
                ref = (int)(w & USB_PATTERN_COUNT_MASK);
            }
        }
        /* stepped: count does not follow this channel's previous one; odd: differs from the reference;
         * gross: either of them by more than 2 LSB. */
        uint8_t stepped = 0;
        uint8_t odd = 0;
        uint8_t gross = id_err;
        const uint8_t had = p->valid;
        for (unsigned c = 0; c < nch; c++) {
            uint8_t bit = (uint8_t)(1u << c);
            if (id_err & bit) {
                continue;
            }
            uint16_t count = (uint16_t)frames[c] & USB_PATTERN_COUNT_MASK;
            if (had & bit) {
                int d = count_diff(count, p->last[c] + 1u);
                if (d != 0) {
                    stepped |= bit;
                    gross |= is_near(d) ? 0 : bit;
                }
            }
            if ((int)count != ref) {
                odd |= bit;
                gross |= is_near(count_diff(count, (unsigned)ref)) ? 0 : bit;
            }
            p->last[c] = count;
        }
        p->valid = (uint8_t)(all & ~id_err);

        if (id_err == 0 && odd == 0 && stepped == 0) {
            p->ok_frames++;
        } else if (id_err == 0 && odd == 0 && stepped == (had & all)) {
            p->jumps++; /* the whole frame is right, only its place in the sequence is not */
        } else {
            p->bad_frames++;
            p->near_frames += gross == 0;
            p->bad_mask |= (uint8_t)(id_err | odd | stepped);
        }
    }
}

void usb_pattern24_init(usb_pattern24_t *p, uint8_t channels)
{
    memset(p, 0, sizeof *p);
    p->channels = channels > USB_PATTERN24_MAX_CH ? USB_PATTERN24_MAX_CH : channels;
}

void usb_pattern24_restart(usb_pattern24_t *p)
{
    p->valid = 0;
    p->prev_low_zero = false;
}

/* a - b on the 20-bit count circle. */
static int count24_diff(uint32_t a, uint32_t b)
{
    int d = (int)((a - b) & USB_PATTERN24_COUNT_MASK);
    return d >= 0x80000 ? d - 0x100000 : d;
}

/* The same classification as usb_pattern_feed(), on 24-bit words with 16 channels. */
void usb_pattern24_feed(usb_pattern24_t *p, const int32_t *frames, size_t n_frames)
{
    const unsigned nch = p->channels;
    const uint16_t all = (uint16_t)((1u << nch) - 1u);
    for (size_t i = 0; i < n_frames; i++, frames += nch) {
        bool silent = true;
        bool padded = false;
        for (unsigned c = 0; c < nch; c++) {
            silent &= frames[c] == 0;
            padded |= ((uint32_t)frames[c] & 0xFFu) != 0;
        }
        if (silent) {
            p->silent_frames++;
            p->valid = 0;
            p->prev_low_zero = false;
            continue;
        }
        p->padded_frames += padded;
        uint16_t id_err = 0;
        bool low_zero = true; /* every channel's bits 7..0 of the 24 are zero */
        int32_t ref = -1;
        for (unsigned c = 0; c < nch; c++) {
            const uint32_t w = (uint32_t)frames[c] >> 8;
            low_zero &= (w & 0xFFu) == 0;
            if ((w >> USB_PATTERN24_ID_SHIFT) != c) {
                id_err |= (uint16_t)(1u << c);
            } else if (ref < 0) {
                ref = (int32_t)(w & USB_PATTERN24_COUNT_MASK);
            }
        }
        uint16_t stepped = 0;
        uint16_t odd = 0;
        uint16_t gross = id_err;
        const uint16_t had = p->valid;
        for (unsigned c = 0; c < nch; c++) {
            const uint16_t bit = (uint16_t)(1u << c);
            if (id_err & bit) {
                continue;
            }
            const uint32_t count = ((uint32_t)frames[c] >> 8) & USB_PATTERN24_COUNT_MASK;
            if (had & bit) {
                const int d = count24_diff(count, p->last[c] + 1u);
                if (d != 0) {
                    stepped |= bit;
                    gross |= is_near(d) ? 0 : bit;
                }
            }
            if ((int32_t)count != ref) {
                odd |= bit;
                gross |= is_near(count24_diff(count, (uint32_t)ref)) ? 0 : bit;
            }
            p->last[c] = count;
        }
        p->valid = (uint16_t)(all & ~id_err);
        /* Cut to 16 bits, the count's low 8 bits stay 0, so 256 frames repeat one count: this frame and the
         * one before both have a zero low byte, which two frames of the real pattern never have. Checked
         * before the jump test, which would take the repeats for frames lost or repeated. */
        const bool cut16 = id_err == 0 && low_zero && p->prev_low_zero && stepped != 0;
        p->prev_low_zero = id_err == 0 && low_zero;

        if (id_err == 0 && odd == 0 && stepped == 0) {
            p->ok_frames++;
        } else if (!cut16 && id_err == 0 && odd == 0 && stepped == (had & all)) {
            p->jumps++;
        } else {
            const uint16_t wrong = (uint16_t)(id_err | odd | stepped);
            p->bad_frames++;
            p->near_frames += gross == 0;
            p->trunc16_frames += cut16;
            p->bad_mask |= wrong;
            for (unsigned c = 0; c < nch; c++) {
                p->bad_ch[c] += (wrong >> c) & 1u;
            }
        }
    }
}
