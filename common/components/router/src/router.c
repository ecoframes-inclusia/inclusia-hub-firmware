/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router.h"

#include <stdio.h>
#include <string.h>

#include "dsp_format.h"
#include "router_route.h"

/* core16 (2026-10-09, audio_hub's CONFIG_AUDIO_HUB_HOT_IRAM, the headless 16-channel build): the functions the audio
 * task runs every block live in the ESP32-P4's SPM (8 KB of zero-wait RAM that is not heap, so not DMA-capable RAM
 * taken from the microSD), out of the flash cache that the phone encoders on core 1 evict
 * (docs/research/p4-audio-core16-2026-10-09.md). Elsewhere, and on the host, nothing changes. */
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_AUDIO_HUB_HOT_IRAM) && defined(CONFIG_IDF_TARGET_ESP32P4)
#include "esp_attr.h"
#define ROUTER_HOT SPM_IRAM_ATTR
#else
#define ROUTER_HOT
#endif

/* router_t.mid: index (0..2) of the slot published last, plus FRESH until the audio task takes it. */
#define SLOT_MASK  3u
#define SLOT_FRESH 4u

#define SCRATCH_FRAMES (sizeof(((router_t *)0)->scratch) / sizeof(int16_t))

/* Routing-check hash of each channel's samples (FNV-1a, one step per sample). */
#define CHK_HASH_BASIS 2166136261u
#define CHK_HASH_PRIME 16777619u

static void check_reset(router_t *r);

#define QUIET_RUN 16 /* frames between two looks at whether every channel has shown sound */

#ifdef ROUTER_TEST_HOOKS
bool router_test_full_pass;
bool router_test_no_rows;
#define FULL_PASS router_test_full_pass
#define NO_ROWS   router_test_no_rows
#else
#define FULL_PASS false
#define NO_ROWS   false
#endif

/* ------------------------------------------------------------------------- */
/* Quiet channels (core16, 2026-10-09)                                        */
/* ------------------------------------------------------------------------- */

/*
 * Bit c: input channel c is digital silence in this block (every sample 0). One sequential pass over the block.
 * On the 16-channel card most channels carry nothing most of the time; the shortcuts that use this mask give
 * exactly the samples, meters, flags and check sums of the full pass (test_router_quiet.c compares them bit for
 * bit), without reading those channels again, one cache line per sample, channel by channel.
 */
static uint32_t quiet_channels(const router_t *r, const void *in, size_t frames)
{
    if (FULL_PASS) {
        return 0;
    }
    const unsigned nch = r->cfg.in_channels;
    const uint32_t all = (1u << nch) - 1u;
    uint32_t any[ROUTER_MAX_IN_CH_ALL] = {0};
    uint32_t loud = 0; /* bit c: a sample of channel c was not 0 */
    /* In runs of QUIET_RUN frames; the scan stops once every channel has shown a sample (all with sound: about
     * QUIET_RUN frames of the block are read, a few per cent of the work it can save). */
    for (size_t i0 = 0; i0 < frames && loud != all; i0 += QUIET_RUN) {
        const size_t i1 = frames - i0 < QUIET_RUN ? frames : i0 + QUIET_RUN;
        if (r->cfg.in_fmt == ROUTER_FMT_S32) {
            const int32_t *x = (const int32_t *)in + i0 * nch;
            if (nch == ROUTER_MAX_IN_CH_ALL) { /* the 16-channel card: a fixed inner loop the compiler unrolls */
                for (size_t i = i0; i < i1; i++, x += ROUTER_MAX_IN_CH_ALL) {
                    for (unsigned c = 0; c < ROUTER_MAX_IN_CH_ALL; c++) {
                        any[c] |= (uint32_t)x[c];
                    }
                }
            } else {
                for (size_t i = i0; i < i1; i++, x += nch) {
                    for (unsigned c = 0; c < nch; c++) {
                        any[c] |= (uint32_t)x[c];
                    }
                }
            }
        } else {
            const int16_t *x = (const int16_t *)in + i0 * nch;
            for (size_t i = i0; i < i1; i++, x += nch) {
                for (unsigned c = 0; c < nch; c++) {
                    any[c] |= (uint16_t)x[c];
                }
            }
        }
        for (unsigned c = 0; c < nch; c++) {
            if (any[c] != 0) {
                loud |= 1u << c;
            }
        }
    }
    return all & ~loud;
}

static inline bool is_quiet(uint32_t quiet, int ch)
{
    return ch >= 0 && ((quiet >> ch) & 1u) != 0;
}

static uint32_t pow_u32(uint32_t b, uint32_t e) /* b^e mod 2^32 */
{
    uint32_t v = 1;
    for (; e; e >>= 1, b *= b) {
        if (e & 1u) {
            v *= b;
        }
    }
    return v;
}

void router_default_cfg(router_cfg_t *cfg, uint32_t sample_rate, uint8_t in_channels)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->sample_rate = sample_rate;
    cfg->in_channels = in_channels;
    cfg->in_fmt = ROUTER_FMT_S16;
    cfg->out_fmt = ROUTER_FMT_S16;
    cfg->meter_hold_ms = 1500;
    cfg->meter_decay_db_s = 20.0f;
    cfg->silence_dbfs = DSP_SILENCE_DEFAULT_DBFS;
    cfg->silence_hold_ms = 5000;
    cfg->clip_hold_ms = ROUTER_CLIP_HOLD_MS_DEFAULT;
}

void router_default_map(router_map_t *m, uint8_t in_channels)
{
    memset(m, 0, sizeof(*m));
    for (int bus = 0; bus < ROUTER_BUSES; bus++) {
        for (int side = 0; side < ROUTER_SIDES; side++) {
            int ch = bus * ROUTER_SIDES + side;
            m->src[bus][side] = (int8_t)(ch < in_channels ? ch : ROUTER_SILENCE);
        }
    }
}

static bool override_set(const router_override_t *o)
{
    return router_override_set(o);
}

bool router_map_valid(const router_t *r, const router_map_t *m)
{
    const int nch = r->cfg.in_channels;
    for (int k = 0; k < r->feeds; k++) { /* hub16: phone feeds the router does not render are not checked */
        const router_route_t rt = router_route_at(r, m, k); /* a phone feed that is off: silence, no mix */
        if (rt.ovr->buf != NULL && rt.ovr->len == 0) {
            return false;
        }
        if (override_set(rt.ovr)) {
            continue;
        }
        if (rt.src != ROUTER_SILENCE && (rt.src < 0 || rt.src >= nch)) {
            return false;
        }
        if (rt.mix && (rt.src < 0 || rt.src2 < 0 || rt.src2 >= nch || rt.src2 == rt.src)) {
            return false;
        }
        if (rt.stereo && !(rt.mix && router_stereo_pair_check(rt.src, rt.src2, (uint8_t)nch, NULL, 0))) {
            return false; /* stereo (2026-10-29): only the mix of a pair that starts on an odd USB channel */
        }
    }
    return true;
}

bool router_init(router_t *r, const router_cfg_t *cfg)
{
    if (r == NULL || cfg == NULL || cfg->in_channels < 2 || cfg->in_channels > ROUTER_MAX_IN_CH_ALL ||
        cfg->sample_rate == 0 || cfg->xfade_ms > ROUTER_XFADE_MS_MAX || cfg->clip_hold_ms > ROUTER_CLIP_HOLD_MS_MAX ||
        (cfg->check_ms != 0 && (cfg->check_ms < ROUTER_CHECK_MS_MIN || cfg->check_ms > ROUTER_CHECK_MS_MAX)) ||
        cfg->phone_feeds > ROUTER_PHONE_FEEDS_ALL ||
        (cfg->bus_slots != 0 && cfg->bus_slots != ROUTER_SIDES && cfg->bus_slots != ROUTER_TDM_SLOTS)) {
        return false;
    }
    memset(r, 0, sizeof(*r));
    r->cfg = *cfg;
    r->phone_feeds = cfg->phone_feeds ? cfg->phone_feeds : ROUTER_PHONE_FEEDS;
    r->bus_slots = cfg->bus_slots == ROUTER_TDM_SLOTS ? ROUTER_TDM_SLOTS : ROUTER_SIDES;
    r->feeds = (uint8_t)(ROUTER_OUTPUTS + r->phone_feeds + (r->bus_slots == ROUTER_TDM_SLOTS ? ROUTER_HI_FEEDS : 0));
    router_default_map(&r->map, cfg->in_channels);
    for (int ch = 0; ch < cfg->in_channels; ch++) {
        dsp_meter_init(&r->meter[ch], cfg->sample_rate, cfg->meter_hold_ms, cfg->meter_decay_db_s);
        dsp_silence_init(&r->silence[ch], cfg->sample_rate, cfg->silence_dbfs, cfg->silence_hold_ms);
    }
    for (int k = 0; k < r->feeds; k++) {
        dsp_meter_init(&r->out_meter[k], cfg->sample_rate, cfg->meter_hold_ms, cfg->meter_decay_db_s);
        dsp_silence_init(&r->out_silence[k], cfg->sample_rate, cfg->silence_dbfs, cfg->silence_hold_ms);
    }
    /* Triple buffer: the control task owns slot 0, slot 1 is published (not fresh), the audio task owns 2. */
    r->wr = 0;
    r->rd = 2;
    atomic_init(&r->mid, 1u);
    atomic_init(&r->busy, false);
    atomic_init(&r->feeds_on, 0u);
    atomic_init(&r->feeds_stereo, 0u);
    r->fade_len = (uint32_t)(((uint64_t)cfg->sample_rate * cfg->xfade_ms) / 1000u);
    r->clip_hold = (uint32_t)(((uint64_t)cfg->sample_rate * cfg->clip_hold_ms) / 1000u);
    /* Check windows, the same triple buffer: the audio task fills slot 0, slot 1 is published (not fresh). */
    r->chk_wr = 0;
    r->chk_rd = 2;
    atomic_init(&r->chk_mid, 1u);
    r->chk_len = (uint32_t)(((uint64_t)cfg->sample_rate * cfg->check_ms) / 1000u);
    if (r->chk_len > 0) {
        check_reset(r);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Taking a map                                                               */
/* ------------------------------------------------------------------------- */

/* What feed k plays, reduced to what makes a difference to the samples. */
static bool same_source(const router_t *r, const router_map_t *a, const router_map_t *b, int k)
{
    const router_route_t ra = router_route_at(r, a, k), rb = router_route_at(r, b, k);
    const router_override_t *oa = ra.ovr;
    const router_override_t *ob = rb.ovr;
    bool va = override_set(oa);
    if (va != override_set(ob)) {
        return false;
    }
    if (va) {
        bool buf_a = oa->buf != NULL && oa->len > 0;
        bool buf_b = ob->buf != NULL && ob->len > 0;
        if (buf_a != buf_b) {
            return false;
        }
        return buf_a ? oa->buf == ob->buf && oa->len == ob->len : oa->gen == ob->gen && oa->gen_ctx == ob->gen_ctx;
    }
    int sa = ra.src, sb = rb.src;
    bool ma = ra.mix && sa >= 0;
    bool mb = rb.mix && sb >= 0;
    if (ma != mb) {
        return false;
    }
    if (!ma) {
        return (sa < 0 ? ROUTER_SILENCE : sa) == (sb < 0 ? ROUTER_SILENCE : sb);
    }
    int ta = ra.src2, tb = rb.src2;
    if (ra.stereo != rb.stereo) {
        return false; /* stereo (2026-10-29): the same mono mix, but its pair appears or goes: crossfade the pair */
    }
    return (sa == sb && ta == tb) || (sa == tb && ta == sb); /* (a + b) / 2 == (b + a) / 2 */
}

/* Make m the map being played; changed feeds restart their override loop and, with fade, crossfade. */
static void take_map(router_t *r, const router_map_t *m, bool fade)
{
    bool any = false;
    unsigned on = 0, st = 0;
    for (int k = 0; k < r->feeds; k++) {
        bool changed = !same_source(r, &r->map, m, k);
        r->fade_out[k] = changed;
        any |= changed;
        const router_route_t rt = router_route_at(r, m, k);
        if (override_set(rt.ovr) || rt.src >= 0) {
            on |= 1u << k;
        }
        if (rt.stereo && rt.src >= 0) {
            st |= 1u << k;
        }
    }
    atomic_store_explicit(&r->feeds_on, on, memory_order_relaxed);
    atomic_store_explicit(&r->feeds_stereo, st, memory_order_relaxed);
    if (fade && any && r->fade_len > 0) {
        r->old = r->map;
        memcpy(r->old_ovr_pos, r->ovr_pos, sizeof(r->old_ovr_pos));
        r->fade_pos = 0;
        r->fade_on = true;
        r->fade_seq++; /* stereo: router_process_pairs() learns that a crossfade began in this block */
    } else {
        r->fade_on = false;
    }
    for (int k = 0; k < r->feeds; k++) {
        if (r->fade_out[k]) {
            r->ovr_pos[k] = 0;
        }
    }
    r->map = *m;
}

bool router_set_map(router_t *r, const router_map_t *m)
{
    if (!router_map_valid(r, m)) {
        return false;
    }
    take_map(r, m, false);
    atomic_store_explicit(&r->busy, false, memory_order_release);
    return true;
}

static void publish(router_t *r, const router_map_t *m)
{
    r->slot[r->wr] = *m;
    unsigned prev = atomic_exchange_explicit(&r->mid, (unsigned)r->wr | SLOT_FRESH, memory_order_acq_rel);
    r->wr = (uint8_t)(prev & SLOT_MASK); /* the slot published before, taken or not: nobody reads it now */
}

bool router_request_map(router_t *r, const router_map_t *m)
{
    if (!router_map_valid(r, m) || (atomic_load_explicit(&r->mid, memory_order_acquire) & SLOT_FRESH)) {
        return false; /* invalid, or the previous request has not been taken yet */
    }
    publish(r, m);
    return true;
}

bool router_publish_map(router_t *r, const router_map_t *m)
{
    if (!router_map_valid(r, m)) {
        return false;
    }
    publish(r, m);
    return true;
}

bool router_settled(const router_t *r)
{
    /* Order matters: `busy` is raised before the fresh flag is cleared (take_published). */
    if (atomic_load_explicit(&r->mid, memory_order_acquire) & SLOT_FRESH) {
        return false;
    }
    return !atomic_load_explicit(&r->busy, memory_order_acquire);
}

/* Audio task, start of a block: take the latest published map, unless a crossfade still runs. */
static void take_published(router_t *r)
{
    if (r->fade_on || !(atomic_load_explicit(&r->mid, memory_order_relaxed) & SLOT_FRESH)) {
        return;
    }
    atomic_store_explicit(&r->busy, true, memory_order_relaxed); /* published by the exchange below */
    unsigned prev = atomic_exchange_explicit(&r->mid, r->rd, memory_order_acq_rel);
    r->rd = (uint8_t)(prev & SLOT_MASK);
    take_map(r, &r->slot[r->rd], true);
    if (!r->fade_on) {
        atomic_store_explicit(&r->busy, false, memory_order_release);
    }
}

/* ------------------------------------------------------------------------- */
/* Rendering one output                                                       */
/* ------------------------------------------------------------------------- */

/* Write one mono s16 sample to an output slot. */
static inline void put_s16(void *dst, router_fmt_t fmt, size_t idx, int16_t v)
{
    if (fmt == ROUTER_FMT_S16) {
        ((int16_t *)dst)[idx] = v;
    } else {
        ((int32_t *)dst)[idx] = dsp_s16_to_slot32(v);
    }
}

static void fill_override(router_t *r, const router_override_t *o, size_t *pos, void *dst, size_t stride,
                          size_t frames)
{
    const router_fmt_t fmt = r->cfg.out_fmt;
    if (o->buf != NULL && o->len > 0) {
        size_t p = *pos;
        for (size_t i = 0; i < frames; i++) {
            put_s16(dst, fmt, i * stride, o->buf[p]);
            if (++p >= o->len) {
                p = 0;
            }
        }
        *pos = p;
        return;
    }
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done < SCRATCH_FRAMES ? frames - done : SCRATCH_FRAMES;
        o->gen(o->gen_ctx, r->scratch, n);
        for (size_t i = 0; i < n; i++) {
            put_s16(dst, fmt, (done + i) * stride, r->scratch[i]);
        }
        done += n;
    }
}

/* stereo (2026-10-29): the leaf helpers of render() and crossfade() are always inlined, as GCC inlined them into the hot
 * router_process_feeds() before router_process_pairs() called them too (else they would leave the ESP32-P4's SPM for
 * flash: CONFIG_AUDIO_HUB_HOT_IRAM). */
#define ROUTER_LEAF static inline __attribute__((always_inline))

/* x points at the first frame's sample of the channel; input frames are nch samples apart. */
ROUTER_LEAF void copy_channel(const router_t *r, const void *x, void *dst, size_t stride, size_t frames)
{
    const size_t nch = r->cfg.in_channels;
    if (r->cfg.in_fmt == ROUTER_FMT_S16) {
        const int16_t *a = x;
        if (r->cfg.out_fmt == ROUTER_FMT_S16) {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = a[i * nch];
            }
        } else {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = dsp_s16_to_slot32(a[i * nch]);
            }
        }
    } else {
        const int32_t *a = x;
        if (r->cfg.out_fmt == ROUTER_FMT_S32) {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = a[i * nch];
            }
        } else {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = dsp_slot32_to_s16(a[i * nch]);
            }
        }
    }
}

/*
 * Mono mix of two channels at -6 dB: (a + b) / 2, rounded toward zero, so it can never clip and
 * a == b comes out bit exact. From s16 into 32-bit slots nothing is rounded: (a + b) * 2^15.
 * stereo (2026-10-29): rule 3 of ADR-0036, the router_mono_*() functions of router.h (the same arithmetic).
 */
ROUTER_LEAF void mix_channels(const router_t *r, const void *xa, const void *xb, void *dst, size_t stride,
                         size_t frames)
{
    const size_t nch = r->cfg.in_channels;
    if (r->cfg.in_fmt == ROUTER_FMT_S16) {
        const int16_t *a = xa, *b = xb;
        if (r->cfg.out_fmt == ROUTER_FMT_S16) {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = router_mono_s16(a[i * nch], b[i * nch]);
            }
        } else {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = router_mono_s16_to_s32(a[i * nch], b[i * nch]);
            }
        }
    } else {
        const int32_t *a = xa, *b = xb;
        if (r->cfg.out_fmt == ROUTER_FMT_S32) {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = router_mono_s32(a[i * nch], b[i * nch]);
            }
        } else {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * stride] = router_mono_s32_to_s16(a[i * nch], b[i * nch]);
            }
        }
    }
}

/* Zero in both formats (dsp_s16_to_slot32(0) is 0): no conversion call per sample (stall, 2026-10-08). */
ROUTER_LEAF void fill_silence(const router_t *r, void *dst, size_t stride, size_t frames)
{
    if (r->cfg.out_fmt == ROUTER_FMT_S16) {
        int16_t *y = dst;
        for (size_t i = 0; i < frames; i++) {
            y[i * stride] = 0;
        }
    } else {
        int32_t *y = dst;
        for (size_t i = 0; i < frames; i++) {
            y[i * stride] = 0;
        }
    }
}

/* Address of input channel ch in frame `frame`. */
ROUTER_LEAF const void *in_at(const router_t *r, const void *in, size_t frame, int ch)
{
    size_t idx = frame * r->cfg.in_channels + (size_t)ch;
    return r->cfg.in_fmt == ROUTER_FMT_S16 ? (const void *)((const int16_t *)in + idx)
                                           : (const void *)((const int32_t *)in + idx);
}

/* What feed k of map m plays in a block whose quiet channels are `quiet`: only zeros (silence by the map, or quiet
 * channels: a copy of zeros, or (0 + 0) / 2). An override never counts as zeros. */
ROUTER_HOT static bool plays_zeros(const router_t *r, const router_map_t *m, int k, uint32_t quiet)
{
    const router_route_t rt = router_route_at(r, m, k);
    if (override_set(rt.ovr)) {
        return false;
    }
    if (rt.src < 0) {
        return true;
    }
    return is_quiet(quiet, rt.src) && (!rt.mix || is_quiet(quiet, rt.src2));
}

/* Render feed k of map m for input frames [start, start + frames) into dst (stride in samples); quiet: the block's
 * quiet channels (a feed of zeros is written as silence without reading them). */
ROUTER_HOT static void render(router_t *r, const router_map_t *m, int k, size_t *pos, const void *in, size_t start,
                   size_t frames, void *dst, size_t stride, uint32_t quiet)
{
    const router_route_t rt = router_route_at(r, m, k);
    const router_override_t *o = rt.ovr;
    int src = rt.src;
    if (override_set(o)) {
        fill_override(r, o, pos, dst, stride, frames);
    } else if (plays_zeros(r, m, k, quiet)) {
        fill_silence(r, dst, stride, frames);
    } else if (rt.mix) {
        mix_channels(r, in_at(r, in, start, src), in_at(r, in, start, rt.src2), dst, stride, frames);
    } else {
        copy_channel(r, in_at(r, in, start, src), dst, stride, frames);
    }
}

/* ------------------------------------------------------------------------- */
/* Crossfade                                                                  */
/* ------------------------------------------------------------------------- */

static inline int32_t round_to_i32(float v) /* |v| < 2^31 */
{
    return (int32_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

/*
 * y (the new source, stride apart) := old + (y - old) * k / len for k = k0 + 1 .. k0 + frames, a linear
 * fade from old to new over len frames. At k == len the output is the new source exactly.
 */
ROUTER_LEAF void blend(const router_t *r, void *y, size_t stride, const void *old, uint32_t k0, size_t frames)
{
    const uint32_t len = r->fade_len;
    const float inv = 1.0f / (float)len;
    if (r->cfg.out_fmt == ROUTER_FMT_S16) {
        int16_t *yy = y;
        const int16_t *o = old;
        for (size_t i = 0; i < frames; i++) {
            uint32_t k = k0 + (uint32_t)i + 1;
            if (k >= len) {
                break;
            }
            int32_t d = (int32_t)yy[i * stride] - o[i]; /* |d| <= 65535, exact in a float */
            yy[i * stride] = (int16_t)(o[i] + round_to_i32((float)d * ((float)k * inv)));
        }
    } else {
        /* 32-bit samples (stall, 2026-10-08): the weight k / len in Q24 from a Q40 step, integers only. The float
         * version converted int64 to float and back for every sample, in software on the RISC-V P4 (__floatdisf,
         * __fixsfdi): a profile apply that changes all 16 feeds of the wide path cost 10-14 ms blocks. */
        const uint64_t step = ((uint64_t)1 << 40) / len; /* once per call */
        int32_t *yy = y;
        const int32_t *o = old;
        for (size_t i = 0; i < frames; i++) {
            uint32_t k = k0 + (uint32_t)i + 1;
            if (k >= len) {
                break;
            }
            const int64_t g = (int64_t)(((uint64_t)k * step + (1u << 15)) >> 16); /* k < len: at most 2^24 */
            const int64_t nw = yy[i * stride];
            const int64_t d = nw - o[i];
            const int64_t v = (int64_t)o[i] + ((d * g + (1 << 23)) >> 24);
            const int64_t lo = nw < o[i] ? nw : o[i];
            const int64_t hi = nw < o[i] ? o[i] : nw;
            yy[i * stride] = (int32_t)(v < lo ? lo : v > hi ? hi : v);
        }
    }
}

/* Where feed k's samples go in this block, and their stride; NULL when its buffer is skipped.
 * click-1112 (fwrefactor-plan item 3): always inlined. GCC kept it out of line (three callers), so in flash, called
 * for every feed of every block from the SPM's router_process_feeds() and the IRAM's router_process_stereo_src(). */
ROUTER_LEAF uint8_t *feed_dst(const router_t *r, int k, void *const buses[ROUTER_BUSES], void *phone, size_t *stride)
{
    const size_t bytes = r->cfg.out_fmt == ROUTER_FMT_S16 ? sizeof(int16_t) : sizeof(int32_t);
    if (k < ROUTER_OUTPUTS) {
        void *bus = buses[k / ROUTER_SIDES];
        *stride = r->bus_slots; /* ROUTER_SIDES, or ROUTER_TDM_SLOTS (s31tdm) */
        return bus ? (uint8_t *)bus + (size_t)(k % ROUTER_SIDES) * bytes : NULL;
    }
    const int hi = ROUTER_OUTPUTS + r->phone_feeds; /* s31tdm: the bus slots 2-3 follow the phone feeds */
    if (k >= hi) {
        void *bus = buses[(k - hi) / ROUTER_HI_SLOTS];
        *stride = r->bus_slots;
        return bus ? (uint8_t *)bus + (size_t)(ROUTER_SIDES + (k - hi) % ROUTER_HI_SLOTS) * bytes : NULL;
    }
    *stride = r->phone_feeds;
    return phone ? (uint8_t *)phone + (size_t)(k - ROUTER_OUTPUTS) * bytes : NULL;
}

static void crossfade(router_t *r, const void *in, size_t frames, void *const buses[ROUTER_BUSES], void *phone,
                      uint32_t quiet)
{
    size_t left = r->fade_len - r->fade_pos;
    size_t n_fade = frames < left ? frames : left;
    const size_t bytes = r->cfg.out_fmt == ROUTER_FMT_S16 ? sizeof(int16_t) : sizeof(int32_t);
    for (int k = 0; k < r->feeds; k++) {
        size_t stride;
        uint8_t *y = feed_dst(r, k, buses, phone, &stride);
        if (y == NULL || !r->fade_out[k]) {
            continue;
        }
        for (size_t done = 0; done < n_fade;) {
            size_t n = n_fade - done < SCRATCH_FRAMES ? n_fade - done : SCRATCH_FRAMES;
            render(r, &r->old, k, &r->old_ovr_pos[k], in, done, n, &r->fade_buf, 1, quiet);
            blend(r, y + done * stride * bytes, stride, &r->fade_buf, r->fade_pos + (uint32_t)done, n);
            done += n;
        }
    }
    r->fade_pos += (uint32_t)n_fade;
    if (r->fade_pos >= r->fade_len) {
        r->fade_on = false;
        atomic_store_explicit(&r->busy, false, memory_order_release); /* old sources no longer read */
    }
}

/* ------------------------------------------------------------------------- */
/* Clip flags                                                                 */
/* ------------------------------------------------------------------------- */

/* A clip in this block turns the flag on; it goes off `hold` frames after the block of the last one. */
static void clip_update(router_clip_t *c, bool clipped, uint32_t hold, size_t frames)
{
    if (clipped) {
        c->age = 0;
        c->on = true;
    } else if (c->on) {
        c->age += (uint32_t)frames;
        if (c->age >= hold) {
            c->on = false;
        }
    }
}

/* A meter that has measured silence long enough for its hold to decay: everything at the floor. */
static bool meter_at_floor(const dsp_meter_t *m)
{
    return m->peak_dbfs <= DSP_DBFS_FLOOR && m->rms_dbfs <= DSP_DBFS_FLOOR && m->hold_dbfs <= DSP_DBFS_FLOOR;
}

/* A block of `frames` zeros into the meter: the state the full pass leaves, without reading the zeros. A meter at
 * the floor stays there (dsp_meter: a peak at the held level restarts the hold's age); one still decaying takes the
 * zeros from one word (stride 0), so its hold decays exactly as before. */
static void meter_zeros(dsp_meter_t *m, size_t frames)
{
    static const int32_t zero = 0;
    if (meter_at_floor(m)) {
        m->hold_age = 0;
        return;
    }
    dsp_meter_process_s32(m, &zero, frames, 0);
}

/*
 * block-cost (2026-10-26): feed k's meter for a block in which the feed is a plain copy of input channel `src` (no
 * override, no mix, no crossfade, the same sample format in and out), from that channel's meter, which has just
 * measured the very same samples: dsp_meter's block results (peak and RMS from the same peak and sum of squares, the
 * same clips) without the second pass over them, and its peak hold advanced as dsp_meter's finish_block() does. On
 * the 16-channel card that is 16 x 240 meter samples a block less, half of its meter passes. test_router_quiet.c
 * compares it with the full pass (FULL_PASS), bit for bit.
 */
static void meter_follow(dsp_meter_t *m, const dsp_meter_t *in, uint32_t clips, size_t frames)
{
    m->clips += clips;
    m->peak_dbfs = in->peak_dbfs;
    m->rms_dbfs = in->rms_dbfs;
    if (m->peak_dbfs >= m->hold_dbfs) {
        m->hold_dbfs = m->peak_dbfs;
        m->hold_age = 0;
        return;
    }
    const uint32_t prev_age = m->hold_age;
    m->hold_age += (uint32_t)frames;
    if (m->hold_age > m->hold_samples && m->sample_rate) {
        /* Decay only for the part of this block that lies after the hold time. */
        const uint32_t decaying = m->hold_age - (prev_age > m->hold_samples ? prev_age : m->hold_samples);
        m->hold_dbfs -= m->decay_db_per_s * (float)decaying / (float)m->sample_rate;
        if (m->hold_dbfs < m->peak_dbfs) {
            m->hold_dbfs = m->peak_dbfs;
        }
    }
}

/* The input channel feed k of map m copies sample for sample in this block, or -1 (an override, a mix, silence, or the
 * output format differs from the input's). */
ROUTER_HOT static int copies_input(const router_t *r, const router_map_t *m, int k)
{
    if (r->cfg.in_fmt != r->cfg.out_fmt) {
        return -1;
    }
    const router_route_t rt = router_route_at(r, m, k);
    if (override_set(rt.ovr) || rt.src < 0 || rt.mix) {
        return -1;
    }
    return rt.src;
}

/* True if the meter counted clips since the last block. */
static bool clip_counted(router_clip_t *c, const dsp_meter_t *m)
{
    bool clipped = m->clips != c->seen;
    c->seen = m->clips;
    return clipped;
}

/* Does feed k of map m play an input channel that clipped in this block? */
ROUTER_HOT static bool plays_clipped(const router_t *r, const router_map_t *m, int k, const bool *in_clip)
{
    const router_route_t rt = router_route_at(r, m, k);
    if (override_set(rt.ovr)) {
        return false; /* the feed's own meter tells */
    }
    if (rt.src < 0) {
        return false;
    }
    return in_clip[rt.src] || (rt.mix && in_clip[rt.src2]);
}

/* ------------------------------------------------------------------------- */
/* Routing check: sums over every ROUTER_CHECK_STEP-th frame (router_check.h judges them) */
/* ------------------------------------------------------------------------- */

static void check_reset(router_t *r)
{
    router_check_window_t *w = &r->chk[r->chk_wr];
    memset(w, 0, sizeof(*w));
    for (unsigned c = 0; c < r->cfg.in_channels; c++) {
        w->hash[c] = CHK_HASH_BASIS;
    }
    r->chk_pos = 0;
}

/* Hand the finished window to the reader and start the next one. */
static void check_publish(router_t *r)
{
    router_check_window_t *w = &r->chk[r->chk_wr];
    const unsigned nch = r->cfg.in_channels;
    /* Sums were taken on raw samples; scale once to full-scale units. */
    const float k2 = r->cfg.in_fmt == ROUTER_FMT_S16 ? 0x1p-30f : 0x1p-62f;
    for (unsigned c = 0; c < nch; c++) {
        w->sumsq[c] *= k2;
    }
    for (unsigned c = 0; c + 1 < nch; c++) {
        w->cross[c] *= k2;
    }
    w->seq = ++r->chk_seq;
    w->in_channels = (uint8_t)nch;
    unsigned prev = atomic_exchange_explicit(&r->chk_mid, (unsigned)r->chk_wr | SLOT_FRESH, memory_order_acq_rel);
    r->chk_wr = (uint8_t)(prev & SLOT_MASK); /* published before, taken or not: the reader holds another */
    check_reset(r);
}

/*
 * Accumulate the analysed frames among input frames [0, frames) of x; r->chk_skip carries the
 * subsampling phase from block to block. Per analysed frame and channel: one square, one cross
 * product with the channel before, one hash step.
 */
/* check_frames() with quiet channels (core16): the others only; a quiet channel adds nothing to its sums or to the
 * cross products it is part of (+0 changes no sum), and its hash takes n steps of (h ^ 0) * prime = h * prime^n. */
static uint32_t check_frames_quiet(router_t *r, const void *x, size_t frames, uint32_t quiet, size_t *pi)
{
    router_check_window_t *w = &r->chk[r->chk_wr];
    const unsigned nch = r->cfg.in_channels;
    uint8_t act[ROUTER_MAX_IN_CH_ALL];
    unsigned na = 0;
    for (unsigned c = 0; c < nch; c++) {
        if (!is_quiet(quiet, (int)c)) {
            act[na++] = (uint8_t)c;
        }
    }
    size_t i = *pi;
    uint32_t n = 0;
    if (r->cfg.in_fmt == ROUTER_FMT_S16) {
        const int16_t *in = x;
        for (; i < frames; i += ROUTER_CHECK_STEP, n++) {
            const int16_t *f = in + i * nch;
            for (unsigned a = 0; a < na; a++) {
                const unsigned c = act[a];
                float v = (float)f[c];
                w->sumsq[c] += v * v;
                if (c > 0 && !is_quiet(quiet, (int)c - 1)) {
                    float prev = (float)f[c - 1];
                    w->cross[c - 1] += prev * v;
                }
                w->hash[c] = (w->hash[c] ^ (uint16_t)f[c]) * CHK_HASH_PRIME;
            }
        }
    } else {
        const int32_t *in = x;
        for (; i < frames; i += ROUTER_CHECK_STEP, n++) {
            const int32_t *f = in + i * nch;
            for (unsigned a = 0; a < na; a++) {
                const unsigned c = act[a];
                float v = (float)f[c];
                w->sumsq[c] += v * v;
                if (c > 0 && !is_quiet(quiet, (int)c - 1)) {
                    float prev = (float)f[c - 1];
                    w->cross[c - 1] += prev * v;
                }
                w->hash[c] = (w->hash[c] ^ (uint32_t)f[c]) * CHK_HASH_PRIME;
            }
        }
    }
    if (n > 0) {
        const uint32_t pn = pow_u32(CHK_HASH_PRIME, n);
        for (unsigned c = 0; c < nch; c++) {
            if (is_quiet(quiet, (int)c)) {
                w->hash[c] *= pn;
            }
        }
    }
    *pi = i;
    return n;
}

static void check_frames(router_t *r, const void *x, size_t frames, uint32_t quiet)
{
    router_check_window_t *w = &r->chk[r->chk_wr];
    const unsigned nch = r->cfg.in_channels;
    size_t i = r->chk_skip;
    uint32_t n = 0;
    if (quiet != 0) {
        n = check_frames_quiet(r, x, frames, quiet, &i);
    } else if (r->cfg.in_fmt == ROUTER_FMT_S16) {
        const int16_t *in = x;
        for (; i < frames; i += ROUTER_CHECK_STEP, n++) {
            const int16_t *f = in + i * nch;
            float prev = (float)f[0];
            w->sumsq[0] += prev * prev;
            w->hash[0] = (w->hash[0] ^ (uint16_t)f[0]) * CHK_HASH_PRIME;
            for (unsigned c = 1; c < nch; c++) {
                float v = (float)f[c];
                w->sumsq[c] += v * v;
                w->cross[c - 1] += prev * v;
                w->hash[c] = (w->hash[c] ^ (uint16_t)f[c]) * CHK_HASH_PRIME;
                prev = v;
            }
        }
    } else {
        const int32_t *in = x;
        for (; i < frames; i += ROUTER_CHECK_STEP, n++) {
            const int32_t *f = in + i * nch;
            float prev = (float)f[0];
            w->sumsq[0] += prev * prev;
            w->hash[0] = (w->hash[0] ^ (uint32_t)f[0]) * CHK_HASH_PRIME;
            for (unsigned c = 1; c < nch; c++) {
                float v = (float)f[c];
                w->sumsq[c] += v * v;
                w->cross[c - 1] += prev * v;
                w->hash[c] = (w->hash[c] ^ (uint32_t)f[c]) * CHK_HASH_PRIME;
                prev = v;
            }
        }
    }
    w->frames += n;
    r->chk_skip = (uint32_t)(i - frames);
}

/* Lean mode's skipped blocks: the window moves on by frames without analysing them (the subsampling phase
 * carries on from the last analysed block), so it still closes every check_ms. */
static void check_advance(router_t *r, size_t frames)
{
    while (frames > 0) {
        size_t n = frames;
        if (n > r->chk_len - r->chk_pos) {
            n = r->chk_len - r->chk_pos;
        }
        r->chk_pos += (uint32_t)n;
        frames -= n;
        if (r->chk_pos == r->chk_len) {
            check_publish(r);
        }
    }
}

static void check_block(router_t *r, const void *in, size_t frames, uint32_t quiet)
{
    const size_t frame_bytes =
        (r->cfg.in_fmt == ROUTER_FMT_S16 ? sizeof(int16_t) : sizeof(int32_t)) * r->cfg.in_channels;
    for (size_t done = 0; done < frames;) {
        size_t n = frames - done;
        if (n > r->chk_len - r->chk_pos) {
            n = r->chk_len - r->chk_pos;
        }
        check_frames(r, (const uint8_t *)in + done * frame_bytes, n, quiet);
        r->chk_pos += (uint32_t)n;
        done += n;
        if (r->chk_pos == r->chk_len) {
            check_publish(r);
        }
    }
}

bool router_take_check_window(router_t *r, router_check_window_t *out)
{
    if (r->chk_len == 0 || !(atomic_load_explicit(&r->chk_mid, memory_order_acquire) & SLOT_FRESH)) {
        return false;
    }
    unsigned prev = atomic_exchange_explicit(&r->chk_mid, r->chk_rd, memory_order_acq_rel);
    r->chk_rd = (uint8_t)(prev & SLOT_MASK);
    *out = r->chk[r->chk_rd];
    return true;
}

/* ------------------------------------------------------------------------- */
/* Output pairs (stereo, 2026-10-29, ADR-0036): router_process_pairs()        */
/* ------------------------------------------------------------------------- */

/* A route whose pair is kept: a stereo feed (no override, on; router_map_valid() made it the mix of src, src + 1). */
static bool pair_route(const router_route_t *rt)
{
    return rt->stereo && rt->mix && rt->src >= 0;
}

/* One side of a route without override, for input frames [start, start + frames): the pair's left (side 0) or right
 * (side 1) channel, or for a mono route what its feed plays (silence, a copy or the mix). */
static void render_side(const router_t *r, const router_route_t *rt, int side, const void *in, size_t start,
                        size_t frames, void *dst, size_t stride)
{
    if (pair_route(rt)) {
        copy_channel(r, in_at(r, in, start, side ? rt->src2 : rt->src), dst, stride, frames);
    } else if (rt->src < 0) {
        fill_silence(r, dst, stride, frames);
    } else if (rt->mix) {
        mix_channels(r, in_at(r, in, start, rt->src), in_at(r, in, start, rt->src2), dst, stride, frames);
    } else {
        copy_channel(r, in_at(r, in, start, rt->src), dst, stride, frames);
    }
}

/* Copy a feed's samples (stride sstride) to one side of the pairs (stride dstride), out_fmt both. */
static void copy_feed(const router_t *r, const uint8_t *src, size_t sstride, uint8_t *dst, size_t dstride,
                      size_t frames)
{
    if (r->cfg.out_fmt == ROUTER_FMT_S16) {
        const int16_t *x = (const int16_t *)(const void *)src;
        int16_t *y = (int16_t *)(void *)dst;
        for (size_t i = 0; i < frames; i++) {
            y[i * dstride] = x[i * sstride];
        }
    } else {
        const int32_t *x = (const int32_t *)(const void *)src;
        int32_t *y = (int32_t *)(void *)dst;
        for (size_t i = 0; i < frames; i++) {
            y[i * dstride] = x[i * sstride];
        }
    }
}

/*
 * The block's pairs, after the feeds (dst/stride: where each feed was rendered, crossfades included). out[k]: where
 * feed k's left side goes (its right follows), NULL = not asked for; ps: samples a frame in the pairs. faded: a
 * crossfade ran in this block from frame position fade_pos0 (before crossfade() moved it on); the pair sides fade
 * with the same weights (blend()). r->old is still the faded-out map here, and only its input channels are read.
 */
static void render_pairs(router_t *r, const void *in, size_t frames, uint8_t *const dst[], const size_t stride[],
                         uint8_t *const out[], size_t ps, bool faded, uint32_t fade_pos0)
{
    const size_t bytes = r->cfg.out_fmt == ROUTER_FMT_S16 ? sizeof(int16_t) : sizeof(int32_t);
    size_t n_fade = 0;
    if (faded) {
        const size_t left = r->fade_len - fade_pos0;
        n_fade = frames < left ? frames : left;
    }
    for (int k = 0; k < r->feeds; k++) {
        if (out[k] == NULL) {
            continue;
        }
        uint8_t *const side[2] = {out[k], out[k] + bytes};
        if (dst[k] == NULL) {
            fill_silence(r, side[0], ps, frames);
            fill_silence(r, side[1], ps, frames);
            continue;
        }
        const router_route_t rt = router_route_at(r, &r->map, k);
        const bool fading = faded && r->fade_out[k];
        const router_route_t ro = router_route_at(r, &r->old, k);
        const bool own = fading ? override_set(rt.ovr) || override_set(ro.ovr) || (!pair_route(&rt) && !pair_route(&ro))
                                : !pair_route(&rt);
        if (own) { /* mono both ways, or an override in the crossfade: the feed's samples on both sides */
            copy_feed(r, dst[k], stride[k], side[0], ps, frames);
            copy_feed(r, dst[k], stride[k], side[1], ps, frames);
            continue;
        }
        for (int s = 0; s < 2; s++) {
            render_side(r, &rt, s, in, 0, frames, side[s], ps);
            for (size_t done = 0; fading && done < n_fade;) {
                size_t n = n_fade - done < SCRATCH_FRAMES ? n_fade - done : SCRATCH_FRAMES;
                render_side(r, &ro, s, in, done, n, &r->fade_buf, 1);
                blend(r, side[s] + done * ps * bytes, ps, &r->fade_buf, fade_pos0 + (uint32_t)done, n);
                done += n;
            }
        }
    }
}

/*
 * stereo-cost (2026-10-31, bench M1): the compact pairs of router_process_stereo() in one pass over the frames, every
 * picked feed's left and right a frame, instead of render_pairs()'s pass per side, which starts a new cache line for
 * every sample once a frame is a cache line wide (the stereo stream tap's block in PSRAM: about 0.4 ms a block on the
 * kit for the first pair). Only for what render_pairs() renders as two plain copies: 32-bit in and out, no crossfade in
 * the block, every picked feed a stereo pair route (no override) with its buffer; false = nothing written, the caller
 * renders them with render_pairs(). The samples are render_pairs()'s exactly (test_router_stereo_phones.c).
 * stereo-src (2026-10-31, bench m1r8E): pairs_rows_src() is the check and the input channels (left, right of each picked
 * feed in feed order, 2 x n); router_process_stereo_src() hands them to the caller instead of copying them.
 */
ROUTER_LEAF bool pairs_rows_src(const router_t *r, uint8_t *const dst[], uint32_t picked, uint8_t src[])
{
    if (NO_ROWS || r->cfg.in_fmt != ROUTER_FMT_S32 || r->cfg.out_fmt != ROUTER_FMT_S32) {
        return false;
    }
    unsigned m = 0;
    for (int k = 0; k < r->feeds; k++) {
        if (((picked >> k) & 1u) == 0) {
            continue;
        }
        const router_route_t rt = router_route_at(r, &r->map, k);
        if (dst[k] == NULL || !pair_route(&rt)) {
            return false;
        }
        src[m++] = (uint8_t)rt.src;
        src[m++] = (uint8_t)rt.src2;
    }
    return true;
}

static bool render_pairs_rows(const router_t *r, const void *in, size_t frames, uint8_t *const dst[], uint32_t picked,
                              void *stereo, uint8_t base, unsigned n)
{
    uint8_t src[2 * ROUTER_FEEDS_MAX];
    if (!pairs_rows_src(r, dst, picked, src)) {
        return false;
    }
    const unsigned m = 2u * n;
    const size_t nch = r->cfg.in_channels;
    const size_t ps = (size_t)base + 2u * n;
    const int32_t *x = in;
    int32_t *y = (int32_t *)stereo + base;
    for (size_t i = 0; i < frames; i++, x += nch, y += ps) {
        for (unsigned c = 0; c < m; c++) {
            y[c] = x[src[c]];
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Block processing                                                           */
/* ------------------------------------------------------------------------- */

void router_process(router_t *r, const void *in, size_t frames, void *bus0, void *bus1)
{
    router_process_feeds(r, in, frames, bus0, bus1, NULL);
}

ROUTER_HOT void router_process_feeds(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone)
{
    take_published(r);

    /* Lean mode: meters, silence, clips and the check's sums on one block in ROUTER_LEAN_EVERY; a metered block
     * counts for the blocks skipped before it (their frames) in the silence holds and clip lights. */
    const bool metered = !r->lean || r->lean_phase + 1u >= ROUTER_LEAN_EVERY;
    const size_t span = frames * ((size_t)r->lean_phase + 1u);
    r->lean_phase = metered ? 0 : (uint8_t)(r->lean_phase + 1u);
    const unsigned nch = r->cfg.in_channels;
    const uint32_t quiet = quiet_channels(r, in, frames);
    bool in_clip[ROUTER_MAX_IN_CH_ALL] = {false};
    uint32_t in_clips[ROUTER_MAX_IN_CH_ALL] = {0}; /* clips each input meter counted in this block (meter_follow()) */
    for (unsigned ch = 0; metered && ch < nch; ch++) {
        const uint32_t clips_before = r->meter[ch].clips;
        if (is_quiet(quiet, (int)ch)) {
            meter_zeros(&r->meter[ch], frames);
        } else if (r->cfg.in_fmt == ROUTER_FMT_S16) {
            dsp_meter_process_s16(&r->meter[ch], (const int16_t *)in + ch, frames, nch);
        } else {
            dsp_meter_process_s32(&r->meter[ch], (const int32_t *)in + ch, frames, nch);
        }
        in_clips[ch] = r->meter[ch].clips - clips_before;
        dsp_silence_update(&r->silence[ch], r->meter[ch].rms_dbfs, span);
        in_clip[ch] = clip_counted(&r->clip[ch], &r->meter[ch]);
        clip_update(&r->clip[ch], in_clip[ch], r->clip_hold, span);
    }
    if (r->chk_len > 0) {
        if (metered) {
            check_block(r, in, frames, quiet);
        } else {
            check_advance(r, frames);
        }
    }

    /* Before rendering: a crossfade that ends in this block still played its old source. */
    const int feeds = r->feeds;
    bool src_clip[ROUTER_FEEDS_MAX];
    for (int k = 0; k < feeds; k++) {
        src_clip[k] = plays_clipped(r, &r->map, k, in_clip) ||
                      (r->fade_on && r->fade_out[k] && plays_clipped(r, &r->old, k, in_clip));
    }

    void *const buses[ROUTER_BUSES] = {bus0, bus1};
    uint8_t *dst[ROUTER_FEEDS_MAX];
    size_t stride[ROUTER_FEEDS_MAX];
    for (int k = 0; k < feeds; k++) {
        dst[k] = feed_dst(r, k, buses, phone, &stride[k]);
        if (dst[k] != NULL) {
            render(r, &r->map, k, &r->ovr_pos[k], in, 0, frames, dst[k], stride[k], quiet);
        }
    }
    const bool faded = r->fade_on; /* a crossfade ending in this block clears fade_on, its samples are in the block */
    if (faded) {
        crossfade(r, in, frames, buses, phone, quiet);
    }

    for (int k = 0; metered && k < feeds; k++) {
        bool clipped = false; /* a skipped buffer sends nothing: its flags only age */
        if (dst[k] != NULL) {
            dsp_meter_t *m = &r->out_meter[k];
            /* stall (2026-10-08), core16 (2026-10-09): a feed that plays only zeros in this block (off by the map, or
             * from quiet channels; no crossfade in this block, not even one that ended in it) is metered as zeros without reading its 240 samples: twelve of the
             * sixteen feeds on the kit's night of 2026-10-07/08, all but the few versions with sound on the
             * 16-channel card. */
            const bool plain = !FULL_PASS && !(faded && r->fade_out[k]);
            const bool zeros = plain && plays_zeros(r, &r->map, k, quiet);
            const int src = plain && !zeros ? copies_input(r, &r->map, k) : -1;
            if (zeros) {
                meter_zeros(m, frames);
            } else if (src >= 0) {
                meter_follow(m, &r->meter[src], in_clips[src], frames);
            } else if (r->cfg.out_fmt == ROUTER_FMT_S16) {
                dsp_meter_process_s16(m, (const int16_t *)(const void *)dst[k], frames, stride[k]);
            } else {
                dsp_meter_process_s32(m, (const int32_t *)(const void *)dst[k], frames, stride[k]);
            }
            dsp_silence_update(&r->out_silence[k], m->rms_dbfs, span);
            clipped = clip_counted(&r->out_clip[k], m) || src_clip[k];
        }
        clip_update(&r->out_clip[k], clipped, r->clip_hold, span);
    }
}

/*
 * stereo (2026-10-29): the block exactly as router_process_feeds() renders it (that call is the whole block: the hot
 * path stays as it was), then the pairs from the same input. Which crossfade ran in the block: one that was running
 * before (from fade_pos at the call), or one that a map taken at the block's start began (fade_seq moved: from 0).
 */
void router_process_pairs(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone, void *pairs)
{
    (void)router_process_stereo(r, in, frames, bus0, bus1, phone, pairs, NULL, 0, 0, 0);
}

/* stereo phone streams (2026-10-30): router_process_pairs() and the compact pairs of the stereo feeds from one pass. */
uint32_t router_process_stereo(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone,
                               void *pairs, void *stereo, uint8_t base, uint32_t feeds, uint8_t max_pairs)
{
    return router_process_stereo_src(r, in, frames, bus0, bus1, phone, pairs, stereo, base, feeds, max_pairs, NULL,
                                     NULL);
}

uint32_t router_process_stereo_src(router_t *r, const void *in, size_t frames, void *bus0, void *bus1, void *phone,
                                   void *pairs, void *stereo, uint8_t base, uint32_t feeds, uint8_t max_pairs,
                                   uint8_t *src, bool *rendered)
{
    if (rendered != NULL) {
        *rendered = false;
    }
    const bool was_fading = r->fade_on;
    const uint32_t pos_before = r->fade_pos;
    const uint32_t seq_before = r->fade_seq;
    router_process_feeds(r, in, frames, bus0, bus1, phone);
    uint32_t picked = 0;
    unsigned n = 0;
    if (stereo != NULL) {
        const uint32_t st = atomic_load_explicit(&r->feeds_stereo, memory_order_relaxed) & feeds;
        for (int k = 0; st != 0 && k < r->feeds && n < max_pairs; k++) {
            if ((st >> k) & 1u) {
                picked |= 1u << k;
                n++;
            }
        }
    }
    if (pairs == NULL && picked == 0) {
        return 0; /* no pairs asked for, or no stereo feed: router_process_feeds() exactly */
    }
    const bool started = r->fade_seq != seq_before;
    const bool faded = started || was_fading;
    const uint32_t pos0 = started ? 0u : pos_before;
    const size_t bytes = r->cfg.out_fmt == ROUTER_FMT_S16 ? sizeof(int16_t) : sizeof(int32_t);
    void *const buses[ROUTER_BUSES] = {bus0, bus1};
    uint8_t *dst[ROUTER_FEEDS_MAX];
    size_t stride[ROUTER_FEEDS_MAX];
    uint8_t *out[ROUTER_FEEDS_MAX];
    for (int k = 0; k < r->feeds; k++) {
        dst[k] = feed_dst(r, k, buses, phone, &stride[k]);
    }
    if (pairs != NULL) {
        for (int k = 0; k < r->feeds; k++) {
            out[k] = (uint8_t *)pairs + (size_t)(2 * k) * bytes;
        }
        render_pairs(r, in, frames, dst, stride, out, 2u * r->feeds, faded, pos0);
    }
    if (picked != 0 && !faded && src != NULL && pairs_rows_src(r, dst, picked, src)) {
        return picked; /* plain copies: the caller takes them from `in` itself, `stereo` untouched */
    }
    if (rendered != NULL) {
        *rendered = picked != 0;
    }
    if (picked != 0 && !faded && src == NULL && render_pairs_rows(r, in, frames, dst, picked, stereo, base, n)) {
        return picked;
    }
    if (picked != 0) {
        size_t j = 0;
        for (int k = 0; k < r->feeds; k++) {
            out[k] = (picked >> k) & 1u ? (uint8_t *)stereo + (base + 2u * j++) * bytes : NULL;
        }
        render_pairs(r, in, frames, dst, stride, out, base + 2u * n, faded, pos0);
    }
    return picked;
}

void router_set_lean(router_t *r, bool lean)
{
    r->lean = lean; /* lean_phase carries on: the next metered block counts the skipped ones */
}

bool router_lean(const router_t *r)
{
    return r->lean;
}

const dsp_meter_t *router_meter(const router_t *r, unsigned ch)
{
    return ch < r->cfg.in_channels ? &r->meter[ch] : NULL;
}

bool router_channel_silent(const router_t *r, unsigned ch)
{
    return ch < r->cfg.in_channels && r->silence[ch].silent;
}

const dsp_meter_t *router_out_meter(const router_t *r, unsigned bus, unsigned side)
{
    return bus < ROUTER_BUSES && side < ROUTER_SIDES ? &r->out_meter[bus * ROUTER_SIDES + side] : NULL;
}

bool router_out_silent(const router_t *r, unsigned bus, unsigned side)
{
    return bus < ROUTER_BUSES && side < ROUTER_SIDES && r->out_silence[bus * ROUTER_SIDES + side].silent;
}

bool router_channel_clipping(const router_t *r, unsigned ch)
{
    return ch < r->cfg.in_channels && r->clip[ch].on;
}

bool router_out_clipping(const router_t *r, unsigned bus, unsigned side)
{
    return bus < ROUTER_BUSES && side < ROUTER_SIDES && r->out_clip[bus * ROUTER_SIDES + side].on;
}

const dsp_meter_t *router_feed_meter(const router_t *r, unsigned feed)
{
    return feed < r->feeds ? &r->out_meter[feed] : NULL;
}

bool router_feed_silent(const router_t *r, unsigned feed)
{
    return feed < r->feeds && r->out_silence[feed].silent;
}

bool router_feed_clipping(const router_t *r, unsigned feed)
{
    return feed < r->feeds && r->out_clip[feed].on;
}

bool router_feed_on(const router_t *r, unsigned feed)
{
    return feed < r->feeds &&
           (atomic_load_explicit(&r->feeds_on, memory_order_relaxed) & (1u << feed)) != 0;
}

_Static_assert(ROUTER_FEEDS_MAX <= 32, "router_t.feeds_on holds one bit per feed");

uint8_t router_bus_slots(const router_t *r)
{
    return r->bus_slots;
}

int router_slot_feed(const router_t *r, unsigned bus, unsigned slot)
{
    if (bus >= ROUTER_BUSES || slot >= r->bus_slots) {
        return -1;
    }
    if (slot < ROUTER_SIDES) {
        return (int)(bus * ROUTER_SIDES + slot);
    }
    return ROUTER_OUTPUTS + r->phone_feeds + (int)(bus * ROUTER_HI_SLOTS + slot - ROUTER_SIDES);
}

/* ------------------------------------------------------------------------- */
/* Stereo versions (2026-10-29, ADR-0036)                                     */
/* ------------------------------------------------------------------------- */

uint8_t router_feeds(const router_t *r)
{
    return r->feeds;
}

bool router_feed_stereo(const router_t *r, unsigned feed)
{
    return feed < r->feeds &&
           (atomic_load_explicit(&r->feeds_stereo, memory_order_relaxed) & (1u << feed)) != 0;
}

void router_mono_block(router_fmt_t in_fmt, router_fmt_t out_fmt, const void *l, size_t l_stride, const void *r,
                       size_t r_stride, void *dst, size_t dst_stride, size_t frames)
{
    if (in_fmt == ROUTER_FMT_S16) {
        const int16_t *a = l, *b = r;
        if (out_fmt == ROUTER_FMT_S16) {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * dst_stride] = router_mono_s16(a[i * l_stride], b[i * r_stride]);
            }
        } else {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * dst_stride] = router_mono_s16_to_s32(a[i * l_stride], b[i * r_stride]);
            }
        }
    } else {
        const int32_t *a = l, *b = r;
        if (out_fmt == ROUTER_FMT_S32) {
            int32_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * dst_stride] = router_mono_s32(a[i * l_stride], b[i * r_stride]);
            }
        } else {
            int16_t *y = dst;
            for (size_t i = 0; i < frames; i++) {
                y[i * dst_stride] = router_mono_s32_to_s16(a[i * l_stride], b[i * r_stride]);
            }
        }
    }
}

bool router_stereo_pair_check(int l, int r, uint8_t in_channels, char *err, size_t len)
{
    char why[160];
    why[0] = '\0';
    if (l < 0 || r < 0) {
        snprintf(why, sizeof why, "a stereo version needs two USB channels, left and right.");
    } else if (l % 2 != 0) {
        snprintf(why, sizeof why, "USB %d+%d is not a stereo pair: a pair starts on an odd USB channel (1+2, 3+4, ...).",
                 l + 1, r + 1);
    } else if (r != l + 1) {
        snprintf(why, sizeof why,
                 "USB %d+%d is not a stereo pair: the right channel is the one after the left (USB %d+%d).", l + 1,
                 r + 1, l + 1, l + 2);
    } else if (r >= in_channels || r >= ROUTER_MAX_IN_CH_ALL) {
        snprintf(why, sizeof why, "USB %d+%d is not on this card: it has %u channels.", l + 1, r + 1,
                 (unsigned)in_channels);
    }
    if (err != NULL && len > 0) {
        snprintf(err, len, "%s", why);
    }
    return why[0] == '\0';
}
