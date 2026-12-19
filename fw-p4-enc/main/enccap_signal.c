/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* enccap_signal: see enccap_signal.h. */
#include "enccap_signal.h"

#include <math.h>
#include <stdbool.h>

#define TWO_PI   6.28318531f
#define SYL_HZ   4.3f  /* syllables per second */
#define N_HARM   14    /* harmonics of the voice */
#define N_PAD    4     /* notes of a chord */
#define CHORD_S  2.5f  /* seconds per chord */
#define CTRL     240   /* samples per control step (5 ms at 48 kHz) */
#define PEAK     23000 /* about -3 dBFS */

/* Four chords (A minor, F, C, G), Hz. */
static const float CHORD[4][N_PAD] = {
    {110.00f, 220.00f, 261.63f, 329.63f},
    {87.31f, 220.00f, 261.63f, 349.23f},
    {130.81f, 196.00f, 261.63f, 329.63f},
    {98.00f, 196.00f, 246.94f, 293.66f},
};

/* Three resonances (Hz) of five vowels. */
static const float VOWEL[5][3] = {
    {730.0f, 1090.0f, 2440.0f}, {530.0f, 1840.0f, 2480.0f}, {270.0f, 2290.0f, 3010.0f},
    {570.0f, 840.0f, 2410.0f},  {300.0f, 870.0f, 2240.0f},
};

static uint32_t lcg(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s;
}

/* White noise, -1..1. */
static float noise(uint32_t *s)
{
    return (float)(int32_t)lcg(s) * (1.0f / 2147483648.0f);
}

static float resonance(float hz, const float f[3])
{
    static const float gain[3] = {1.0f, 0.55f, 0.28f};
    float a = 0.02f;
    for (int i = 0; i < 3; i++) {
        const float d = (hz - f[i]) / (70.0f + 0.06f * f[i]);
        a += gain[i] / (1.0f + d * d);
    }
    return a;
}

static float wrap(float phase)
{
    return phase >= 1.0f ? phase - 1.0f : phase;
}

void enccap_signal_fill(int16_t *pcm, size_t n, uint32_t rate)
{
    const float dt = 1.0f / (float)rate;
    uint32_t seed_noise = 0x1234567u, seed_syl = 0x89ABCDEu;
    float voice_ph = 0.0f, pad_ph[N_PAD] = {0}, trem_ph = 0.0f;
    float amp[N_HARM] = {0}, f0 = 120.0f, syl_ph = 1.0f, level = 0.0f, fric = 0.0f;
    float base = 120.0f, hp = 0.0f, floor_lp = 0.0f;
    const float *from = VOWEL[0], *to = VOWEL[1];
    bool voiced = true, paused = false;

    for (size_t i = 0; i < n; i++) {
        if (i % CTRL == 0) {
            syl_ph += SYL_HZ * CTRL * dt;
            if (syl_ph >= 1.0f) { /* the next syllable */
                syl_ph -= 1.0f;
                const uint32_t r = lcg(&seed_syl) >> 8;
                from = to;
                to = VOWEL[r % 5u];
                paused = (r >> 4) % 7u == 0;
                voiced = (r >> 7) % 4u != 0;
                base = 105.0f + (float)((r >> 10) % 60u);
            }
            f0 = base * (1.12f - 0.22f * syl_ph);
            level = paused ? 0.0f : sinf(0.5f * TWO_PI * syl_ph);
            fric = paused ? 0.0f : (voiced ? (syl_ph < 0.18f ? 0.35f : 0.03f) : 0.5f * level);
            float f[3];
            for (int k = 0; k < 3; k++) {
                f[k] = from[k] + (to[k] - from[k]) * syl_ph;
            }
            for (int h = 0; h < N_HARM; h++) {
                amp[h] = voiced ? level * resonance(f0 * (float)(h + 1), f) : 0.0f;
            }
        }

        float v = 0.0f;
        for (int h = 0; h < N_HARM; h++) {
            if (amp[h] > 0.0f) {
                v += amp[h] * sinf(TWO_PI * voice_ph * (float)(h + 1));
            }
        }
        voice_ph = wrap(voice_ph + f0 * dt);

        /* Fricatives: white noise without its low end. */
        const float w = noise(&seed_noise);
        hp += 0.35f * (w - hp);
        v += fric * (w - hp);

        /* The pad: each note with its second harmonic, a slow tremolo, a fade at each chord change. */
        const float t = (float)i * dt;
        const unsigned chord = (unsigned)(t / CHORD_S);
        const float in_chord = t - (float)chord * CHORD_S;
        const float edge = fminf(in_chord, CHORD_S - in_chord);
        const float fade = edge < 0.08f ? edge / 0.08f : 1.0f;
        float p = 0.0f;
        for (int k = 0; k < N_PAD; k++) {
            const float a = TWO_PI * pad_ph[k];
            p += sinf(a) + 0.4f * sinf(2.0f * a);
            pad_ph[k] = wrap(pad_ph[k] + CHORD[chord % 4u][k] * dt);
        }
        p *= fade * (0.85f + 0.15f * sinf(TWO_PI * trem_ph));
        trem_ph = wrap(trem_ph + 5.1f * dt);

        floor_lp += 0.08f * (w - floor_lp);
        float s = 0.30f * v + 0.055f * p + 0.02f * floor_lp;
        s = s / (1.0f + fabsf(s)); /* a soft limit, then the hard one at PEAK */
        const float y = 1.35f * (float)PEAK * s;
        pcm[i] = (int16_t)lrintf(fmaxf(-(float)PEAK, fminf((float)PEAK, y)));
    }
}
