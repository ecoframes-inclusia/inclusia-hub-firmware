/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * audio_ring — lock-free single-producer / single-consumer byte ring for audio paths.
 *
 * Rules (feasibility study, "real-time audio rules"):
 *  - storage is supplied by the caller and allocated once at boot (internal SRAM for audio);
 *  - exactly one producer calls the write functions, exactly one consumer calls the
 *    read/peek/skip functions; level/space may be read from either side;
 *  - nothing blocks, nothing allocates. When the ring is full the producer drops the new
 *    data and the drop is counted. A consumer that fell behind discards the *oldest* data
 *    with audio_ring_skip() — so a late network task never stalls the audio path.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *buf;
    size_t mask;                     /* capacity - 1 (capacity is a power of two) */
    atomic_size_t head;              /* bytes ever written; producer-owned */
    atomic_size_t tail;              /* bytes ever read; consumer-owned */
    atomic_uint_least32_t overruns;  /* producer writes rejected because the ring was full */
    atomic_uint_least32_t dropped;   /* bytes rejected by the producer */
} audio_ring_t;

/** Initialise over caller-owned storage. Returns false unless capacity is a non-zero power of two. */
bool audio_ring_init(audio_ring_t *r, void *storage, size_t capacity);

size_t audio_ring_capacity(const audio_ring_t *r);

/** Bytes available to the consumer. */
size_t audio_ring_level(const audio_ring_t *r);

/** Bytes the producer can write without dropping. */
size_t audio_ring_space(const audio_ring_t *r);

/** Producer: write up to len bytes; returns bytes written. Any shortfall counts as dropped. */
size_t audio_ring_write(audio_ring_t *r, const void *src, size_t len);

/** Producer: write all len bytes or nothing (keeps audio frames whole). */
bool audio_ring_write_all(audio_ring_t *r, const void *src, size_t len);

/** Consumer: read up to len bytes; returns bytes read. */
size_t audio_ring_read(audio_ring_t *r, void *dst, size_t len);

/** Consumer: read exactly len bytes or nothing. */
bool audio_ring_read_all(audio_ring_t *r, void *dst, size_t len);

/** Consumer: copy up to len bytes without consuming them. */
size_t audio_ring_peek(const audio_ring_t *r, void *dst, size_t len);

/** Consumer: discard up to len of the oldest bytes; returns bytes discarded. */
size_t audio_ring_skip(audio_ring_t *r, size_t len);

/** Consumer: discard everything currently buffered. */
void audio_ring_flush(audio_ring_t *r);

/** Number of rejected producer writes since init. */
uint32_t audio_ring_overruns(const audio_ring_t *r);

/** Number of bytes rejected by the producer since init. */
uint32_t audio_ring_dropped_bytes(const audio_ring_t *r);

#ifdef __cplusplus
}
#endif
