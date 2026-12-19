/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * monitor_src - selection packing, channel pick, the tap side and the playback timing for the local
 * speaker (see monitor_src.h).
 */
#include "monitor_src.h"

int monitor_src_pack(monitor_src_kind_t kind, int index)
{
    if (kind == MONITOR_SRC_OFF || index < 0) {
        return MONITOR_SRC_PACKED_OFF;
    }
    if (index > MONITOR_SRC_MAX_INDEX) {
        index = MONITOR_SRC_MAX_INDEX; /* kept as a selection that no tap can play */
    }
    return kind == MONITOR_SRC_BROADCAST ? MONITOR_SRC_BCAST_BASE + index : index;
}

monitor_src_t monitor_src_unpack(int packed)
{
    if (packed < 0) {
        return (monitor_src_t){MONITOR_SRC_OFF, -1};
    }
    if (packed >= MONITOR_SRC_BCAST_BASE) {
        return (monitor_src_t){MONITOR_SRC_BROADCAST, packed - MONITOR_SRC_BCAST_BASE};
    }
    return (monitor_src_t){MONITOR_SRC_USB, packed};
}

bool monitor_src_usb_tap_idle(int packed)
{
    return monitor_src_unpack(packed).kind != MONITOR_SRC_USB;
}

monitor_take_t monitor_src_take(int packed, monitor_src_kind_t tap_kind, const int16_t *frames, size_t n_frames,
                                unsigned channels, int16_t *out)
{
    monitor_src_t s = monitor_src_unpack(packed);
    if (s.kind == MONITOR_SRC_OFF || s.kind != tap_kind) {
        return MONITOR_TAKE_NONE;
    }
    if ((unsigned)s.index >= channels) {
        return MONITOR_TAKE_OUT_OF_RANGE;
    }
    for (size_t i = 0; i < n_frames; i++) {
        out[i] = frames[i * channels + (unsigned)s.index];
    }
    return MONITOR_TAKE_COPIED;
}

bool monitor_src_feed(monitor_feed_t *f, int packed, monitor_src_kind_t tap_kind, const int16_t *frames,
                      size_t n_frames, unsigned channels)
{
    int16_t piece[MONITOR_SRC_PIECE_FRAMES];
    bool wrote = false;
    while (n_frames > 0) {
        size_t n = n_frames < MONITOR_SRC_PIECE_FRAMES ? n_frames : MONITOR_SRC_PIECE_FRAMES;
        monitor_take_t r = monitor_src_take(packed, tap_kind, frames, n, channels, piece);
        if (r != MONITOR_TAKE_COPIED) {
            if (r == MONITOR_TAKE_OUT_OF_RANGE && !atomic_load(&f->no_source)) {
                atomic_store(&f->no_source, true);
            }
            return wrote;
        }
        if (atomic_load(&f->no_source)) {
            atomic_store(&f->no_source, false);
        }
        if (audio_ring_write_all(f->ring, piece, n * sizeof(int16_t))) {
            wrote = true;
        } else {
            atomic_fetch_add(&f->dropped, 1);
        }
        frames += n * channels;
        n_frames -= n;
    }
    return wrote;
}

unsigned monitor_src_start_blocks(unsigned cushion_ms)
{
    const unsigned block_ms = MONITOR_SRC_BLOCK_US / 1000u;
    unsigned cushion = (cushion_ms + block_ms - 1) / block_ms;
    return MONITOR_SRC_DMA_DESC + (cushion ? cushion : 1u);
}

uint32_t monitor_src_ring_dma_us(unsigned start_blocks)
{
    return (start_blocks - 1u) * MONITOR_SRC_BLOCK_US + MONITOR_SRC_BLOCK_US / 2u;
}

uint32_t monitor_src_local_latency_us(unsigned cushion_ms, unsigned usb_target_ms)
{
    return usb_target_ms * 1000u + MONITOR_SRC_BLOCK_US + monitor_src_ring_dma_us(monitor_src_start_blocks(cushion_ms)) +
           MONITOR_SRC_DAC_US;
}

void monitor_src_ramp(int16_t *buf, size_t n, bool fade_in)
{
    for (size_t i = 0; i < n; i++) {
        int32_t g = (int32_t)(fade_in ? i : n - i); /* gain g / n: in 0 .. (n-1)/n, out 1 .. 1/n */
        buf[i] = (int16_t)((int32_t)buf[i] * g / (int32_t)n);
    }
}

unsigned monitor_src_skip_late(audio_ring_t *ring, unsigned silent)
{
    const size_t block_bytes = MONITOR_SRC_PIECE_FRAMES * sizeof(int16_t);
    size_t held = audio_ring_level(ring) / block_bytes;
    unsigned n = silent < held ? silent : (unsigned)held;
    audio_ring_skip(ring, (size_t)n * block_bytes);
    return n;
}
