/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_ring.h"

#include <string.h>

bool audio_ring_init(audio_ring_t *r, void *storage, size_t capacity)
{
    if (r == NULL || storage == NULL || capacity == 0 || (capacity & (capacity - 1)) != 0) {
        return false;
    }
    r->buf = storage;
    r->mask = capacity - 1;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    atomic_init(&r->overruns, 0);
    atomic_init(&r->dropped, 0);
    return true;
}

size_t audio_ring_capacity(const audio_ring_t *r)
{
    return r->mask + 1;
}

size_t audio_ring_level(const audio_ring_t *r)
{
    size_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    return head - tail;
}

size_t audio_ring_space(const audio_ring_t *r)
{
    return audio_ring_capacity(r) - audio_ring_level(r);
}

/* Copy len bytes into the ring starting at logical position pos (handles wrap). */
static void copy_in(audio_ring_t *r, size_t pos, const uint8_t *src, size_t len)
{
    size_t off = pos & r->mask;
    size_t first = audio_ring_capacity(r) - off;
    if (first > len) {
        first = len;
    }
    memcpy(r->buf + off, src, first);
    memcpy(r->buf, src + first, len - first);
}

static void copy_out(const audio_ring_t *r, size_t pos, uint8_t *dst, size_t len)
{
    size_t off = pos & r->mask;
    size_t first = audio_ring_capacity(r) - off;
    if (first > len) {
        first = len;
    }
    memcpy(dst, r->buf + off, first);
    memcpy(dst + first, r->buf, len - first);
}

static void count_drop(audio_ring_t *r, size_t bytes)
{
    atomic_fetch_add_explicit(&r->overruns, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&r->dropped, (uint_least32_t)bytes, memory_order_relaxed);
}

size_t audio_ring_write(audio_ring_t *r, const void *src, size_t len)
{
    size_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    size_t space = audio_ring_capacity(r) - (head - tail);
    size_t n = len < space ? len : space;

    if (n > 0) {
        copy_in(r, head, src, n);
        atomic_store_explicit(&r->head, head + n, memory_order_release);
    }
    if (n < len) {
        count_drop(r, len - n);
    }
    return n;
}

bool audio_ring_write_all(audio_ring_t *r, const void *src, size_t len)
{
    size_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (audio_ring_capacity(r) - (head - tail) < len) {
        count_drop(r, len);
        return false;
    }
    copy_in(r, head, src, len);
    atomic_store_explicit(&r->head, head + len, memory_order_release);
    return true;
}

size_t audio_ring_peek(const audio_ring_t *r, void *dst, size_t len)
{
    size_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t avail = head - tail;
    size_t n = len < avail ? len : avail;
    if (n > 0) {
        copy_out(r, tail, dst, n);
    }
    return n;
}

size_t audio_ring_read(audio_ring_t *r, void *dst, size_t len)
{
    size_t n = audio_ring_peek(r, dst, len);
    if (n > 0) {
        size_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
        atomic_store_explicit(&r->tail, tail + n, memory_order_release);
    }
    return n;
}

bool audio_ring_read_all(audio_ring_t *r, void *dst, size_t len)
{
    if (audio_ring_level(r) < len) {
        return false;
    }
    return audio_ring_read(r, dst, len) == len;
}

size_t audio_ring_skip(audio_ring_t *r, size_t len)
{
    size_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t avail = head - tail;
    size_t n = len < avail ? len : avail;
    atomic_store_explicit(&r->tail, tail + n, memory_order_release);
    return n;
}

void audio_ring_flush(audio_ring_t *r)
{
    size_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    atomic_store_explicit(&r->tail, head, memory_order_release);
}

uint32_t audio_ring_overruns(const audio_ring_t *r)
{
    return (uint32_t)atomic_load_explicit(&r->overruns, memory_order_relaxed);
}

uint32_t audio_ring_dropped_bytes(const audio_ring_t *r)
{
    return (uint32_t)atomic_load_explicit(&r->dropped, memory_order_relaxed);
}
