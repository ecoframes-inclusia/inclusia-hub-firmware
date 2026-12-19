/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_tdmin_util - the pure parts of the TDM show input (CONFIG_AURACAST_TX_TDM_IN, tx_tdmin.c; tx_audio.h, the
 * additions of 2026-10-24): the encoder plan from the slot map, the ADR-0004 stretcher for the 4 TDM slots
 * (24 bits left-aligned in 32) and the per-slot input meters. Host-tested in test/test_tx_tdmin.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_ring.h"
#include "drift.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TXT_TDM_SLOTS 4    /* = TX_AUDIO_TDM_SLOTS (tx_tdmin.c asserts it) */
#define TXT_MAX_OUT   6    /* on-air slots = TX_AUDIO_MAX_ENCODERS */
#define TXT_NONE      0xFF /* = TX_AUDIO_SLOT_NOT_FED */

/* ------------------------------------------------------------------------- */
/* Encoder plan                                                               */
/* ------------------------------------------------------------------------- */

/* Which encoder feeds which on-air slot. On-air slots that take the same TDM slot share one encoder (LC3 is
 * deterministic: the same input gives the same frames), so the encoders are the distinct TDM slots in use,
 * in the order of their first on-air slot. */
typedef struct {
    uint8_t n_out;                 /* on-air slots */
    uint8_t n_enc;                 /* encoders used */
    uint8_t n_fed;                 /* on-air slots with an encoder */
    uint8_t enc_src[TXT_MAX_OUT];  /* TDM slot of encoder e */
    uint8_t out_enc[TXT_MAX_OUT];  /* encoder of on-air slot k, TXT_NONE: the silence frame */
    uint8_t out_src[TXT_MAX_OUT];  /* TDM slot of on-air slot k as asked (TXT_NONE: none) */
} txt_plan_t;

/** The plan for `n_out` on-air slots (0..TXT_MAX_OUT) with at most `max_enc` encoders. src[k] is the TDM
 *  slot of on-air slot k (0..3, TXT_NONE for none; a value above 3 counts as none); src NULL: slot k takes
 *  TDM slot k, slots 4-5 none. A slot whose TDM slot would need an encoder beyond max_enc is not fed. */
void txt_plan_make(txt_plan_t *p, uint8_t n_out, uint8_t max_enc, const uint8_t *src);

/* ------------------------------------------------------------------------- */
/* Drift stretcher for the TDM ring (ADR-0004)                                */
/* ------------------------------------------------------------------------- */

/* drift_stretch_f32 (common/components/drift) for up to 4 channels of 24 bits left-aligned in 32 (the TDM
 * ring's layout): the same output positions (output j at X = 1 + j * in / out over [3 history frames, the
 * input]), the same Catmull-Rom interpolation on the 24-bit values, the same 2-frame delay, rounded and
 * clipped to 24 bits. A tick without a correction (in == out) is a bit-exact delayed copy and costs no
 * arithmetic, which matters on core 1: drift.c's version divides 64-bit numbers for every output frame. */
typedef struct {
    uint8_t ch;
    int32_t hist[3 * TXT_TDM_SLOTS]; /* the last 3 input frames, oldest first (left-aligned) */
} txt_stretch_t;

void txt_stretch_init(txt_stretch_t *s, uint8_t ch);

/** in_frames interleaved frames (ch channels) to exactly out_frames (1 <= in_frames <= 2 * out_frames). */
void txt_stretch_s32(txt_stretch_t *s, const int32_t *in, size_t in_frames, int32_t *out, size_t out_frames);

/** A silent tick: the history fades out (its last 2 frames, then zeros), as drift_stretch_silence_s16. */
void txt_stretch_silence_s32(txt_stretch_t *s, int32_t *out, size_t out_frames);

/* ------------------------------------------------------------------------- */
/* The live input step: drift controller, stretch and concealment             */
/* ------------------------------------------------------------------------- */

/* One block per consumer tick from the TDM ring (frames of `ch` left-aligned words), held at the controller's
 * level by drift.c (ADR-0004) and stretched by txt_stretch_s32. When the ring cannot give a whole block while the
 * controller runs (an input chunk very late, a catch-up tick, the P4's clock stopping), drift.c would go silent and
 * refill to its target; instead:
 *  1. that block is what the ring has, stretched to a whole block (at least half a block, else a fade to silence);
 *  2. then the ring refills slowly: TXT_SLOW_TAKE(tick) frames a block (1 % less) stretched to a whole one, until
 *     the ring is back near the target; the controller, still running with its state, then takes over again.
 *     While the ring has not even that much (the clock stopped), the blocks fade to silence.
 * txt_feed_restart() (off air, another input) starts the controller afresh (prefill: silence up to the target);
 * the counters keep counting. */

#define TXT_SLOW_TAKE(tick) ((tick) - (tick) / 96) /* 475 of 480: about 1 % slower, 0.17 semitone */

typedef struct {
    uint32_t slips, inserts, underflows, overflows; /* the controller's, earlier runs included */
    uint32_t shorts; /* blocks the ring could not give (drift underflows + concealed starts) */
    uint32_t part;   /* short blocks played from what the ring had */
    uint32_t silent; /* blocks faded to silence while the ring was empty */
    uint32_t slow;   /* blocks of the 1 % slow refill */
} txt_feed_totals_t;

typedef struct {
    drift_cfg_t cfg;
    drift_ctrl_t drift;
    txt_stretch_t st;
    uint8_t ch;
    bool slow;                 /* refilling 1 % slow */
    bool faded;                /* the last block was silence: the next one with audio fades in */
    uint32_t silent_run;       /* silent blocks in a row */
    uint32_t events, part, silent, slow_blocks;
    uint32_t acc[4];           /* slips, inserts, underflows, overflows of earlier controller runs */
} txt_feed_t;

bool txt_feed_init(txt_feed_t *f, const drift_cfg_t *cfg, uint8_t ch);
void txt_feed_restart(txt_feed_t *f);

/** One block of cfg->frames_per_tick frames into out. us_since_chunk: microseconds since the last chunk reached the
 *  ring (0 if unknown, e.g. no clock). in_buf holds frames_per_tick + 1 frames. out must be the same buffer every
 *  call and hold the previous block on entry: a concealed silence starts with that block played backwards under a
 *  fade-out (no step in the waveform), and the first block with audio after silence fades in. */
void txt_feed_block(txt_feed_t *f, audio_ring_t *ring, uint32_t us_since_chunk, int32_t *in_buf, int32_t *out);

void txt_feed_totals(const txt_feed_t *f, txt_feed_totals_t *o);
bool txt_feed_refilling(const txt_feed_t *f);

/* ------------------------------------------------------------------------- */
/* Per-slot input meters                                                      */
/* ------------------------------------------------------------------------- */

#define TXT_QUIET_DBFS (-60.0f) /* a block under this RMS counts as quiet */

typedef struct {
    float sumsq;         /* window: sum of squares of the samples (full scale = 1) */
    uint32_t peak;       /* window: largest |sample| (left-aligned, 0..0x80000000) */
    uint32_t samples;    /* window: samples per slot */
    uint32_t quiet;      /* window: samples in quiet blocks */
    uint32_t zero;       /* window: samples in all-zero blocks */
    uint32_t clips;      /* since init: samples at full scale (24 bits) */
    uint32_t low_byte;   /* since init: words with a non-zero low byte */
} txt_meter_slot_t;

typedef struct {
    uint8_t ch;
    bool check_low;      /* 32-bit slots: count non-zero low bytes */
    txt_meter_slot_t s[TXT_TDM_SLOTS];
} txt_meter_t;

/* The figures of one window, per slot (tx_audio_slot_health_t carries them). */
typedef struct {
    float rms_dbfs;
    float peak_dbfs;
    uint32_t quiet_ms;
    uint32_t zero_ms;
    uint32_t clips;
    uint32_t low_byte;
} txt_slot_figures_t;

void txt_meter_init(txt_meter_t *m, uint8_t ch, bool check_low);

/** One block of `frames` interleaved frames of m->ch left-aligned 32-bit samples (a DMA chunk). */
void txt_meter_block(txt_meter_t *m, const int32_t *in, uint32_t frames);

/** Ends the window: the figures of every slot (rate_hz converts samples to ms), then a new window. The
 *  since-init counters (clips, low_byte) keep counting. */
void txt_meter_finish(txt_meter_t *m, uint32_t rate_hz, txt_slot_figures_t out[TXT_TDM_SLOTS]);

/** dBFS of a left-aligned 32-bit peak (0 dBFS = 0x80000000, -120 floor for 0). */
float txt_peak_dbfs(uint32_t peak);

/** Frame rate of `frames` counted over `us` microseconds of the local clock against `rate_hz`, in milli-ppm (integer
 *  arithmetic, exact to 1 milli-ppm; 0 under one second; clamped to +-INT32_MAX). */
int32_t txt_rate_mppm(uint64_t frames, uint64_t us, uint32_t rate_hz);

/* ------------------------------------------------------------------------- */
/* Slot order (2026-10-27; runbook docs/runbooks/s31-audio-tdmin.md, "Slot order")                            */
/* ------------------------------------------------------------------------- */

/*
 * A slave I2S RX DMA stores a plain stream of words: nothing in it marks a frame's first slot. The driver
 * calls whatever word arrives first slot 0, so a start into a running clock, or a clock that stops in the
 * middle of a frame, rotates every slot until the channel restarts (bench 2026-10-27: hub slot n -> S31 slot
 * n+1, every broadcast airing its neighbour's language). Two guards:
 *   1. tdm_rx restarts the channel in every clock gap, so the next BCLK start is a frame start
 *      (txt_rx_on_read() says when).
 *   2. Slot tags (a contract addition, pending; the runbook has the text): the hub puts TXT_TAG_BASE | k
 *      into the low byte of slot k (24-bit audio in the upper 3 bytes leaves it free). txt_align_block()
 *      finds where slot 0 sits in each DMA block, re-frames the stream to it and clears the tags. A stream
 *      without tags (today's hub, 24-bit slots) passes unchanged.
 */

/** What tdm_rx does after one read. */
typedef enum {
    TXT_RX_NOTHING = 0,
    TXT_RX_CLOCK_BACK, /* the first full chunk after no clock: the clock (re)started */
    TXT_RX_RESTART,    /* restart the channel now (a gap, or a failed read), then call txt_rx_restarted() */
} txt_rx_action_t;

/** The receiver's clock state (tdm_rx's). All false at start: a channel opened while the hub may already send. */
typedef struct {
    bool clock; /* chunks are coming */
    bool fresh; /* the channel was restarted in a gap and has had no chunk since */
    bool sure;  /* the running stream began in a gap and every read since was whole frames */
    uint32_t odd_reads; /* reads whose byte count was not whole frames (the word position was lost) */
} txt_rx_t;

/** One read's outcome: full = a whole chunk came; timeout = none (or only part of one) within the read's
 *  timeout; neither = the read failed (a channel that is not running). Every gap restarts the channel once
 *  (also the first one after power-up, when the channel was opened without knowing whether the clock ran). */
txt_rx_action_t txt_rx_on_read(txt_rx_t *r, bool full, bool timeout);

/** The restart's result (ok = the channel runs again, waiting for the clock). */
void txt_rx_restarted(txt_rx_t *r, bool ok);

/** The word-position guard: every read's byte count, frame_bytes a frame. tdm_rx takes the words of each read as
 *  starting at slot 0, which holds only while every read is whole frames (ESP-IDF returns whole DMA buffers, and
 *  the buffer is whole frames; a timed-out read restarts the channel). A read that is not whole frames (a driver
 *  that changed its buffer, a partial read kept) loses the position: sure goes false until the next restart.
 *  Returns false for such a read. */
bool txt_rx_words(txt_rx_t *r, size_t bytes, size_t frame_bytes);

/*
 * Rotation detector (bench 2026-10-27, round 2: in 3 of 8 hub restarts the order was right and then rotated by
 * one DURING the run, 3-6 s after the film's audio started, with no clock gap and no event on either board). The
 * S31's own path moves whole frames only (txt_rx_words, the ring, txt_feed_block), so the word came in on the
 * wire (a hub TX FIFO underrun or a WS glitch); without slot tags nothing marks it. This heuristic watches the
 * slots' levels: per DMA block the level of each slot (dB) against each slot's slow level. After at least
 * TXT_ROT_STEADY blocks whose levels fit the slow levels in their own order (mean error <= TXT_ROT_FIT_DB), when
 * for TXT_ROT_CONFIRM blocks in a row the levels fit the slow levels rotated by r (1..3) that closely and the
 * unrotated order TXT_ROT_MARGIN_DB worse, with sound on at least all slots but one, a rotation is suspected. It
 * sees a slip only in steady passages with slots of different levels (the bench's quick check: 6 dB apart; a
 * tone, music under different dialogue levels); slots at the same level make a slip invisible here (and, at that
 * moment, inaudible). Only slot tags check every moment. A false alarm only marks the order NOT SURE.
 */
#define TXT_ROT_FLOOR_DB   (-90.0f) /* levels clamp here (silence) */
#define TXT_ROT_ACTIVE_DB  (-60.0f) /* a slot with sound */
#define TXT_ROT_SLOW       32u      /* blocks: the slow level's time constant (160 ms at 5 ms blocks) */
#define TXT_ROT_FIT_DB     2.0f     /* mean |level - slow level| of a close fit */
#define TXT_ROT_MARGIN_DB  4.0f     /* the rotated fit must beat the unrotated one by this much (mean dB) */
#define TXT_ROT_STEADY     16u      /* blocks of a close unrotated fit before a rotation counts (80 ms) */
#define TXT_ROT_CONFIRM    4u       /* blocks in a row */

typedef struct {
    uint8_t ch;
    bool primed;                 /* the slow levels have a first block */
    float slow[TXT_TDM_SLOTS];   /* dB */
    uint16_t steady;             /* +1 per block with a close unrotated fit, -TXT_ROT_STEADY per other block */
    uint8_t cand;                /* the rotation seen in the last blocks (0: none) */
    uint8_t cand_n;
    uint8_t last;                /* the last suspected rotation (1..3), 0 none since the last reset */
    uint32_t suspects;           /* rotations suspected since init */
} txt_rot_t;

void txt_rot_init(txt_rot_t *d, uint8_t ch);

/** Forgets the slow levels and the last suspicion (the receiver restarted in a gap). The count is kept. */
void txt_rot_reset(txt_rot_t *d);

/** One DMA block of `frames` interleaved left-aligned frames. Returns the rotation r (1..ch-1: wire slot n now
 *  arrives in slot n + r) when one is newly suspected in this block, else 0. */
uint8_t txt_rot_block(txt_rot_t *d, const int32_t *in, uint32_t frames);

#define TXT_TAG_BASE      0xA0u /* the low byte of slot k (k < 8): 0xA0 | k */
#define TXT_TAG_MASK      0xF8u
#define TXT_TAG_SLOTS     8u
#define TXT_ALIGN_CONFIRM 4u    /* tagged blocks in a row at a new position before the aligner moves to it */

typedef enum {
    TXT_TAGS_NONE = 0, /* no tag in the block: passed unchanged */
    TXT_TAGS_OK,       /* every word tagged, all at one position */
    TXT_TAGS_BAD,      /* tags mixed with other words, or tags that disagree: not used for the position */
} txt_tags_t;

typedef struct {
    uint8_t words;    /* words per frame in the DMA (the TDM slots received) */
    uint8_t first;    /* the wire slot of the first word of a frame (0; 4 for the upper half of 8 slots) */
    bool known;       /* a position was found since init or txt_align_reset() */
    uint8_t pos;      /* the word of each DMA frame where slot `first` sits */
    uint8_t cand;     /* another position seen, waiting for TXT_ALIGN_CONFIRM blocks in a row */
    uint8_t cand_n;
    int32_t carry[TXT_TAG_SLOTS]; /* the start of the frame the last block ended in */
    txt_tags_t last;  /* the last block's verdict */
    uint8_t last_raw; /* the last tagged block's position before re-framing (the bench line) */
    uint32_t tagged, untagged, bad, moves; /* blocks; moves: the position changed after it was known */
} txt_align_t;

/** words 1..TXT_TAG_SLOTS with first + words <= TXT_TAG_SLOTS, else false and an aligner that passes every
 *  block through unchanged. */
bool txt_align_init(txt_align_t *a, uint8_t words, uint8_t first);

/** Forgets the position (the receiver restarted): the next tagged block sets it at once. Counters kept. */
void txt_align_reset(txt_align_t *a);

/** One DMA block of `frames` frames of a->words words, in place: the tags cleared and, once the position
 *  is known, the stream re-framed so that word k of every frame is wire slot first + k. A frame split across
 *  two blocks is completed from the last block, so the output runs (words - pos) words late; the first
 *  frame after a move is part zeros. Returns the block's verdict. */
txt_tags_t txt_align_block(txt_align_t *a, int32_t *buf, uint32_t frames);

/* The slot-order verdict of the 5 s line and the STATE note. */
typedef enum {
    TXT_ORDER_NO_CLOCK = 0,
    TXT_ORDER_VERIFIED,   /* slot tags: the last block was tagged at the position in use (re-framed if moved) */
    TXT_ORDER_UNVERIFIED, /* started in a clock gap, whole frames since, no rotation seen; no tags to check it */
    TXT_ORDER_NOT_SURE,   /* started into a running clock, lost word position, bad tags, or a rotation suspected */
} txt_order_t;

/** align: NULL without tags (the option off, 24-bit slots); rot: the detector (NULL: none). */
txt_order_t txt_order(const txt_rx_t *r, const txt_align_t *align, const txt_rot_t *rot);

#ifdef __cplusplus
}
#endif
