/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_ring - the 16-channel card's input ring (usb_ring.h).
 */
#include "usb_ring.h"

#include <string.h>

void usb_ring_init(usb_ring_t *r, void *buf, uint32_t cap_frames, uint32_t frame_bytes)
{
    r->buf = (uint8_t *)buf;
    r->frame_bytes = frame_bytes;
    r->cap_frames = buf ? cap_frames : 0;
    usb_ring_clear(r);
}

void usb_ring_clear(usb_ring_t *r)
{
    r->rd = 0;
    r->count = 0;
}

uint32_t usb_ring_fill(usb_ring_t *r, uint32_t max_frames, usb_ring_src_fn src, void *ctx)
{
    uint32_t n = usb_ring_space(r);
    if (n > max_frames) {
        n = max_frames;
    }
    uint32_t moved = 0;
    while (moved < n) {
        const uint32_t wr = (r->rd + r->count) % r->cap_frames;
        uint32_t k = r->cap_frames - wr; /* contiguous up to the end of the buffer */
        if (k > n - moved) {
            k = n - moved;
        }
        const uint32_t got = src(ctx, r->buf + (size_t)wr * r->frame_bytes, k * r->frame_bytes) / r->frame_bytes;
        r->count += got;
        moved += got;
        if (got < k) {
            break;
        }
    }
    return moved;
}

uint32_t usb_ring_take(usb_ring_t *r, void *dst, uint32_t n)
{
    if (n > r->count) {
        n = r->count;
    }
    uint8_t *out = (uint8_t *)dst;
    uint32_t taken = 0;
    while (taken < n) {
        uint32_t k = r->cap_frames - r->rd;
        if (k > n - taken) {
            k = n - taken;
        }
        memcpy(out + (size_t)taken * r->frame_bytes, r->buf + (size_t)r->rd * r->frame_bytes, (size_t)k * r->frame_bytes);
        r->rd = (r->rd + k) % r->cap_frames;
        r->count -= k;
        taken += k;
    }
    return taken;
}

uint32_t usb_ring_plan_fill(const usb_ring_t *r, uint32_t max_frames, const void *src_a, uint32_t a_bytes,
                            const void *src_b, uint32_t b_bytes, usb_ring_copy_t c[USB_RING_COPIES_MAX],
                            int *n_copies)
{
    *n_copies = 0;
    uint32_t n = usb_ring_space(r);
    if (n > max_frames) {
        n = max_frames;
    }
    if (n == 0) {
        return 0;
    }
    if (n > (a_bytes + b_bytes) / r->frame_bytes) {
        n = (a_bytes + b_bytes) / r->frame_bytes;
    }
    const uint32_t ring_bytes = r->cap_frames * r->frame_bytes;
    uint32_t wr = (r->rd + r->count) % r->cap_frames * r->frame_bytes;
    const uint8_t *s = (const uint8_t *)src_a;
    uint32_t s_left = a_bytes;
    uint32_t left = n * r->frame_bytes;
    /* Each copy ends at the end of the move, of part a (once) or of the ring (once): three at most. */
    while (left > 0) {
        if (s_left == 0) {
            s = (const uint8_t *)src_b;
            s_left = b_bytes;
        }
        uint32_t k = left;
        if (k > s_left) {
            k = s_left;
        }
        if (k > ring_bytes - wr) {
            k = ring_bytes - wr;
        }
        c[*n_copies] = (usb_ring_copy_t){.dst = r->buf + wr, .src = s, .bytes = k};
        (*n_copies)++;
        s += k;
        s_left -= k;
        left -= k;
        wr += k;
        if (wr == ring_bytes) {
            wr = 0;
        }
    }
    return n;
}

uint32_t usb_ring_plan_take(const usb_ring_t *r, void *dst, uint32_t n, usb_ring_copy_t c[USB_RING_COPIES_MAX],
                            int *n_copies)
{
    *n_copies = 0;
    if (n > r->count) {
        n = r->count;
    }
    uint8_t *out = (uint8_t *)dst;
    uint32_t rd = r->rd;
    uint32_t taken = 0;
    while (taken < n) {
        uint32_t k = r->cap_frames - rd; /* contiguous up to the end of the buffer */
        if (k > n - taken) {
            k = n - taken;
        }
        c[*n_copies] = (usb_ring_copy_t){.dst = out + (size_t)taken * r->frame_bytes,
                                         .src = r->buf + (size_t)rd * r->frame_bytes,
                                         .bytes = k * r->frame_bytes};
        (*n_copies)++;
        rd = (rd + k) % r->cap_frames;
        taken += k;
    }
    return n;
}
