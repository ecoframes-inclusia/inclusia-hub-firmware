/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * clock_check - the arithmetic of audio_hub's audio clock self-check (pure C, host-tested in test/).
 *
 * audio_hub counts audio frames against esp_timer, which runs from the 40 MHz crystal (bench L1: it
 * agrees with a PC's clock to 25 ppm): at boot for each I2S clock candidate (the boot probe, which
 * picks the clock) and then once a minute while running. Bench L1 (2026-09-28) found the APLL-clocked
 * buses at about 47.1 kHz instead of 48 kHz on an ESP32-P4 v1.3; docs/runbooks/p4-audio-clock.md.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLK_CHECK_NOMINAL_HZ    48000u
#define CLK_CHECK_WARN_PPM      100u    /* running check: a warning beyond this */
#define CLK_CHECK_PROBE_OK_PPM  500u    /* boot probe: a candidate this close to 48 kHz is usable */
#define CLK_CHECK_PPM_LIMIT     1000000000 /* ppm results are clamped to +-this */

typedef struct {
    uint32_t millihz;   /* measured frame rate in mHz (48000000 = 48 kHz); 0 = not measured */
    int32_t ppm;        /* deviation from CLK_CHECK_NOMINAL_HZ, rounded; 0 when not measured */
    bool warn;          /* measured and |ppm| > the limit given to clk_check_rate() */
} clk_check_rate_t;

/** Frames counted over span_us of esp_timer time, as a rate in mHz (rounded; 0 if span_us <= 0). */
uint32_t clk_check_millihz(uint64_t frames, int64_t span_us);

/** Deviation of that rate from nominal_hz in ppm (rounded, clamped to +-CLK_CHECK_PPM_LIMIT; 0 if
 *  span_us <= 0 or nominal_hz == 0). */
int32_t clk_check_ppm(uint64_t frames, int64_t span_us, uint32_t nominal_hz);

/** True when |ppm| <= limit_ppm. */
bool clk_check_within(int32_t ppm, uint32_t limit_ppm);

/** Rate, ppm against 48 kHz and the warning flag in one; all zero/false when span_us <= 0. */
clk_check_rate_t clk_check_rate(uint64_t frames, int64_t span_us, uint32_t warn_ppm);

/** The worse of two measurements (larger |ppm|); a measurement with millihz == 0 is ignored. */
clk_check_rate_t clk_check_worse(clk_check_rate_t a, clk_check_rate_t b);

/**
 * The boot probe's choice among n candidates in preference order: the first measured one within
 * ok_ppm; otherwise the measured one closest to 48 kHz (the caller reports that none was good);
 * -1 when none was measured (millihz == 0 everywhere).
 */
int clk_check_pick(const clk_check_rate_t *probe, int n, uint32_t ok_ppm);

/*
 * Confirming a running check (bench L1b 2026-09-29): check 34 of 39 read the wire at +10416 ppm while
 * the DMA count, the checks before and after it and the multicast rate were exact; that was a counting
 * glitch (a PCNT accumulation step, see clk_check_step_offset), not the clock. A clock fault moves both
 * measures, and it lasts. So one window beyond the limit in one measure only is a SUSPECT; a WARN
 * needs both measures beyond the limit in the same window, or one measure beyond it in two windows in
 * a row (with a single measure, a fault is warned one window later).
 */
typedef enum {
    CLK_CHECK_OK = 0,
    CLK_CHECK_SUSPECT,  /* one measure beyond the limit, not confirmed: logged, no warning */
    CLK_CHECK_WARN,     /* confirmed */
} clk_check_verdict_t;

typedef struct {
    bool dma;   /* the previous window was beyond the limit in this measure */
    bool wire;
} clk_check_confirm_t;

/**
 * Verdict of this window (dma, wire as from clk_check_rate() with the warning limit; millihz 0 = not
 * measured); remembers this window in *prev for the next call. Start with *prev zeroed. wire_steps:
 * clk_check_step_offset() of this window's wire count; when it is not 0 and the DMA count is within the
 * limit, the wire reading is a counting glitch: SUSPECT at most, and it never confirms the next window.
 */
clk_check_verdict_t clk_check_confirm(clk_check_confirm_t *prev, clk_check_rate_t dma, clk_check_rate_t wire,
                                      int32_t wire_steps);

/**
 * The wire count against what the DMA rate predicts over the same span: k when the edges are off by
 * k whole PCNT accumulation steps (k * step, within tol_edges; k != 0), else 0. A clock fault does not
 * come in exact steps of the counter's limit; a lost or doubled accumulation does.
 */
int32_t clk_check_step_offset(uint64_t edges, int64_t span_us, uint32_t ref_millihz, uint32_t step,
                              uint32_t tol_edges);

/** Edges between two readings of a free-running count (the PCNT driver's int), modulo 2^32: right
 *  across the wrap of the int, which comes after 2^31 edges (12.4 h at 48 kHz). */
uint32_t clk_check_count_delta(int32_t now, int32_t before);

#ifdef __cplusplus
}
#endif
