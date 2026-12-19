/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_bench_util - the pure parts of the S31 bench image (CONFIG_AURACAST_TX_BENCH, tx_bench.c): the
 * console command parser, the synthetic 24-bit source, the sample-format conversions for the encoders
 * and a timing accumulator. Host-tested in test/test_tx_bench_util.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dsp_halfband.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TXB_MAX_CH 4 /* input channels = TDM slots of bus A = encoders of each kind at most */

/* ------------------------------------------------------------------------- */
/* Console commands                                                           */
/* ------------------------------------------------------------------------- */

typedef enum {
    TXB_CMD_NONE = 0,  /* empty line */
    TXB_CMD_ERR,       /* not understood: see tx_bench_cmd_t.err */
    TXB_CMD_HELP,
    TXB_CMD_STATS,     /* print the lines now */
    TXB_CMD_RESET,     /* zero the counters and maxima */
    TXB_CMD_SRC,       /* a = txb_src_t */
    TXB_CMD_STEP,      /* a = LC3 encodes 0..4, b = Opus encodes 0..4 */
    TXB_CMD_LC3,       /* a = LC3 encodes 0..4 */
    TXB_CMD_LC3_RATE,  /* a = 24 or 48 (kHz) */
    TXB_CMD_LC3_BITS,  /* a = 16, 24 or 32 */
    TXB_CMD_LC3_BYTES, /* a = octets per frame 20..400 */
    TXB_CMD_OPUS,      /* a = Opus encodes 0..4, b = kbit/s (64/128) or 0 = unchanged */
    TXB_CMD_OPUS_KBPS, /* a = 64 or 128 */
    TXB_CMD_OPUS_CX,   /* a = complexity 0..10 */
    TXB_CMD_OPUS_CORE, /* a = 0 or 1 */
    TXB_CMD_OPUS_DITHER, /* a = 1: TPDF dither before the 24 -> 16-bit shift, 0: plain shift */
    TXB_CMD_TDM_BITS,  /* a = slot width 32 (4 x 32, 6.144 MHz) or 24 (4 x 24, 4.608 MHz) */
    TXB_CMD_TDM_RATIO, /* a = module clock / BCLK ratio 3..8, b = 1 for the XTAL source, 0 for the APLL */
    TXB_CMD_LC3_RS,    /* a = txb_rs_t: how 48 kHz becomes 24 kHz for LC3 */
    TXB_CMD_OPUS_SPLIT, /* a = Opus encodes on core 1 (the first a streams, the rest on core 0), 0..4 */
    TXB_CMD_OPUS_SLACK, /* a = 20 ms frames an Opus stream may wait besides the one due, 0..TXB_OPUS_SLACK_MAX */
} txb_cmd_type_t;

/* 48 -> 24 kHz for LC3 at 24 kHz. */
typedef enum {
    TXB_RS_HALF = 0, /* dsp_util's half-band decimator, only on the channels encoded */
    TXB_RS_ASRC = 1, /* esp_asrc, all 4 channels in one 32-bit instance (images A-D) */
} txb_rs_t;

#define TXB_OPUS_SLACK_MAX 2 /* the per-stream Opus rings hold 4.3 frames (tx_bench.c) */

typedef enum {
    TXB_SRC_AUTO = 0, /* TDM while a TDM clock arrives, else synthetic */
    TXB_SRC_SYNTH = 1,
    TXB_SRC_TDM = 2,
    TXB_SRC_CLIP = 3, /* pre-encoded LC3 frames from the clip partition (CONFIG_AURACAST_TX_BENCH_CLIP) */
} txb_src_t;

typedef struct {
    txb_cmd_type_t type;
    int a;
    int b;
    const char *err; /* static text for TXB_CMD_ERR */
} tx_bench_cmd_t;

/** Parses one console line (case-insensitive, extra spaces allowed). Never fails: a line it does not
 *  understand gives TXB_CMD_ERR with a reason. */
tx_bench_cmd_t tx_bench_parse(const char *line);

/** One-line text of a source. */
const char *tx_bench_src_name(txb_src_t s);

/* ------------------------------------------------------------------------- */
/* Synthetic 24-bit source                                                    */
/* ------------------------------------------------------------------------- */

/* Per channel two tones (different per channel), a slow "syllable" amplitude modulation and white
 * noise, about -12 dBFS peak: the encoders see a busy, full-band signal like real programme audio. */
typedef struct {
    uint32_t phase[3]; /* tone A, tone B, modulation */
    uint32_t inc[3];
    uint32_t rng;
} tx_synth_ch_t;

typedef struct {
    tx_synth_ch_t ch[TXB_MAX_CH];
    uint8_t nch;
} tx_synth_t;

void tx_synth_init(tx_synth_t *s, uint8_t nch, uint32_t rate_hz);

/** `frames` interleaved frames of nch 32-bit samples, 24 valid bits left-aligned (sample << 8, the low
 *  byte 0), exactly like the TDM input. */
void tx_synth_fill(tx_synth_t *s, int32_t *out, uint32_t frames);

/** As tx_synth_fill(), but only channels 0..used-1 of each frame (stride s->nch) are written; the others keep
 *  what they held. Every channel has its own generator, so a channel's signal does not depend on `used`. */
void tx_synth_fill_ch(tx_synth_t *s, int32_t *out, uint32_t frames, uint8_t used);

/* ------------------------------------------------------------------------- */
/* 48 -> 24 kHz without the ASRC                                              */
/* ------------------------------------------------------------------------- */

/** Channel `ch` of `n_in` (even) interleaved frames (`stride` channels of left-aligned 32-bit samples, 24
 *  bits) through the half-band decimator `d` (dsp_util, one per channel). The n_in / 2 output samples are
 *  written left-aligned (24 bits, rounded and clipped, the low byte 0) to out[i * stride + ch], so the
 *  result has the layout of the input. `work` holds n_in + n_in / 2 floats. Returns the samples written. */
size_t tx_decim_channel(dsp_hb_decim_t *d, const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n_in,
                        float *work, int32_t *out);

/* ------------------------------------------------------------------------- */
/* Opus streams on the two cores                                              */
/* ------------------------------------------------------------------------- */

/** Bit k set: Opus stream k (of `m`) runs on core 1. The first `on_core1` streams go to core 1 and the
 *  rest to core 0; with `core1_only` (the PIE assembly library: its codec calls must run on core 1) all
 *  of them. */
uint8_t tx_opus_core1_mask(uint8_t m, uint8_t on_core1, bool core1_only);

/** Frames of 20 ms an Opus stream drops (oldest first) when `waiting` whole frames are queued and it may
 *  keep `slack` besides the one due: a late task catches up by losing audio, never by running on and
 *  starving the idle task of its core (the task watchdog). */
static inline uint32_t tx_opus_frames_to_drop(uint32_t waiting, uint8_t slack)
{
    return waiting > (uint32_t)slack + 1u ? waiting - slack - 1u : 0u;
}

/* ------------------------------------------------------------------------- */
/* Sample formats for the encoders                                            */
/* ------------------------------------------------------------------------- */

typedef enum {
    TXB_PCM_INVALID = 0,
    TXB_PCM_S16,      /* 16-bit (the top 16 of the 24) */
    TXB_PCM_S24_3LE,  /* 24-bit packed, 3 bytes, low byte first */
    TXB_PCM_S24_IN32, /* 24-bit right-aligned in 32 (sign-extended) */
    TXB_PCM_S32,      /* 32-bit, the 24 bits left-aligned (low byte 0) */
} txb_pcm_t;

/** The format an encoder takes for `bits` per sample when its input frame is `bytes_per_sample` wide
 *  (in_size / samples from esp_lc3_enc_get_frame_size()). */
txb_pcm_t tx_pcm_format(int bits, int bytes_per_sample);

/** Bytes per sample of a format (0 for INVALID). */
int tx_pcm_bytes(txb_pcm_t f);

/** Takes channel `ch` of `n` interleaved frames (`stride` channels of left-aligned 32-bit samples) into
 *  `out` in format `f`. Returns the bytes written. */
size_t tx_pcm_pick(const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n, txb_pcm_t f, void *out);

/** Opus takes 16-bit input only (esp_audio_codec 2.6.2): channel `ch` of `n` interleaved left-aligned
 *  frames to 16 bits. dither false: a plain arithmetic shift (the top 16 of the 24 bits). dither true:
 *  TPDF dither of +-1 16-bit LSB (two uniform values summed) added before the shift, with clipping;
 *  *rng is the generator state (xorshift32, never 0). */
void tx_pcm_to_s16(const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n, bool dither, uint32_t *rng,
                   int16_t *out);

/* ------------------------------------------------------------------------- */
/* Timing                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint64_t sum_us;
    uint32_t count;
    uint32_t max_us;
} tx_timing_t;

static inline void tx_timing_add(tx_timing_t *t, uint32_t us)
{
    t->sum_us += us;
    t->count++;
    if (us > t->max_us) {
        t->max_us = us;
    }
}

static inline uint32_t tx_timing_avg(const tx_timing_t *t)
{
    return t->count ? (uint32_t)(t->sum_us / t->count) : 0;
}

#ifdef __cplusplus
}
#endif
