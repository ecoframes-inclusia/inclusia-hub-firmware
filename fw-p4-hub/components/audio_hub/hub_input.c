/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_input.h"

#include <string.h>

void hub_input_init(hub_input_t *in, uint32_t frame_bytes, uint32_t block_frames, uint32_t target_bytes,
                    uint32_t rate_hz)
{
    memset(in, 0, sizeof *in);
    in->frame_bytes = frame_bytes ? frame_bytes : 1;
    in->block_bytes = block_frames * in->frame_bytes;
    in->target_bytes = target_bytes;
    in->start_bytes = target_bytes + in->block_bytes;
    in->rate_hz = rate_hz ? rate_hz : 1;
    in->state = HUB_INPUT_IDLE;
}

void hub_input_set_trim(hub_input_t *in, uint32_t margin_bytes, uint32_t hold_blocks, uint32_t ceil_bytes)
{
    in->trim_margin_bytes = margin_bytes - margin_bytes % in->frame_bytes;
    in->trim_hold_blocks = hold_blocks ? hold_blocks : 1;
    in->trim_ceil_bytes = ceil_bytes - ceil_bytes % in->frame_bytes;
    if (in->trim_ceil_bytes < in->trim_margin_bytes) {
        in->trim_ceil_bytes = in->trim_margin_bytes;
    }
    in->trim_high = 0;
    in->trim_more = false;
}

void hub_input_lag(hub_input_t *in, bool on, size_t lag_bytes)
{
    in->lag_on = on;
    in->lag_bytes = on ? (uint32_t)(lag_bytes - lag_bytes % in->frame_bytes) : 0u;
}

size_t hub_input_less_lag(const hub_input_t *in, size_t avail)
{
    if (!in->lag_on) {
        return avail;
    }
    return avail > in->lag_bytes ? avail - in->lag_bytes : 0;
}

uint32_t hub_input_us(const hub_input_t *in, size_t bytes)
{
    uint64_t frames = (uint64_t)(bytes / in->frame_bytes);
    return (uint32_t)(frames * 1000000u / in->rate_hz);
}

/* The current fall ended above the dry line or in a counted underrun: its lowest level (the last one)
 * joins the minimum for good. */
static void keep_fall(hub_input_t *in)
{
    if (in->falling && in->prev_us < in->min_kept_us) {
        in->min_kept_us = in->prev_us;
    }
    in->falling = false;
    in->fifo_min_us = in->min_kept_us;
}

static void finish_event(const hub_input_t *in, hub_input_step_t *s)
{
    if (s->event.ev == HUB_INPUT_EV_NONE) {
        return;
    }
    s->event.fifo_min_us = in->fifo_min_us;
    s->event.fifo_max_us = in->fifo_max_us;
    s->event.underruns = in->underruns;
    s->event.underruns_at_stop = in->underruns_at_stop;
}

/* The catch-up trim for a block that reads a whole block and leaves `after` bytes: the bytes to skip. */
static size_t trim(hub_input_t *in, size_t after)
{
    if (in->trim_margin_bytes == 0) {
        return 0;
    }
    if (!in->trim_more) {
        if (after <= in->target_bytes + in->trim_margin_bytes) {
            in->trim_high = 0;
            return 0;
        }
        if (after <= in->target_bytes + in->trim_ceil_bytes && ++in->trim_high < in->trim_hold_blocks) {
            return 0;
        }
    } else if (after <= in->target_bytes) {
        in->trim_more = false;
        in->trim_high = 0;
        return 0;
    }
    size_t skip = after - in->target_bytes;
    skip -= skip % in->frame_bytes;
    if (skip > in->block_bytes) {
        skip = in->block_bytes;
        in->trim_more = true; /* the rest in the next blocks, down to the target */
    } else {
        in->trim_more = false;
        in->trim_high = 0;
    }
    if (skip == 0) {
        return 0;
    }
    in->trims++;
    in->trim_frames += (uint32_t)(skip / in->frame_bytes);
    in->rate_trims++;
    in->rate_trim_frames += (uint32_t)(skip / in->frame_bytes);
    return skip;
}

hub_input_step_t hub_input_block(hub_input_t *in, bool streaming, size_t avail)
{
    hub_input_step_t s;
    memset(&s, 0, sizeof s);
    in->blk_running = false;

    if (!streaming) {
        if (in->state != HUB_INPUT_IDLE) {
            if (!in->ran) {
                s.event.ev = HUB_INPUT_EV_STOPPED_EARLY;
            } else {
                if (in->dry_pending) {
                    in->underruns_at_stop++;
                    s.event.dry_at_stop = true;
                }
                if (in->falling) { /* the laptop's final drain: not a dip of the stream */
                    in->falling = false;
                    in->fifo_min_us = in->min_kept_us;
                }
                s.event.ev = HUB_INPUT_EV_STOPPED;
            }
        }
        in->state = HUB_INPUT_IDLE;
        in->dry_pending = false;
        in->rate_on = false; /* a window cut short by the stop is dropped */
        in->last_read_frames = 0;
        in->last_pad_frames = 0;
        in->last_dry = false;
        finish_event(in, &s);
        return s;
    }

    if (in->state == HUB_INPUT_IDLE) {
        in->state = HUB_INPUT_PREFILL;
        in->ran = false;
        in->dry_pending = false;
        in->range_reset = true;
        in->falling = false;
        in->fade_next = true;
        in->rate_on = false;
        in->rate_windows = 0;
        in->trim_high = 0;
        in->trim_more = false;
        in->streams++;
        in->pos = 0;
        s.new_stream = true;
    }
    in->last_read_frames = 0;
    in->last_pad_frames = 0;
    in->last_dry = false;
    if (in->state == HUB_INPUT_PREFILL) {
        if (in->dry_pending && avail >= in->frame_bytes) {
            /* The dry block took every whole frame: this is new data, so the gap was inside the stream. */
            in->dry_pending = false;
            in->underruns++;
            keep_fall(in);
            in->prev_us = 0;
            s.event.ev = HUB_INPUT_EV_UNDERRUN;
        }
        if (avail < in->start_bytes) {
            if (in->ran) {
                in->last_pad_frames = in->block_bytes / in->frame_bytes;
            }
            finish_event(in, &s);
            return s;
        }
        in->state = HUB_INPUT_RUN;
        if (!in->ran) {
            in->ran = true;
            s.event.ev = HUB_INPUT_EV_RUNNING;
            s.event.fifo_us = hub_input_us(in, avail);
        }
    }
    in->blk_running = true;
    if (avail < in->block_bytes) {
        /* Dry: play what is there (fading out), pad with silence, rebuild the cushion. */
        s.read_bytes = avail - avail % in->frame_bytes;
        s.fade_out = s.read_bytes > 0;
        s.fade_in = in->fade_next && s.read_bytes > 0;
        in->fade_next = true;
        in->state = HUB_INPUT_PREFILL;
        in->dry_pending = true;
        in->last_dry = true;
        in->trim_high = 0;
        in->trim_more = false;
        in->last_pad_frames = (uint32_t)((in->block_bytes - s.read_bytes) / in->frame_bytes);
    } else {
        s.read_bytes = in->block_bytes;
        s.update_feedback = true;
        s.fade_in = in->fade_next;
        in->fade_next = false;
        size_t after = avail - in->block_bytes;
        if (in->lag_on) {
            /* pair-cost2: the trim holds the FIFO and the DMA together; the lag waits in the FIFO */
            const size_t less = after > in->lag_bytes ? after - in->lag_bytes : 0;
            const size_t ceil = (size_t)in->target_bytes + in->trim_ceil_bytes;
            if (in->trim_margin_bytes != 0 && !in->trim_more && after > ceil && less <= ceil) {
                in->rate_lag_held++;
            }
            in->rate_lag_blocks++;
            const uint32_t lag = in->lag_bytes / in->frame_bytes;
            if (lag > in->rate_lag_max) {
                in->rate_lag_max = lag;
            }
            after = less;
        }
        s.skip_bytes = trim(in, after);
    }
    in->last_read_frames = (uint32_t)((s.read_bytes + s.skip_bytes) / in->frame_bytes);
    finish_event(in, &s);
    return s;
}

void hub_input_take_pos(hub_input_t *in, uint32_t read_frames, uint32_t skip_frames, hub_input_pos_t *out)
{
    uint32_t block = in->block_bytes / in->frame_bytes;
    if (!in->blk_running) {
        read_frames = 0;
        skip_frames = 0;
    }
    if (read_frames > block) {
        read_frames = block;
    }
    out->running = in->blk_running;
    out->stream = in->streams;
    out->pos = in->pos;
    out->read = (uint16_t)read_frames;
    out->pad = (uint16_t)(block - read_frames);
    out->skipped = (uint16_t)skip_frames;
    in->pos += (uint64_t)read_frames + skip_frames;
}

/* The received rate: one window of HUB_INPUT_RATE_BLOCKS blocks after the level that opened it. */
static void rate_open(hub_input_t *in, uint32_t level)
{
    in->rate_on = true;
    in->rate_level0 = level;
    in->rate_blocks = 0;
    in->rate_read = 0;
    in->rate_pad = 0;
    in->rate_gaps = 0;
    in->rate_trims = 0;
    in->rate_trim_frames = 0;
    in->rate_lag_blocks = 0;
    in->rate_lag_max = 0;
    in->rate_lag_held = 0;
    in->rate_min = level;
    in->rate_max = level;
}

static void rate_close(hub_input_t *in, uint32_t level)
{
    hub_input_rate_t *r = &in->rate;
    uint64_t played = (uint64_t)in->rate_blocks * (in->block_bytes / in->frame_bytes);
    int64_t rx = (int64_t)in->rate_read + (int64_t)level - (int64_t)in->rate_level0;
    if (rx < 0) {
        rx = 0;
    }
    in->rate_windows++;
    r->window = in->rate_windows;
    r->played_frames = (uint32_t)played;
    r->rx_frames = (uint32_t)rx;
    r->ppm = (int32_t)((rx - (int64_t)played) * 1000000 / (int64_t)played);
    r->rx_millihz = (uint32_t)((uint64_t)rx * in->rate_hz * 1000u / played);
    r->pad_frames = in->rate_pad;
    r->gaps = in->rate_gaps;
    r->trims = in->rate_trims;
    r->trim_frames = in->rate_trim_frames;
    r->lag_blocks = in->rate_lag_blocks;
    r->lag_max_us = hub_input_us(in, (size_t)in->rate_lag_max * in->frame_bytes);
    r->lag_held = in->rate_lag_held;
    r->fifo_min_us = hub_input_us(in, (size_t)in->rate_min * in->frame_bytes);
    r->fifo_max_us = hub_input_us(in, (size_t)in->rate_max * in->frame_bytes);
    int32_t mag = r->ppm < 0 ? -r->ppm : r->ppm;
    r->report = r->window == 1 || r->gaps > 0 || r->trims > 0 || mag >= HUB_INPUT_RATE_NEWS_PPM ||
                r->window % HUB_INPUT_RATE_EVERY == 0 || r->lag_held > 0;
    in->rate_ready = true;
    rate_open(in, level);
}

static void rate_block(hub_input_t *in, uint32_t level)
{
    if (in->state == HUB_INPUT_IDLE || !in->ran) {
        return;
    }
    if (!in->rate_on) {
        if (in->state == HUB_INPUT_RUN) {
            rate_open(in, level);
        }
        return;
    }
    in->rate_blocks++;
    in->rate_read += in->last_read_frames;
    in->rate_pad += in->last_pad_frames;
    in->rate_gaps += in->last_dry ? 1u : 0u;
    if (level < in->rate_min) {
        in->rate_min = level;
    }
    if (level > in->rate_max) {
        in->rate_max = level;
    }
    if (in->rate_blocks >= HUB_INPUT_RATE_BLOCKS) {
        rate_close(in, level);
    }
}

bool hub_input_take_rate(hub_input_t *in, hub_input_rate_t *out)
{
    if (!in->rate_ready) {
        return false;
    }
    in->rate_ready = false;
    *out = in->rate;
    return true;
}

void hub_input_splice(int16_t *block, uint32_t n, const int16_t *ahead, uint32_t e, uint32_t channels)
{
    int32_t den = (int32_t)n + 1;
    /* Forward: block[i] is written after every block[i + e] it needs was read (e >= 1). */
    for (uint32_t i = 0; i < n; i++) {
        int32_t w = (int32_t)i + 1;
        const int16_t *b = i + e < n ? &block[(i + e) * channels] : &ahead[(i + e - n) * channels];
        for (uint32_t c = 0; c < channels; c++) {
            int16_t *x = &block[i * channels + c];
            *x = (int16_t)(((int32_t)*x * (den - w) + (int32_t)b[c] * w) / den);
        }
    }
}

void hub_input_fade(int16_t *frames, uint32_t n, uint32_t channels, bool in)
{
    int32_t den = (int32_t)n + 1;
    for (uint32_t i = 0; i < n; i++) {
        int32_t num = in ? (int32_t)i + 1 : (int32_t)(n - i);
        for (uint32_t c = 0; c < channels; c++) {
            int16_t *x = &frames[i * channels + c];
            *x = (int16_t)((int32_t)*x * num / den);
        }
    }
}

uint32_t hub_input_level(hub_input_t *in, size_t avail)
{
    uint32_t us = hub_input_us(in, avail);
    rate_block(in, (uint32_t)(avail / in->frame_bytes));
    if (in->state != HUB_INPUT_RUN) {
        return us;
    }
    if (in->range_reset) {
        in->range_reset = false;
        in->falling = false;
        in->prev_us = us;
        in->min_kept_us = us;
        in->fifo_min_us = us;
        in->fifo_max_us = us;
        return us;
    }
    if (us > in->fifo_max_us) {
        in->fifo_max_us = us;
    }
    if (us < in->prev_us) {
        in->falling = true;
        in->fifo_min_us = us < in->min_kept_us ? us : in->min_kept_us;
    } else {
        keep_fall(in);
        if (us < in->min_kept_us) {
            in->min_kept_us = us;
            in->fifo_min_us = us;
        }
    }
    in->prev_us = us;
    return us;
}

/* The 32-bit splice and fades weigh each frame by w / den as a Q24 fraction, one 32-bit division per frame and
 * none per sample (stall, 2026-10-08): the RISC-V P4 has no 64-bit divide, and libgcc's __divdi3 for every sample
 * of a 16-channel block (3840 a block) cost the kit's audio task about 1-2 ms per trimmed block, while the trim
 * fired 50-70 times a second (docs/research/p4-audio-stall-2026-10-08.md). x + (b - x) * g in 64 bits stays
 * between x and b, so it never overflows; the result is within 1 of the exact quotient in the 24-bit sample's
 * bits 31..8 (|error| <= 2^-24 of the step). */
#define Q24_HALF (1 << 23)

/* w / den in Q24, w <= den; a 32-bit division for the 5 ms block's w <= 241 (once per frame). */
static inline uint32_t q24_weight(uint32_t w, uint32_t den)
{
    return w < 256u ? (w << 24) / den : (uint32_t)(((uint64_t)w << 24) / den);
}

void hub_input_splice32(int32_t *block, uint32_t n, const int32_t *ahead, uint32_t e, uint32_t channels)
{
    const uint32_t den = n + 1;
    for (uint32_t i = 0; i < n; i++) {
        const int64_t g = (int64_t)q24_weight(i + 1, den);
        const int32_t *b = i + e < n ? &block[(i + e) * channels] : &ahead[(i + e - n) * channels];
        for (uint32_t c = 0; c < channels; c++) {
            int32_t *x = &block[i * channels + c];
            const int64_t d = (int64_t)b[c] - *x;
            *x = (int32_t)(*x + ((d * g + Q24_HALF) >> 24));
        }
    }
}

void hub_input_fade32(int32_t *frames, uint32_t n, uint32_t channels, bool in)
{
    const uint32_t den = n + 1;
    for (uint32_t i = 0; i < n; i++) {
        const int64_t g = (int64_t)q24_weight(in ? i + 1 : n - i, den);
        for (uint32_t c = 0; c < channels; c++) {
            int32_t *x = &frames[i * channels + c];
            *x = (int32_t)(((int64_t)*x * g + Q24_HALF) >> 24);
        }
    }
}

void hub_input_widen16(void *buf, uint32_t n, uint32_t in_ch, uint32_t out_ch)
{
    const int16_t *in = buf;
    int32_t *out = buf;
    /* Back to front: frame i's output (bytes 4 * out_ch * i ..) starts at or after its input (2 * in_ch * i ..)
     * and only overlaps the inputs of later frames, which are already widened. Within a frame the channels go
     * from the last to the first for the same reason; the input frame is copied first as it may overlap. */
    for (uint32_t i = n; i-- > 0;) {
        int16_t f[32];
        uint32_t k = in_ch < 32 ? in_ch : 32;
        for (uint32_t c = 0; c < k; c++) {
            f[c] = in[(size_t)i * in_ch + c];
        }
        for (uint32_t c = out_ch; c-- > 0;) {
            out[(size_t)i * out_ch + c] = c < k ? (int32_t)f[c] * 65536 : 0;
        }
    }
}
