/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tx_bench_util.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Console commands                                                           */
/* ------------------------------------------------------------------------- */

#define MAX_TOK 4
#define TOK_LEN 12

static int tokenize(const char *line, char tok[MAX_TOK][TOK_LEN])
{
    int n = 0;
    const char *p = line;
    for (;;) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            return n;
        }
        if (n == MAX_TOK) {
            return -1; /* too many words */
        }
        int len = 0;
        while (*p && !isspace((unsigned char)*p)) {
            if (len == TOK_LEN - 1) {
                return -1; /* a word too long for any command */
            }
            tok[n][len++] = (char)tolower((unsigned char)*p++);
        }
        tok[n][len] = '\0';
        n++;
    }
}

/* A whole decimal number in [lo, hi]. */
static bool number(const char *s, int lo, int hi, int *out)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < lo || v > hi) {
        return false;
    }
    *out = (int)v;
    return true;
}

static tx_bench_cmd_t err(const char *why)
{
    return (tx_bench_cmd_t){.type = TXB_CMD_ERR, .err = why};
}

static tx_bench_cmd_t cmd(txb_cmd_type_t t, int a, int b)
{
    return (tx_bench_cmd_t){.type = t, .a = a, .b = b};
}

static tx_bench_cmd_t parse_lc3(char tok[MAX_TOK][TOK_LEN], int n)
{
    int v;
    if (n == 2 && number(tok[1], 0, TXB_MAX_CH, &v)) {
        return cmd(TXB_CMD_LC3, v, 0);
    }
    if (n == 3 && strcmp(tok[1], "rate") == 0) {
        if (number(tok[2], 24, 48, &v) && (v == 24 || v == 48)) {
            return cmd(TXB_CMD_LC3_RATE, v, 0);
        }
        return err("lc3 rate: 24 or 48");
    }
    if (n == 3 && strcmp(tok[1], "bits") == 0) {
        if (number(tok[2], 16, 32, &v) && (v == 16 || v == 24 || v == 32)) {
            return cmd(TXB_CMD_LC3_BITS, v, 0);
        }
        return err("lc3 bits: 16, 24 or 32");
    }
    if (n == 3 && strcmp(tok[1], "bytes") == 0) {
        if (number(tok[2], 20, 400, &v)) {
            return cmd(TXB_CMD_LC3_BYTES, v, 0);
        }
        return err("lc3 bytes: 20..400");
    }
    if (n == 3 && strcmp(tok[1], "rs") == 0) {
        if (strcmp(tok[2], "half") == 0) {
            return cmd(TXB_CMD_LC3_RS, TXB_RS_HALF, 0);
        }
        if (strcmp(tok[2], "asrc") == 0) {
            return cmd(TXB_CMD_LC3_RS, TXB_RS_ASRC, 0);
        }
        return err("lc3 rs half|asrc");
    }
    return err("lc3 <0-4> | lc3 rate 24|48 | lc3 rs half|asrc | lc3 bits 16|24|32 | lc3 bytes <20-400>");
}

static bool kbps(const char *s, int *v)
{
    return number(s, 64, 128, v) && (*v == 64 || *v == 128);
}

static tx_bench_cmd_t parse_opus(char tok[MAX_TOK][TOK_LEN], int n)
{
    int v;
    int k;
    if ((n == 2 || n == 3) && number(tok[1], 0, TXB_MAX_CH, &v)) {
        if (n == 2) {
            return cmd(TXB_CMD_OPUS, v, 0);
        }
        if (kbps(tok[2], &k)) {
            return cmd(TXB_CMD_OPUS, v, k);
        }
        return err("opus <0-4> [64|128]");
    }
    if (n == 3 && strcmp(tok[1], "kbps") == 0) {
        return kbps(tok[2], &v) ? cmd(TXB_CMD_OPUS_KBPS, v, 0) : err("opus kbps: 64 or 128");
    }
    if (n == 3 && strcmp(tok[1], "cx") == 0) {
        return number(tok[2], 0, 10, &v) ? cmd(TXB_CMD_OPUS_CX, v, 0) : err("opus cx: 0..10");
    }
    if (n == 3 && strcmp(tok[1], "core") == 0) {
        return number(tok[2], 0, 1, &v) ? cmd(TXB_CMD_OPUS_CORE, v, 0) : err("opus core: 0 or 1");
    }
    if (n == 3 && strcmp(tok[1], "dither") == 0) {
        if (strcmp(tok[2], "on") == 0) {
            return cmd(TXB_CMD_OPUS_DITHER, 1, 0);
        }
        if (strcmp(tok[2], "off") == 0) {
            return cmd(TXB_CMD_OPUS_DITHER, 0, 0);
        }
        return err("opus dither on|off");
    }
    if (n == 3 && strcmp(tok[1], "split") == 0) {
        return number(tok[2], 0, TXB_MAX_CH, &v) ? cmd(TXB_CMD_OPUS_SPLIT, v, 0) : err("opus split: 0..4 on core 1");
    }
    if (n == 3 && strcmp(tok[1], "slack") == 0) {
        return number(tok[2], 0, TXB_OPUS_SLACK_MAX, &v) ? cmd(TXB_CMD_OPUS_SLACK, v, 0) : err("opus slack: 0..2");
    }
    return err("opus <0-4> [64|128] | opus kbps 64|128 | opus cx <0-10> | opus core 0|1 | opus split <0-4> | "
               "opus slack <0-2> | opus dither on|off");
}

static tx_bench_cmd_t parse_tdm(char tok[MAX_TOK][TOK_LEN], int n)
{
    int v;
    if (n == 2 && number(tok[1], 24, 32, &v) && (v == 24 || v == 32)) {
        return cmd(TXB_CMD_TDM_BITS, v, 0);
    }
    if ((n == 3 || n == 4) && strcmp(tok[1], "r") == 0 && number(tok[2], 3, 8, &v)) {
        if (n == 3 || strcmp(tok[3], "apll") == 0) {
            return cmd(TXB_CMD_TDM_RATIO, v, 0);
        }
        if (strcmp(tok[3], "xtal") == 0) {
            return cmd(TXB_CMD_TDM_RATIO, v, 1);
        }
    }
    return err("tdm 32|24 | tdm r <3-8> [apll|xtal]");
}

tx_bench_cmd_t tx_bench_parse(const char *line)
{
    char tok[MAX_TOK][TOK_LEN];
    int n = tokenize(line ? line : "", tok);
    if (n < 0) {
        return err("too long");
    }
    if (n == 0) {
        return cmd(TXB_CMD_NONE, 0, 0);
    }
    /* "bench <cmd>" is accepted too, like the P4's "tdm t1". */
    if (strcmp(tok[0], "bench") == 0) {
        for (int i = 1; i < n; i++) {
            memcpy(tok[i - 1], tok[i], TOK_LEN);
        }
        if (--n == 0) {
            return cmd(TXB_CMD_HELP, 0, 0);
        }
    }
    int a;
    int b;
    if (n == 1 && (strcmp(tok[0], "help") == 0 || strcmp(tok[0], "?") == 0)) {
        return cmd(TXB_CMD_HELP, 0, 0);
    }
    if (n == 1 && strcmp(tok[0], "stats") == 0) {
        return cmd(TXB_CMD_STATS, 0, 0);
    }
    if (n == 1 && strcmp(tok[0], "reset") == 0) {
        return cmd(TXB_CMD_RESET, 0, 0);
    }
    if (strcmp(tok[0], "src") == 0) {
        if (n == 2 && strcmp(tok[1], "auto") == 0) {
            return cmd(TXB_CMD_SRC, TXB_SRC_AUTO, 0);
        }
        if (n == 2 && strcmp(tok[1], "synth") == 0) {
            return cmd(TXB_CMD_SRC, TXB_SRC_SYNTH, 0);
        }
        if (n == 2 && strcmp(tok[1], "tdm") == 0) {
            return cmd(TXB_CMD_SRC, TXB_SRC_TDM, 0);
        }
        if (n == 2 && strcmp(tok[1], "clip") == 0) {
            return cmd(TXB_CMD_SRC, TXB_SRC_CLIP, 0);
        }
        return err("src auto|synth|tdm|clip");
    }
    if (strcmp(tok[0], "step") == 0) {
        if (n == 3 && number(tok[1], 0, TXB_MAX_CH, &a) && number(tok[2], 0, TXB_MAX_CH, &b)) {
            return cmd(TXB_CMD_STEP, a, b);
        }
        return err("step <lc3 0-4> <opus 0-4>");
    }
    if (strcmp(tok[0], "lc3") == 0) {
        return parse_lc3(tok, n);
    }
    if (strcmp(tok[0], "opus") == 0) {
        return parse_opus(tok, n);
    }
    if (strcmp(tok[0], "tdm") == 0) {
        return parse_tdm(tok, n);
    }
    return err("unknown command (help)");
}

const char *tx_bench_src_name(txb_src_t s)
{
    switch (s) {
        case TXB_SRC_AUTO:
            return "auto";
        case TXB_SRC_SYNTH:
            return "synth";
        case TXB_SRC_TDM:
            return "tdm";
        case TXB_SRC_CLIP:
            return "clip";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Synthetic source                                                           */
/* ------------------------------------------------------------------------- */

#define SINE_BITS  10
#define SINE_LEN   (1u << SINE_BITS)
#define FULL_SCALE 8388607 /* 24-bit */
#define TWO_PI     6.283185307179586

static int32_t s_sine[SINE_LEN]; /* Q23 */
static bool s_sine_ready;

/* Tones per channel (Hz): a low "voice" tone and a higher "presence" tone, different on every channel. */
static const uint16_t k_tone_a[TXB_MAX_CH] = {196, 247, 311, 370};
static const uint16_t k_tone_b[TXB_MAX_CH] = {1250, 2150, 3300, 5100};
static const uint8_t k_mod_dhz[TXB_MAX_CH] = {31, 37, 43, 53}; /* modulation, tenths of Hz */

static uint32_t phase_inc(double hz, uint32_t rate)
{
    return (uint32_t)(hz / (double)rate * 4294967296.0 + 0.5);
}

void tx_synth_init(tx_synth_t *s, uint8_t nch, uint32_t rate_hz)
{
    if (!s_sine_ready) {
        for (uint32_t i = 0; i < SINE_LEN; i++) {
            s_sine[i] = (int32_t)lround(sin(TWO_PI * (double)i / SINE_LEN) * FULL_SCALE);
        }
        s_sine_ready = true;
    }
    memset(s, 0, sizeof *s);
    s->nch = nch > TXB_MAX_CH ? TXB_MAX_CH : nch;
    for (uint8_t k = 0; k < s->nch; k++) {
        tx_synth_ch_t *c = &s->ch[k];
        c->inc[0] = phase_inc(k_tone_a[k], rate_hz);
        c->inc[1] = phase_inc(k_tone_b[k], rate_hz);
        c->inc[2] = phase_inc(k_mod_dhz[k] / 10.0, rate_hz);
        c->phase[1] = 0x40000000u * k; /* not all channels in phase */
        c->rng = 0x9E3779B9u ^ (0x85EBCA6Bu * (k + 1u));
    }
}

static inline int32_t sine(uint32_t phase)
{
    return s_sine[phase >> (32 - SINE_BITS)];
}

void tx_synth_fill(tx_synth_t *s, int32_t *out, uint32_t frames)
{
    tx_synth_fill_ch(s, out, frames, s->nch);
}

void tx_synth_fill_ch(tx_synth_t *s, int32_t *out, uint32_t frames, uint8_t used)
{
    if (used > s->nch) {
        used = s->nch;
    }
    const uint8_t skip = (uint8_t)(s->nch - used);
    for (uint32_t f = 0; f < frames; f++, out += skip) {
        for (uint8_t k = 0; k < used; k++) {
            tx_synth_ch_t *c = &s->ch[k];
            /* Tones at -14 and -20 dBFS, modulated between 20 % and 100 %, plus white noise at -30 dBFS. */
            int64_t tone = (int64_t)sine(c->phase[0]) * 6554 + (int64_t)sine(c->phase[1]) * 3277; /* Q15 gains */
            int64_t mod = 19661 + (((int64_t)sine(c->phase[2]) * 13107) >> 23);                  /* Q15 0.2..1 */
            int64_t v = ((tone >> 15) * mod) >> 15;
            c->rng ^= c->rng << 13;
            c->rng ^= c->rng >> 17;
            c->rng ^= c->rng << 5;
            v += ((int32_t)c->rng >> 8) / 32; /* +-2^23 / 32 = -30 dBFS */
            if (v > FULL_SCALE) {
                v = FULL_SCALE;
            } else if (v < -FULL_SCALE) {
                v = -FULL_SCALE;
            }
            *out++ = (int32_t)((uint32_t)(int32_t)v << 8);
            for (int i = 0; i < 3; i++) {
                c->phase[i] += c->inc[i];
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 48 -> 24 kHz without the ASRC                                              */
/* ------------------------------------------------------------------------- */

size_t tx_decim_channel(dsp_hb_decim_t *d, const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n_in,
                        float *work, int32_t *out)
{
    float *x = work;
    float *y = work + n_in;
    const int32_t *p = in + ch;
    for (uint32_t i = 0; i < n_in; i++, p += stride) {
        x[i] = (float)(*p >> 8) * (1.0f / 8388608.0f); /* 24 bits: exact in a float */
    }
    const size_t n_out = dsp_hb_decim_process_f32(d, x, n_in, 1, y);
    int32_t *o = out + ch;
    for (size_t i = 0; i < n_out; i++, o += stride) {
        const float v = y[i] * 8388608.0f;
        int32_t q;
        if (v >= 8388607.0f) {
            q = 8388607;
        } else if (v <= -8388608.0f) {
            q = -8388608;
        } else {
            q = (int32_t)lrintf(v);
        }
        *o = (int32_t)((uint32_t)q << 8);
    }
    return n_out;
}

/* ------------------------------------------------------------------------- */
/* Opus streams on the two cores                                              */
/* ------------------------------------------------------------------------- */

uint8_t tx_opus_core1_mask(uint8_t m, uint8_t on_core1, bool core1_only)
{
    if (m > TXB_MAX_CH) {
        m = TXB_MAX_CH;
    }
    const uint8_t n1 = core1_only || on_core1 > m ? m : on_core1;
    return (uint8_t)((1u << n1) - 1u);
}

/* ------------------------------------------------------------------------- */
/* Sample formats                                                             */
/* ------------------------------------------------------------------------- */

txb_pcm_t tx_pcm_format(int bits, int bytes_per_sample)
{
    if (bits == 16 && bytes_per_sample == 2) {
        return TXB_PCM_S16;
    }
    if (bits == 24 && bytes_per_sample == 3) {
        return TXB_PCM_S24_3LE;
    }
    if (bits == 24 && bytes_per_sample == 4) {
        return TXB_PCM_S24_IN32;
    }
    if (bits == 32 && bytes_per_sample == 4) {
        return TXB_PCM_S32;
    }
    return TXB_PCM_INVALID;
}

int tx_pcm_bytes(txb_pcm_t f)
{
    switch (f) {
        case TXB_PCM_S16:
            return 2;
        case TXB_PCM_S24_3LE:
            return 3;
        case TXB_PCM_S24_IN32:
        case TXB_PCM_S32:
            return 4;
        case TXB_PCM_INVALID:
            break;
    }
    return 0;
}

size_t tx_pcm_pick(const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n, txb_pcm_t f, void *out)
{
    const int32_t *p = in + ch;
    switch (f) {
        case TXB_PCM_S16: {
            int16_t *o = out;
            for (uint32_t i = 0; i < n; i++, p += stride) {
                o[i] = (int16_t)(*p >> 16);
            }
            return (size_t)n * 2;
        }
        case TXB_PCM_S24_3LE: {
            uint8_t *o = out;
            for (uint32_t i = 0; i < n; i++, p += stride) {
                const uint32_t v = (uint32_t)*p >> 8;
                *o++ = (uint8_t)v;
                *o++ = (uint8_t)(v >> 8);
                *o++ = (uint8_t)(v >> 16);
            }
            return (size_t)n * 3;
        }
        case TXB_PCM_S24_IN32: {
            int32_t *o = out;
            for (uint32_t i = 0; i < n; i++, p += stride) {
                o[i] = *p >> 8;
            }
            return (size_t)n * 4;
        }
        case TXB_PCM_S32: {
            int32_t *o = out;
            for (uint32_t i = 0; i < n; i++, p += stride) {
                o[i] = *p;
            }
            return (size_t)n * 4;
        }
        case TXB_PCM_INVALID:
            break;
    }
    return 0;
}

void tx_pcm_to_s16(const int32_t *in, uint8_t stride, uint8_t ch, uint32_t n, bool dither, uint32_t *rng,
                   int16_t *out)
{
    const int32_t *p = in + ch;
    if (!dither) {
        for (uint32_t i = 0; i < n; i++, p += stride) {
            out[i] = (int16_t)(*p >> 16);
        }
        return;
    }
    uint32_t r = *rng ? *rng : 1u;
    for (uint32_t i = 0; i < n; i++, p += stride) {
        r ^= r << 13;
        r ^= r >> 17;
        r ^= r << 5;
        /* Two 8-bit uniform values (in 24-bit LSBs: one 16-bit LSB = 256) summed: triangular, -255..+255. */
        const int32_t d = (int32_t)(r & 0xFFu) + (int32_t)((r >> 8) & 0xFFu) - 255;
        int32_t v = (*p >> 8) + d; /* 24-bit value + dither */
        v >>= 8;
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    *rng = r;
}
