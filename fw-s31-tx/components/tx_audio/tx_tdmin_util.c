/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_tdmin_util - pure parts of the TDM show input (see tx_tdmin_util.h).
 */
#include "tx_tdmin_util.h"

#include <math.h>
#include <string.h>

#include "dsp_meter.h"

/* ------------------------------------------------------------------------- */
/* Encoder plan                                                               */
/* ------------------------------------------------------------------------- */

void txt_plan_make(txt_plan_t *p, uint8_t n_out, uint8_t max_enc, const uint8_t *src)
{
    memset(p, 0, sizeof *p);
    memset(p->enc_src, TXT_NONE, sizeof p->enc_src);
    memset(p->out_enc, TXT_NONE, sizeof p->out_enc);
    memset(p->out_src, TXT_NONE, sizeof p->out_src);
    p->n_out = n_out > TXT_MAX_OUT ? TXT_MAX_OUT : n_out;
    if (max_enc > TXT_MAX_OUT) {
        max_enc = TXT_MAX_OUT;
    }
    for (uint8_t k = 0; k < p->n_out; k++) {
        uint8_t t = src ? src[k] : k < TXT_TDM_SLOTS ? k : TXT_NONE;
        if (t >= TXT_TDM_SLOTS) {
            continue;
        }
        p->out_src[k] = t;
        uint8_t e = 0;
        while (e < p->n_enc && p->enc_src[e] != t) {
            e++;
        }
        if (e == p->n_enc) {
            if (p->n_enc >= max_enc) {
                continue; /* over the budget: this slot sends the silence frame */
            }
            p->enc_src[p->n_enc++] = t;
        }
        p->out_enc[k] = e;
        p->n_fed++;
    }
}

/* ------------------------------------------------------------------------- */
/* Drift stretcher                                                            */
/* ------------------------------------------------------------------------- */

void txt_stretch_init(txt_stretch_t *s, uint8_t ch)
{
    memset(s, 0, sizeof *s);
    s->ch = ch == 0 ? 1 : ch > TXT_TDM_SLOTS ? TXT_TDM_SLOTS : ch;
}

/* Catmull-Rom between p1 and p2: the expression of drift.c, so both give the same values. */
static inline float cubic(float p0, float p1, float p2, float p3, float t)
{
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

/* A 24-bit value (as float) back to the left-aligned word, rounded and clipped. */
static inline int32_t to_s32(float v)
{
    if (v >= 8388607.0f) {
        return 0x7FFFFF00;
    }
    if (v <= -8388608.0f) {
        return INT32_MIN;
    }
    return (int32_t)((uint32_t)(int32_t)lrintf(v) << 8);
}

/* X = [hist0, hist1, hist2, in0, in1, ...] as in drift.c. */
#define X(idx, c) ((idx) < 3 ? s->hist[(idx) * ch + (c)] : in[((idx) - 3) * ch + (c)])
#define XF(idx, c) ((float)(X(idx, c) >> 8))

void txt_stretch_s32(txt_stretch_t *s, const int32_t *in, size_t in_frames, int32_t *out, size_t out_frames)
{
    const uint32_t ch = s->ch;
    if (in_frames == out_frames) {
        /* No correction: output j is X[j + 1], the input 2 frames late. */
        const size_t n = out_frames;
        for (size_t j = 0; j < n && j < 2; j++) {
            memcpy(&out[j * ch], &s->hist[(j + 1) * ch], ch * sizeof(int32_t));
        }
        if (n > 2) {
            memcpy(&out[2 * ch], in, (n - 2) * ch * sizeof(int32_t));
        }
    } else {
        /* Output j at X position 1 + j * in / out: base and remainder kept incrementally (no division). */
        size_t base = 1;
        uint32_t rem = 0;
        const uint32_t m = (uint32_t)in_frames;
        const uint32_t nn = (uint32_t)out_frames;
        for (size_t j = 0; j < out_frames; j++) {
            if (rem == 0) {
                for (uint32_t c = 0; c < ch; c++) {
                    out[j * ch + c] = X(base, c);
                }
            } else {
                const float t = (float)rem / (float)nn;
                for (uint32_t c = 0; c < ch; c++) {
                    out[j * ch + c] = to_s32(cubic(XF(base - 1, c), XF(base, c), XF(base + 1, c), XF(base + 2, c), t));
                }
            }
            rem += m;
            while (rem >= nn) {
                rem -= nn;
                base++;
            }
        }
    }
    int32_t nh[3 * TXT_TDM_SLOTS];
    for (uint32_t k = 0; k < 3; k++) {
        for (uint32_t c = 0; c < ch; c++) {
            nh[k * ch + c] = X(in_frames + k, c);
        }
    }
    memcpy(s->hist, nh, 3 * ch * sizeof(int32_t));
}

#undef XF
#undef X

void txt_stretch_silence_s32(txt_stretch_t *s, int32_t *out, size_t out_frames)
{
    const uint32_t ch = s->ch;
    for (size_t j = 0; j < out_frames; j++) {
        for (uint32_t c = 0; c < ch; c++) {
            out[j * ch + c] = j + 1 < 3 ? s->hist[(j + 1) * ch + c] : 0;
        }
    }
    memset(s->hist, 0, sizeof s->hist);
}

/* ------------------------------------------------------------------------- */
/* Live input step                                                            */
/* ------------------------------------------------------------------------- */

bool txt_feed_init(txt_feed_t *f, const drift_cfg_t *cfg, uint8_t ch)
{
    memset(f, 0, sizeof *f);
    f->cfg = *cfg;
    f->ch = ch;
    txt_stretch_init(&f->st, ch);
    return drift_init(&f->drift, cfg);
}

void txt_feed_restart(txt_feed_t *f)
{
    drift_stats_t ds;
    drift_get_stats(&f->drift, &ds);
    f->acc[0] += ds.slips;
    f->acc[1] += ds.inserts;
    f->acc[2] += ds.underflows;
    f->acc[3] += ds.overflows;
    drift_init(&f->drift, &f->cfg);
    txt_stretch_init(&f->st, f->ch);
    f->slow = false;
    f->faded = true; /* the first block after the prefill fades in */
}

#define FEED_PI 3.14159265f

/* A gain ramp over the block, in place: down (1 -> 0, the first frame unchanged) or up (0 -> 1). Raised cosine. */
static void feed_ramp(int32_t *out, uint32_t n, uint8_t ch, bool down)
{
    for (uint32_t j = 0; j < n; j++) {
        const float x = (float)(down ? j : j + 1) / (float)n;
        const float g = down ? 0.5f * (1.0f + cosf(FEED_PI * x)) : 0.5f * (1.0f - cosf(FEED_PI * x));
        for (uint32_t c = 0; c < ch; c++) {
            const float v = (float)(out[j * ch + c] >> 8) * g;
            out[j * ch + c] = (int32_t)((uint32_t)(int32_t)lrintf(v) << 8);
        }
    }
}

/* A block of silence: the first after audio is the previous block (still in out) played backwards under a fade-out,
 * so the waveform goes on without a step and dies away; the next ones are zeros. The history restarts at zero and
 * the next block with audio fades in. */
static void feed_silence(txt_feed_t *f, int32_t *out, bool mirror)
{
    const uint32_t n = f->cfg.frames_per_tick;
    const uint8_t ch = f->st.ch;
    if (mirror && f->silent_run == 0) {
        for (uint32_t j = 0; j < n / 2; j++) {
            for (uint32_t c = 0; c < ch; c++) {
                const int32_t x = out[j * ch + c];
                out[j * ch + c] = out[(n - 1 - j) * ch + c];
                out[(n - 1 - j) * ch + c] = x;
            }
        }
        feed_ramp(out, n, ch, true);
    } else {
        memset(out, 0, (size_t)n * ch * sizeof(int32_t));
    }
    txt_stretch_init(&f->st, ch);
    f->silent_run++;
    f->faded = true;
}

/* After a block with audio: the first one after silence fades in. */
static void feed_audio(txt_feed_t *f, int32_t *out)
{
    if (f->faded) {
        feed_ramp(out, f->cfg.frames_per_tick, f->st.ch, false);
        f->faded = false;
    }
    f->silent_run = 0;
}

/* The ring cannot give a whole block (see the header): a short block from what is there, then the slow refill. */
static void feed_conceal(txt_feed_t *f, audio_ring_t *ring, uint32_t have, uint32_t us_since_chunk, int32_t *in_buf,
                         int32_t *out)
{
    const uint32_t n = f->cfg.frames_per_tick;
    const size_t fb = (size_t)f->st.ch * sizeof(int32_t);
    if (!f->slow) {
        f->slow = true;
        f->events++;
        const uint32_t take = have > n ? n : have;
        if (take >= n / 2 && audio_ring_read_all(ring, in_buf, take * fb)) {
            txt_stretch_s32(&f->st, in_buf, take, out, n);
            f->part++;
            feed_audio(f, out);
            return;
        }
        /* Too little to play: drop it. When the input comes back after lost data, these frames would join it with
         * a step in the waveform (the host test's 30 ms loss); without them the new audio starts under the fade-in. */
        audio_ring_skip(ring, (size_t)have * fb);
    } else {
        const uint32_t take = TXT_SLOW_TAKE(n);
        if (have >= take && audio_ring_read_all(ring, in_buf, take * fb)) {
            txt_stretch_s32(&f->st, in_buf, take, out, n);
            f->slow_blocks++;
            feed_audio(f, out);
            /* The level as drift.c sees it: the ring plus the part of the next chunk already captured. */
            const uint64_t chunk_us = (uint64_t)f->cfg.chunk_frames * 1000000u / f->cfg.sample_rate;
            const uint64_t part_us = us_since_chunk < chunk_us ? us_since_chunk : chunk_us;
            const uint64_t eff = have + part_us * f->cfg.sample_rate / 1000000u;
            if (eff >= f->cfg.target_frames) {
                f->slow = false; /* back at the target: the controller goes on from the next block */
            }
            return;
        }
    }
    feed_silence(f, out, true);
    f->silent++;
}

void txt_feed_block(txt_feed_t *f, audio_ring_t *ring, uint32_t us_since_chunk, int32_t *in_buf, int32_t *out)
{
    const uint32_t n = f->cfg.frames_per_tick;
    const size_t fb = (size_t)f->st.ch * sizeof(int32_t);
    const uint32_t have = (uint32_t)(audio_ring_level(ring) / fb);
    if (f->slow || (f->drift.state == DRIFT_STATE_RUN && have < n)) {
        feed_conceal(f, ring, have, us_since_chunk, in_buf, out);
        return;
    }
    const drift_decision_t d = drift_tick(&f->drift, have, us_since_chunk);
    if (d.skip_frames) {
        audio_ring_skip(ring, d.skip_frames * fb);
    }
    if (d.read_frames > 0 && audio_ring_read_all(ring, in_buf, d.read_frames * fb)) {
        txt_stretch_s32(&f->st, in_buf, d.read_frames, out, n);
        feed_audio(f, out);
    } else {
        feed_silence(f, out, false); /* prefill after a restart: nothing to continue */
    }
}

void txt_feed_totals(const txt_feed_t *f, txt_feed_totals_t *o)
{
    drift_stats_t ds;
    drift_get_stats(&f->drift, &ds);
    o->slips = f->acc[0] + ds.slips;
    o->inserts = f->acc[1] + ds.inserts;
    o->underflows = f->acc[2] + ds.underflows;
    o->overflows = f->acc[3] + ds.overflows;
    o->shorts = o->underflows + f->events;
    o->part = f->part;
    o->silent = f->silent;
    o->slow = f->slow_blocks;
}

bool txt_feed_refilling(const txt_feed_t *f)
{
    return f->slow;
}

/* ------------------------------------------------------------------------- */
/* Meters                                                                     */
/* ------------------------------------------------------------------------- */

void txt_meter_init(txt_meter_t *m, uint8_t ch, bool check_low)
{
    memset(m, 0, sizeof *m);
    m->ch = ch == 0 ? 1 : ch > TXT_TDM_SLOTS ? TXT_TDM_SLOTS : ch;
    m->check_low = check_low;
}

void txt_meter_block(txt_meter_t *m, const int32_t *in, uint32_t frames)
{
    const uint32_t ch = m->ch;
    /* A block is quiet when its mean square is under -60 dBFS: 1e-6 of full scale. */
    const float quiet_lim = 1e-6f * (float)frames;
    for (uint32_t c = 0; c < ch; c++) {
        txt_meter_slot_t *s = &m->s[c];
        float acc = 0.0f;
        uint32_t pk = 0;
        uint32_t any = 0;
        uint32_t low = 0;
        uint32_t clip = 0;
        for (uint32_t i = 0; i < frames; i++) {
            const int32_t v = in[i * ch + c];
            const uint32_t a = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
            pk = a > pk ? a : pk;
            any |= (uint32_t)v;
            low += (v & 0xFF) != 0;
            clip += a >= 0x7FFFFF00u;
            const float x = (float)v * (1.0f / 2147483648.0f);
            acc += x * x;
        }
        s->sumsq += acc;
        s->samples += frames;
        s->peak = pk > s->peak ? pk : s->peak;
        if (any == 0) {
            s->zero += frames;
        }
        if (acc < quiet_lim) {
            s->quiet += frames;
        }
        s->clips += clip;
        if (m->check_low) {
            s->low_byte += low;
        }
    }
}

float txt_peak_dbfs(uint32_t peak)
{
    return dsp_lin_to_dbfs((float)peak * (1.0f / 2147483648.0f));
}

int32_t txt_rate_mppm(uint64_t frames, uint64_t us, uint32_t rate_hz)
{
    if (us < 1000000u || rate_hz == 0) {
        return 0;
    }
    /* (frames - expected) / expected * 1e9, with expected = us * rate / 1e6, in milli-frames. */
    const int64_t expected_mfr = (int64_t)(us * rate_hz / 1000u);
    const int64_t diff_mfr = (int64_t)frames * 1000 - expected_mfr;
    const int64_t expected = expected_mfr / 1000;
    if (expected <= 0) {
        return 0;
    }
    const int64_t lim = INT64_MAX / 1000000;
    const int64_t d = diff_mfr > lim ? lim : diff_mfr < -lim ? -lim : diff_mfr;
    const int64_t m = d * 1000000 / expected;
    return m > INT32_MAX ? INT32_MAX : m < -INT32_MAX ? -INT32_MAX : (int32_t)m;
}

void txt_meter_finish(txt_meter_t *m, uint32_t rate_hz, txt_slot_figures_t out[TXT_TDM_SLOTS])
{
    for (uint32_t c = 0; c < TXT_TDM_SLOTS; c++) {
        txt_meter_slot_t *s = &m->s[c];
        txt_slot_figures_t *f = &out[c];
        const float ms = s->samples ? s->sumsq / (float)s->samples : 0.0f;
        f->rms_dbfs = dsp_lin_to_dbfs(sqrtf(ms));
        f->peak_dbfs = txt_peak_dbfs(s->peak);
        f->quiet_ms = rate_hz ? (uint32_t)((uint64_t)s->quiet * 1000u / rate_hz) : 0;
        f->zero_ms = rate_hz ? (uint32_t)((uint64_t)s->zero * 1000u / rate_hz) : 0;
        f->clips = s->clips;
        f->low_byte = s->low_byte;
        s->sumsq = 0.0f;
        s->peak = 0;
        s->samples = 0;
        s->quiet = 0;
        s->zero = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* Slot order                                                                 */
/* ------------------------------------------------------------------------- */

txt_rx_action_t txt_rx_on_read(txt_rx_t *r, bool full, bool timeout)
{
    if (full) {
        if (r->clock) {
            return TXT_RX_NOTHING;
        }
        r->clock = true;
        r->sure = r->fresh;
        r->fresh = false;
        return TXT_RX_CLOCK_BACK;
    }
    r->clock = false;
    r->sure = false;
    if (timeout && r->fresh) {
        return TXT_RX_NOTHING; /* still the same gap: the channel already waits, fresh */
    }
    return TXT_RX_RESTART;
}

void txt_rx_restarted(txt_rx_t *r, bool ok)
{
    r->fresh = ok;
}

bool txt_rx_words(txt_rx_t *r, size_t bytes, size_t frame_bytes)
{
    if (frame_bytes == 0 || bytes % frame_bytes == 0) {
        return true;
    }
    r->odd_reads++;
    r->sure = false;
    return false;
}

void txt_rot_init(txt_rot_t *d, uint8_t ch)
{
    memset(d, 0, sizeof *d);
    d->ch = ch < 2 ? 2 : ch > TXT_TDM_SLOTS ? TXT_TDM_SLOTS : ch;
}

void txt_rot_reset(txt_rot_t *d)
{
    d->primed = false;
    d->cand = 0;
    d->cand_n = 0;
    d->steady = 0;
    d->last = 0;
}

uint8_t txt_rot_block(txt_rot_t *d, const int32_t *in, uint32_t frames)
{
    const uint32_t ch = d->ch;
    /* txt_rot_init clamps ch to 2..TXT_TDM_SLOTS; the check also tells the compiler that err[0] is always set. */
    if (frames == 0 || ch < 2u || ch > TXT_TDM_SLOTS) {
        return 0;
    }
    float lv[TXT_TDM_SLOTS];
    for (uint32_t c = 0; c < ch; c++) {
        float acc = 0.0f;
        for (uint32_t i = 0; i < frames; i++) {
            const float x = (float)in[i * ch + c] * (1.0f / 2147483648.0f);
            acc += x * x;
        }
        const float ms = acc / (float)frames;
        const float db = ms > 1e-9f ? 10.0f * log10f(ms) : TXT_ROT_FLOOR_DB;
        lv[c] = db < TXT_ROT_FLOOR_DB ? TXT_ROT_FLOOR_DB : db > 0.0f ? 0.0f : db;
    }
    if (!d->primed) {
        memcpy(d->slow, lv, sizeof lv);
        d->primed = true;
        return 0;
    }
    /* The mean |block - slow| per hypothesis: r = 0 unrotated, r: wire slot n arrives in slot n + r. */
    float err[TXT_TDM_SLOTS] = {0};
    for (uint32_t r = 0; r < ch; r++) {
        float e = 0.0f;
        for (uint32_t c = 0; c < ch; c++) {
            e += fabsf(lv[c] - d->slow[(c + ch - r) % ch]);
        }
        err[r] = e / (float)ch;
    }
    uint8_t best = 0;
    for (uint32_t r = 1; r < ch; r++) {
        if (err[r] < err[best]) {
            best = (uint8_t)r;
        }
    }
    uint32_t active = 0;
    for (uint32_t c = 0; c < ch; c++) {
        active += lv[c] > TXT_ROT_ACTIVE_DB && d->slow[c] > TXT_ROT_ACTIVE_DB;
    }
    /* A slip: the levels were steady in their order, and this block fits that order rotated, closely, on slots
     * that carry sound. Content that changes (dialogue starting, pauses) is not steady or does not fit closely. */
    const bool rotated = best != 0 && active + 1u >= ch && err[best] <= TXT_ROT_FIT_DB &&
                         err[best] + TXT_ROT_MARGIN_DB <= err[0] && (d->cand_n > 0 || d->steady >= TXT_ROT_STEADY);
    /* Up by one per fitting block (to 3 x STEADY), down by STEADY per other block: a long steady passage survives
     * the one or two blocks the slip itself mixes. */
    if (err[0] <= TXT_ROT_FIT_DB) {
        d->steady = d->steady < 3u * TXT_ROT_STEADY ? (uint16_t)(d->steady + 1u) : d->steady;
    } else {
        d->steady = d->steady > TXT_ROT_STEADY ? (uint16_t)(d->steady - TXT_ROT_STEADY) : 0u;
    }
    for (uint32_t c = 0; c < ch; c++) {
        d->slow[c] += (lv[c] - d->slow[c]) * (1.0f / (float)TXT_ROT_SLOW);
    }
    if (!rotated) {
        d->cand = 0;
        d->cand_n = 0;
        return 0;
    }
    d->cand_n = d->cand == best ? (uint8_t)(d->cand_n + 1u) : 1u;
    d->cand = best;
    if (d->cand_n != TXT_ROT_CONFIRM) {
        return 0;
    }
    /* The slow levels follow the new order at once, so the same rotation is reported once. */
    for (uint32_t c = 0; c < ch; c++) {
        d->slow[c] = lv[c];
    }
    d->last = best;
    d->suspects++;
    return best;
}

bool txt_align_init(txt_align_t *a, uint8_t words, uint8_t first)
{
    memset(a, 0, sizeof *a);
    if (words == 0 || words > TXT_TAG_SLOTS || (uint32_t)first + words > TXT_TAG_SLOTS) {
        return false; /* words 0: every block passes unchanged */
    }
    a->words = words;
    a->first = first;
    return true;
}

void txt_align_reset(txt_align_t *a)
{
    a->known = false;
    a->cand_n = 0;
    memset(a->carry, 0, sizeof a->carry);
}

/* The block's tags: the verdict, and with TXT_TAGS_OK the word of a DMA frame where slot `first` sits. Clears
 * the low byte of every word that carries a tag of a slot this board receives. */
static txt_tags_t tags_scan(const txt_align_t *a, int32_t *buf, uint32_t n, uint8_t *pos)
{
    uint32_t tagged = 0;
    int p = -1;
    bool agree = true;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t low = (uint32_t)buf[i] & 0xFFu;
        if ((low & TXT_TAG_MASK) != TXT_TAG_BASE) {
            continue;
        }
        const uint32_t k = low & (TXT_TAG_SLOTS - 1u);
        if (k < a->first || k >= (uint32_t)a->first + a->words) {
            agree = false; /* a slot this board does not receive: kept, the meter counts its low byte */
            continue;
        }
        buf[i] = (int32_t)((uint32_t)buf[i] & ~0xFFu);
        tagged++;
        const uint32_t j = i % a->words;
        const int q = (int)((j + a->words - (k - a->first)) % a->words);
        if (p < 0) {
            p = q;
        } else if (q != p) {
            agree = false;
        }
    }
    if (tagged == 0) {
        return agree ? TXT_TAGS_NONE : TXT_TAGS_BAD;
    }
    if (tagged != n || !agree) {
        return TXT_TAGS_BAD;
    }
    *pos = (uint8_t)p;
    return TXT_TAGS_OK;
}

txt_tags_t txt_align_block(txt_align_t *a, int32_t *buf, uint32_t frames)
{
    if (a->words == 0 || frames == 0) {
        return TXT_TAGS_NONE;
    }
    const uint32_t n = frames * a->words;
    uint8_t p = 0;
    const txt_tags_t v = tags_scan(a, buf, n, &p);
    a->last = v;
    if (v == TXT_TAGS_NONE) {
        a->untagged++;
    } else if (v == TXT_TAGS_BAD) {
        a->bad++;
    } else {
        a->tagged++;
        a->last_raw = p;
        if (!a->known) {
            a->known = true;
            a->pos = p;
            a->cand_n = 0;
            memset(a->carry, 0, sizeof a->carry);
        } else if (p == a->pos) {
            a->cand_n = 0;
        } else {
            /* A one-off disagreement (a bit error in every tag is unlikely, a clock glitch is not) moves nothing
             * until it holds for TXT_ALIGN_CONFIRM blocks. */
            a->cand_n = (a->cand_n != 0 && a->cand == p) ? (uint8_t)(a->cand_n + 1u) : 1u;
            a->cand = p;
            if (a->cand_n >= TXT_ALIGN_CONFIRM) {
                a->pos = p;
                a->moves++;
                a->cand_n = 0;
                memset(a->carry, 0, sizeof a->carry);
            }
        }
    }
    if (!a->known || a->pos == 0) {
        return v;
    }
    /* Slot `first` sits at word pos: the frame that starts at the end of a block (c words) ends in the next one.
     * Out = the last block's c words, then this block less its own last c words, which wait for the next. */
    const uint32_t c = (uint32_t)a->words - a->pos;
    int32_t tail[TXT_TAG_SLOTS];
    memcpy(tail, buf + n - c, c * sizeof *buf);
    memmove(buf + c, buf, (n - c) * sizeof *buf);
    memcpy(buf, a->carry, c * sizeof *buf);
    memcpy(a->carry, tail, c * sizeof *buf);
    return v;
}

txt_order_t txt_order(const txt_rx_t *r, const txt_align_t *align, const txt_rot_t *rot)
{
    if (!r->clock) {
        return TXT_ORDER_NO_CLOCK;
    }
    if (align && align->words) {
        if (align->last == TXT_TAGS_OK && align->known) {
            /* The tags are the hub's own frame: they outrank the guesses below. A frame seen elsewhere than the
             * position in use (a move not yet confirmed) is not re-framed yet. */
            return align->last_raw == align->pos ? TXT_ORDER_VERIFIED : TXT_ORDER_NOT_SURE;
        }
        if (align->last == TXT_TAGS_BAD) {
            return TXT_ORDER_NOT_SURE;
        }
    }
    if (!r->sure || (rot && rot->last)) {
        return TXT_ORDER_NOT_SURE;
    }
    return TXT_ORDER_UNVERIFIED;
}
