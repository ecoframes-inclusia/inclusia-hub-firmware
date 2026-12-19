/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_line: the PCM5122 line out (variant dac5122, 2026-10-31; docs/runbooks/p4-audio-dac5122.md), pure C for the host
 * tests (test/test_hub_line.c). audio_hub.h has the contract (audio_hub_get_line_out()).
 *
 * The DAC hangs on bus A's clocks: its BCK is a copy of bus A's BCLK, its LRCK bus A's WS, its DIN bus B (I2S1), a TDM
 * slave of those clocks. Bus B's slots 2 and 3 carry the line out's left and right; the PCM5122 reads them in TDM/DSP
 * mode, 32-bit words, offset 1 BCK after LRCK's rising edge (bus A's WS rises at the frame's half, slot 2's MSB follows
 * one BCK later: Philips TDM). Bus B's slots 0 and 1 and every slot of bus A are never written here.
 *
 *   router ─► bus B slots 2/3 = the stream's channel (or its pair) ─► [T on: 24-bit line, read at T - L_line]
 *          ─► hub_tdm_pack (24-bit words, tags) ─► I2S1 slave ─► GPIO26 ─► PCM5122 DIN
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_tdm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_LINE_BUS     1 /* bus B (I2S1) */
#define HUB_LINE_SLOT_L  2
#define HUB_LINE_SLOT_R  3
/* the two channels in the 24-bit delay line's frame (hub_tdm_join(): bus 0 slots 0..3, then bus 1 slots 0..3) */
#define HUB_LINE_LINE_CH_L (HUB_LINE_BUS * HUB_TDM_SLOTS + HUB_LINE_SLOT_L)
#define HUB_LINE_LINE_CH_R (HUB_LINE_BUS * HUB_TDM_SLOTS + HUB_LINE_SLOT_R)
#define HUB_LINE_STREAMS 16 /* hub streams 1..16 = the wide stream tap's channels 0..15 */
#define HUB_LINE_FEED_CH 4  /* channels 0..3: the broadcast feed (two stereo buses); 4..15: the phone feeds */

/*
 * The line out's path latency estimate (us), written for the USB input part HUB_DELAY_INPUT_EST_US and 3 DMA blocks
 * (as AUDIO_HUB_*_LATENCY_US_EST): USB FIFO 13 + bus B's DMA 15 + the PCM5122's interpolation filter 0.5 (group delay
 * 20 / fS, SLAS763C). audio_hub adds a deeper USB target and DMA cushion as for the Auracast path.
 */
#define HUB_LINE_LATENCY_US_EST 28500u

/* What the line out plays this block: the router's blocks in the wide stream tap's layout (audio_hub.h). */
typedef struct {
    const int32_t *bus0;   /* the broadcast feed's channels 0, 1 (stereo, interleaved; hub_tdm_feed()) */
    const int32_t *bus1;   /* channels 2, 3 */
    const int32_t *phone;  /* the phone feeds, phone_feeds a frame: channel 4 + k = phone feed k */
    uint32_t phone_feeds;
    const int32_t *stereo; /* the stereo stream tap's block (NULL = none this block) */
    uint32_t stereo_ch;    /* its channels a frame */
    int stereo_left;       /* the stream's left channel in it (audio_hub_stereo_left()), -1 = a mono stream */
} hub_line_src_t;

/**
 * Bus B's slots 2 and 3 (bus1: n frames of HUB_TDM_SLOTS words, the router's TDM block) = hub stream `stream`
 * (1..HUB_LINE_STREAMS; anything else = off: zeros): left = right = its channel (stream - 1), or, with a stereo block and
 * a left channel in it, that pair. Slots 0 and 1 are not touched. Returns true when it wrote a pair (stereo).
 */
bool hub_line_fill(const hub_line_src_t *src, unsigned stream, int32_t *bus1, uint32_t n);

/** The line reader's delay for T (ms; 0 = off -> 0) and the line's latency (us): T - latency rounded to the nearest
 *  frame, 0 when the latency is longer than T (as hub_delay_plan()). */
uint32_t hub_line_delay_frames(uint32_t t_ms, uint32_t latency_us, uint32_t rate_hz);

/*
 * lock-dac (2026-11-03; bench 11-02 S+D: DELAY still +108 us with the pair delayed the rest of the way after the Auracast
 * read, its 8 slots read and written as before): while T is on the 24-bit line carries 6 slots, and the pair goes through
 * a 2-channel line of its own at the line out's whole delay (audio_hub.c line_delay_block()). The same PSRAM and the same
 * bytes a block as the 8-slot line without a line out.
 */

/** Words o0 and o1 of n frames of stride words (bus B's TDM block) into dst as n 2-channel frames. */
void hub_line_take_pair(const int32_t *tdm, uint32_t stride, uint32_t o0, uint32_t o1, int32_t *dst, uint32_t n);

/*
 * hall-pair (2026-11-04, our layout: the hall plays its own pair, e.g. USB 1+2, while Auracast and the phones
 * carry USB 3..6): the line out's source, chosen at run time (audio_hub_set_line_out(), the profile's [line_out]).
 * HUB_LINE_SRC_USB reads the USB input block as the router reads it (before any route, gain or mix), so the line out
 * needs no broadcast or phone stream of its own and the hub encodes and sends nothing more for it. Every source goes
 * the same way afterwards: bus B's slots 2-3, the pair's own line at the line out's delay (line_delay_block()).
 */
enum {
    HUB_LINE_SRC_STREAM = 0, /* a hub stream 1..16 as its route and mix make it (hub_line_fill(); before 2026-11-04 the only one) */
    HUB_LINE_SRC_USB = 1,    /* USB channels as they come: a pair, one channel on both sides, or a pair's mono mix */
    HUB_LINE_SRC_OFF = 2,    /* silence */
};

typedef struct {
    uint8_t source; /* HUB_LINE_SRC_* */
    uint8_t stream; /* SRC_STREAM: 1..HUB_LINE_STREAMS (0 = silence, as off) */
    int8_t usb_l;   /* SRC_USB: the left USB channel, 0-based (the profile's usb_channel) */
    int8_t usb_r;   /* SRC_USB: the right one, 0-based; -1 = usb_l on both sides */
    bool mono;      /* SRC_USB with usb_r: both sides the pair's mix (L + R) / 2 (ADR-0036 rule 3, router_mono_s32()) */
} hub_line_pick_t;

#define HUB_LINE_USB_MAX 16 /* USB channels 0..15 (the 16-channel card; a smaller card's missing ones play silence) */

bool hub_line_pick_equal(const hub_line_pick_t *a, const hub_line_pick_t *b);

/** In range: STREAM with stream 0..HUB_LINE_STREAMS; USB with usb_l 0..15 and usb_r -1..15; OFF. */
bool hub_line_pick_valid(const hub_line_pick_t *p);

/** Plain words, USB channels 1-based as the operator counts them: "stream 3", "USB 1+2", "USB 1+2 as mono", "USB 5 on
 *  both sides", "nothing (off)". */
size_t hub_line_pick_text(const hub_line_pick_t *p, char *buf, size_t len);

/** One 32-bit word for a pick (an atomic between the setter and the audio task) and back. */
uint32_t hub_line_pick_pack(const hub_line_pick_t *p);
hub_line_pick_t hub_line_pick_unpack(uint32_t w);

/**
 * Bus B's slots 2 and 3 (bus1: n frames of HUB_TDM_SLOTS words) from the USB input block (in: n frames of in_ch 32-bit
 * words, s_w.in): left = channel l, right = channel r; r < 0: channel l on both sides; mono (with r >= 0): both sides
 * router_mono_s32(l, r). A channel the input does not have (l < 0 or >= in_ch, or r >= in_ch) = silence on both sides.
 * Slots 0 and 1 are not touched. Returns true when it wrote two different channels (a stereo pair).
 */
bool hub_line_fill_usb(const int32_t *in, uint32_t in_ch, int l, int r, bool mono, int32_t *bus1, uint32_t n);

/*
 * A change of source never clicks: the line out dips (HUB_LINE_DIP_FRAMES down on the old source, then as many up on the
 * new one, linear gains in Q15 on slots 2-3), so no second source is read and nothing costs more while it runs. A
 * change back during the dip turns it round where it is. Audio task only.
 */
#define HUB_LINE_DIP_FRAMES 480u /* 10 ms each way */

typedef struct {
    hub_line_pick_t cur; /* what the fill plays this block */
    uint8_t phase;       /* 0 steady, 1 down (on cur, the old one), 2 up (on cur, the new one) */
    uint32_t pos;        /* frames into the phase, 0..HUB_LINE_DIP_FRAMES */
    uint32_t word;       /* line-cost: hub_line_pick_pack(&cur), for hub_line_sel_steady() */
} hub_line_sel_t;

/** Start: steady on *first (no dip). */
void hub_line_sel_init(hub_line_sel_t *s, const hub_line_pick_t *first);
/** Before a block's fill: follow want (start a dip, take the new source at the bottom, or turn round). The fill then
 *  plays s->cur. */
void hub_line_sel_begin(hub_line_sel_t *s, const hub_line_pick_t *want);
/** After the fill: the dip's gains on slots 2-3 of n frames (nothing while steady); the dip moves on by n. */
void hub_line_sel_end(hub_line_sel_t *s, int32_t *bus1, uint32_t n);

/** line-cost (2026-11-05, bench: +35 us a block from hub_line_sel_* and hub_line_pick_unpack in flash): true when want
 *  (the packed pick, as the setter stores it) is what plays and no dip runs. Then hub_line_sel_begin() would change
 *  nothing and hub_line_sel_end() write nothing: the block skips both (and the unpack), one compare instead. */
static inline bool hub_line_sel_steady(const hub_line_sel_t *s, uint32_t want)
{
    return s->phase == 0 && want == s->word;
}

/* ------------------------------------------------------------------------- */
/* The PCM5122 (TI SLAS763C), I2C, software control, clock slave, PLL from BCK */
/* ------------------------------------------------------------------------- */

#define PCM5122_I2C_ADDR 0x4C /* the HAT's ADR1/ADR2 low (Waveshare: "I2C1 0x4C") */

/* Page 0 registers (SLAS763C Table 53) */
#define PCM5122_REG_PAGE     0x00
#define PCM5122_REG_RESET    0x01 /* RSTM b4, RSTR b0 */
#define PCM5122_REG_POWER    0x02 /* RQST b4 (standby), RQPD b0 */
#define PCM5122_REG_MUTE     0x03 /* RQML b4, RQMR b0 */
#define PCM5122_REG_PLL      0x04 /* PLCK b4 (1 = not locked, read only), PLLE b0 */
#define PCM5122_REG_BCK_LRCK 0x09 /* BCKP b5, BCKO b4, LRKO b0 */
#define PCM5122_REG_PLL_REF  0x0D /* SREF b6..4: 001 = BCK */
#define PCM5122_REG_PLL_P    0x14
#define PCM5122_REG_PLL_J    0x15
#define PCM5122_REG_PLL_D_HI 0x16
#define PCM5122_REG_PLL_D_LO 0x17
#define PCM5122_REG_PLL_R    0x18
#define PCM5122_REG_DDSP     0x1B
#define PCM5122_REG_DDAC     0x1C
#define PCM5122_REG_DNCP     0x1D
#define PCM5122_REG_DOSR     0x1E
#define PCM5122_REG_FS_SPEED 0x22
#define PCM5122_REG_IDAC_HI  0x23
#define PCM5122_REG_IDAC_LO  0x24
#define PCM5122_REG_ERRDET   0x25 /* IDFS b6, IDBK b5, IDSK b4, IDCH b3, IDCM b2, DCAS b1, IPLK b0 */
#define PCM5122_REG_FORMAT   0x28 /* AFMT b5..4 (01 TDM/DSP), ALEN b1..0 (11 32 bit) */
#define PCM5122_REG_AOFS     0x29
#define PCM5122_REG_DATAPATH 0x2A
#define PCM5122_REG_VOL_CTL  0x3C /* PCTL b1..0: 01 = right follows left */
#define PCM5122_REG_VOL_L    0x3D
#define PCM5122_REG_VOL_R    0x3E
#define PCM5122_REG_AUTOMUTE 0x41
#define PCM5122_REG_CLKDET   0x5E /* CDST b6, PLL-L b5, LrckBck b4, fS-SCKr b3, SCKval b2, BCKval b1, fSval b0 */
#define PCM5122_REG_CLKERR   0x5F /* LTSH b4, CKMF b2, CSRF b1, CERF b0 */
#define PCM5122_REG_AMUTE    0x6C /* AMLM b1, AMRM b0: 1 = unmuted */
#define PCM5122_REG_STATE    0x76 /* BOTM b7, PSTM b3..0 */

#define PCM5122_FORMAT_TDM32  0x13 /* TDM/DSP, 32-bit words */
#define PCM5122_FORMAT_RESET  0x02 /* the reset value: I2S, 24 bit (a board that lost power and came back) */
#define PCM5122_ERRDET_BCKPLL 0x7A /* ignore FS, BCK, SCK, SCK halt; keep LRCK/BCK missing and PLL lock; no autoset */
#define PCM5122_AOFS_LINE     1    /* slot 2's MSB, one BCK after bus A's WS rises (Philips TDM) */
#define PCM5122_STATE_RUN     5    /* PSTM: "Run (Playing)" */

#define HUB_LINE_LEVEL_MIN_DB (-60) /* = HUB_API_LINE_LEVEL_MIN_DB (control-api.md: -60..0) */

typedef struct {
    int level_db;  /* HUB_LINE_LEVEL_MIN_DB..0 (clamped), whole dB */
    bool muted;    /* soft mute (Register 3) */
    uint8_t aofs;  /* PCM5122_AOFS_LINE; the console may move it (bench) */
    bool bckp;     /* inverted BCK (Register 9 BCKP): the bench's fallback for a marginal data edge */
} pcm5122_cfg_t;

typedef struct {
    uint8_t reg;
    uint8_t val;
    uint8_t delay_ms; /* wait this long after the write */
} pcm5122_wr_t;

#define PCM5122_SEQ_MAX 40

/** The digital volume register for level_db (clamped to HUB_LINE_LEVEL_MIN_DB..0): 0x30 = 0 dB, +1 a -0.5 dB step. */
uint8_t pcm5122_volume_reg(int level_db);

/**
 * The whole set-up, in order (at most max writes; returns how many, 0 if max is too small): page 0; standby; reset
 * registers and modules (in standby, SLAS763C Register 1); standby again; clock-error handling (PCM5122_ERRDET_BCKPLL);
 * slave with cfg->bckp; PLL reference BCK, PLL on, P 1, J 16, D 0, R 1 (Table 131: fS 48 kHz, 128 fS reference,
 * 98.304 MHz); dividers DSP 2, DAC 16, NCP 4, OSR 8; single speed; IDAC 1024; TDM/DSP 32-bit, cfg->aofs; data path
 * left/right; auto mute off; right volume follows left, cfg's level on both; cfg's mute; wake (Register 2 = 0, last).
 */
size_t pcm5122_init_seq(const pcm5122_cfg_t *cfg, pcm5122_wr_t *out, size_t max);

/* What the 10 s check and the boot line read (the raw registers) and make of them. */
typedef struct {
    uint8_t pll;    /* Register 4 */
    uint8_t clkdet; /* Register 94 */
    uint8_t clkerr; /* Register 95 */
    uint8_t amute;  /* Register 108 */
    uint8_t state;  /* Register 118 */
    uint8_t format; /* Register 40 (the set-up still there?) */
} pcm5122_regs_t;

/** Register 118's power state name: "powerdown", "charge pump", "calibration", "ramp up", "run", "short",
 *  "ramp down", "standby", "?". */
const char *pcm5122_power_name(uint8_t state);
static inline bool pcm5122_running(const pcm5122_regs_t *r)
{
    return (r->state & 0x0F) == PCM5122_STATE_RUN;
}
static inline bool pcm5122_pll_locked(const pcm5122_regs_t *r)
{
    return (r->pll & 0x10) == 0;
}
/** True when the registers no longer hold our set-up (the board lost power and came back at its reset values). */
static inline bool pcm5122_lost_setup(const pcm5122_regs_t *r)
{
    return r->format != PCM5122_FORMAT_TDM32;
}
/** The registers as one log line's part: "run, PLL locked, clock flags 0x00/0x00, unmuted" (with the raw values a
 *  wiring mistake shows: "standby, PLL NOT locked, clock flags 0x31/0x05 (no BCK/LRCK, clock error), muted"). */
size_t pcm5122_status_text(const pcm5122_regs_t *r, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
