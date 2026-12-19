/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_ring - the 16-channel card's input ring and the 32-bit read's sample helpers (usb_audio.c).
 *
 * Why (2026-10-07, p4-usb/show16): TinyUSB's receive FIFO takes at most 32 768 bytes, which is 10.7 ms of
 * the 16-channel 24-bit card (64 B per frame). The show builds hold a 16 ms input cushion
 * (CONFIG_HUB_USB_TARGET_MS, audio_hub's catch-up trim two blocks above it), which does not fit. With
 * CONFIG_HUB_USB_CARD16_RING the audio task moves every whole frame TinyUSB has received into this ring
 * (48 ms in PSRAM) at each usb_audio_available*() / usb_audio_read*() call, so TinyUSB's FIFO holds only
 * what arrived since the last block (about 5 ms) and the cushion lives here. One reader and one writer, both
 * the audio task: no locks. Pure C, no ESP-IDF: host tests in test/test_usb_ring.c.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *buf;         /* cap_frames x frame_bytes; NULL = no ring */
    uint32_t frame_bytes;
    uint32_t cap_frames;
    uint32_t rd;          /* the oldest frame's index, 0 .. cap_frames - 1 */
    uint32_t count;       /* frames held */
} usb_ring_t;

/** Source of usb_ring_fill(): write exactly `bytes` (whole frames) to dst if it can; returns the bytes
 *  written (TinyUSB's tud_audio_n_read() in the firmware). */
typedef uint32_t (*usb_ring_src_fn)(void *ctx, void *dst, uint32_t bytes);

void usb_ring_init(usb_ring_t *r, void *buf, uint32_t cap_frames, uint32_t frame_bytes);
void usb_ring_clear(usb_ring_t *r);
static inline uint32_t usb_ring_frames(const usb_ring_t *r)
{
    return r->count;
}
static inline uint32_t usb_ring_space(const usb_ring_t *r)
{
    return r->cap_frames - r->count;
}

/** Move up to max_frames whole frames from src into the ring (as many as fit; at most two src calls, at
 *  the wrap). Returns the frames moved; a short src stops there. */
uint32_t usb_ring_fill(usb_ring_t *r, uint32_t max_frames, usb_ring_src_fn src, void *ctx);

/** Take up to n frames, oldest first, into dst. Returns the frames taken. */
uint32_t usb_ring_take(usb_ring_t *r, void *dst, uint32_t n);

/* The same moves as copies the caller makes (core16, 2026-10-10: the firmware gives them to the GDMA,
 * CONFIG_HUB_USB_RING_DMA, so the ring's PSRAM lines never pass through the L2 cache): plan, copy every
 * planned copy, then commit. A plan does not change the ring; the copies never cross the ring's end. */
#define USB_RING_COPIES_MAX 3

typedef struct {
    void *dst;
    const void *src;
    uint32_t bytes;
} usb_ring_copy_t;

/** Plan the move of up to max_frames whole frames into the ring (as many as fit) from a source in two linear
 *  parts, a_bytes at src_a then b_bytes at src_b (TinyUSB's FIFO around its wrap; a frame may straddle it).
 *  Fills c[] with *n_copies copies (at most USB_RING_COPIES_MAX) and returns the frames planned. */
uint32_t usb_ring_plan_fill(const usb_ring_t *r, uint32_t max_frames, const void *src_a, uint32_t a_bytes,
                            const void *src_b, uint32_t b_bytes, usb_ring_copy_t c[USB_RING_COPIES_MAX],
                            int *n_copies);

/** Plan taking up to n frames, oldest first, into dst: at most two copies (the ring's wrap). Returns the
 *  frames planned. */
uint32_t usb_ring_plan_take(const usb_ring_t *r, void *dst, uint32_t n, usb_ring_copy_t c[USB_RING_COPIES_MAX],
                            int *n_copies);

/** After the planned copies are done: the frames planned by usb_ring_plan_fill() / usb_ring_plan_take(). */
static inline void usb_ring_commit_fill(usb_ring_t *r, uint32_t frames)
{
    r->count += frames;
}
static inline void usb_ring_commit_take(usb_ring_t *r, uint32_t frames)
{
    if (frames > 0) {
        r->rd = (r->rd + frames) % r->cap_frames;
        r->count -= frames;
    }
}

/** 24-bit samples in 4-byte subslots (MSB-justified, as the card's wire carries them): the low byte is the
 *  subslot's padding and is cleared, so exactly the 24 bits the card declares go on. */
static inline void usb_pcm_keep24(int32_t *s, size_t n_samples)
{
    for (size_t i = 0; i < n_samples; i++) {
        s[i] = (int32_t)((uint32_t)s[i] & 0xFFFFFF00u);
    }
}

/** n_samples 16-bit samples at the start of buf widened in place to 32 bit, MSB-justified (s16 << 16):
 *  the 32-bit read of the 2-, 4- and 8-channel cards. buf holds 4 x n_samples bytes. */
static inline void usb_pcm_widen16(void *buf, size_t n_samples)
{
    const int16_t *in = (const int16_t *)buf;
    int32_t *out = (int32_t *)buf;
    /* From the end: out[i] covers in[2i] and in[2i + 1], which are read before (2i >= i). */
    for (size_t i = n_samples; i-- > 0;) {
        out[i] = (int32_t)((uint32_t)(uint16_t)in[i] << 16);
    }
}

#ifdef __cplusplus
}
#endif
