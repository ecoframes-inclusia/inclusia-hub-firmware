/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_input - the USB input state machine of audio_hub's audio task (pure C, host-tested in test/).
 *
 * Once per 5 ms block the audio task tells it whether the laptop's stream is open and how many bytes
 * the USB FIFO holds; it answers how many bytes to read, whether to run the feedback controller, and
 * at most one event to log. It never logs itself: the audio task hands the event to audio_hub's
 * monitor task (bench film run 2026-09-29: log lines written from the audio task stalled it for about
 * 40 ms at a USB stop, 2 multicast packets short per stream).
 *
 * States: IDLE (no stream: silence) -> PREFILL (fill the FIFO to the start level) -> RUN (one block read
 * per block). A block that finds less than one block in the FIFO plays what is there, pads with
 * silence and goes back to PREFILL: the FIFO "ran dry".
 *
 * Start level (2026-10-02, the High-Speed distortion, docs/runbooks/p4-audio-usb-input.md): the target
 * is the level the feedback holds AFTER a block's read, so a stream (and a refill after a dry-out)
 * starts when the FIFO holds the target plus one block: the first read leaves exactly the target. It
 * used to start at the target before the read, 5 ms below what the feedback holds, and relied on the
 * host following the feedback to win the 5 ms back (at High Speed it never did, so every stream ran
 * with a 3 ms cushion instead of 8).
 *
 * Fades: a dry block's last frames fade out and the first block after a refill fades in
 * (HUB_INPUT_FADE_FRAMES, hub_input_fade()), so a gap is a short dip instead of two hard steps.
 *
 * Received rate: over windows of HUB_INPUT_RATE_BLOCKS blocks of the I2S clock while a stream runs,
 * the frames that came over USB = the frames read + the change of the FIFO level. A host (or a USB
 * path) that delivers less than the I2S plays shows here directly, whatever the feedback says
 * (hub_input_take_rate()).
 *
 * Underruns (bench L1b 2026-09-29, docs/research/usb_device_uac.md section 7.3): at a stop the laptop
 * sends its last packet before it closes the stream (SET_INTERFACE alt 0), so the FIFO can run dry in
 * the last blocks of every stream. Such a dry-out is held as pending: it counts as an underrun only
 * when data arrives again while the stream stays open (a gap inside the stream); if the stream closes
 * first it counts in underruns_at_stop instead.
 *
 * Catch-up trim (2026-10-02 night, CONFIG_AUDIO_HUB_USB_CUSHION, off by default; hub_input_set_trim()):
 * the picture's offset is the input level plus what the host still owes, so a dry FIFO (the buses wait
 * for the refill) moves the sound later by the wait. If the host then makes the frames up, the level
 * ends above the target by that much, and with a host that ignores the feedback it would stay there.
 * The trim bounds it: a level after the read above the target by more than margin for hold blocks in a
 * row, or above it by more than ceil at once, skips the excess (at most one block per block) with a
 * crossfade over the block (hub_input_splice()), so the level after the read is the target again.
 * Below the target nothing is trimmed: the sound is early by the shortfall until the feedback or a
 * refill brings it back. Lost frames (never sent: the laptop's "bad mode", bench round 3) leave no
 * offset once the level is back; delayed frames leave at most margin (docs/runbooks/p4-audio-usb-input.md
 * section 8).
 *
 * FIFO range (fifo_min_us / fifo_max_us): the levels of the running blocks since the stream started,
 * taken after each block. The last fall before a close (the levels that only went down since the
 * last level that did not) is the laptop's final drain and is left out of the minimum at the close,
 * for the same reason; a fall that ends in a counted underrun stays in (the dip that caused it).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same values as audio_hub_in_state_t (audio_hub.h). */
typedef enum {
    HUB_INPUT_IDLE = 0,
    HUB_INPUT_PREFILL,
    HUB_INPUT_RUN,
} hub_input_state_t;

typedef enum {
    HUB_INPUT_EV_NONE = 0,
    HUB_INPUT_EV_RUNNING,       /* first time this stream reached the target: fifo_us */
    HUB_INPUT_EV_STOPPED,       /* stream closed after it ran: fifo_min_us..fifo_max_us, dry_at_stop */
    HUB_INPUT_EV_STOPPED_EARLY, /* stream closed before it reached the target */
    HUB_INPUT_EV_UNDERRUN,      /* data came again after a dry FIFO: underruns, fifo_min_us (the dip) */
} hub_input_ev_t;

typedef struct {
    hub_input_ev_t ev;
    uint32_t fifo_us;           /* RUNNING: the level it started with */
    uint32_t fifo_min_us;       /* STOPPED, UNDERRUN: the range so far */
    uint32_t fifo_max_us;
    bool dry_at_stop;           /* STOPPED: the FIFO had run dry before the close (not an underrun) */
    uint32_t underruns;         /* the counters after this event */
    uint32_t underruns_at_stop;
} hub_input_event_t;

typedef struct {
    size_t read_bytes;          /* read this many bytes (whole frames, <= one block); silence after them */
    bool update_feedback;       /* a whole block was read: run the feedback controller */
    bool new_stream;            /* a stream opened: reset the feedback controller */
    bool fade_in;               /* the first block after silence: fade its first frames in */
    bool fade_out;              /* a dry block: fade the last frames read out before the silence */
    size_t skip_bytes;          /* catch-up trim: after the block, take these bytes too and splice the
                                   block into the frames that far ahead (hub_input_splice()); 0 = none */
    hub_input_event_t event;    /* ev == HUB_INPUT_EV_NONE: nothing to log */
} hub_input_step_t;

#define HUB_INPUT_FADE_FRAMES  48    /* 1 ms at 48 kHz */
#define HUB_INPUT_RATE_BLOCKS  1000  /* 5 s of 5 ms blocks */
#define HUB_INPUT_RATE_EVERY   12    /* a window without news is reported once a minute */
#define HUB_INPUT_RATE_NEWS_PPM 1000 /* 0.1 %: a window this far from the played rate is news */

/* One window of the received rate (HUB_INPUT_RATE_BLOCKS blocks while a stream ran). */
typedef struct {
    uint32_t window;            /* 1 = the stream's first window */
    uint32_t played_frames;     /* frames the buses played in the window (blocks x block, silence too) */
    uint32_t rx_frames;         /* frames that came over USB: read + level change */
    int32_t ppm;                /* (rx - played) / played, in ppm */
    uint32_t rx_millihz;        /* rx_frames as a rate at the I2S clock's nominal rate */
    uint32_t pad_frames;        /* silence the buses played for want of USB data (dry blocks, refills) */
    uint32_t gaps;              /* dry-outs in the window */
    uint32_t fifo_min_us;       /* the level after the blocks, lowest and highest in the window */
    uint32_t fifo_max_us;
    uint32_t trims;             /* catch-up trims in the window (0 while the trim is off) */
    uint32_t trim_frames;       /* frames they skipped */
    bool report;                /* worth a log line: first window, a gap, a trim, |ppm| >= news, or once a
                                   minute */
    /* pair-cost2 (2026-10-31, hub_input_lag()): blocks of the window read with the lag taken out (0: never on) */
    uint32_t lag_blocks;
    uint32_t lag_max_us;        /* the largest lag taken out */
    uint32_t lag_held;          /* blocks whose level was above the trim's ceiling but not its level less the lag */
} hub_input_rate_t;

typedef struct {
    /* set by hub_input_init() */
    uint32_t frame_bytes;
    uint32_t block_bytes;
    uint32_t target_bytes;
    uint32_t start_bytes;       /* target + one block: the level a stream starts and refills at */
    uint32_t rate_hz;
    /* catch-up trim (hub_input_set_trim(); margin 0 = off) */
    uint32_t trim_margin_bytes;
    uint32_t trim_hold_blocks;
    uint32_t trim_ceil_bytes;
    uint32_t trim_high;         /* blocks in a row above target + margin */
    bool trim_more;             /* a trim larger than a block goes on in the next blocks */
    /* state */
    hub_input_state_t state;
    bool ran;                   /* this stream reached RUN */
    bool dry_pending;           /* ran dry while running, no data since */
    bool range_reset;           /* the next running level starts a new range */
    bool falling;               /* the levels went only down since the last one that did not */
    uint32_t prev_us;           /* the last running level (0 after a refill: the next one starts over) */
    uint32_t min_kept_us;       /* the minimum without the current fall */
    bool fade_next;             /* the next block read after silence fades in */
    /* received rate (hub_input_level) */
    uint32_t last_read_frames;  /* read by the last block */
    uint32_t last_pad_frames;   /* silence of the last block while the stream had run */
    bool last_dry;              /* the last block ran dry */
    bool rate_on;               /* a window is open */
    uint32_t rate_level0;       /* frames in the FIFO when the window opened */
    uint32_t rate_blocks;
    uint32_t rate_read;
    uint32_t rate_pad;
    uint32_t rate_gaps;
    uint32_t rate_trims;
    uint32_t rate_trim_frames;
    uint32_t rate_min;          /* frames */
    uint32_t rate_max;
    uint32_t rate_windows;      /* windows closed in this stream */
    bool rate_ready;
    hub_input_rate_t rate;
    /* results (audio_hub_stats_t) */
    uint32_t underruns;
    uint32_t underruns_at_stop;
    uint32_t fifo_min_us;
    uint32_t fifo_max_us;
    uint32_t trims;             /* catch-up trims since init */
    uint32_t trim_frames;
    /* USB positions (block-pos, 2026-10-07; hub_input_take_pos()) */
    uint32_t streams;           /* streams opened since init */
    uint64_t pos;               /* frames of this stream taken from the FIFO (read + trimmed) */
    bool blk_running;           /* the last hub_input_block() read while running */
    /* pair-cost2 (2026-10-31, hub_input_lag()): the next block's lag, off after hub_input_init() */
    bool lag_on;
    uint32_t lag_bytes;
    uint32_t rate_lag_blocks;
    uint32_t rate_lag_max;      /* frames */
    uint32_t rate_lag_held;
} hub_input_t;

void hub_input_init(hub_input_t *in, uint32_t frame_bytes, uint32_t block_frames, uint32_t target_bytes,
                    uint32_t rate_hz);

/* The catch-up trim's settings for the cushion variant (audio_hub.c): one block of margin for 2 s, two
 * blocks at once. */
#define HUB_INPUT_TRIM_HOLD_BLOCKS 400

/**
 * dma-cushion (2026-10-28, Kconfig AUDIO_HUB_DMA_BLOCKS): the "at once" ceiling in blocks for buses with dma_blocks DMA
 * blocks: dma_blocks - 1 (2 with 3, as before). While the audio task lags its pace the input holds that lag on top of
 * the target; the DMA covers dma_blocks - 1 blocks of lag, so a lower ceiling would trim (skip) frames the buses were
 * still going to play on time, and the task's catch-up would then leave the input that far below the target.
 */
static inline uint32_t hub_input_trim_ceil_blocks(uint32_t dma_blocks)
{
    return dma_blocks > 3u ? dma_blocks - 1u : 2u;
}

/**
 * Turn the catch-up trim on (margin_bytes > 0) or off (0, the default after hub_input_init()): a level
 * after the read above target + margin_bytes for hold_blocks blocks in a row, or above target +
 * ceil_bytes in one block, is trimmed back to the target. Whole frames.
 */
void hub_input_set_trim(hub_input_t *in, uint32_t margin_bytes, uint32_t hold_blocks, uint32_t ceil_bytes);

/**
 * pair-cost2 (2026-10-31, docs/runbooks/p4-audio-stereo.md section 4.2; hub_pace.h): the audio task's lag behind its
 * I2S pace for the next hub_input_block(), as bytes of the FIFO (whole frames). While the task lags, the frames it
 * has not taken yet wait in the FIFO instead of the DMA, so the level holds the lag on top of the target. With on, the
 * catch-up trim decides on the level less the lag (what the FIFO and the DMA together hold above the target: the
 * silence the buses played if the lag went past the DMA's cushion, or frames the host really sent ahead), and
 * hub_input_less_lag() gives the feedback the same. With off (the default after hub_input_init(), and the call never
 * made) every decision is exactly as before. Called once a block before hub_input_block(); the value stays until the
 * next call.
 */
void hub_input_lag(hub_input_t *in, bool on, size_t lag_bytes);

/** The level the trim and the feedback hold: avail less the lag while hub_input_lag() is on (never below 0). */
size_t hub_input_less_lag(const hub_input_t *in, size_t avail);

/** One block: streaming = the stream is open, avail = bytes in the FIFO now. */
hub_input_step_t hub_input_block(hub_input_t *in, bool streaming, size_t avail);

/** After the block (its I2S write done): the FIFO level in us for the stats; tracks the range while
 *  running. */
uint32_t hub_input_level(hub_input_t *in, size_t avail);

/** Bytes of the FIFO as microseconds of audio (whole frames). */
uint32_t hub_input_us(const hub_input_t *in, size_t bytes);

/** A window of the received rate closed since the last call: copy it out (once). */
bool hub_input_take_rate(hub_input_t *in, hub_input_rate_t *out);

/**
 * The trim's splice: block holds n frames just read, ahead the next e frames after it (1 <= e <= n). The
 * block becomes a linear crossfade from itself to the n frames that start e frames later, so the audio
 * jumps ahead by e frames without a click.
 */
void hub_input_splice(int16_t *block, uint32_t n, const int16_t *ahead, uint32_t e, uint32_t channels);

/* The USB position of one block (block-pos, 2026-10-07): audio_hub_block_pos_t (audio_hub.h), field for field. */
typedef struct {
    bool running;               /* read while running (HUB_INPUT_RUN), a dry block's partial read included */
    uint32_t stream;            /* streams opened since init (1 = the first) */
    uint64_t pos;               /* frames of this stream taken from the FIFO before this block */
    uint16_t read;              /* frames read into the block (they come first) */
    uint16_t pad;               /* silence after them: the block's rest */
    uint16_t skipped;           /* frames the catch-up trim took after the read */
} hub_input_pos_t;

/**
 * After a block's reads (hub_input_block(), then read_frames read into the block and skip_frames taken by the
 * trim, as the FIFO actually gave them): describe the block in *out and move the stream's position on by
 * read_frames + skip_frames. Outside a running block nothing is read and the position stays.
 */
void hub_input_take_pos(hub_input_t *in, uint32_t read_frames, uint32_t skip_frames, hub_input_pos_t *out);

/** Fade n frames of interleaved 16-bit audio linearly: in = from silence up, else down to silence. */
void hub_input_fade(int16_t *frames, uint32_t n, uint32_t channels, bool in);

/* wide16 (2026-10-07, ADR-0020): the same for the 32-bit input of the 16-channel card (samples MSB-justified,
 * audio_hub_tap32_fn), and the 16-bit read widened for the wide path while p4-usb's 32-bit read is missing. */

/** hub_input_splice() for 32-bit samples. */
void hub_input_splice32(int32_t *block, uint32_t n, const int32_t *ahead, uint32_t e, uint32_t channels);

/** hub_input_fade() for 32-bit samples. */
void hub_input_fade32(int32_t *frames, uint32_t n, uint32_t channels, bool in);

/**
 * In place: buf holds n frames of in_ch 16-bit samples from its start; they become n frames of out_ch 32-bit
 * samples (s16 << 16), channels in_ch..out_ch-1 silent. out_ch >= in_ch; buf holds n * out_ch * 4 bytes.
 */
void hub_input_widen16(void *buf, uint32_t n, uint32_t in_ch, uint32_t out_ch);

#ifdef __cplusplus
}
#endif
