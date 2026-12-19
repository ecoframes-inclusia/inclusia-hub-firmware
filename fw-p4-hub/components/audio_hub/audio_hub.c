/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_hub.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "driver/pulse_cnt.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "clock_check.h"
#include "hub_delay.h"
#include "hub_fb.h"
#include "hub_feed.h"
#include "hub_input.h"
#include "hub_jobs.h"
#include "hub_pace.h"
#include "hub_pause.h"
#include "hub_stall.h"
#include "hub_line.h"
#include "hub_tdm.h"
#include "line_dac.h"
#include "tdm_test.h"
#include "usb_audio.h"

#include "driver/gpio.h"
#include "esp_private/gpio.h"  /* dac5122: gpio_func_sel() for the BCLK copy, as the I2S driver does */
#include "esp_rom_gpio.h"
#include "hal/i2s_periph.h"     /* dac5122: I2S0's BCLK and I2S1's slave inputs in the GPIO matrix */
#if CONFIG_AUDIO_HUB_S31TDM
#include "hal/ahb_dma_ll.h"     /* slot-tag (3): the buses' GDMA TX FIFO underflow bit, read only but for its clear */
#include "hal/gdma_channel.h"   /* SOC_GDMA_TRIG_PERIPH_I2S0/1: the channel's peripheral select */
#endif

static const char *TAG = "audio_hub";

#define RATE          48000
#define BLOCK_FRAMES  240   /* 5 ms */
#define MAX_IN_CH     8
#define BUS_CH        2
#define DL_CH         AUDIO_HUB_STREAM_CHANNELS /* the delay line holds the stream feed (phone-feeds) */

_Static_assert(HUB_FEED_OUTPUTS == AUDIO_HUB_FEED_CHANNELS && HUB_FEED_PHONE == ROUTER_PHONE_FEEDS &&
                   HUB_FEED_STREAMS == AUDIO_HUB_STREAM_CHANNELS &&
                   AUDIO_HUB_STREAM_PHONE_BASE == HUB_FEED_OUTPUTS && HUB_FEED_PHONE_ALL == ROUTER_PHONE_FEEDS_ALL &&
                   HUB_FEED_WIDE == AUDIO_HUB_WIDE_STREAM_CHANNELS,
               "hub_feed.h and audio_hub.h must agree");

/* The USB input cushion (bench variant usbcushion, 2026-10-02 night, docs/runbooks/p4-audio-usb-input.md
 * section 8): the cushion's depth is CONFIG_HUB_USB_TARGET_MS itself, so every latency that counts the
 * input (net_mcast's O, monitor_out's local path, the estimates here) follows it and the sound stays at
 * T. CONFIG_AUDIO_HUB_USB_CUSHION adds the catch-up trim; CONFIG_AUDIO_HUB_USB_FB_BOOST_HZ the feedback
 * boost. TinyUSB's FIFO holds 32 ms: a stream starts at the target plus one block and the catch-up trim
 * acts two blocks above the target, so a deeper target would need audio_hub's own ring. */
#if CONFIG_HUB_USB_TARGET_MS > 24
#error "CONFIG_HUB_USB_TARGET_MS above 24 does not fit TinyUSB's 32 ms FIFO with a block and a catch-up on top"
#endif
#ifdef CONFIG_AUDIO_HUB_USB_CUSHION
#define USB_TRIM_ON 1
#else
#define USB_TRIM_ON 0
#endif
#ifdef CONFIG_AUDIO_HUB_USB_FB_BOOST_HZ
#define USB_FB_BOOST_HZ CONFIG_AUDIO_HUB_USB_FB_BOOST_HZ
#else
#define USB_FB_BOOST_HZ 0
#endif

/* Test 3.1a (ADR-0021, variant tdmtest, bench only): tdm_test.c owns the three I2S controllers, so the
 * two S31 buses never start and the audio task (USB input, router, taps: the hub load of case T4) is
 * paced by a 5 ms timer instead of its blocking I2S writes. No boot probe, no clock check. */
#if CONFIG_AUDIO_HUB_TDMTEST
#define TDMTEST_ON 1
#else
#define TDMTEST_ON 0
#endif
static TaskHandle_t s_audio_task;

/* s31tdm (2026-10-24, Kconfig AUDIO_HUB_S31TDM, variant s31tdm; hub_tdm.h, docs/runbooks/p4-audio-s31tdm.md): our
 * layout Option A, one S31 per bus with 4 languages. Both buses are TDM masters (Philips TDM, 4 x 32-bit slots,
 * 24 valid bits left-aligned, BCLK 6.144 MHz, MCLK 1024 fs from one APLL at 98.304 MHz), in the format Test 3.1b step
 * 2 passed bit-exact with S31 board A (tdm_test.c's tdm_cfg/chan_cfg). The router renders 4 slots a bus in 32 bit from
 * the wide path into h.tdm[bus]; hub_tdm_feed() gives the taps their 4-channel broadcast feed; while T is on the
 * Auracast path goes through a 32-bit delay line (hub_delay_line32); hub_tdm_pack() makes the 24-bit words (and the
 * one-board fold) just before the writes, and hub_tdm_meter_add() measures them for the 5 s TDM lines. No boot probe
 * of the stereo clocks: the APLL is measured on bus A and logged, then checked once a minute as before. Off: none of
 * it is built and the stereo 16-bit buses run as before. */
#if CONFIG_AUDIO_HUB_S31TDM
#define TDM_ON 1
#if !CONFIG_AUDIO_HUB_WIDE16
#error "s31tdm needs the 16-wide 24-bit path (AUDIO_HUB_WIDE16): put s31tdm after usb16 in -Variant"
#endif
#if CONFIG_AUDIO_HUB_TDMTEST
#error "s31tdm and tdmtest both take I2S0 and I2S1: never in one build"
#endif
#ifdef CONFIG_AUDIO_HUB_S31TDM_ONE_BOARD
#define TDM_ONE_BOARD_DEFAULT true
#else
#define TDM_ONE_BOARD_DEFAULT false
#endif
#if CONFIG_AUDIO_HUB_S31TDM_CONSOLE && defined(CONFIG_ESP_CONSOLE_UART_NUM)
#define TDM_CONSOLE_ON 1
#else
#define TDM_CONSOLE_ON 0
#endif
#else
#define TDM_ON 0
#define TDM_ONE_BOARD_DEFAULT false
#define TDM_CONSOLE_ON 0
#endif
/* slot-tag (2026-10-27, contract docs/research/integ-tdm-s31.md section 7; hub_tdm.h): 0xA0 | k in the low byte of
 * every S31 bus slot k, after the meters. Kconfig keeps it off in the 24-bit pattern images. */
#if CONFIG_AUDIO_HUB_TDM_SLOT_TAG
#define TDM_TAG_ON 1
#else
#define TDM_TAG_ON 0
#endif
/* slot-tag (2), bench: the buses (bit 0 = bus A, bit 1 = bus B) whose DMA buffers go to internal DMA-capable RAM. */
#ifdef CONFIG_AUDIO_HUB_S31TDM_DMA_INTERNAL
#define TDM_DMA_INTERNAL_MASK ((unsigned)CONFIG_AUDIO_HUB_S31TDM_DMA_INTERNAL)
#else
#define TDM_DMA_INTERNAL_MASK 0u
#endif
#define TDM_DMA_INTERNAL_RESERVE (32 * 1024) /* DMA-capable heap left free after a bus's buffers, or PSRAM */
/* dac5122 (2026-10-31, hub_line.h, docs/runbooks/p4-audio-dac5122.md): the PCM5122 line out on bus B's slots 2 and 3,
 * bus B (I2S1) a TDM slave of bus A's clocks. It runs only when bus B has no pins of its own (the enc* variants give
 * them to the encoder link); with pins it stays off at start (a log line) and bus B is an S31 bus as before. */
#if CONFIG_AUDIO_HUB_LINE_OUT
#define LINE_ON 1
#if !CONFIG_AUDIO_HUB_S31TDM
#error "dac5122 needs s31tdm (bus A a 4-slot TDM master): put dac5122 after s31tdm in -Variant"
#endif
#define LINE_STREAM   CONFIG_AUDIO_HUB_LINE_OUT_STREAM
#define LINE_LEVEL_DB CONFIG_AUDIO_HUB_LINE_OUT_LEVEL_DB
#define LINE_DIN_GPIO CONFIG_AUDIO_HUB_LINE_OUT_DIN_GPIO
#define LINE_BCK_GPIO CONFIG_AUDIO_HUB_LINE_OUT_BCK_GPIO
#else
#define LINE_ON       0
#define LINE_STREAM   0
#define LINE_LEVEL_DB 0
#define LINE_DIN_GPIO (-1)
#define LINE_BCK_GPIO (-1)
#endif
#define LINE_POLL_TDM_LINES 2 /* the DAC's check: every second 5 s TDM line (10 s) */
#define TDM_SLOTS        ROUTER_TDM_SLOTS
#define TDM_BLOCK_WORDS  (BLOCK_FRAMES * TDM_SLOTS)
#define TDM_BLOCK_BYTES  (TDM_BLOCK_WORDS * sizeof(int32_t)) /* 3840 B: one DMA descriptor */
/* dma-cushion (2026-10-28, Kconfig AUDIO_HUB_DMA_BLOCKS; hub_stall.h, hub_delay.h): the blocks queued on each bus's
 * DMA, the TDM buses and the stereo buses alike; 3 = 15 ms as before. */
#ifdef CONFIG_AUDIO_HUB_DMA_BLOCKS
#define DMA_BLOCKS CONFIG_AUDIO_HUB_DMA_BLOCKS
#else
#define DMA_BLOCKS 3
#endif
/* pair-cost2 (2026-10-31, Kconfig AUDIO_HUB_STEREO_PACE / _LEAN, hub_pace.h): while the stereo stream tap sends pairs,
 * the USB trim and feedback hold the input less the task's lag, and the router runs lean. */
#if CONFIG_AUDIO_HUB_STEREO_PACE
#define STEREO_PACE_ON 1
#else
#define STEREO_PACE_ON 0
#endif
/* night-1101 (Kconfig AUDIO_HUB_PACE_ALL): the same for every profile, stereo or not */
#if CONFIG_AUDIO_HUB_PACE_ALL
#define PACE_ALL_ON 1
#else
#define PACE_ALL_ON 0
#endif
#if CONFIG_AUDIO_HUB_STEREO_LEAN
#define STEREO_LEAN_ON 1
#else
#define STEREO_LEAN_ON 0
#endif
_Static_assert(DMA_BLOCKS >= HUB_STALL_DMA_BLOCKS_MIN && DMA_BLOCKS <= HUB_STALL_DMA_BLOCKS_MAX &&
                   DMA_BLOCKS >= HUB_DELAY_DMA_EST_BLOCKS && DMA_BLOCKS <= HUB_PAUSE_PRELOAD_MAX,
               "AUDIO_HUB_DMA_BLOCKS is 3..6");
#define TDM_DMA_DESC     DMA_BLOCKS                           /* 15 ms a bus (3), as the stereo buses */
#define TDM_WINDOW_BLOCKS 1000                                /* the 5 s level window */
_Static_assert(HUB_TDM_SLOTS == ROUTER_TDM_SLOTS && HUB_TDM_BUSES == ROUTER_BUSES && HUB_TDM_SIDES == ROUTER_SIDES,
               "hub_tdm.h and router.h must agree");
_Static_assert(AUDIO_HUB_TDM_BCLK_HZ == 48000u * TDM_SLOTS * 32u, "48 kHz x 4 slots x 32 bits");

/* wide16 (2026-10-07, ADR-0020 point 2, docs/runbooks/p4-audio-hub16.md; Kconfig AUDIO_HUB_WIDE16, bench only, on the
 * 16-channel card): the router takes 16 USB channels x 32 bit (24-bit samples MSB-justified, as the card's 4-byte
 * subslots carry them) and renders the four broadcasts and twelve phone feeds in 32 bit; the S31 buses (16-bit I2S
 * until the TDM buses of ADR-0021), the 8-wide stream tap, the delay line and the local taps get them rounded to
 * 16 bit, the wide stream tap all 24 bits. p4-usb's 32-bit read (usb_audio.h USB_AUDIO_READ_S32) gives all 16
 * channels x 24 bits; without it the build widens today's 16-bit read of USB 1-8 (USB 9-16 silent), so the bench
 * can measure the wide path's load before the read exists. The wide buffers live in PSRAM; without them the hub
 * runs 8 x 16 bit as before. */
#if CONFIG_AUDIO_HUB_WIDE16
#define WIDE_ON 1
#else
#define WIDE_ON 0
#endif
#if WIDE_ON && defined(USB_AUDIO_READ_S32)
#define WIDE_READ24 1
#else
#define WIDE_READ24 0
#endif

/* sample-true (2026-10-09, docs/runbooks/p4-audio-usb-input.md section 10): usb_audio's counts of the laptop's packet
 * slots (missing, concealed), in the 5 s "USB input" line once p4-usb's usb_audio.h has them. */
#ifdef USB_AUDIO_RX_TOTALS
#define USB_RX_TOTALS_ON 1
#else
#define USB_RX_TOTALS_ON 0
#endif

/* job timers (2026-10-12, Kconfig AUDIO_HUB_JOB_TIMERS, variant jobtimers, bench only; hub_jobs.h,
 * docs/runbooks/p4-audio-jobs.md): a mark after every job of the block attributes the time since the last mark
 * to it (JT(job)); jobs_block_end() folds the block into a 10 s window, and the monitor task prints the closed
 * window (jobs_log()). The 1 ms tick hook on core 0 notes which task it found there (jobs_core0_tick()): a
 * table over the window and a ring of the last samples, from which the window's slowest block gets what the
 * tick saw during its processing. Off: JT() is nothing and the block path is exactly as before. */
#if CONFIG_AUDIO_HUB_JOB_TIMERS
#define JOBS_ON 1
#include "esp_freertos_hooks.h"
#define JT_JOBS(job) hub_jobs_mark(&s_jobs, HUB_JOB_##job, esp_timer_get_time())
#else
#define JOBS_ON 0
#define JT_JOBS(job) ((void)0)
#endif

/* cost line (taps-cost 2026-10-26, Kconfig AUDIO_HUB_TAP_COST, on in the s31tdm bench build; hub_cost.h): the same marks
 * by the CPU's cycle counter (a CSR read and an add each), folded at the block's end; every 2000 blocks the window goes
 * to the monitor task, which prints the two "cost" lines (cost_log()). Off: nothing of it is built. */
#if CONFIG_AUDIO_HUB_TAP_COST
#define COST_ON 1
#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "hub_cost.h"
#define JT_COST(job) hub_cost_mark(&s_cost, HUB_JOB_##job, (uint32_t)esp_cpu_get_cycle_count())
#else
#define COST_ON 0
#define JT_COST(job) ((void)0)
#endif

#define JT(job)       \
    do {              \
        JT_JOBS(job); \
        JT_COST(job); \
    } while (0)

/* hubpattern24 (2026-10-15, Kconfig AUDIO_HUB_PATTERN24, variant hubpattern24, bench only; hub_pattern.h,
 * docs/runbooks/p4-audio-pattern24.md): the laptop's 24-bit pattern checked on the router's 32-bit outputs, the four
 * broadcasts and the twelve phone feeds, right after router_process_feeds() and before the 16-bit cut of the S31
 * buses. The router plays hub_pattern_map()'s identity route (output k = USB k + 1 alone, unity) whatever the
 * control task asks; nothing in the hub changes a sample on the way: no catch-up trim, no feedback boost, no
 * concealment fills (checked below at build time), no fades at a stream's start or a gap (read_input()). The
 * monitor task prints one "hub pattern24" line every 5 s (pattern_log()). Off: none of it is built. */
#if CONFIG_AUDIO_HUB_PATTERN24
#define PAT_ON 1
#include "hub_pattern.h"
#if !WIDE_READ24
#error "hubpattern24 checks the wide path's 24 bits: it needs AUDIO_HUB_WIDE16 and p4-usb's 32-bit read (usb16)"
#endif
#if USB_TRIM_ON || USB_FB_BOOST_HZ != 0
#error "hubpattern24 runs without the catch-up trim and the feedback boost: put hubpattern24 after usb16 in -Variant"
#endif
#if CONFIG_HUB_USB_GAP_FILL
#error "hubpattern24 runs without usb_audio's concealment fills: put hubpattern24 after usb16 in -Variant"
#endif
#define PAT_LOG_EVERY_US 5000000
#else
#define PAT_ON 0
#endif

static void tdm_pace(void *arg)
{
    xTaskNotifyGive(s_audio_task);
}

_Static_assert((int)HUB_INPUT_IDLE == (int)HUB_IN_IDLE && (int)HUB_INPUT_PREFILL == (int)HUB_IN_PREFILL &&
                   (int)HUB_INPUT_RUN == (int)HUB_IN_RUN,
               "hub_input_state_t and audio_hub_in_state_t must agree");

static struct {
    router_t router;
    i2s_chan_handle_t tx[ROUTER_BUSES];
    hub_input_t in;         /* USB input state machine (hub_input.c) */
    hub_fb_t fb;            /* USB feedback controller (hub_fb.c) */
    void *ahead;            /* catch-up trim: the frames after the block (one block, PSRAM); NULL = no trim */
    int64_t slow_posted_us; /* last slow-block event posted */
    uint32_t slow_more;     /* slow blocks since then, not posted */
    audio_hub_stats_t st;
    /* presentation time (ADR-0015): the delay line while T is on, audio task only */
    hub_delay_line_t dl;
    hub_delay_reader_t rd[AUDIO_HUB_PATHS];
    bool dl_on;             /* the line is attached and runs */
    bool dl_off;            /* turning off: the readers fade to 0, then the line is let go */
    hub_input_pos_t pos;    /* the USB position of this pass's block (audio_hub_block_pos()), audio task only */
    /* wide16 (2026-10-07): the input and the phone feeds as the router has them, fixed at start */
    uint8_t in_ch;
    uint8_t in_bits;
    uint8_t phone_feeds;
    bool wide;              /* the wide path runs (CONFIG_AUDIO_HUB_WIDE16 and its buffers) */
    uint8_t nar_ch;         /* wide without the 32-bit read: the 16-bit read's channels (usb_audio_channels()) */
    /* stall watchdog (2026-10-08, hub_stall.h): audio task only; published through s_stall_pub */
    hub_stall_t stall;
    uint32_t trim_us;       /* this block's catch-up trim (read_input) */
    uint32_t tap_max_us;    /* this block's slowest tap callback (call_taps) */
    uint8_t tap_kind;
    uint32_t tap_cb_us;     /* this block's tap callbacks so far, all kinds */
    int64_t t_written;      /* the end of the last block's I2S writes; 0 before the first */
    int64_t behind_posted_us;
    /* s31tdm (2026-10-24): audio task only, but for the pointers (set at start) */
    int32_t *tdm[ROUTER_BUSES]; /* the TDM blocks: the router's 4-slot buses, then the words sent; NULL elsewhere */
    bool tdm_wide;          /* the router renders 4-slot buses (s31tdm with the wide path) */
    bool tdm_internal;      /* h.tdm in internal RAM (else PSRAM) */
    hub_delay_line32_t dl32; /* T on: the Auracast path's 24-bit delay line (hub_tdm_delay(), in place) */
    bool stream_packed;     /* this block's s_stream was packed (a stream tap took it); else the line packs its own */
    hub_tdm_meter_t tdm_meter; /* the open 5 s window */
    uint32_t tdm_window_blocks;
    /* dac5122 (2026-10-31): audio task only, but for `line` (set at start) */
    bool line;                 /* the line out runs: bus B is the DAC's slave bus, its slots 2-3 the line out */
    /* lock-dac: T on: the line out's pair at its own delay (line_delay_block()); dl32 is then 6 slots wide */
    hub_delay_line32_t dl_line; /* 2 channels */
    hub_delay_reader_t rd_line; /* T - the line out's latency */
    hub_line_sel_t line_sel;    /* hall-pair: the source playing now and its dip on a change */
    /* pair-cost2 (2026-10-31): audio task only */
    hub_pace_t pace;           /* the task's lag behind its I2S pace, tracked while stereo pairs are sent */
    bool lean_set;             /* the router's lean mode: the watchdog's, or on for the stereo pairs */
    bool lean_stereo;          /* lean is on for the stereo pairs (the watchdog alone would have it off) */
} h;

/* dac5122: what the other tasks set and read. */
static struct {
    atomic_uint pick;          /* hall-pair: its source (hub_line_pick_pack()); the build's stream until a set */
    atomic_int level_want;     /* hall-pair: audio_hub_set_line_out()'s level for a DAC that starts later, else KEEP */
    atomic_int muted_want;     /* the same for mute */
    atomic_bool stereo;        /* the last block played a pair */
    uint32_t lat_set_us;       /* `hub dac lat` (0 = the estimate); under the presentation setter's lock */
    bool restarted_b;          /* audio task: a linked pause restarted bus B with bus A in this block */
    int ws_gpio;               /* bus A's WS pin = the DAC's LRCK (for the boot line) */
} s_line = {.pick = (unsigned)LINE_STREAM << 8, .level_want = AUDIO_HUB_LINE_KEEP, .muted_want = AUDIO_HUB_LINE_KEEP};

/* s31tdm: what the 5 s TDM lines and audio_hub_get_stats() read. The last closed window's sums under a sequence count
 * (odd while the audio task writes; the readers turn them into dBFS); the counters as atomics (underruns from the
 * buses' DMA interrupts, overflows from the audio task). */
static struct {
    atomic_uint seq;
    hub_tdm_meter_t last;
    uint32_t windows;
} s_tdm_pub;
static atomic_uint s_tdm_underruns[ROUTER_BUSES];
static atomic_uint s_tdm_overflows[ROUTER_BUSES];
/* night-1101: a bus found stopped while written, or still running at a restart, and given a short pause to start again
 * (tdm_write(), tdm_pause_restart()) */
static atomic_uint s_tdm_recovered[ROUTER_BUSES];
#define TDM_RECOVER_BLOCKS 2u /* the short pause: stop, one block, start */
#define TDM_RECOVER_TRIES  5u /* failed restarts in a row that get another one */
/* slot-tag (3): the GDMA's level-1 TX FIFO underflow per bus (the AHB GDMA channel's latched raw bit, read and cleared
 * once a block by the audio task after the bus's write: blocks with at least one underflow); the channel found at
 * init by its peripheral select (-1: not found, not counted). Where each bus's DMA buffers are (slot-tag (2)). */
static atomic_uint s_tdm_fifo_udf[ROUTER_BUSES];
static int8_t s_tdm_gdma_ch[ROUTER_BUSES] = {-1, -1};
static bool s_tdm_dma_internal[ROUTER_BUSES];
static atomic_bool s_tdm_one_board = TDM_ONE_BOARD_DEFAULT; /* = hub_tdm_fold_on(&s_fold), what the audio task reads */
/* The one-board fold's decision per map and the console override (hub_tdm.h); maps come from hub_ctl's task, the
 * override from the console task. */
static hub_tdm_fold_t s_fold = {.built = TDM_ONE_BOARD_DEFAULT, .auto_on = TDM_ONE_BOARD_DEFAULT};
static portMUX_TYPE s_fold_mux = portMUX_INITIALIZER_UNLOCKED;
static void fold_from_map(const router_map_t *map);

/* tdm-pause (2026-10-27, hub_pause.h, audio_hub_tdm_pause()): a bus's clock stopped for a while after an S31 restart, so
 * the S31's receiver starts again in the gap and takes slot 0 where it is. Asks come from any task (s_pause.bus[].req);
 * the rest is the audio task's, but for the counters the getters and the clock check read. */
_Static_assert(HUB_PAUSE_BUSES == ROUTER_BUSES && HUB_PAUSE_PRELOAD_BLOCKS == TDM_DMA_DESC &&
                   HUB_PAUSE_MS_DEFAULT == AUDIO_HUB_TDM_PAUSE_MS_DEFAULT &&
                   HUB_PAUSE_MS_MIN == AUDIO_HUB_TDM_PAUSE_MS_MIN && HUB_PAUSE_MS_MAX == AUDIO_HUB_TDM_PAUSE_MS_MAX,
               "hub_pause.h and audio_hub.h must agree");
static hub_pause_t s_pause;
static esp_timer_handle_t s_pause_timer; /* paces the audio task while no bus is written (both stopped) */
static bool s_pause_pacing;              /* s_pause_timer runs */
static int64_t s_pause_stop_us[ROUTER_BUSES];
static int s_pause_ws0;                  /* bus A's WS count at its stop (the edges in the gap: 0 = it stopped) */
static bool s_pause_ws_ok;
static atomic_uint s_pause_gen;          /* +1 at bus A's stop and at its restart: odd while it is stopped */
static atomic_uint s_tdm_pauses[ROUTER_BUSES];
#define BLOCK_US ((uint32_t)((uint64_t)BLOCK_FRAMES * 1000000u / RATE))
/* What a restarted bus's DMA starts with: HUB_PAUSE_PRELOAD_BLOCKS of these (flash; read once a pause). With slot tags
 * (slot-tag 2026-10-27) the same silence tagged, in PSRAM (made at init; s_tdm_zero if there was no memory), so the
 * S31's aligner sees tags from the restart's first word. */
static const int32_t s_tdm_zero[TDM_BLOCK_WORDS];
static int32_t *s_tdm_silence;

_Static_assert((int)HUB_STALL_TRIM == (int)AUDIO_HUB_STALL_TRIM && (int)HUB_STALL_DELAY == (int)AUDIO_HUB_STALL_DELAY &&
                   (int)HUB_STALL_TAPS == (int)AUDIO_HUB_STALL_TAPS && AUDIO_HUB_STALL_CAUSES == 6 &&
                   (int)HUB_TAP_WIDE == (int)AUDIO_HUB_TAP_WIDE && (int)HUB_TAP_STREAM == (int)AUDIO_HUB_TAP_STREAM,
               "hub_stall.h and audio_hub.h must agree");
_Static_assert(sizeof(hub_stall_rec_t) == sizeof(audio_hub_stall_t), "hub_stall_rec_t is audio_hub_stall_t");

/* What audio_hub_get_stats() reads of the watchdog, written by the audio task under a sequence count (odd while
 * it writes): a reader on another core retries rather than read half of one block's record. */
static struct {
    atomic_uint seq;
    hub_stall_rec_t max;
    hub_stall_rec_t recent;
    uint32_t slow, late, behind_s, held_max_us, held_at_ms, lean_s;
    uint16_t blocks_per_s;
    uint8_t load_pct;
    bool lean;
} s_stall_pub;

/* What the audio task has to say, printed by the monitor task (hub_mon). The audio task never writes
 * to the console: at the film run's USB stop (bench 2026-09-29) its "USB stream stopped" lines waited
 * behind other tasks' lines on the console and stalled it for about 40 ms (block_max 49924 us, 2
 * multicast packets short per stream). Posting is a non-blocking queue send; a full queue counts the
 * event as lost and the monitor says so. */
typedef struct {
    int64_t t_us;               /* esp_timer time in the audio task */
    bool is_rate;               /* a window of the received USB rate (rate), nothing else */
    hub_input_rate_t rate;
    hub_input_event_t in;       /* ev HUB_INPUT_EV_NONE (and not is_rate): a slow block */
    uint32_t slow_us;           /* slow block: its processing time and the parts of it */
    uint32_t slow_in_us;
    uint32_t slow_route_us;
    uint32_t slow_tap_us;
    uint32_t slow_more;         /* slow blocks before this one that were not posted (rate limit) */
    uint32_t slow_trim_us;      /* stall (2026-10-08): the trim's share of slow_in_us, the delay line, */
    uint32_t slow_delay_us;     /* the slowest tap callback and its kind, the cause; */
    uint32_t slow_tap_max_us;
    uint8_t slow_tap_kind;
    uint8_t slow_cause;
    bool slow_new_max;          /* the slowest block since start */
    bool is_behind;             /* a second behind real time (nothing else) */
    uint16_t behind_blocks;     /* its blocks */
    uint8_t behind_load;        /* its load, % */
    uint32_t behind_s;          /* such seconds since start */
    bool is_lean;               /* lean mode went on or off (nothing else; behind_blocks/load: the second) */
    bool lean_on;
    bool lean_stereo;           /* pair-cost2: on for the stereo pairs (lean_on), or off as they stopped (!lean_on) */
    bool is_jobs;               /* job timers: a 10 s window closed into s_jobs_pub (nothing else) */
    bool is_tdm;                /* s31tdm: a 5 s TDM level window closed into s_tdm_pub (nothing else) */
    bool is_cost;               /* cost line: a 10 s window closed into s_cost_pub (nothing else) */
    bool is_pause;              /* tdm-pause: a bus stopped (pause_restart false) or started again (nothing else) */
    bool pause_restart;
    uint8_t pause_bus;
    uint32_t pause_ms;          /* stop: the gap asked; restart: the gap it had */
    uint32_t pause_n;           /* restart: the bus's pauses so far */
    int32_t pause_ws_edges;     /* restart, bus A: WS edges counted in the gap (0: the clock stopped); -1 not counted */
    int32_t pause_err;          /* esp_err_t of the driver calls */
} hub_event_t;

/* s31tdm (the end of this file): the 5 s TDM lines, their window, and the UART console. */
static void tdm_log(const char *late);
static void tdm_read(hub_tdm_meter_t *m, uint32_t *windows);
static void lat_est(uint32_t out[AUDIO_HUB_PATHS]); /* presentation time (below): the paths' latency estimates */
#if TDM_CONSOLE_ON
static void tdm_console_start(void);
#endif

#define HUB_EVENTS          16
#define SLOW_BLOCK_US       5000    /* one block period: the DMA's cushion shrank */
/* the queued blocks but one (10 ms with 3; dma-cushion: 5 ms more a block): slower, the buses may carry silence */
#define DMA_CUSHION_US      ((DMA_BLOCKS - 1) * 5000)
#define SLOW_POST_EVERY_US  1000000

static QueueHandle_t s_events;
static atomic_uint s_events_lost;

static void post_event(const hub_event_t *e)
{
    if (s_events == NULL || xQueueSend(s_events, e, 0) != pdTRUE) {
        atomic_fetch_add_explicit(&s_events_lost, 1, memory_order_relaxed);
    }
}

/* Outside h: audio_hub_start() clears h, and taps may be registered before it. */
typedef struct {
    atomic_bool claimed;              /* slot taken by a registration (any task) */
    _Atomic(audio_hub_tap_fn) fn;     /* published after ctx */
    void *ctx;
    atomic_bool idle;                 /* tap-idle: not called (raw taps only: audio_hub_tap_set_idle()) */
} tap_slot_t;

static tap_slot_t s_tap[AUDIO_HUB_MAX_TAPS];
static tap_slot_t s_feed_tap[AUDIO_HUB_MAX_FEED_TAPS];
static tap_slot_t s_local_tap[AUDIO_HUB_MAX_LOCAL_TAPS];
static tap_slot_t s_stream_tap[AUDIO_HUB_MAX_STREAM_TAPS];
static tap_slot_t s_local_stream_tap[AUDIO_HUB_MAX_LOCAL_STREAM_TAPS];

/* wide16 (2026-10-07): the wide stream taps (32-bit, 16 wide) and their block (PSRAM, taken at start). */
typedef struct {
    atomic_bool claimed;
    _Atomic(audio_hub_tap32_fn) fn;
    void *ctx;
} tap32_slot_t;

static tap32_slot_t s_wide_tap[AUDIO_HUB_MAX_WIDE_STREAM_TAPS];
static int32_t *s_wide; /* BLOCK_FRAMES * AUDIO_HUB_WIDE_STREAM_CHANNELS; NULL = no PSRAM: wide taps get nothing */

/* stereo (2026-10-29, ADR-0036): the pair taps (32-bit, two channels a feed) and their block (PSRAM, taken by the first
 * registration, never freed). s_pairs_block: the pairs route_wide() rendered in this block for feed_taps(), or NULL. */
static tap32_slot_t s_pair_tap[AUDIO_HUB_MAX_PAIR_TAPS];
static _Atomic(int32_t *) s_pairs_buf; /* BLOCK_FRAMES * AUDIO_HUB_PAIR_CHANNELS_MAX */
static int32_t *s_pairs_block;
static uint8_t s_pairs_channels;       /* 2 x router_feeds() of this block's pairs */

/* stereo phone streams (2026-10-30, ADR-0036 S2): the stereo stream taps and their wider block (PSRAM, taken by the first
 * registration on the wide path, never freed). s_stereo_feeds: the stream channels whose pairs route_wide() rendered in
 * this block (0 = the stereo taps get the wide block; on s31tdm channel 2 + j can be bus A slot 2 + j's pair),
 * s_stereo_channels the block's width. */
static tap32_slot_t s_stereo_tap[AUDIO_HUB_MAX_STEREO_STREAM_TAPS];
static _Atomic(int32_t *) s_stereo_buf; /* BLOCK_FRAMES * STEREO_BUF_CHANNELS: the block, then the pair scratch */
/* stereo-cost (2026-10-31): route_wide() has the router render the stereo feeds' pairs compactly (2 x feeds a frame) into
 * the scratch after the block, and feed_taps() packs the 16 channels and the pairs into the block in one sequential pass.
 * Rendered straight into the block (16 + 2 x feeds a frame, in PSRAM) every sample started a new cache line: the first
 * pair cost about 0.4 ms a block on the kit (bench M1 2026-10-31). */
#define STEREO_BUF_CHANNELS (AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX + 2 * AUDIO_HUB_STEREO_PAIRS_MAX)
#define STEREO_SCRATCH(buf) ((buf) + (size_t)BLOCK_FRAMES * AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX)
static atomic_uint s_stereo_feeds;
static uint8_t s_stereo_channels;
static uint8_t s_stereo_order[AUDIO_HUB_WIDE_STREAM_CHANNELS]; /* hub_feed_stereo_order(): the scratch pair of pair j */
/* stereo-src (2026-10-31, bench m1r8E): the compact scratch is a second PSRAM block, and packing from it filled the
 * block's lines and read the scratch's back (8 pairs: pack 481 us against 125 before, router -107 us). When the pairs
 * are plain copies of the input (router_process_stereo_src()), feed_taps() copies them from s_w.in (internal RAM)
 * itself: s_stereo_src holds their input channels in stream-channel order; the scratch only in a crossfade or an
 * override. */
static bool s_stereo_rows;
static uint8_t s_stereo_src[2 * AUDIO_HUB_STEREO_PAIRS_MAX];

/* Audio clock (clock-check 2026-09-28, docs/runbooks/p4-audio-clock.md): the candidates, the boot probe
 * that picks one, and the once-a-minute check. */
#define CLK_PROBE_SETTLE_MS  20
#define CLK_PROBE_MS         200     /* 40 blocks: +-20 us of stamp jitter = +-100 ppm, vs 500 to pass */
#define CLK_CHECK_PERIOD_MS  60000
#define CLK_WS_PCNT_LIMIT    30000   /* PCNT high limit; the driver accumulates past it */
#define CLK_STEP_TOL_EDGES   1000    /* clk_check_step_offset(): whole steps within this many edges */
/* The first minute window starts this long after the monitor task starts. The boot probe ends by
 * switching bus 0 to the chosen clock (disable, reconfigure, enable) and bus 1 starts just before:
 * the last end-of-block stamp at that point is older than the pause, so a window from it counts the
 * pause as time without frames. Bench L1b: clock check 1 read -81 ppm (4.9 ms = one block short in a
 * minute) on two boots, the wire (read later) +0, every later check +0. */
#define CLK_CHECK_SETTLE_MS  100

typedef struct {
    i2s_clock_src_t src;
    i2s_mclk_multiple_t mclk;
    const char *name;
} clk_plan_t;

static const clk_plan_t s_plan[AUDIO_HUB_CLK_COUNT] = {
    [AUDIO_HUB_CLK_NONE] = {I2S_CLK_SRC_APLL, I2S_MCLK_MULTIPLE_256, "none"},
    [AUDIO_HUB_CLK_APLL] = {I2S_CLK_SRC_APLL, I2S_MCLK_MULTIPLE_256, "APLL 256 fs"},
    [AUDIO_HUB_CLK_XTAL] = {I2S_CLK_SRC_XTAL, I2S_MCLK_MULTIPLE_256, "XTAL 256 fs"},
    [AUDIO_HUB_CLK_APLL_384] = {I2S_CLK_SRC_APLL, I2S_MCLK_MULTIPLE_384, "APLL 384 fs"},
};

/* Probe order = preference order of CONFIG_AUDIO_HUB_CLK_AUTO: the APLL first (the design: an integer
 * MCLK divider, no fractional jitter), then the crystal (exact on paper, no APLL), then the APLL with
 * other coefficients (tells an APLL fraction problem from an I2S divider problem). */
static const audio_hub_clk_t s_probe_order[] = {AUDIO_HUB_CLK_APLL, AUDIO_HUB_CLK_XTAL, AUDIO_HUB_CLK_APLL_384};
#define CLK_PROBES ((int)(sizeof s_probe_order / sizeof s_probe_order[0]))

/* End-of-block interrupts of bus 0: count, and esp_timer time of the last one. Outside h (ISR data). */
static struct {
    portMUX_TYPE lock;
    uint32_t blocks;
    int64_t t_us;
} s_eof = {.lock = portMUX_INITIALIZER_UNLOCKED};

static pcnt_unit_handle_t s_ws_pcnt; /* WS edges of bus 0; NULL when they cannot be counted */
static int s_ws_last;                /* its count at the last ws_take() (never cleared, see there) */

static int16_t s_in[BLOCK_FRAMES * MAX_IN_CH];
static int16_t s_bus[ROUTER_BUSES][BLOCK_FRAMES * BUS_CH];
static int16_t s_phone[BLOCK_FRAMES * ROUTER_PHONE_FEEDS];       /* the router's phone feeds */
static int16_t s_feed[BLOCK_FRAMES * AUDIO_HUB_FEED_CHANNELS];
static int16_t s_stream[BLOCK_FRAMES * AUDIO_HUB_STREAM_CHANNELS]; /* the four outputs + the phone feeds */
static int16_t s_dly[BLOCK_FRAMES * DL_CH];                        /* a reader's block of the delay line */

/* wide16: the wide path's blocks (PSRAM, taken once at start; NULL in the other builds) */
static struct {
    int32_t *in;                                /* BLOCK_FRAMES x 16 USB channels */
    int32_t *bus[ROUTER_BUSES];                 /* BLOCK_FRAMES x 2 */
    int32_t *phone;                             /* BLOCK_FRAMES x 12 phone feeds */
    int16_t *in16;                              /* the raw taps' 16-bit copy of in */
} s_w;

/* stall (2026-10-08): the wide path's blocks go to internal RAM when at least WIDE_INTERNAL_RESERVE
 * stays free after them, else to PSRAM as before. The router reads them channel by channel, one cache line per
 * sample: from PSRAM, with the encoders on the other core sharing the cache, the 16-wide router took 2.5-3.8 ms of
 * every 5 ms block on the kit (docs/research/p4-audio-stall-2026-10-08.md). The headless build (noui) has about
 * 200 KB internal free at this point, the touchscreen build about 45 KB (PSRAM there). */
#define WIDE_BYTES             ((size_t)BLOCK_FRAMES * (ROUTER_MAX_IN_CH_ALL * 4 + 2 * BUS_CH * 4 + ROUTER_PHONE_FEEDS_ALL * 4 +                                                         ROUTER_MAX_IN_CH_ALL * 2))
#define WIDE_INTERNAL_RESERVE  (96 * 1024)

static bool s_w_internal; /* where wide_alloc() put the blocks (for the boot line) */

static void wide_free(void)
{
    heap_caps_free(s_w.in);
    heap_caps_free(s_w.bus[0]);
    heap_caps_free(s_w.bus[1]);
    heap_caps_free(s_w.phone);
    heap_caps_free(s_w.in16);
    memset(&s_w, 0, sizeof s_w);
}

static bool wide_alloc_caps(uint32_t caps)
{
    s_w.in = heap_caps_calloc((size_t)BLOCK_FRAMES * ROUTER_MAX_IN_CH_ALL, sizeof(int32_t), caps);
    s_w.bus[0] = heap_caps_calloc((size_t)BLOCK_FRAMES * BUS_CH, sizeof(int32_t), caps);
    s_w.bus[1] = heap_caps_calloc((size_t)BLOCK_FRAMES * BUS_CH, sizeof(int32_t), caps);
    s_w.phone = heap_caps_calloc((size_t)BLOCK_FRAMES * ROUTER_PHONE_FEEDS_ALL, sizeof(int32_t), caps);
    s_w.in16 = heap_caps_calloc((size_t)BLOCK_FRAMES * ROUTER_MAX_IN_CH_ALL, sizeof(int16_t), caps);
    if (s_w.in && s_w.bus[0] && s_w.bus[1] && s_w.phone && s_w.in16) {
        return true;
    }
    wide_free();
    return false;
}

/* Internal RAM for size bytes if WIDE_INTERNAL_RESERVE stays free after them. */
static bool internal_fits(size_t size)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= size + WIDE_INTERNAL_RESERVE &&
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= size;
}

static bool wide_alloc(void)
{
    if (s_w.in != NULL) {
        return true;
    }
    s_w_internal = internal_fits(WIDE_BYTES) && wide_alloc_caps(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return s_w_internal || wide_alloc_caps(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* The USB FIFO in the input's frames (h.in.frame_bytes): 16 x 4 bytes on the wide path. */
static size_t in_available(void)
{
    if (h.wide) {
#if WIDE_READ24
        return usb_audio_available_s32();
#else
        return usb_audio_available() / ((size_t)h.nar_ch * sizeof(int16_t)) * h.in.frame_bytes;
#endif
    }
    return usb_audio_available();
}

/* Read len bytes of whole input frames into dst; returns the bytes read. */
static size_t in_read(void *dst, size_t len)
{
    if (h.wide) {
#if WIDE_READ24
        return usb_audio_read_s32(dst, len);
#else
        const size_t nar = (size_t)h.nar_ch * sizeof(int16_t);
        size_t n = usb_audio_read(dst, len / h.in.frame_bytes * nar) / nar;
        hub_input_widen16(dst, (uint32_t)n, h.nar_ch, h.in_ch);
        return n * h.in.frame_bytes;
#endif
    }
    return usb_audio_read(dst, len);
}

/* ------------------------------------------------------------------------- */
/* Job timers (bench only, CONFIG_AUDIO_HUB_JOB_TIMERS)                       */
/* ------------------------------------------------------------------------- */

#if JOBS_ON
#define JOBS_CORE0_TASKS 8  /* distinct tasks the tick can count over a window */
#define JOBS_SLOW_TASKS  4  /* ... during the slowest block */
#define JOBS_SAMPLES     64 /* the ring of the last tick samples (64 ms) */
_Static_assert((JOBS_SAMPLES & (JOBS_SAMPLES - 1)) == 0, "a power of two");

typedef struct {
    TaskHandle_t task;
    uint32_t ticks;
} jobs_task_count_t;

typedef struct {
    jobs_task_count_t seen[JOBS_SLOW_TASKS];
    uint32_t ticks;
    uint32_t more; /* ticks on tasks beyond the table */
} jobs_slow_t;

/* What core 0's 1 ms tick found running: written by the tick hook (core 0's tick interrupt), read and reset
 * by the audio task (core 0 too: the hook preempts it and never runs beside it). */
static struct {
    jobs_task_count_t seen[JOBS_CORE0_TASKS]; /* the window's table */
    uint32_t ticks;
    uint32_t more;
    TaskHandle_t ring[JOBS_SAMPLES];           /* the last samples */
    uint32_t ring_w;                           /* samples since boot */
} s_core0;

static hub_jobs_t s_jobs;              /* audio task only */
static uint32_t s_jobs_ring_at_block;  /* s_core0.ring_w at the block's start and before its I2S writes */
static uint32_t s_jobs_ring_at_write;
static jobs_slow_t s_jobs_slow;        /* the ticks during the window's slowest block so far */

/* The closed window for the monitor task, under a sequence count (odd while the audio task writes). */
static struct {
    atomic_uint seq;
    hub_jobs_window_t win;
    jobs_task_count_t seen[JOBS_CORE0_TASKS];
    uint32_t ticks;
    uint32_t more;
    jobs_slow_t slow;
    uint32_t read_ns; /* one esp_timer_get_time() call, measured at the close */
} s_jobs_pub;

/* The tick hook: core 0's tick interrupt, every 1 ms (CONFIG_FREERTOS_HZ 1000). In IRAM: it runs while a
 * flash write has the cache off. */
static IRAM_ATTR void jobs_core0_tick(void)
{
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(0);
    s_core0.ring[s_core0.ring_w & (JOBS_SAMPLES - 1)] = t;
    s_core0.ring_w++;
    s_core0.ticks++;
    for (int i = 0; i < JOBS_CORE0_TASKS; i++) {
        if (s_core0.seen[i].task == t) {
            s_core0.seen[i].ticks++;
            return;
        }
        if (s_core0.seen[i].task == NULL) {
            s_core0.seen[i].task = t;
            s_core0.seen[i].ticks = 1;
            return;
        }
    }
    s_core0.more++;
}

/* Audio task, when the block just folded is the window's slowest so far: the tick samples during its
 * processing (from its start to its I2S writes) into s_jobs_slow. */
static void jobs_core0_note(void)
{
    const uint32_t to = s_jobs_ring_at_write;
    uint32_t from = s_jobs_ring_at_block;
    if (to - from > JOBS_SAMPLES) {
        from = to - JOBS_SAMPLES;
    }
    memset(&s_jobs_slow, 0, sizeof s_jobs_slow);
    for (uint32_t i = from; i != to; i++) {
        TaskHandle_t t = s_core0.ring[i & (JOBS_SAMPLES - 1)];
        s_jobs_slow.ticks++;
        int k;
        for (k = 0; k < JOBS_SLOW_TASKS; k++) {
            if (s_jobs_slow.seen[k].task == t) {
                s_jobs_slow.seen[k].ticks++;
                break;
            }
            if (s_jobs_slow.seen[k].task == NULL) {
                s_jobs_slow.seen[k].task = t;
                s_jobs_slow.seen[k].ticks = 1;
                break;
            }
        }
        if (k == JOBS_SLOW_TASKS) {
            s_jobs_slow.more++;
        }
    }
}

/* Audio task, at a window's close: the rest of the report next to the window hub_jobs closed into
 * s_jobs_pub.win (the sequence count is already odd), then the count goes even. */
static void jobs_publish(uint32_t read_ns, unsigned seq)
{
    memcpy(s_jobs_pub.seen, s_core0.seen, sizeof s_jobs_pub.seen);
    s_jobs_pub.ticks = s_core0.ticks;
    s_jobs_pub.more = s_core0.more;
    memset(s_core0.seen, 0, sizeof s_core0.seen); /* the tick may land inside this reset: a sample lost, bench */
    s_core0.ticks = 0;
    s_core0.more = 0;
    s_jobs_pub.slow = s_jobs_slow;
    s_jobs_pub.read_ns = read_ns;
    atomic_store_explicit(&s_jobs_pub.seq, seq + 2, memory_order_release);
}

/* Audio task, after the block's last mark: fold the block; at a window's close measure one timer read, publish
 * and tell the monitor; then time this accounting itself into HUB_JOB_SELF (its two timer reads included). */
static void jobs_block_end(void)
{
    const int64_t now = esp_timer_get_time();
    const bool closing = now - s_jobs.win_start_us >= HUB_JOBS_WINDOW_US;
    unsigned seq = 0;
    if (closing) {
        seq = atomic_load_explicit(&s_jobs_pub.seq, memory_order_relaxed);
        atomic_store_explicit(&s_jobs_pub.seq, seq + 1, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
    }
    bool slowest = false;
    const bool closed = hub_jobs_block_end(&s_jobs, now, &slowest, &s_jobs_pub.win);
    if (slowest) {
        jobs_core0_note();
    }
    if (closed) {
        /* the cost of one timer read: 64 back to back, once per window */
        const int64_t a = esp_timer_get_time();
        for (int i = 0; i < 63; i++) {
            (void)esp_timer_get_time();
        }
        const int64_t b = esp_timer_get_time();
        jobs_publish((uint32_t)((b - a) * 1000 / 64), seq);
        hub_event_t e = {.t_us = now, .is_jobs = true};
        post_event(&e);
    } else if (closing) {
        atomic_store_explicit(&s_jobs_pub.seq, seq + 2, memory_order_release); /* cannot happen: same test */
    }
    hub_jobs_add(&s_jobs, HUB_JOB_SELF, (uint32_t)(esp_timer_get_time() - now));
}

/* Monitor task: the published window, copied under the sequence count. */
static struct {
    hub_jobs_window_t win;
    jobs_task_count_t seen[JOBS_CORE0_TASKS];
    uint32_t ticks;
    uint32_t more;
    jobs_slow_t slow;
    uint32_t read_ns;
} s_jobs_mon;

static bool jobs_take(void)
{
    for (int tries = 0; tries < 8; tries++) {
        unsigned s0 = atomic_load_explicit(&s_jobs_pub.seq, memory_order_acquire);
        if (s0 & 1u) {
            vTaskDelay(1);
            continue;
        }
        s_jobs_mon.win = s_jobs_pub.win;
        memcpy(s_jobs_mon.seen, s_jobs_pub.seen, sizeof s_jobs_mon.seen);
        s_jobs_mon.ticks = s_jobs_pub.ticks;
        s_jobs_mon.more = s_jobs_pub.more;
        s_jobs_mon.slow = s_jobs_pub.slow;
        s_jobs_mon.read_ns = s_jobs_pub.read_ns;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s_jobs_pub.seq, memory_order_relaxed) == s0) {
            return true;
        }
    }
    return false;
}

static char s_jobs_line[360]; /* monitor task only; our kit-log recorder cuts lines at about 400 chars */

/* Advance the line's length by snprintf's result, never past the buffer (a cut line, not a write past it). */
static void jobs_adv(size_t *len, int k)
{
    if (k > 0) {
        *len += (size_t)k;
        if (*len >= sizeof s_jobs_line) {
            *len = sizeof s_jobs_line - 1;
        }
    }
}

/* Append one job: "name max/p99/avg" and, with runs over 1 ms, " [over1/over2/over4]". Jobs that never ran
 * (max 0) are left out. */
static void jobs_fmt_job(size_t *len, const hub_jobs_window_t *w, hub_job_t job)
{
    const hub_job_stat_t *st = &w->job[job];
    if (st->n == 0 || st->max_us == 0 || *len >= sizeof s_jobs_line) {
        return;
    }
    const uint32_t p99 = hub_jobs_p99_us(st);
    int n = snprintf(s_jobs_line + *len, sizeof s_jobs_line - *len, " %s %" PRIu32 "/%" PRIu32 "/%" PRIu32,
                     hub_job_name(job), st->max_us, p99, st->sum_us / st->n);
    jobs_adv(len, n);
    if (st->over1 && *len < sizeof s_jobs_line) {
        n = snprintf(s_jobs_line + *len, sizeof s_jobs_line - *len, " [%" PRIu32 "/%" PRIu32 "/%" PRIu32 "]",
                     st->over1, st->over2, st->over4);
        jobs_adv(len, n);
    }
}

static void jobs_line(const hub_jobs_window_t *w, const char *group, const hub_job_t *jobs, int n)
{
    size_t len = 0;
    int k = snprintf(s_jobs_line, sizeof s_jobs_line, "jobs #%" PRIu32 " %s:", w->seq, group);
    len = k > 0 ? (size_t)k : 0;
    for (int i = 0; i < n; i++) {
        jobs_fmt_job(&len, w, jobs[i]);
    }
    ESP_LOGI(TAG, "%s", s_jobs_line);
}

static void jobs_fmt_tasks(size_t *len, const jobs_task_count_t *seen, int n, uint32_t total, uint32_t more)
{
    for (int i = 0; i < n && seen[i].task != NULL && *len < sizeof s_jobs_line; i++) {
        int k;
        if (total >= 100) {
            k = snprintf(s_jobs_line + *len, sizeof s_jobs_line - *len, "%s%s %" PRIu32 " (%" PRIu32 " %%)",
                         i ? ", " : "", pcTaskGetName(seen[i].task), seen[i].ticks, seen[i].ticks * 100 / total);
        } else {
            k = snprintf(s_jobs_line + *len, sizeof s_jobs_line - *len, "%s%s %" PRIu32, i ? ", " : "",
                         pcTaskGetName(seen[i].task), seen[i].ticks);
        }
        jobs_adv(len, k);
    }
    if (more && *len < sizeof s_jobs_line) {
        int k = snprintf(s_jobs_line + *len, sizeof s_jobs_line - *len, ", %" PRIu32 " on other tasks", more);
        jobs_adv(len, k);
    }
}

/* The report: six lines per window, each under 360 characters. */
static void jobs_log(void)
{
    if (!jobs_take()) {
        ESP_LOGW(TAG, "jobs: the report could not be copied (the audio task kept writing it)");
        return;
    }
    const hub_jobs_window_t *w = &s_jobs_mon.win;
    if (w->blocks == 0) {
        return;
    }
    static const hub_job_t input[] = {HUB_JOB_IN_DECIDE, HUB_JOB_IN_READ, HUB_JOB_IN_TRIM, HUB_JOB_IN_FIX,
                                      HUB_JOB_IN_FB};
    static const hub_job_t route[] = {HUB_JOB_ROUTER,    HUB_JOB_NARROW,    HUB_JOB_RAW16,    HUB_JOB_TAP_RAW,
                                      HUB_JOB_PRES_TAKE, HUB_JOB_PACK_FEED, HUB_JOB_TAP_FEED, HUB_JOB_TAP_LOCAL};
    static const hub_job_t streams[] = {HUB_JOB_PACK_STREAM, HUB_JOB_TAP_STREAM, HUB_JOB_TAP_LSTREAM,
                                        HUB_JOB_PACK_WIDE,   HUB_JOB_TAP_WIDE,   HUB_JOB_DELAY,
                                        HUB_JOB_TDM,         HUB_JOB_WATCHDOG};
    static const hub_job_t pacing[] = {HUB_JOB_I2S_WRITE, HUB_JOB_IN_LEVEL, HUB_JOB_AFTER, HUB_JOB_SELF};
    ESP_LOGI(TAG, "jobs #%" PRIu32 ": %" PRIu32 " blocks in %" PRIu32 ".%" PRIu32 " s; per job max/p99/avg us, "
                  "[runs over 1/2/4 ms]; the slowest block %" PRIu32 " us was block %" PRIu32 " at +%" PRIu32
                  ".%" PRIu32 " s (docs/runbooks/p4-audio-jobs.md)",
             w->seq, w->blocks, w->span_us / 1000000, (w->span_us / 100000) % 10, w->slow_us, w->slow_index,
             w->slow_at_ms / 1000, (w->slow_at_ms / 100) % 10);
    jobs_line(w, "input", input, sizeof input / sizeof input[0]);
    jobs_line(w, "router+taps", route, sizeof route / sizeof route[0]);
    jobs_line(w, "streams+delay", streams, sizeof streams / sizeof streams[0]);
    jobs_line(w, "pacing", pacing, sizeof pacing / sizeof pacing[0]);
    /* the slowest block's parts and what the tick found on core 0 during them */
    size_t len = 0;
    int k = snprintf(s_jobs_line, sizeof s_jobs_line, "jobs #%" PRIu32 " slowest block %" PRIu32 " us:", w->seq,
                     w->slow_us);
    len = k > 0 ? (size_t)k : 0;
    for (int j = 0; j < HUB_JOB_COUNT && len < sizeof s_jobs_line; j++) {
        if (w->slow_job_us[j] == 0 || j == HUB_JOB_SELF) {
            continue;
        }
        k = snprintf(s_jobs_line + len, sizeof s_jobs_line - len, " %s %" PRIu32, hub_job_name((hub_job_t)j),
                     w->slow_job_us[j]);
        jobs_adv(&len, k);
    }
    if (len < sizeof s_jobs_line) {
        k = snprintf(s_jobs_line + len, sizeof s_jobs_line - len, "; core 0's 1 ms ticks during it (%" PRIu32 "): ",
                     s_jobs_mon.slow.ticks);
        jobs_adv(&len, k);
    }
    jobs_fmt_tasks(&len, s_jobs_mon.slow.seen, JOBS_SLOW_TASKS, 0, s_jobs_mon.slow.more);
    ESP_LOGI(TAG, "%s", s_jobs_line);
    /* the measurement's own cost and the window's core 0 */
    const uint32_t reads = w->reads / w->blocks + 2;                /* the marks, plus block_end's two */
    const hub_job_stat_t *self = &w->job[HUB_JOB_SELF];
    const uint32_t self_avg = self->n ? self->sum_us / self->n : 0; /* includes its own two reads */
    const uint32_t cost_us = (reads - 2) * s_jobs_mon.read_ns / 1000 + self_avg;
    len = 0;
    k = snprintf(s_jobs_line, sizeof s_jobs_line,
                 "jobs #%" PRIu32 " cost: %" PRIu32 " timer reads a block x %" PRIu32 " ns + accounting avg %" PRIu32
                 " us (max %" PRIu32 ") = about %" PRIu32 " us a block (%" PRIu32 ".%" PRIu32 " %% of 5 ms); core 0 "
                 "by 1 ms ticks (%" PRIu32 "): ",
                 w->seq, reads, s_jobs_mon.read_ns, self_avg, self->max_us, cost_us, cost_us / 50,
                 (cost_us * 10 / 50) % 10, s_jobs_mon.ticks);
    len = k > 0 ? (size_t)k : 0;
    jobs_fmt_tasks(&len, s_jobs_mon.seen, JOBS_CORE0_TASKS, s_jobs_mon.ticks, s_jobs_mon.more);
    ESP_LOGI(TAG, "%s", s_jobs_line);
}

static void jobs_start(void)
{
    static bool hooked;
    hub_jobs_init(&s_jobs);
    memset(&s_core0, 0, sizeof s_core0);
    memset(&s_jobs_slow, 0, sizeof s_jobs_slow);
    if (!hooked) {
        hooked = esp_register_freertos_tick_hook_for_cpu(jobs_core0_tick, 0) == ESP_OK;
    }
    ESP_LOGW(TAG, "job timers on (bench build, never a show build): one 'jobs' report every 10 s, %s",
             hooked ? "core 0 sampled by its 1 ms tick" : "no tick hook (core 0 not sampled)");
}
#endif /* JOBS_ON */

/* ------------------------------------------------------------------------- */
/* Cost line (CONFIG_AUDIO_HUB_TAP_COST; s31tdm bench)                        */
/* ------------------------------------------------------------------------- */

#if COST_ON
static hub_cost_t s_cost; /* audio task only */

/* The closed window for the monitor task, under a sequence count (odd while the audio task writes). */
static struct {
    atomic_uint seq;
    hub_cost_window_t win;
} s_cost_pub;

/* Audio task, after the block's last mark. */
static void cost_block_end(void)
{
    unsigned seq = atomic_load_explicit(&s_cost_pub.seq, memory_order_relaxed);
    if (hub_cost_closes(&s_cost)) { /* into s_cost_pub, under the count */
        atomic_store_explicit(&s_cost_pub.seq, seq + 1, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
        (void)hub_cost_end(&s_cost, &s_cost_pub.win);
        atomic_store_explicit(&s_cost_pub.seq, seq + 2, memory_order_release);
        hub_event_t e = {.t_us = esp_timer_get_time(), .is_cost = true};
        post_event(&e);
    } else {
        (void)hub_cost_end(&s_cost, NULL);
    }
}

static hub_cost_window_t s_cost_mon; /* monitor task only */
static char s_cost_line[360];        /* our kit-log recorder cuts lines at about 400 chars */

static bool cost_take(void)
{
    for (int tries = 0; tries < 8; tries++) {
        unsigned s0 = atomic_load_explicit(&s_cost_pub.seq, memory_order_acquire);
        if (s0 & 1u) {
            vTaskDelay(1);
            continue;
        }
        s_cost_mon = s_cost_pub.win;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s_cost_pub.seq, memory_order_relaxed) == s0) {
            return true;
        }
    }
    return false;
}

static void cost_adv(size_t *len, int k)
{
    if (k > 0) {
        *len += (size_t)k;
        if (*len >= sizeof s_cost_line) {
            *len = sizeof s_cost_line - 1;
        }
    }
}

/* " name avg/max" in us; a job that never ran is left out. */
static void cost_fmt(size_t *len, const char *name, const hub_cost_stat_t *st, uint32_t mhz)
{
    if (st->n == 0 || *len >= sizeof s_cost_line) {
        return;
    }
    int k = snprintf(s_cost_line + *len, sizeof s_cost_line - *len, " %s %" PRIu32 "/%" PRIu32, name,
                     hub_cost_avg_us(st, mhz), hub_cost_us(st->max, mhz));
    cost_adv(len, k);
}

/* Two lines a window: the taps and delay-line parts with their jobs (what the slow-block line calls "taps"), then the
 * rest of the block. Per job "avg/max" in us over the blocks it ran in; a part's max is that of one block. */
static void cost_log(void)
{
    if (!cost_take()) {
        ESP_LOGW(TAG, "cost: the window could not be copied (the audio task kept writing it)");
        return;
    }
    const hub_cost_window_t *w = &s_cost_mon;
    const uint32_t mhz = (uint32_t)(esp_clk_cpu_freq() / 1000000);
    if (w->blocks == 0 || mhz == 0) {
        return;
    }
    size_t len = 0;
    int k = snprintf(s_cost_line, sizeof s_cost_line, "cost #%" PRIu32 " (%" PRIu32 " blocks, us avg/max):", w->seq,
                     w->blocks);
    cost_adv(&len, k);
    cost_fmt(&len, "TAPS", &w->group[HUB_COST_TAPS], mhz);
    k = snprintf(s_cost_line + len, sizeof s_cost_line - len, " =");
    cost_adv(&len, k);
    for (int j = 0; j < HUB_JOB_COUNT; j++) {
        if (hub_cost_group_of((hub_job_t)j) == HUB_COST_TAPS) {
            cost_fmt(&len, hub_job_name((hub_job_t)j), &w->job[j], mhz);
        }
    }
    k = snprintf(s_cost_line + len, sizeof s_cost_line - len, ";");
    cost_adv(&len, k);
    cost_fmt(&len, "DELAY", &w->group[HUB_COST_DELAY], mhz);
    k = snprintf(s_cost_line + len, sizeof s_cost_line - len, " =");
    cost_adv(&len, k);
    cost_fmt(&len, hub_job_name(HUB_JOB_DELAY), &w->job[HUB_JOB_DELAY], mhz);
    cost_fmt(&len, hub_job_name(HUB_JOB_TDM), &w->job[HUB_JOB_TDM], mhz);
    ESP_LOGI(TAG, "%s", s_cost_line);
    len = 0;
    k = snprintf(s_cost_line, sizeof s_cost_line, "cost #%" PRIu32 " block:", w->seq);
    cost_adv(&len, k);
    cost_fmt(&len, "BLOCK", &w->group[HUB_COST_BLOCK], mhz);
    k = snprintf(s_cost_line + len, sizeof s_cost_line - len, " =");
    cost_adv(&len, k);
    for (int j = 0; j < HUB_JOB_COUNT; j++) {
        if (hub_cost_group_of((hub_job_t)j) == HUB_COST_BLOCK) {
            cost_fmt(&len, hub_job_name((hub_job_t)j), &w->job[j], mhz);
        }
    }
    k = snprintf(s_cost_line + len, sizeof s_cost_line - len, " + TAPS + DELAY; waiting:");
    cost_adv(&len, k);
    cost_fmt(&len, hub_job_name(HUB_JOB_I2S_WRITE), &w->job[HUB_JOB_I2S_WRITE], mhz);
    ESP_LOGI(TAG, "%s", s_cost_line);
}
#endif /* COST_ON */

/* ------------------------------------------------------------------------- */
/* USB feedback: hold the FIFO at the target level (hub_fb.c: P control + slow I) */
/* ------------------------------------------------------------------------- */

static void update_feedback(size_t fifo_bytes)
{
    float adj = hub_fb_update(&h.fb, (uint32_t)(fifo_bytes / h.in.frame_bytes),
                              h.in.target_bytes / h.in.frame_bytes);
    usb_audio_set_feedback_hz((double)RATE + (double)adj);
    h.st.fb_millihz = (int32_t)((float)RATE * 1000.0f + adj * 1000.0f);
}

/* ------------------------------------------------------------------------- */
/* Audio task                                                                 */
/* ------------------------------------------------------------------------- */

#if PAT_ON
/* ------------------------------------------------------------------------- */
/* hubpattern24: the 24-bit pattern on the router's outputs (bench only)     */
/* ------------------------------------------------------------------------- */

static hub_pattern_t s_pat;      /* audio task only */
static bool s_pat_on;            /* the check runs: the wide path is up and the identity route set (start) */
static uint32_t s_pat_cost_max;  /* audio task: the slowest check of a block, us */
static atomic_uint s_pat_maps_ignored; /* audio_hub_set_map() calls the variant did not play */

/* What pattern_log() prints, written by the audio task under a sequence count (odd while it writes). */
static struct {
    atomic_uint seq;
    uint32_t ok, bad, near, trunc16, jumps, silent, low_byte, restarts, cost_max_us;
    uint16_t mask;
    uint32_t bad_ch[HUB_PATTERN_OUTPUTS];
} s_pat_pub;

static void pattern_publish(void)
{
    const usb_pattern24_t *c = &s_pat.chk;
    unsigned seq = atomic_load_explicit(&s_pat_pub.seq, memory_order_relaxed);
    atomic_store_explicit(&s_pat_pub.seq, seq + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    s_pat_pub.ok = c->ok_frames;
    s_pat_pub.bad = c->bad_frames;
    s_pat_pub.near = c->near_frames;
    s_pat_pub.trunc16 = c->trunc16_frames;
    s_pat_pub.jumps = c->jumps;
    s_pat_pub.silent = c->silent_frames;
    s_pat_pub.low_byte = c->padded_frames;
    s_pat_pub.restarts = s_pat.restarts;
    s_pat_pub.cost_max_us = s_pat_cost_max;
    s_pat_pub.mask = c->bad_mask;
    memcpy(s_pat_pub.bad_ch, c->bad_ch, sizeof s_pat_pub.bad_ch);
    atomic_store_explicit(&s_pat_pub.seq, seq + 2, memory_order_release);
}

static void pattern_restart(void)
{
    if (s_pat_on) {
        hub_pattern_restart(&s_pat);
    }
}

/* The router's 32-bit outputs of this block, before hub_feed_s32_to_s16() (route_block()). */
static void pattern_block(void)
{
    if (!s_pat_on) {
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    hub_pattern_feed(&s_pat, s_w.bus[0], s_w.bus[1], s_w.phone, BLOCK_FRAMES);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > s_pat_cost_max) {
        s_pat_cost_max = us;
    }
    pattern_publish();
}

/* At start, after router_init(): the identity route for every output the wide path has. */
static void pattern_start(void)
{
    if (!h.wide) {
        ESP_LOGE(TAG, "hubpattern24 (bench): no wide path (no PSRAM for its blocks): no 24-bit check");
        return;
    }
    const unsigned outputs = hub_pattern_init(&s_pat, h.in_ch, h.phone_feeds);
    router_map_t m;
    hub_pattern_map(&m, outputs);
    if (!router_set_map(&h.router, &m)) {
        ESP_LOGE(TAG, "hubpattern24 (bench): the router refused the identity route: no 24-bit check");
        return;
    }
    s_pat_on = true;
    pattern_publish();
    ESP_LOGW(TAG, "hubpattern24 (bench): the laptop's 24-bit pattern checked on %u router outputs (32-bit, before the "
                  "16-bit cut): outputs 1-4 = the broadcasts (bus 0 L/R, bus 1 L/R) = USB 1-4, outputs 5-%u = phone "
                  "feeds 1-%u = USB 5-%u, each one channel at unity; control-task maps ignored; no trim, no feedback "
                  "boost, no concealment, no fades. Mask bit k = output k + 1. The S31 buses, phones and speaker "
                  "carry the pattern (loud noise)",
             outputs, outputs, outputs > ROUTER_OUTPUTS ? outputs - ROUTER_OUTPUTS : 0u, outputs);
}

/* One line every 5 s (monitor task). PASS (bench) = ok rising, bad 0 and low_byte 0 over the whole run. */
static void pattern_log(void)
{
    if (!s_pat_on) {
        return;
    }
    uint32_t ok = 0, bad = 0, near = 0, trunc16 = 0, jumps = 0, silent = 0, low = 0, restarts = 0, cost = 0;
    uint32_t bad_ch[HUB_PATTERN_OUTPUTS];
    uint16_t mask = 0;
    for (int tries = 0; tries < 100; tries++) {
        unsigned seq = atomic_load_explicit(&s_pat_pub.seq, memory_order_acquire);
        if (seq & 1u) {
            continue;
        }
        ok = s_pat_pub.ok;
        bad = s_pat_pub.bad;
        near = s_pat_pub.near;
        trunc16 = s_pat_pub.trunc16;
        jumps = s_pat_pub.jumps;
        silent = s_pat_pub.silent;
        low = s_pat_pub.low_byte;
        restarts = s_pat_pub.restarts;
        cost = s_pat_pub.cost_max_us;
        mask = s_pat_pub.mask;
        memcpy(bad_ch, s_pat_pub.bad_ch, sizeof bad_ch);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s_pat_pub.seq, memory_order_relaxed) == seq) {
            break;
        }
    }
    const char *verdict = bad || low ? "FAIL" : ok ? "pass so far" : "no pattern yet";
    ESP_LOGI(TAG, "hub pattern24 ok=%" PRIu32 " bad=%" PRIu32 " near=%" PRIu32 " jumps=%" PRIu32 " silent=%" PRIu32
                  " low_byte=%" PRIu32 " trunc16=%" PRIu32 " mask=0x%04x outputs=%u restarts=%" PRIu32
                  " maps_ignored=%u cost_max=%" PRIu32 "us: %s",
             ok, bad, near, jumps, silent, low, trunc16, (unsigned)mask, (unsigned)s_pat.outputs, restarts,
             atomic_load_explicit(&s_pat_maps_ignored, memory_order_relaxed), cost, verdict);
    if (mask) {
        char line[200] = "";
        size_t len = 0;
        for (unsigned k = 0; k < s_pat.outputs && len < sizeof line; k++) {
            if (bad_ch[k]) {
                int n = snprintf(line + len, sizeof line - len, " out%u=%" PRIu32, k + 1, bad_ch[k]);
                len += n > 0 ? (size_t)n : 0;
            }
        }
        ESP_LOGW(TAG, "hub pattern24 bad frames per output:%s", line);
    }
}
#endif

/* pair-cost2: the stereo stream tap sent pairs in the last block (route_wide() sets it each block). */
static bool stereo_pairs_sent(void)
{
    return atomic_load_explicit(&s_stereo_feeds, memory_order_relaxed) != 0;
}

/* The trim and the feedback hold the input less the task's lag: every profile (night-1101), or with stereo pairs. */
static bool pace_on(void)
{
    return PACE_ALL_ON || (STEREO_PACE_ON && stereo_pairs_sent());
}

/* One block of USB input into s_in (s_w.in on the wide path; silence where there is none); hub_input.c decides,
 * this reads. */
static void read_input(int64_t now_us)
{
    /* pair-cost2 (hub_input_lag()): the trim and the feedback hold the input less the task's lag (night-1101: every
     * profile with AUDIO_HUB_PACE_ALL); off, every decision is the one before */
    const bool lag_on = pace_on();
    hub_input_lag(&h.in, lag_on, lag_on ? hub_pace_lag_bytes(hub_pace_lag_us(&h.pace), RATE, h.in.frame_bytes) : 0u);
    hub_input_step_t s = hub_input_block(&h.in, usb_audio_streaming(), in_available());
    if (s.new_stream) {
        hub_fb_reset(&h.fb);
    }
    JT(IN_DECIDE);
    void *in = h.wide ? (void *)s_w.in : (void *)s_in;
    size_t got = s.read_bytes ? in_read(in, s.read_bytes) : 0;
    JT(IN_READ);
    uint32_t ch = h.in_ch;
    uint32_t frames = (uint32_t)(got / h.in.frame_bytes);
    uint32_t skipped = 0;
    h.trim_us = 0;
    if (s.skip_bytes && h.ahead && got == h.in.block_bytes) {
        /* Catch-up trim: the block crossfades into the audio skip frames ahead, which are taken too. */
        const int64_t t_trim = esp_timer_get_time();
        size_t skip = in_read(h.ahead, s.skip_bytes);
        skipped = (uint32_t)(skip / h.in.frame_bytes);
        if (skipped && h.wide) {
            hub_input_splice32(s_w.in, frames, h.ahead, skipped, ch);
        } else if (skipped) {
            hub_input_splice(s_in, frames, h.ahead, skipped, ch);
        }
        h.trim_us = (uint32_t)(esp_timer_get_time() - t_trim);
        JT(IN_TRIM);
    }
    hub_input_take_pos(&h.in, frames, skipped, &h.pos); /* the frames the FIFO gave, for audio_hub_block_pos() */
    /* A gap fades out and the audio after it fades in (1 ms each): a dip, not two hard steps. */
    uint32_t fade = frames < HUB_INPUT_FADE_FRAMES ? frames : HUB_INPUT_FADE_FRAMES;
#if PAT_ON
    if (s.new_stream) {
        pattern_restart();
    }
    fade = 0; /* hubpattern24: no fades, the router gets the samples as the USB read gave them (a gap: hard steps) */
#endif
    if (h.wide) {
        if (s.fade_in && fade) {
            hub_input_fade32(s_w.in, fade, ch, true);
        }
        if (s.fade_out && fade) {
            hub_input_fade32(s_w.in + (size_t)(frames - fade) * ch, fade, ch, false);
        }
    } else {
        if (s.fade_in && fade) {
            hub_input_fade(s_in, fade, ch, true);
        }
        if (s.fade_out && fade) {
            hub_input_fade(s_in + (size_t)(frames - fade) * ch, fade, ch, false);
        }
    }
    if (got < h.in.block_bytes) {
        memset((uint8_t *)in + got, 0, h.in.block_bytes - got);
    }
    JT(IN_FIX);
    if (s.update_feedback) {
        update_feedback(hub_input_less_lag(&h.in, in_available()));
    }
    if (s.event.ev != HUB_INPUT_EV_NONE) {
        hub_event_t e = {.t_us = now_us, .in = s.event};
        post_event(&e);
    }
    JT(IN_FB);
}

/* A block over 5 ms: one line a second at most, but always the slowest block since start once it is over the
 * DMA's 10 ms (the night of 2026-10-07/08 logged none of its 105 ms block: it fell inside the rate limit). */
static void note_slow_block(int64_t t0, int64_t t_end, const hub_stall_parts_t *p, bool new_max)
{
    const uint32_t us = (uint32_t)(t_end - t0);
    if (t_end - h.slow_posted_us < SLOW_POST_EVERY_US && !(new_max && us > DMA_CUSHION_US)) {
        h.slow_more++;
        return;
    }
    hub_event_t e = {
        .t_us = t0,
        .slow_us = us,
        .slow_in_us = p->in_us,
        .slow_route_us = p->route_us,
        .slow_tap_us = p->taps_us + p->delay_us,
        .slow_more = h.slow_more,
        .slow_trim_us = p->trim_us,
        .slow_delay_us = p->delay_us,
        .slow_tap_max_us = p->tap_max_us,
        .slow_tap_kind = p->tap_kind,
        .slow_cause = (uint8_t)hub_stall_cause(p),
        .slow_new_max = new_max,
    };
    post_event(&e);
    h.slow_posted_us = t_end;
    h.slow_more = 0;
}

/* The watchdog's records for audio_hub_get_stats(), under the sequence count. */
static void stall_publish(void)
{
    unsigned seq = atomic_load_explicit(&s_stall_pub.seq, memory_order_relaxed);
    atomic_store_explicit(&s_stall_pub.seq, seq + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    s_stall_pub.max = h.stall.max;
    s_stall_pub.recent = h.stall.recent;
    s_stall_pub.slow = h.stall.slow;
    s_stall_pub.late = h.stall.late;
    s_stall_pub.behind_s = h.stall.behind_s;
    s_stall_pub.held_max_us = h.stall.held_max_us;
    s_stall_pub.held_at_ms = h.stall.held_at_ms;
    s_stall_pub.blocks_per_s = h.stall.blocks_per_s;
    s_stall_pub.load_pct = h.stall.load_pct;
    s_stall_pub.lean = h.lean_set; /* the router's (pair-cost2: the watchdog's, or on for the stereo pairs) */
    s_stall_pub.lean_s = h.stall.lean_s;
    atomic_store_explicit(&s_stall_pub.seq, seq + 2, memory_order_release);
}

/* One block into the watchdog: records, the slow-block line, a line when a second fell behind real time (at
 * most one every 10 s; the count says how many). */
static void stall_block(int64_t t0, int64_t t_end, const hub_stall_parts_t *p)
{
    const uint32_t behind_before = h.stall.behind_s;
    const bool new_max = hub_stall_block(&h.stall, t0, p);
    const uint32_t us = (uint32_t)(t_end - t0);
    if (us > SLOW_BLOCK_US) {
        note_slow_block(t0, t_end, p, new_max);
    }
    if (h.stall.behind_s != behind_before && t_end - h.behind_posted_us >= 10 * SLOW_POST_EVERY_US) {
        hub_event_t e = {.t_us = t0,
                         .is_behind = true,
                         .behind_blocks = h.stall.blocks_per_s,
                         .behind_load = h.stall.load_pct,
                         .behind_s = h.stall.behind_s};
        post_event(&e);
        h.behind_posted_us = t_end;
    }
    /* pair-cost2: lean while the stereo stream tap sends pairs (AUDIO_HUB_STEREO_LEAN), else the watchdog's decision
     * alone (then lean_set follows h.stall.lean and this is the watchdog's lean_changed exactly) */
    const bool stereo = STEREO_LEAN_ON && stereo_pairs_sent() && !h.stall.lean;
    const bool lean = h.stall.lean || stereo;
    if (lean != h.lean_set) {
        router_set_lean(&h.router, lean);
        hub_event_t e = {.t_us = t0,
                         .is_lean = true,
                         .lean_on = lean,
                         .lean_stereo = lean ? stereo : h.lean_stereo,
                         .behind_blocks = h.stall.blocks_per_s,
                         .behind_load = h.stall.load_pct};
        post_event(&e);
        h.lean_set = lean;
    }
    h.lean_stereo = stereo;
    stall_publish();
}

/* A tap of these that is called this block: registered and not idle. */
static bool any_tap(tap_slot_t *slots, int n)
{
    for (int t = 0; t < n; t++) {
        if (atomic_load_explicit(&slots[t].fn, memory_order_acquire) != NULL &&
            !atomic_load_explicit(&slots[t].idle, memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

/* A tap callback's time, for the watchdog's slowest tap of the block. */
static void tap_timed(int64_t t_start, hub_tap_kind_t kind)
{
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t_start);
    h.tap_cb_us += us;
    if (us > h.tap_max_us) {
        h.tap_max_us = us;
        h.tap_kind = (uint8_t)kind;
    }
}

static void call_taps(tap_slot_t *slots, int n, const int16_t *frames, uint8_t channels, hub_tap_kind_t kind)
{
    for (int t = 0; t < n; t++) {
        audio_hub_tap_fn fn = atomic_load_explicit(&slots[t].fn, memory_order_acquire);
        if (fn && !atomic_load_explicit(&slots[t].idle, memory_order_relaxed)) {
            const int64_t t0 = esp_timer_get_time();
            fn(slots[t].ctx, frames, BLOCK_FRAMES, channels);
            tap_timed(t0, kind);
        }
    }
}

static bool any_tap32(tap32_slot_t *slots, int n)
{
    for (int t = 0; t < n; t++) {
        if (atomic_load_explicit(&slots[t].fn, memory_order_acquire) != NULL) {
            return true;
        }
    }
    return false;
}

static void call_taps32(tap32_slot_t *slots, int n, const int32_t *frames, uint8_t channels)
{
    for (int t = 0; t < n; t++) {
        audio_hub_tap32_fn fn = atomic_load_explicit(&slots[t].fn, memory_order_acquire);
        if (fn) {
            const int64_t t0 = esp_timer_get_time();
            fn(slots[t].ctx, frames, BLOCK_FRAMES, channels);
            tap_timed(t0, HUB_TAP_WIDE);
        }
    }
}

static void presentation_take(void);
static uint32_t line_latency_us(void); /* dac5122 */
static void fmt_ms(char *buf, size_t len, uint32_t us);
static void presentation_run(void);

/* The four outputs (bus 0 L/R, bus 1 L/R) as one 4-channel block, for the broadcast-feed taps and the
 * local-output taps, which get it undelayed while T is off; and with the phone feeds as the 8-channel stream
 * block (hub_feed.h), for the stream taps and the local stream taps while T is off. Each block is built only
 * when someone takes it: while T is on and no stream tap takes it, presentation_run() packs the stream feed
 * straight into the delay line instead (taps-cost 2026-10-26; h.stream_packed says which). */
static void feed_taps(void)
{
    bool local = !h.dl_on && any_tap(s_local_tap, AUDIO_HUB_MAX_LOCAL_TAPS);
    bool local8 = !h.dl_on && any_tap(s_local_stream_tap, AUDIO_HUB_MAX_LOCAL_STREAM_TAPS);
    if (local || any_tap(s_feed_tap, AUDIO_HUB_MAX_FEED_TAPS)) {
        hub_feed_pack_outputs(s_bus[0], s_bus[1], s_feed, BLOCK_FRAMES);
        JT(PACK_FEED);
        call_taps(s_feed_tap, AUDIO_HUB_MAX_FEED_TAPS, s_feed, AUDIO_HUB_FEED_CHANNELS, HUB_TAP_FEED);
        JT(TAP_FEED);
        if (local) {
            call_taps(s_local_tap, AUDIO_HUB_MAX_LOCAL_TAPS, s_feed, AUDIO_HUB_FEED_CHANNELS, HUB_TAP_LOCAL);
            JT(TAP_LOCAL);
        }
    }
    h.stream_packed = local8 || any_tap(s_stream_tap, AUDIO_HUB_MAX_STREAM_TAPS);
    if (h.stream_packed) {
        hub_feed_pack_streams(s_bus[0], s_bus[1], s_phone, s_stream, BLOCK_FRAMES);
        JT(PACK_STREAM);
        call_taps(s_stream_tap, AUDIO_HUB_MAX_STREAM_TAPS, s_stream, AUDIO_HUB_STREAM_CHANNELS, HUB_TAP_STREAM);
        JT(TAP_STREAM);
        if (local8) {
            call_taps(s_local_stream_tap, AUDIO_HUB_MAX_LOCAL_STREAM_TAPS, s_stream, AUDIO_HUB_STREAM_CHANNELS,
                      HUB_TAP_LOCAL_STREAM);
            JT(TAP_LSTREAM);
        }
    }
    /* stereo phone streams (2026-10-30): a stereo stream tap takes the wide block itself while no feed is stereo */
    const bool stereo_taps = s_wide && any_tap32(s_stereo_tap, AUDIO_HUB_MAX_STEREO_STREAM_TAPS);
    const bool stereo_pairs = stereo_taps && atomic_load_explicit(&s_stereo_feeds, memory_order_relaxed) != 0;
    const bool wide_taps = s_wide && any_tap32(s_wide_tap, AUDIO_HUB_MAX_WIDE_STREAM_TAPS);
    if (wide_taps || (stereo_taps && !stereo_pairs)) {
        if (h.wide) {
            hub_feed_pack_wide_s32(s_w.bus[0], s_w.bus[1], s_w.phone, h.phone_feeds, s_wide, BLOCK_FRAMES);
        } else {
            hub_feed_pack_wide_s16(s_bus[0], s_bus[1], s_phone, ROUTER_PHONE_FEEDS, s_wide, BLOCK_FRAMES);
        }
        JT(PACK_WIDE);
        call_taps32(s_wide_tap, AUDIO_HUB_MAX_WIDE_STREAM_TAPS, s_wide, AUDIO_HUB_WIDE_STREAM_CHANNELS);
        if (stereo_taps && !stereo_pairs) {
            call_taps32(s_stereo_tap, AUDIO_HUB_MAX_STEREO_STREAM_TAPS, s_wide, AUDIO_HUB_WIDE_STREAM_CHANNELS);
        }
        JT(TAP_WIDE);
    }
    if (stereo_pairs) { /* the 16 channels into the wider block, after the pairs route_wide() rendered there */
        int32_t *blk = atomic_load_explicit(&s_stereo_buf, memory_order_relaxed);
        if (s_stereo_rows) { /* stereo-src: the plain pairs straight from the input */
            hub_feed_pack_wide_s32_src(s_w.bus[0], s_w.bus[1], s_w.phone, h.phone_feeds, s_w.in, h.in_ch,
                                       s_stereo_src, s_stereo_channels - AUDIO_HUB_WIDE_STREAM_CHANNELS, blk,
                                       BLOCK_FRAMES);
        } else {
            hub_feed_pack_wide_s32_pairs(s_w.bus[0], s_w.bus[1], s_w.phone, h.phone_feeds, STEREO_SCRATCH(blk),
                                         s_stereo_channels - AUDIO_HUB_WIDE_STREAM_CHANNELS, s_stereo_order, blk,
                                         BLOCK_FRAMES);
        }
        JT(PACK_WIDE);
        call_taps32(s_stereo_tap, AUDIO_HUB_MAX_STEREO_STREAM_TAPS, blk, s_stereo_channels);
        JT(TAP_WIDE);
    }
    if (s_pairs_block != NULL) { /* stereo: the pair taps (the wide path, a pair tap registered) */
        call_taps32(s_pair_tap, AUDIO_HUB_MAX_PAIR_TAPS, s_pairs_block, s_pairs_channels);
        JT(TAP_WIDE);
    }
}

/* stereo (2026-10-29): the wide path's router block. With a pair tap and its block, router_process_pairs() also renders
 * the feeds' left/right pairs (the feeds themselves bit for bit the same); otherwise exactly router_process_feeds(),
 * the hot path as before. */
static void route_wide(void *bus0, void *bus1)
{
    int32_t *pairs = any_tap32(s_pair_tap, AUDIO_HUB_MAX_PAIR_TAPS)
                         ? atomic_load_explicit(&s_pairs_buf, memory_order_acquire)
                         : NULL;
    s_pairs_block = pairs;
    if (pairs != NULL) {
        s_pairs_channels = (uint8_t)(2u * router_feeds(&h.router));
    }
    /* stereo phone streams (2026-10-30): the stereo feeds' pairs, compact in the scratch (stereo-cost 2026-10-31);
     * feed_taps() packs them after the 16 channels of the stereo stream tap's block */
    int32_t *st = s_wide && any_tap32(s_stereo_tap, AUDIO_HUB_MAX_STEREO_STREAM_TAPS)
                      ? atomic_load_explicit(&s_stereo_buf, memory_order_acquire)
                      : NULL;
    if (st != NULL) {
        st = STEREO_SCRATCH(st);
    }
    uint32_t feeds = 0;
    s_stereo_rows = false;
    if (pairs != NULL || st != NULL) {
        /* s31tdm (stereo-cost 2026-10-31, bench m1r8): bus A slots 2-3 are feeds after the phone feeds, and stream
         * channels 2-3 (hub_tdm_feed()); a broadcast there was never asked for its pair */
        const int hi[2] = {router_slot_feed(&h.router, 0, 2), router_slot_feed(&h.router, 0, 3)};
        uint32_t on = 0;
        for (unsigned j = 0; j < 2; j++) {
            const unsigned lo = 2u + j;
            on |= router_feed_on(&h.router, lo) ? 1u << lo : 0u;
            on |= hi[j] >= 0 && router_feed_on(&h.router, (unsigned)hi[j]) ? 1u << hi[j] : 0u;
        }
        uint8_t src[2 * AUDIO_HUB_STEREO_PAIRS_MAX];
        bool rendered = false;
        const uint32_t picked = router_process_stereo_src(&h.router, s_w.in, BLOCK_FRAMES, bus0, bus1, s_w.phone,
                                                          pairs, st, 0, hub_feed_stereo_ask(on, hi),
                                                          AUDIO_HUB_STEREO_PAIRS_MAX, src, &rendered);
        feeds = picked != 0 ? hub_feed_stereo_order(picked, hi, s_stereo_order) : 0u;
        s_stereo_rows = feeds != 0 && !rendered;
        unsigned j = 0;
        for (uint32_t f = s_stereo_rows ? feeds : 0u; f != 0; f &= f - 1u, j++) {
            s_stereo_src[2u * j] = src[2u * s_stereo_order[j]];
            s_stereo_src[2u * j + 1u] = src[2u * s_stereo_order[j] + 1u];
        }
    } else {
        router_process_feeds(&h.router, s_w.in, BLOCK_FRAMES, bus0, bus1, s_w.phone);
    }
    unsigned n = 0;
    for (uint32_t f = feeds; f != 0; f &= f - 1u) {
        n++;
    }
    s_stereo_channels = (uint8_t)(AUDIO_HUB_WIDE_STREAM_CHANNELS + 2u * n);
    atomic_store_explicit(&s_stereo_feeds, feeds, memory_order_relaxed);
}

/* The router's block. The wide path renders in 32 bit and hands the 16-bit buses, the 4 phone feeds of the 8-wide
 * stream feed and the raw taps their rounded copies; the wide stream tap takes the 32-bit blocks (feed_taps()). */
static void route_block(void)
{
    if (!h.wide) {
        s_pairs_block = NULL; /* stereo: no pair taps without the wide path */
        atomic_store_explicit(&s_stereo_feeds, 0u, memory_order_relaxed); /* nor pairs in the stereo stream taps */
        router_process_feeds(&h.router, s_in, BLOCK_FRAMES, s_bus[0], s_bus[1], s_phone);
        JT(ROUTER);
        call_taps(s_tap, AUDIO_HUB_MAX_TAPS, s_in, h.in_ch, HUB_TAP_RAW);
        JT(TAP_RAW);
        return;
    }
    if (h.tdm_wide) {
        /* s31tdm: the router's 4-slot buses, and from them the 4-channel broadcast feed as the stereo 32-bit buses the
         * rest of the wide path takes (channel (board - 'A') * 2 + slot, hub_tdm_feed()) */
        route_wide(h.tdm[0], h.tdm[1]);
        hub_tdm_feed(h.tdm[0], h.tdm[1], s_w.bus[0], s_w.bus[1], BLOCK_FRAMES);
    } else {
        route_wide(s_w.bus[0], s_w.bus[1]);
    }
    JT(ROUTER);
#if PAT_ON
    pattern_block(); /* the 32-bit outputs, before the 16-bit cut below */
#endif
    for (int b = 0; b < ROUTER_BUSES; b++) {
        hub_feed_s32_to_s16(s_w.bus[b], BUS_CH, s_bus[b], BUS_CH, BLOCK_FRAMES);
    }
    hub_feed_s32_to_s16(s_w.phone, h.phone_feeds, s_phone, ROUTER_PHONE_FEEDS, BLOCK_FRAMES);
    JT(NARROW);
    if (any_tap(s_tap, AUDIO_HUB_MAX_TAPS)) {
        hub_feed_s32_to_s16(s_w.in, h.in_ch, s_w.in16, h.in_ch, BLOCK_FRAMES);
        JT(RAW16);
        call_taps(s_tap, AUDIO_HUB_MAX_TAPS, s_w.in16, h.in_ch, HUB_TAP_RAW);
        JT(TAP_RAW);
    }
}

/* dac5122: bus B's slots 2-3 = the line out's source, right after the router: hall-pair (2026-11-04) USB channels
 * straight from the input block (hub_line_fill_usb()), or a stream (hub_line_fill()): its channel from the broadcast
 * feed or the phone feeds, or its own pair where route_wide() left it when the stream has one. A change of source dips
 * (hub_line_sel_*). Bus A and bus B's slots 0-1 are not touched.
 * line-cost (2026-11-05, bench bisect: router +35 us a block with hall-pair): hub_line_pick_unpack() and
 * hub_line_sel_begin/end() are in flash, and the L2 cache misses on their 9 lines cost about 3.5 us each (DIO flash at
 * 80 MHz). Steady (no change, no dip: every block of a film) they are not called at all: one load and one compare; they
 * run only in the 4 blocks of a dip. The fills are in IRAM (linker.lf), the stream fill inlined here as before. */
static inline bool line_fill_stream(unsigned stream, int32_t *bus1);
static void line_fill_block(void)
{
    const uint32_t want = atomic_load_explicit(&s_line.pick, memory_order_relaxed);
    const bool steady = hub_line_sel_steady(&h.line_sel, want);
    if (!steady) {
        const hub_line_pick_t w = hub_line_pick_unpack(want);
        hub_line_sel_begin(&h.line_sel, &w);
    }
    const hub_line_pick_t *p = &h.line_sel.cur;
    int32_t *t = h.tdm[HUB_LINE_BUS];
    bool pair;
    if (p->source == HUB_LINE_SRC_USB) {
        pair = hub_line_fill_usb(s_w.in, h.in_ch, p->usb_l, p->usb_r, p->mono, t, BLOCK_FRAMES);
    } else {
        pair = line_fill_stream(p->source == HUB_LINE_SRC_STREAM ? p->stream : 0u, t);
    }
    if (!steady) {
        hub_line_sel_end(&h.line_sel, t, BLOCK_FRAMES);
    }
    atomic_store_explicit(&s_line.stereo, pair, memory_order_relaxed);
}

/* line_fill_block()'s stream source (dac5122, before hall-pair the only one); stream 0 = silence. */
static inline bool line_fill_stream(unsigned stream, int32_t *bus1)
{
    const uint32_t feeds = atomic_load_explicit(&s_stereo_feeds, memory_order_relaxed);
    const int left = stream >= 1 && stream <= HUB_LINE_STREAMS ? audio_hub_stereo_left(feeds, stream - 1u) : -1;
    /* stereo-src (2026-10-31): the stereo block is packed only in feed_taps(); here the pair is still where route_wide()
     * left it: the input's two channels (plain copies; a stereo pair is USB l, l + 1, router_map_valid()), or the
     * scratch (a crossfade or an override, compact in feed order) */
    const int32_t *st = NULL;
    uint32_t st_ch = 0;
    int st_left = -1;
    if (left >= 0) {
        const unsigned j = ((unsigned)left - AUDIO_HUB_WIDE_STREAM_CHANNELS) / 2u;
        if (s_stereo_rows) {
            if (s_stereo_src[2u * j + 1u] == s_stereo_src[2u * j] + 1u) {
                st = s_w.in, st_ch = h.in_ch, st_left = s_stereo_src[2u * j];
            }
        } else {
            st = STEREO_SCRATCH(atomic_load_explicit(&s_stereo_buf, memory_order_relaxed));
            st_ch = s_stereo_channels - AUDIO_HUB_WIDE_STREAM_CHANNELS, st_left = 2 * s_stereo_order[j];
        }
    }
    const hub_line_src_t src = {
        .bus0 = s_w.bus[0],
        .bus1 = s_w.bus[1],
        .phone = s_w.phone,
        .phone_feeds = h.phone_feeds,
        .stereo = st,
        .stereo_ch = st_ch,
        .stereo_left = st_left,
    };
    return hub_line_fill(&src, stream, bus1, BLOCK_FRAMES);
}

/* dac5122 lock-dac, T on: bus B's slots 2-3 as hub_line_fill() left them (hub_tdm_delay_less_pair() leaves them alone)
 * through the line out's own 2-channel line. */
static void line_delay_block(void)
{
    int32_t *t = h.tdm[HUB_LINE_BUS];
    int32_t *first = NULL;
    int32_t *second = NULL;
    const uint32_t n1 = hub_delay_line32_spans(&h.dl_line, BLOCK_FRAMES, &first, &second);
    hub_line_take_pair(t, TDM_SLOTS, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, first, n1);
    if (n1 < BLOCK_FRAMES && second != NULL) {
        hub_line_take_pair(t + (size_t)n1 * TDM_SLOTS, TDM_SLOTS, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, second,
                           BLOCK_FRAMES - n1);
    }
    hub_delay_line32_commit(&h.dl_line, BLOCK_FRAMES);
    hub_delay_line32_read_pair(&h.dl_line, &h.rd_line, 0, 1, t, TDM_SLOTS, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R,
                               BLOCK_FRAMES);
}

/* s31tdm: this block's words (after the delay line while T is on): from the 16-bit buses if the wide path has no memory,
 * the one-board fold and the 24-bit rounding, then into the open 5 s level window; a closed window goes to the monitor
 * task (the sums only: it does the dBFS). */
static void tdm_prepare(void)
{
    if (!h.tdm_wide) {
        hub_tdm_from_stereo16(s_bus[0], s_bus[1], h.tdm[0], h.tdm[1], BLOCK_FRAMES);
    }
    /* the words and their levels in one pass a bus (block-cost 2026-10-26; = hub_tdm_pack() + hub_tdm_meter_add()) */
    hub_tdm_pack_meter(&h.tdm_meter, h.tdm[0], h.tdm[1], BLOCK_FRAMES,
                       atomic_load_explicit(&s_tdm_one_board, memory_order_relaxed), TDM_TAG_ON);
    if (++h.tdm_window_blocks < TDM_WINDOW_BLOCKS) {
        return;
    }
    unsigned seq = atomic_load_explicit(&s_tdm_pub.seq, memory_order_relaxed);
    atomic_store_explicit(&s_tdm_pub.seq, seq + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    s_tdm_pub.last = h.tdm_meter;
    s_tdm_pub.windows++;
    atomic_store_explicit(&s_tdm_pub.seq, seq + 2, memory_order_release);
    hub_tdm_meter_reset(&h.tdm_meter);
    h.tdm_window_blocks = 0;
    hub_event_t e = {.t_us = esp_timer_get_time(), .is_tdm = true};
    post_event(&e);
}

/* The task watchdog's reset every this many blocks (a power of 2; block-cost 2026-10-26: was every block). */
#define WDT_RESET_EVERY 8u
_Static_assert((WDT_RESET_EVERY & (WDT_RESET_EVERY - 1u)) == 0, "WDT_RESET_EVERY is a power of 2");

#if CONFIG_AUDIO_HUB_S31TDM
#define TDM_GDMA_TX_FIFO_UDF (1u << 5) /* AHB GDMA out_int raw: outfifo_udf_chn ("level 1 fifo ... is underflow") */

/* slot-tag (3): the AHB GDMA TX channel that feeds bus b (I2S0/I2S1), found by its peripheral select; -1 if none. */
static int tdm_gdma_find(int b)
{
    ahb_dma_dev_t *dev = AHB_DMA_LL_GET_HW(0);
    const uint32_t want = b == 0 ? SOC_GDMA_TRIG_PERIPH_I2S0 : SOC_GDMA_TRIG_PERIPH_I2S1;
    for (int ch = 0; ch < (int)(sizeof dev->channel / sizeof dev->channel[0]); ch++) {
        if (dev->channel[ch].out.out_peri_sel.peri_out_sel_chn == want) {
            return ch;
        }
    }
    return -1;
}

/* The bus's latched TX FIFO underflow bit, cleared: true if it was set. */
static bool tdm_fifo_udf_take(int b)
{
    const int ch = s_tdm_gdma_ch[b];
    if (ch < 0) {
        return false;
    }
    ahb_dma_dev_t *dev = AHB_DMA_LL_GET_HW(0);
    if ((ahb_dma_ll_tx_get_interrupt_status(dev, (uint32_t)ch, true) & TDM_GDMA_TX_FIFO_UDF) == 0) {
        return false;
    }
    ahb_dma_ll_tx_clear_interrupt_status(dev, (uint32_t)ch, TDM_GDMA_TX_FIFO_UDF);
    return true;
}
#else
static bool tdm_fifo_udf_take(int b)
{
    (void)b;
    return false;
}
#endif

/* s31tdm: the TDM buses' writes and their clock pause (hub_pause_write_block(); audio task). */
static void tdm_write(void *ctx, int b)
{
    /* one TDM block (3840 B) a bus; a write the DMA did not take is an overflow */
    size_t written = 0;
    const esp_err_t err = i2s_channel_write(h.tx[b], h.tdm[b], TDM_BLOCK_BYTES, &written, pdMS_TO_TICKS(100));
    if (written < TDM_BLOCK_BYTES) {
        atomic_fetch_add_explicit(&s_tdm_overflows[b], 1, memory_order_relaxed);
    }
    if (err == ESP_ERR_INVALID_STATE) {
        /* night-1101 (bench 2026-11-01: bus B stuck until a reboot): the bus is not running although the pause machine
         * says it is. Give it a short pause of its own, so the next blocks stop it (if needed) and start it as after
         * any pause: zeros, then enable at a frame start. */
        atomic_fetch_add_explicit(&s_tdm_recovered[b], 1, memory_order_relaxed);
        hub_pause_request(&s_pause, b, TDM_RECOVER_BLOCKS);
    }
    /* slot-tag (3): a block of this bus with at least one GDMA TX FIFO underflow since the last write */
    if (tdm_fifo_udf_take(b)) {
        atomic_fetch_add_explicit(&s_tdm_fifo_udf[b], 1, memory_order_relaxed);
    }
}

/* bus A's raw WS edge count (the clock check's counter, read only: ws_take()'s s_ws_last is not touched) */
static bool ws_raw(int *n)
{
    return s_ws_pcnt != NULL && pcnt_unit_get_count(s_ws_pcnt, n) == ESP_OK;
}

/* Stop the bus: i2s_channel_disable() clears tx_start and stops its GDMA; with tx_stop_en (1 from reset, never
 * changed by the HAL) the P4's transmitter also stops BCK and WS once its FIFO is empty (docs/runbooks/
 * p4-audio-s31tdm.md section 9). The DMA's queued blocks are dropped. */
static void tdm_pause_stop(void *ctx, int b)
{
    const esp_err_t err = i2s_channel_disable(h.tx[b]);
    s_pause_stop_us[b] = esp_timer_get_time();
    if (b == 0) {
        atomic_fetch_add_explicit(&s_pause_gen, 1, memory_order_relaxed);
        s_pause_ws_ok = ws_raw(&s_pause_ws0);
    }
    hub_event_t e = {.t_us = s_pause_stop_us[b], .is_pause = true, .pause_bus = (uint8_t)b,
                     .pause_ms = s_pause.bus[b].gap_blocks * (BLOCK_US / 1000u), .pause_err = err};
    post_event(&e);
}

/* Start the bus again: its three DMA blocks zeros (whole frames), then i2s_channel_enable(), which resets the
 * transmitter, its FIFO and the GDMA: the first word on the wire is slot 0 of a frame, as at boot. Called right after
 * the other bus's write returned at its end of block, so the bus runs in step with it: the next block written plays
 * when the other bus plays the same block (same latency as before the pause). */
/* The restart's zero blocks into the stopped bus's DMA. */
static esp_err_t tdm_pause_preload(int b)
{
    esp_err_t err = ESP_OK;
    for (int i = 0; i < HUB_PAUSE_PRELOAD_BLOCKS && err == ESP_OK; i++) {
        size_t loaded = 0;
        err = i2s_channel_preload_data(h.tx[b], s_tdm_silence != NULL ? s_tdm_silence : s_tdm_zero, TDM_BLOCK_BYTES,
                                       &loaded);
        if (err == ESP_OK && loaded != TDM_BLOCK_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    return err;
}

static void tdm_pause_restart(void *ctx, int b)
{
    esp_err_t err = tdm_pause_preload(b);
    if (err == ESP_ERR_INVALID_STATE) {
        /* night-1101: the channel still runs (a restart without its stop): stop it, then the restart as always */
        (void)i2s_channel_disable(h.tx[b]);
        atomic_fetch_add_explicit(&s_tdm_recovered[b], 1, memory_order_relaxed);
        err = tdm_pause_preload(b);
    }
    int32_t edges = -1;
    int n = 0;
    if (b == 0 && s_pause_ws_ok && ws_raw(&n)) {
        edges = (int32_t)clk_check_count_delta(n, s_pause_ws0);
    }
    const esp_err_t en = i2s_channel_enable(h.tx[b]); /* always: the bus must run again */
    (void)tdm_fifo_udf_take(b); /* slot-tag (3): an underflow latched while the bus was stopped is not counted */
    const int64_t now = esp_timer_get_time();
    if (b == 0) {
        atomic_fetch_add_explicit(&s_pause_gen, 1, memory_order_relaxed);
    }
    const unsigned pauses = atomic_fetch_add_explicit(&s_tdm_pauses[b], 1, memory_order_relaxed) + 1u;
    /* night-1101: a bus that did not start again gets another short pause (at most TDM_RECOVER_TRIES in a row), so it
     * never stays stopped while the pause machine writes it */
    static uint8_t s_fails[ROUTER_BUSES];
    if (err != ESP_OK || en != ESP_OK) {
        if (s_fails[b] < TDM_RECOVER_TRIES) {
            s_fails[b]++;
            hub_pause_request(&s_pause, b, TDM_RECOVER_BLOCKS);
        }
    } else {
        s_fails[b] = 0;
    }
    hub_event_t e = {.t_us = now, .is_pause = true, .pause_restart = true, .pause_bus = (uint8_t)b,
                     .pause_ms = (uint32_t)((now - s_pause_stop_us[b]) / 1000), .pause_n = pauses,
                     .pause_ws_edges = edges, .pause_err = err != ESP_OK ? err : en};
    post_event(&e);
}

/* No bus was written this block (both stopped): a 5 ms timer paces the task instead. */
static void tdm_pause_wait(void *ctx)
{
    if (s_pause_timer == NULL) {
        vTaskDelay(pdMS_TO_TICKS(BLOCK_US / 1000u)); /* never: audio_hub_tdm_pause() refuses without the timer */
        return;
    }
    if (!s_pause_pacing) {
        ulTaskNotifyTake(pdTRUE, 0); /* nothing stale */
        esp_timer_start_periodic(s_pause_timer, BLOCK_US);
        s_pause_pacing = true;
    }
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
}

/* dac5122: bus B is bus A's slave, so audio_hub_tdm_pause() pauses both in step (same gap, same blocks); at the restart
 * hub_pause_write_block() restarts bus A first: the slave bus B is restarted just before it instead (armed when bus A's
 * clock starts, its first word slot 0 of bus A's first frame), and its own restart call of that block is then done. */
static void tdm_pause_restart_line(void *ctx, int b)
{
    if (!h.line) {
        tdm_pause_restart(ctx, b);
    } else if (b == 0) {
        tdm_pause_restart(ctx, HUB_LINE_BUS);
        s_line.restarted_b = true;
        tdm_pause_restart(ctx, 0);
    } else if (b == HUB_LINE_BUS && s_line.restarted_b) {
        s_line.restarted_b = false;
    } else {
        tdm_pause_restart(ctx, b);
    }
}

static const hub_pause_ops_t s_tdm_ops = {
    .write = tdm_write, .stop = tdm_pause_stop, .restart = LINE_ON ? tdm_pause_restart_line : tdm_pause_restart,
    .wait = tdm_pause_wait};

static void eof_read(uint32_t *blocks, int64_t *t_us);

/* pair-cost2 (hub_pace.h): after the block's writes, the task's lag behind its I2S pace from bus 0's last end of block.
 * Tracked while the input takes it (paced, pace_on()); otherwise, and when a bus was not written (a clock pause: bus 0's
 * ends of block may stop), unknown. */
static void pace_write(bool paced, int64_t t_write, int64_t t_done, bool wrote)
{
    if (!paced || !wrote) {
        hub_pace_reset(&h.pace);
        return;
    }
    uint32_t blocks = 0;
    int64_t eof_us = 0;
    eof_read(&blocks, &eof_us);
    (void)hub_pace_write(&h.pace, t_write, t_done, eof_us);
}

static void hub_audio_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        int64_t t0 = esp_timer_get_time();
        if (h.t_written != 0) {
            hub_stall_held(&h.stall, t0, (uint32_t)(t0 - h.t_written));
        }
#if JOBS_ON
        hub_jobs_block_begin(&s_jobs, t0);
        s_jobs_ring_at_block = s_core0.ring_w;
#endif
#if COST_ON
        hub_cost_begin(&s_cost, (uint32_t)esp_cpu_get_cycle_count());
#endif
        h.tap_max_us = 0;
        h.tap_kind = HUB_TAP_NONE;
        h.tap_cb_us = 0;
        read_input(t0);
        int64_t t_in = esp_timer_get_time();
        route_block(); /* the router, and the raw taps */
        if (LINE_ON && h.line) {
            line_fill_block(); /* dac5122: bus B's slots 2-3 */
            JT(ROUTER);
        }
        int64_t t_route = esp_timer_get_time();
        const uint32_t cb_route = h.tap_cb_us;
        /* Before any delay of the Auracast path: the phones apply the presentation time themselves. */
        presentation_take();
        JT(PRES_TAKE);
        feed_taps();
        int64_t t_taps = esp_timer_get_time();
        const uint32_t cb_taps = h.tap_cb_us;
        presentation_run(); /* T on: the buses and the local taps get the delay line's blocks */
        if (TDM_ON) {
            tdm_prepare(); /* s31tdm: the words to send (counted in the delay line's part) */
            JT(TDM);
        }
        int64_t t_end = esp_timer_get_time();
        uint32_t us = (uint32_t)(t_end - t0);
        if (us > h.st.block_us_max) {
            h.st.block_us_max = us;
        }
        /* The watchdog's parts: tap callbacks count as taps wherever they run (raw taps in the router's step,
         * the local taps in the delay line's). */
        const uint32_t cb_delay = h.tap_cb_us - cb_taps;
        const hub_stall_parts_t parts = {
            .in_us = (uint32_t)(t_in - t0),
            .trim_us = h.trim_us,
            .route_us = (uint32_t)(t_route - t_in) - cb_route,
            .taps_us = (uint32_t)(t_taps - t_route) + cb_route + cb_delay,
            .delay_us = (uint32_t)(t_end - t_taps) - cb_delay,
            .tap_max_us = h.tap_max_us,
            .tap_kind = h.tap_kind,
        };
        stall_block(t0, t_end, &parts);
        JT(WATCHDOG);
#if JOBS_ON
        s_jobs_ring_at_write = s_core0.ring_w;
#endif
        /* pair-cost2: the writes' start for the pace (hub_pace.h), while the input takes the lag (pace_on()) */
        const bool paced = !TDMTEST_ON && pace_on();
        const int64_t t_write = paced ? esp_timer_get_time() : 0;
        int wrote = ROUTER_BUSES;
        if (TDMTEST_ON) {
            ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(100)); /* one block per tick; late ticks catch up */
        } else if (TDM_ON) {
            /* s31tdm: the same pacing (tdm_write()); a bus in a clock pause (tdm-pause) is not written, and while
             * neither is, the pause timer paces */
            wrote = hub_pause_write_block(&s_pause, ROUTER_BUSES, &s_tdm_ops, NULL);
            if (wrote > 0 && s_pause_pacing) {
                esp_timer_stop(s_pause_timer);
                s_pause_pacing = false;
            }
        } else {
            /* Blocking writes pace this task at the I2S frame rate; both buses share one clock. */
            for (int b = 0; b < ROUTER_BUSES; b++) {
                size_t written = 0;
                i2s_channel_write(h.tx[b], s_bus[b], sizeof s_bus[b], &written, pdMS_TO_TICKS(100));
            }
        }
        h.t_written = esp_timer_get_time();
        pace_write(paced, t_write, h.t_written, wrote == ROUTER_BUSES); /* a paused bus: the pace is unknown again */
#if JOBS_ON
        hub_jobs_mark(&s_jobs, HUB_JOB_I2S_WRITE, h.t_written); /* the read above is the mark's */
#endif
        /* block-cost (2026-10-26): the cost line's own mark for the wait too. Without it (taps-cost, bench-47) the
         * wait for the DMA counted in "after", 1.8 ms of a 5 ms block, and the line's "waiting:" stayed empty. */
        JT_COST(I2S_WRITE);
        h.st.blocks++;
        if (TDM_ON && h.st.blocks == TDM_DMA_DESC + 1) {
            /* s31tdm: the DMA ran on zeros from the buses' start until the first writes filled it (the clock
             * measurement, the task's start): not underruns. Counted from here. */
            for (int b = 0; b < ROUTER_BUSES; b++) {
                atomic_store_explicit(&s_tdm_underruns[b], 0, memory_order_relaxed);
                (void)tdm_fifo_udf_take(b); /* slot-tag (3): the same for the GDMA's FIFO underflows */
                atomic_store_explicit(&s_tdm_fifo_udf[b], 0, memory_order_relaxed);
            }
        }
        h.st.fifo_us = hub_input_level(&h.in, in_available());
        h.st.fifo_paced_us = hub_pace_level_us(h.st.fifo_us, hub_pace_lag_us(&h.pace)); /* this block's writes' lag */
        JT(IN_LEVEL);
        hub_input_rate_t rate;
        if (hub_input_take_rate(&h.in, &rate) && (rate.report || USB_RX_TOTALS_ON)) {
            /* With the USB slot counts every window goes to the monitor, which prints it when hub_input reports
             * it or when USB audio was lost in it (log_rate()). */
            hub_event_t e = {.t_us = t_end, .is_rate = true, .rate = rate};
            post_event(&e);
        }
        h.st.state = (audio_hub_in_state_t)h.in.state;
        h.st.underruns = h.in.underruns;
        h.st.underruns_at_stop = h.in.underruns_at_stop;
        h.st.fifo_min_us = h.in.fifo_min_us;
        h.st.fifo_max_us = h.in.fifo_max_us;
        if ((h.st.blocks & (WDT_RESET_EVERY - 1u)) == 0) {
            esp_task_wdt_reset(); /* a flash function with a spinlock: every 40 ms is plenty for a 5 s timeout */
        }
        JT(AFTER);
#if JOBS_ON
        jobs_block_end();
#endif
#if COST_ON
        cost_block_end();
#endif
    }
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                      */
/* ------------------------------------------------------------------------- */

static IRAM_ATTR bool on_bus0_sent(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_eof.lock);
    s_eof.blocks++;
    s_eof.t_us = now;
    portEXIT_CRITICAL_ISR(&s_eof.lock);
    return false;
}

static void eof_read(uint32_t *blocks, int64_t *t_us)
{
    portENTER_CRITICAL(&s_eof.lock);
    *blocks = s_eof.blocks;
    *t_us = s_eof.t_us;
    portEXIT_CRITICAL(&s_eof.lock);
}

static void clk_cfg_for(i2s_std_clk_config_t *cc, audio_hub_clk_t clk)
{
    *cc = (i2s_std_clk_config_t)I2S_STD_CLK_DEFAULT_CONFIG(RATE);
    cc->clk_src = s_plan[clk].src;
    cc->mclk_multiple = s_plan[clk].mclk;
}

static esp_err_t i2s_bus_init(int bus, const audio_hub_pins_t *p, audio_hub_clk_t clk)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(bus, I2S_ROLE_MASTER);
    cc.dma_desc_num = DMA_BLOCKS; /* dma-cushion: 3 as before, or the deeper cushion */
    cc.dma_frame_num = BLOCK_FRAMES;
    cc.auto_clear = true; /* underflow -> zeros, never stale audio */
    esp_err_t err = i2s_new_channel(&cc, &h.tx[bus], NULL);
    if (err) {
        return err;
    }
    /* Link format (docs/hardware/wiring.md): Philips I2S, 48 kHz, 16-bit stereo slots, BCLK 1.536 MHz.
     * Clock: the APLL by design (study p.38); the boot probe may choose another (clock_probe()). */
    i2s_std_config_t sc = {
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = p->bclk_gpio[bus],
            .ws = p->ws_gpio[bus],
            .dout = p->dout_gpio[bus],
            .din = I2S_GPIO_UNUSED,
        },
    };
    clk_cfg_for(&sc.clk_cfg, clk);
    err = i2s_channel_init_std_mode(h.tx[bus], &sc);
    if (err == ESP_OK && bus == 0) {
        const i2s_event_callbacks_t cbs = {.on_sent = on_bus0_sent};
        err = i2s_channel_register_event_callback(h.tx[bus], &cbs, NULL);
    }
    if (err == ESP_OK) {
        err = i2s_channel_enable(h.tx[bus]);
    }
    return err;
}

/* Change a running bus's clock. The bus runs again afterwards, on its old clock if this fails. */
static esp_err_t i2s_bus_set_clock(int bus, audio_hub_clk_t clk)
{
    i2s_std_clk_config_t cc;
    clk_cfg_for(&cc, clk);
    esp_err_t err = i2s_channel_disable(h.tx[bus]);
    if (err == ESP_OK) {
        err = i2s_channel_reconfig_std_clock(h.tx[bus], &cc);
        esp_err_t en = i2s_channel_enable(h.tx[bus]);
        if (err == ESP_OK) {
            err = en;
        }
    }
    return err;
}

/* s31tdm: a DMA block the bus sent that nobody refilled (the driver found every block free: auto-clear sent zeros).
 * ctx = the bus's counter. */
static IRAM_ATTR bool on_tdm_underrun(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    atomic_fetch_add_explicit((atomic_uint *)ctx, 1, memory_order_relaxed);
    return false;
}

/* s31tdm: one TDM bus (bus 0 = I2S0 = bus A, bus 1 = I2S1 = bus B) in the format of Test 3.1b step 2 (tdm_test.c
 * tdm_cfg/chan_cfg): Philips TDM, 4 x 32-bit slots, 32-bit words with the 24-bit sample left-aligned (hub_tdm_pack),
 * WS half a frame, MCLK 1024 fs = 49.152 MHz from the APLL at 98.304 MHz (the second bus asks the same, so both share
 * it; monitor_out's I2S2 on the APLL finds it held and divides it by 8 for its 256 fs), BCLK = MCLK / 8 = 6.144 MHz;
 * DMA 3 x 240 frames (one 5 ms block a descriptor, 15 ms as the stereo buses) in PSRAM, the descriptors internal
 * (docs/runbooks/tdm-bus-test.md section 8). Bus 0's end-of-block interrupts feed the clock check as before.
 * slot-tag (2), bench: with the bus's bit in CONFIG_AUDIO_HUB_S31TDM_DMA_INTERNAL its buffers go to internal
 * DMA-capable RAM if TDM_DMA_INTERNAL_RESERVE stays free after them (else, or if that fails, PSRAM as before). */
static esp_err_t tdm_bus_open(int bus, const audio_hub_pins_t *p, bool internal);

/* dac5122: bus B's slave BCK and WS inputs from bus A's pads through the GPIO matrix (only the pads' input is enabled,
 * as the WS edge counter does: bus A keeps driving them). Before bus A starts, so bus B's first frame starts at bus A's
 * first WS edge. */
static void line_bus_inputs(const audio_hub_pins_t *p)
{
    gpio_input_enable((gpio_num_t)p->bclk_gpio[0]);
    esp_rom_gpio_connect_in_signal(p->bclk_gpio[0], i2s_periph_signal[HUB_LINE_BUS].s_tx_bck_sig, false);
    gpio_input_enable((gpio_num_t)p->ws_gpio[0]);
    esp_rom_gpio_connect_in_signal(p->ws_gpio[0], i2s_periph_signal[HUB_LINE_BUS].s_tx_ws_sig, false);
}

/* dac5122: bus A's bit clock also on the DAC's BCK pin (one matrix output on a second pad: the S31's BCLK wire keeps
 * its one load). After bus A's set-up. */
static void line_bck_copy(void)
{
    gpio_func_sel((gpio_num_t)LINE_BCK_GPIO, PIN_FUNC_GPIO); /* GPIO26/27: turns the OTG1.1 PHY's pad off */
    esp_rom_gpio_connect_out_signal(LINE_BCK_GPIO, i2s_periph_signal[0].m_tx_bck_sig, false, false);
}

static esp_err_t tdm_bus_init(int bus, const audio_hub_pins_t *p)
{
    const size_t dma_bytes = (size_t)TDM_DMA_DESC * TDM_BLOCK_BYTES;
    bool internal = false;
    if (TDM_DMA_INTERNAL_MASK & (1u << bus)) {
        const size_t free_dma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        internal = free_dma >= dma_bytes + TDM_DMA_INTERNAL_RESERVE &&
                   heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) >= TDM_BLOCK_BYTES;
        if (!internal) {
            ESP_LOGW(TAG, "TDM bus %c: DMA buffers in PSRAM, not internal RAM as built (DMA-capable heap %u B free, "
                          "%u B needed + %u B kept free)",
                     'A' + bus, (unsigned)free_dma, (unsigned)dma_bytes, (unsigned)TDM_DMA_INTERNAL_RESERVE);
        }
    }
    const size_t dma_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA); /* the line out's bus below */
    esp_err_t err = tdm_bus_open(bus, p, internal);
    if (err != ESP_OK && internal) {
        ESP_LOGW(TAG, "TDM bus %c: no internal DMA buffers (%s): PSRAM as before", 'A' + bus, esp_err_to_name(err));
        internal = false;
        err = tdm_bus_open(bus, p, false);
    }
    if (err != ESP_OK) {
        return err;
    }
    s_tdm_dma_internal[bus] = internal;
#if CONFIG_AUDIO_HUB_S31TDM
    s_tdm_gdma_ch[bus] = (int8_t)tdm_gdma_find(bus);
#endif
    err = i2s_channel_enable(h.tx[bus]);
    if (LINE_ON && h.line && bus == HUB_LINE_BUS) {
        /* 11-03 (X+D's DMA-capable low 3.5 KB under X): what the line out's slave bus itself takes */
        ESP_LOGI(TAG, "line out: bus B's channel took %d B of the DMA-capable heap (%u B free now)",
                 (int)dma_before - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    }
    if (err == ESP_OK && internal) {
        ESP_LOGW(TAG, "TDM bus %c (bench): DMA buffers in internal RAM (%u B; DMA-capable heap now %u B free)",
                 'A' + bus, (unsigned)dma_bytes,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    }
    return err;
}

/* tdm_bus_init()'s channel up to its callbacks (not enabled); on failure the channel is deleted again. */
static esp_err_t tdm_bus_open(int bus, const audio_hub_pins_t *p, bool internal)
{
    /* dac5122: bus B is a slave of bus A's clocks (its inputs connected in line_bus_inputs()), data on the DAC's DIN */
    const bool slave = LINE_ON && h.line && bus == HUB_LINE_BUS;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(bus, slave ? I2S_ROLE_SLAVE : I2S_ROLE_MASTER);
    cc.dma_desc_num = TDM_DMA_DESC;
    cc.dma_frame_num = BLOCK_FRAMES;
    cc.auto_clear = true; /* underflow -> zeros, never stale audio */
    cc.dma_buffer_in_psram = !internal;
    esp_err_t err = i2s_new_channel(&cc, &h.tx[bus], NULL);
    if (err) {
        return err;
    }
    const i2s_tdm_config_t tc = {
        .clk_cfg =
            {
                .sample_rate_hz = RATE,
                .clk_src = I2S_CLK_SRC_APLL,
                .ext_clk_freq_hz = 0,
                .mclk_multiple = I2S_MCLK_MULTIPLE_1024,
                .bclk_div = 8,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT, /* 24 valid bits << 8 */
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT,
                .slot_mode = I2S_SLOT_MODE_STEREO, /* with a mask: "these slots" */
                .slot_mask = (i2s_tdm_slot_mask_t)((1u << TDM_SLOTS) - 1u),
                .ws_width = I2S_TDM_AUTO_WS_WIDTH, /* half a frame */
                .ws_pol = false,
                .bit_shift = true, /* Philips TDM */
                .left_align = true,
                .big_endian = false,
                .bit_order_lsb = false,
                .skip_mask = false,
                .total_slot = TDM_SLOTS,
            },
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = slave ? I2S_GPIO_UNUSED : (gpio_num_t)p->bclk_gpio[bus],
                .ws = slave ? I2S_GPIO_UNUSED : (gpio_num_t)p->ws_gpio[bus],
                .dout = slave ? (gpio_num_t)LINE_DIN_GPIO : (gpio_num_t)p->dout_gpio[bus],
                .din = I2S_GPIO_UNUSED,
                .invert_flags = {0},
            },
    };
    err = i2s_channel_init_tdm_mode(h.tx[bus], &tc);
    if (err == ESP_OK) {
        const i2s_event_callbacks_t cbs = {.on_sent = bus == 0 ? on_bus0_sent : NULL, .on_send_q_ovf = on_tdm_underrun};
        err = i2s_channel_register_event_callback(h.tx[bus], &cbs, &s_tdm_underruns[bus]);
    }
    if (err != ESP_OK) {
        i2s_del_channel(h.tx[bus]);
        h.tx[bus] = NULL;
    }
    return err;
}

/* The clock's name in the log lines. */
static const char *clk_name(audio_hub_clk_t clk)
{
    return TDM_ON ? "APLL 1024 fs (TDM)" : s_plan[clk].name;
}

/* Count WS rising edges (one per frame) on bus 0's pin: the frame clock the S31 gets. The PCNT channel
 * only enables the pad's input (gpio_input_enable); the pin's I2S output routing stays as it is. */
static void ws_counter_start(int ws_gpio)
{
    pcnt_unit_config_t uc = {
        .low_limit = -1,
        .high_limit = CLK_WS_PCNT_LIMIT,
        .flags.accum_count = 1,
    };
    pcnt_chan_config_t chc = {
        .edge_gpio_num = ws_gpio,
        .level_gpio_num = -1,
    };
    pcnt_unit_handle_t unit = NULL;
    pcnt_channel_handle_t chan = NULL;
    bool enabled = false;
    esp_err_t err = pcnt_new_unit(&uc, &unit);
    if (err == ESP_OK) {
        err = pcnt_new_channel(unit, &chc, &chan);
    }
    if (err == ESP_OK) {
        err = pcnt_channel_set_edge_action(chan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
    }
    if (err == ESP_OK) {
        err = pcnt_unit_add_watch_point(unit, CLK_WS_PCNT_LIMIT); /* accum_count needs the limit watched */
    }
    if (err == ESP_OK) {
        err = pcnt_unit_enable(unit);
        enabled = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = pcnt_unit_clear_count(unit); /* before it starts: nothing can be pending yet */
    }
    if (err == ESP_OK) {
        err = pcnt_unit_start(unit);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "clock check: cannot count WS edges on GPIO %d (%s): end-of-block count only", ws_gpio,
                 esp_err_to_name(err));
        if (enabled) {
            pcnt_unit_disable(unit);
        }
        if (chan) {
            pcnt_del_channel(chan);
        }
        if (unit) {
            pcnt_del_unit(unit);
        }
        return;
    }
    s_ws_last = 0;
    s_ws_pcnt = unit;
}

/* WS edges since the last call and the esp_timer time of the reading; the scheduler is held so the
 * stamps bracket the read closely. The counter is never cleared once running, only read: the driver's
 * pcnt_unit_clear_count() zeroes the count and its accumulator but not an accumulation interrupt that
 * is already pending (the counter reached CLK_WS_PCNT_LIMIT and restarted at 0 just before); that
 * interrupt then adds CLK_WS_PCNT_LIMIT to the fresh window. Bench L1b's clock check 34 read exactly
 * 30000 edges too many in one minute (+10416 ppm) while the DMA count was exact: that race. The
 * differences of a free-running count have no such window (clk_check_count_delta: modulo 2^32). */
static bool ws_take(uint32_t *edges, int64_t *t_us)
{
    if (s_ws_pcnt == NULL) {
        return false;
    }
    int n = 0;
    vTaskSuspendAll();
    int64_t t1 = esp_timer_get_time();
    esp_err_t err = pcnt_unit_get_count(s_ws_pcnt, &n);
    int64_t t2 = esp_timer_get_time();
    xTaskResumeAll();
    if (err != ESP_OK) {
        return false;
    }
    *edges = clk_check_count_delta(n, s_ws_last);
    s_ws_last = n;
    *t_us = t1 + (t2 - t1) / 2;
    return true;
}

/* Frames the DMA sent between two readings of the end-of-block counter. A window without any interrupt
 * (a stopped clock) counts as no frames over the time waited, never as "not measured". */
static clk_check_rate_t dma_rate(uint32_t b0, int64_t t0, uint32_t b1, int64_t t1, int64_t waited_us,
                                 uint32_t limit_ppm)
{
    if (b1 == b0 || t1 <= t0) {
        return clk_check_rate(0, waited_us, limit_ppm);
    }
    return clk_check_rate((uint64_t)(uint32_t)(b1 - b0) * BLOCK_FRAMES, t1 - t0, limit_ppm);
}

static void fmt_rate(char *buf, size_t len, clk_check_rate_t r)
{
    if (r.millihz == 0) {
        snprintf(buf, len, "not counted");
    } else {
        snprintf(buf, len, "%" PRIu32 ".%03" PRIu32 " Hz (%+" PRId32 " ppm)", r.millihz / 1000, r.millihz % 1000,
                 r.ppm);
    }
}

/* Bus 0 runs on s_probe_order[0]. Measure every candidate on it, then leave it on the one to use. */
static audio_hub_clk_t clock_probe(void)
{
    clk_check_rate_t res[CLK_PROBES] = {0};
    audio_hub_clk_t cur = s_probe_order[0]; /* the clock bus 0 runs on */
    for (int i = 0; i < CLK_PROBES; i++) {
        audio_hub_clk_t clk = s_probe_order[i];
        esp_err_t err = clk == cur ? ESP_OK : i2s_bus_set_clock(0, clk);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "clock probe %s: cannot set it (%s)", s_plan[clk].name, esp_err_to_name(err));
            continue;
        }
        cur = clk;
        vTaskDelay(pdMS_TO_TICKS(CLK_PROBE_SETTLE_MS));
        uint32_t b0, b1, w = 0;
        int64_t t0, t1, tw0 = 0, tw1 = 0;
        eof_read(&b0, &t0);
        bool wire = ws_take(&w, &tw0);
        int64_t start = esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(CLK_PROBE_MS));
        eof_read(&b1, &t1);
        wire = wire && ws_take(&w, &tw1);
        clk_check_rate_t dma = dma_rate(b0, t0, b1, t1, esp_timer_get_time() - start, CLK_CHECK_PROBE_OK_PPM);
        clk_check_rate_t wr = {0};
        int32_t steps = 0;
        if (wire) {
            wr = clk_check_rate(w, tw1 - tw0, CLK_CHECK_PROBE_OK_PPM);
            steps = clk_check_step_offset(w, tw1 - tw0, dma.millihz, CLK_WS_PCNT_LIMIT, CLK_STEP_TOL_EDGES);
        }
        bool glitch = steps != 0 && !dma.warn; /* the wire is whole counter steps off a good DMA count */
        res[i] = glitch ? dma : clk_check_worse(dma, wr);
        char a[48], b[48];
        fmt_rate(a, sizeof a, dma);
        fmt_rate(b, sizeof b, wr);
        ESP_LOGI(TAG, "clock probe %s: DMA %s, wire %s%s", s_plan[clk].name, a, b,
                 glitch ? " (whole PCNT steps off the DMA count: a counting glitch, wire ignored)" : "");
    }

    int pick = clk_check_pick(res, CLK_PROBES, CLK_CHECK_PROBE_OK_PPM);
    audio_hub_clk_t use = pick < 0 ? AUDIO_HUB_CLK_APLL : s_probe_order[pick];
    const char *why = "boot probe";
#if defined(CONFIG_AUDIO_HUB_CLK_FORCE_APLL)
    use = AUDIO_HUB_CLK_APLL;
    why = "forced by CONFIG_AUDIO_HUB_CLK_FORCE_APLL";
#elif defined(CONFIG_AUDIO_HUB_CLK_FORCE_XTAL)
    use = AUDIO_HUB_CLK_XTAL;
    why = "forced by CONFIG_AUDIO_HUB_CLK_FORCE_XTAL";
#elif defined(CONFIG_AUDIO_HUB_CLK_FORCE_APLL_384)
    use = AUDIO_HUB_CLK_APLL_384;
    why = "forced by CONFIG_AUDIO_HUB_CLK_FORCE_APLL_384";
#endif
    if (use != cur) {
        esp_err_t err = i2s_bus_set_clock(0, use);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "I2S clock: cannot set %s (%s): the buses stay on %s", s_plan[use].name,
                     esp_err_to_name(err), s_plan[cur].name);
            use = cur;
            why = "fallback";
        }
    }
    clk_check_rate_t got = {0};
    for (int i = 0; i < CLK_PROBES; i++) {
        if (s_probe_order[i] == use) {
            got = res[i];
        }
    }
    if (got.millihz == 0) {
        ESP_LOGE(TAG, "I2S clock: %s (%s), not measured", s_plan[use].name, why);
    } else if (!clk_check_within(got.ppm, CLK_CHECK_PROBE_OK_PPM)) {
        ESP_LOGE(TAG, "I2S clock: %s (%s) at %+" PRId32 " ppm: the broadcasts, the phones' streams and the "
                 "laptop run off 48 kHz (docs/runbooks/p4-audio-clock.md)", s_plan[use].name, why, got.ppm);
    } else if (use != AUDIO_HUB_CLK_APLL) {
        ESP_LOGW(TAG, "I2S clock: %s (%s, %+" PRId32 " ppm), not the APLL (docs/runbooks/p4-audio-clock.md)",
                 s_plan[use].name, why, got.ppm);
    } else {
        ESP_LOGI(TAG, "I2S clock: %s (%s, %+" PRId32 " ppm)", s_plan[use].name, why, got.ppm);
    }
    return use;
}

/* s31tdm: no candidates to choose from (the TDM format of Test 3.1b runs on the APLL): measure it on bus A as the boot
 * probe measures a candidate (DMA frames and WS edges against the crystal, 200 ms) and log it. The once-a-minute check
 * follows as in every build. */
static void tdm_clock_log(void)
{
    vTaskDelay(pdMS_TO_TICKS(CLK_PROBE_SETTLE_MS));
    uint32_t b0, b1, w = 0;
    int64_t t0, t1, tw0 = 0, tw1 = 0;
    eof_read(&b0, &t0);
    bool wire = ws_take(&w, &tw0);
    const int64_t start = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(CLK_PROBE_MS));
    eof_read(&b1, &t1);
    wire = wire && ws_take(&w, &tw1);
    const clk_check_rate_t dma = dma_rate(b0, t0, b1, t1, esp_timer_get_time() - start, CLK_CHECK_PROBE_OK_PPM);
    clk_check_rate_t wr = {0};
    if (wire) {
        wr = clk_check_rate(w, tw1 - tw0, CLK_CHECK_PROBE_OK_PPM);
    }
    char a[48], b[48];
    fmt_rate(a, sizeof a, dma);
    fmt_rate(b, sizeof b, wr);
    const bool good = dma.millihz != 0 && clk_check_within(dma.ppm, CLK_CHECK_PROBE_OK_PPM);
    ESP_LOG_LEVEL(good ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG,
                  "TDM clock (both buses, APLL 98.304 MHz, MCLK 1024 fs, BCLK %u Hz) on bus A: DMA %s, wire %s%s",
                  (unsigned)AUDIO_HUB_TDM_BCLK_HZ, a, b,
                  good ? "" : ": the broadcasts, the phones' streams and the laptop run off 48 kHz");
}

static void log_rate(const hub_input_rate_t *r, const char *late);

/* The audio task's events (hub_event_t), printed here instead of in the audio task. The texts of the
 * stream lines are the ones the audio task used to print (runbooks grep them). */
static void log_event(const hub_event_t *e)
{
    char late[40] = "";
    int64_t late_ms = (esp_timer_get_time() - e->t_us) / 1000;
    if (late_ms >= 100) {
        snprintf(late, sizeof late, " [%" PRId64 " ms ago]", late_ms);
    }
    if (e->is_rate) {
        log_rate(&e->rate, late);
        return;
    }
#if JOBS_ON
    if (e->is_jobs) {
        jobs_log();
        return;
    }
#endif
#if COST_ON
    if (e->is_cost) {
        cost_log();
        return;
    }
#endif
    if (e->is_tdm) {
        tdm_log(late);
        return;
    }
    if (e->is_pause) {
        const char bus = (char)('A' + e->pause_bus);
        const int s31 = e->pause_bus + 1;
        if (!e->pause_restart && e->pause_err != ESP_OK) {
            ESP_LOGE(TAG, "TDM bus %c (S31 #%d): cannot stop the clock (%s): no gap, the S31's slot order stays as it "
                     "is%s", bus, s31, esp_err_to_name(e->pause_err), late);
        } else if (!e->pause_restart) {
            ESP_LOGW(TAG, "TDM bus %c (S31 #%d): clock stopped for %" PRIu32 " ms so the S31's receiver starts again in "
                     "the gap (slot order); its broadcasts are silent until then%s", bus, s31, e->pause_ms, late);
        } else if (e->pause_err != ESP_OK) {
            ESP_LOGE(TAG, "TDM bus %c (S31 #%d): clock start after the pause: %s (pause %" PRIu32 ")%s", bus, s31,
                     esp_err_to_name(e->pause_err), e->pause_n, late);
        } else if (e->pause_ws_edges > 0) {
            ESP_LOGE(TAG, "TDM bus %c (S31 #%d): clock started again after %" PRIu32 " ms, but %" PRId32 " WS edges "
                     "in the gap: the clock did not stop, the S31 got no gap (docs/runbooks/p4-audio-s31tdm.md "
                     "section 9; pause %" PRIu32 ")%s", bus, s31, e->pause_ms, e->pause_ws_edges, e->pause_n, late);
        } else {
            char edges[24] = "not counted";
            if (e->pause_ws_edges == 0) {
                snprintf(edges, sizeof edges, "0");
            }
            ESP_LOGW(TAG, "TDM bus %c (S31 #%d): clock started again at a frame start after %" PRIu32 " ms (pause %"
                     PRIu32 "; WS edges in the gap: %s)%s", bus, s31, e->pause_ms, e->pause_n, edges, late);
        }
        return;
    }
    if (e->is_lean && e->lean_stereo) {
        if (e->lean_on) {
            ESP_LOGI(TAG, "lean mode on while stereo pairs are sent (AUDIO_HUB_STEREO_LEAN): the router meters and "
                          "checks one block in %d; the sound is unchanged%s",
                     ROUTER_LEAN_EVERY, late);
        } else {
            ESP_LOGI(TAG, "lean mode off: no stereo pairs sent any more, load %u %%: every block metered again%s",
                     (unsigned)e->behind_load, late);
        }
        return;
    }
    if (e->is_lean && e->lean_on) {
        ESP_LOGW(TAG, "lean mode on: %u blocks in the last second, load %u %%: the router meters and checks one "
                      "block in %d until the load stays at %u %% or less for %u s; the sound is unchanged%s",
                 (unsigned)e->behind_blocks, (unsigned)e->behind_load, ROUTER_LEAN_EVERY,
                 (unsigned)HUB_STALL_LEAN_OFF_PCT, (unsigned)HUB_STALL_LEAN_OFF_S, late);
        return;
    }
    if (e->is_lean) {
        ESP_LOGI(TAG, "lean mode off: load %u %%, %u blocks a second: every block metered again%s",
                 (unsigned)e->behind_load, (unsigned)e->behind_blocks, late);
        return;
    }
    if (e->is_behind) {
        ESP_LOGW(TAG, "audio task behind real time: %u blocks in a second (200 = real time), load %u %%: every "
                      "output played silence in between; %" PRIu32 " such seconds since start "
                      "(docs/runbooks/p4-audio-stall.md)%s",
                 (unsigned)e->behind_blocks, (unsigned)e->behind_load, e->behind_s, late);
        return;
    }
    const hub_input_event_t *in = &e->in;
    switch (in->ev) {
    case HUB_INPUT_EV_NONE: {
        /* stall (2026-10-08): the largest part, the trim's share of the input, the slowest tap callback */
        char tap[48] = "";
        if (e->slow_tap_kind != HUB_TAP_NONE) {
            snprintf(tap, sizeof tap, ", slowest tap %s %" PRIu32 " us",
                     audio_hub_tap_kind_name((audio_hub_tap_kind_t)e->slow_tap_kind), e->slow_tap_max_us);
        }
        ESP_LOGW(TAG, "audio block took %" PRIu32 " us (input %" PRIu32 ", router %" PRIu32 ", taps %" PRIu32
                 " us)%s%s; %" PRIu32 " more over 5 ms since the last such line; largest part %s (trim %" PRIu32
                 " us, delay line %" PRIu32 " us%s)%s%s",
                 e->slow_us, e->slow_in_us, e->slow_route_us, e->slow_tap_us,
                 e->slow_us > DMA_CUSHION_US ? (DMA_BLOCKS == 3 ? ": over the DMA's 10 ms" : ": over the DMA's cushion")
                                             : "",
                 e->slow_us > DMA_CUSHION_US ? ", the buses may have carried silence" : "", e->slow_more,
                 audio_hub_stall_cause_name((audio_hub_stall_cause_t)e->slow_cause), e->slow_trim_us,
                 e->slow_delay_us, tap, e->slow_new_max ? "; the slowest block since start" : "", late);
        break;
    }
    case HUB_INPUT_EV_RUNNING:
        ESP_LOGI(TAG, "USB stream running (FIFO %" PRIu32 " us)%s", in->fifo_us, late);
        break;
    case HUB_INPUT_EV_STOPPED_EARLY:
        ESP_LOGI(TAG, "USB stream stopped before it ran: buses carry silence%s", late);
        break;
    case HUB_INPUT_EV_STOPPED:
        if (in->dry_at_stop) {
            ESP_LOGI(TAG, "USB stream stopped: buses carry silence (FIFO %" PRIu32 "..%" PRIu32 " us while "
                     "running); the FIFO ran dry before the laptop closed the stream: not an underrun (%" PRIu32
                     " such stops)%s", in->fifo_min_us, in->fifo_max_us, in->underruns_at_stop, late);
        } else {
            ESP_LOGI(TAG, "USB stream stopped: buses carry silence (FIFO %" PRIu32 "..%" PRIu32
                     " us while running)%s", in->fifo_min_us, in->fifo_max_us, late);
        }
        break;
    case HUB_INPUT_EV_UNDERRUN: {
        /* At most one line a second: the High-Speed card underran ~19 times a second (2026-10-02) and
         * its lines pushed everything else out of the log ring. The 5 s "USB input" line has the totals. */
        static int64_t s_last_us;
        static uint32_t s_last_n;
        if (s_last_us != 0 && e->t_us - s_last_us < 1000000 && in->underruns > s_last_n) {
            break;
        }
        uint32_t more = (s_last_n != 0 && in->underruns > s_last_n + 1) ? in->underruns - s_last_n - 1 : 0;
        s_last_us = e->t_us;
        s_last_n = in->underruns;
        ESP_LOGW(TAG, "USB underrun %" PRIu32 ": the FIFO ran dry inside the stream and data came again (lowest "
                 "level %" PRIu32 " us); the buses carried silence for the gap (faded); %" PRIu32 " more since "
                 "the last such line%s", in->underruns, in->fifo_min_us, more, late);
        break;
    }
    }
}

/* A window of the received USB rate (hub_input.c): what reached the FIFO against what the buses played,
 * both counted in I2S blocks. A healthy stream reads +-0 ppm (the feedback holds the level); a negative
 * value with gaps means USB data never reached the FIFO (docs/runbooks/p4-audio-usb-input.md). */
static void log_rate(const hub_input_rate_t *r, const char *late)
{
    int32_t mag = r->ppm < 0 ? -r->ppm : r->ppm;
    bool bad = r->gaps > 0 || mag >= HUB_INPUT_RATE_NEWS_PPM;
    bool print = r->report;
    char usb[96] = ""; /* sample-true (2026-10-09): the USB packet slots of the window (usb_audio_rx_totals()) */
#if USB_RX_TOTALS_ON
    /* Monitor task only. A slot the laptop left empty or the endpoint missed is concealed with a copy of the last
     * one (the film's timeline stays exact) or, beyond 8 ms at once, left to the FIFO: those frames are gone from
     * the film, which then runs early by them (the 2026-10-09 kit: 743 ppm of the slots, the film 0.08 % early). */
    static usb_audio_rx_totals_t prev;
    usb_audio_rx_totals_t t;
    usb_audio_rx_totals(&t);
    if (t.stream_starts != prev.stream_starts) {
        memset(&prev, 0, sizeof prev);
    }
    const uint32_t missing = t.missing - prev.missing;
    const uint32_t concealed = t.concealed - prev.concealed;
    const uint32_t left = missing > concealed ? missing - concealed : 0;
    const uint32_t left_us = (uint32_t)((uint64_t)left * t.slot_frames * 1000000u / RATE);
    prev = t;
    if (missing || concealed || r->report) {
        snprintf(usb, sizeof usb, ", USB slots missing %" PRIu32 " (concealed %" PRIu32 ", lost %" PRIu32 ".%01" PRIu32
                 " ms)", missing, concealed, left_us / 1000u, left_us % 1000u / 100u);
    }
    if (left) {
        bad = true;
        print = true;
    }
#endif
    if (!print) {
        return;
    }
    uint32_t pad_ms = r->pad_frames / (RATE / 1000);
    esp_log_level_t lvl = bad ? ESP_LOG_WARN : ESP_LOG_INFO;
    char trims[48] = ""; /* the cushion variant's catch-up trim (hub_input.h) */
    if (h.ahead || r->trims) {
        snprintf(trims, sizeof trims, ", %" PRIu32 " trims (%" PRIu32 ".%" PRIu32 " ms skipped)", r->trims,
                 r->trim_frames / (RATE / 1000), (r->trim_frames % (RATE / 1000)) * 10 / (RATE / 1000));
    }
    char lag[112] = ""; /* pair-cost2: only in windows with stereo pairs (hub_input_lag() on) */
    if (r->lag_blocks) {
        snprintf(lag, sizeof lag, "; pace: task lag max %" PRIu32 " us taken out of the level in %" PRIu32
                 " blocks, %" PRIu32 " trims held back", r->lag_max_us, r->lag_blocks, r->lag_held);
    }
    ESP_LOG_LEVEL(lvl, TAG, "USB input over %" PRIu32 " s: %" PRIu32 ".%03" PRIu32 " Hz received, %+" PRId32
                  " ppm against the I2S (%" PRIu32 " of %" PRIu32 " frames), %" PRIu32 " ms of silence in %" PRIu32
                  " gaps%s%s, FIFO %" PRIu32 "..%" PRIu32 " us after the blocks (window %" PRIu32 ")%s%s%s",
                  r->played_frames / RATE, r->rx_millihz / 1000u, r->rx_millihz % 1000u, r->ppm, r->rx_frames,
                  r->played_frames, pad_ms, r->gaps, trims, usb, r->fifo_min_us, r->fifo_max_us, r->window,
                  r->ppm <= -HUB_INPUT_RATE_NEWS_PPM ? ": USB data is missing before the FIFO" : "", lag, late);
}

/* One minute window closed: the frame rate over it against esp_timer, into the stats and the log. */
typedef struct {
    uint32_t b0;
    int64_t t0;
    int64_t start;
    bool wire;
    int64_t tw0;
    clk_check_confirm_t confirm;
    unsigned pause_gen; /* s_pause_gen at the window's start */
} clk_mon_t;

static void clk_window_begin(clk_mon_t *m)
{
    uint32_t w = 0;
    m->pause_gen = atomic_load_explicit(&s_pause_gen, memory_order_relaxed);
    eof_read(&m->b0, &m->t0);
    m->wire = ws_take(&w, &m->tw0);
    m->start = esp_timer_get_time();
}

static void clk_window_close(clk_mon_t *m)
{
    uint32_t b1, w = 0;
    int64_t t1, tw1 = 0;
    eof_read(&b1, &t1);
    int64_t now = esp_timer_get_time();
    clk_check_rate_t dma = dma_rate(m->b0, m->t0, b1, t1, now - m->start, CLK_CHECK_WARN_PPM);
    clk_check_rate_t wr = {0};
    int32_t steps = 0;
    if (m->wire && ws_take(&w, &tw1)) {
        wr = clk_check_rate(w, tw1 - m->tw0, CLK_CHECK_WARN_PPM);
        steps = clk_check_step_offset(w, tw1 - m->tw0, dma.millihz, CLK_WS_PCNT_LIMIT, CLK_STEP_TOL_EDGES);
        m->tw0 = tw1;
    }
    m->b0 = b1;
    m->t0 = t1;
    m->start = now;

    clk_check_verdict_t v = clk_check_confirm(&m->confirm, dma, wr, steps);
    bool warn = v == CLK_CHECK_WARN;
    h.st.clk_millihz = dma.millihz;
    h.st.clk_ppm = dma.ppm;
    h.st.clk_wire_millihz = wr.millihz;
    h.st.clk_wire_ppm = wr.ppm;
    h.st.clk_warn = warn;
    h.st.clk_warnings += warn ? 1u : 0u;
    h.st.clk_suspects += v == CLK_CHECK_SUSPECT ? 1u : 0u;
    h.st.clk_checks++;

    char a[48], b[48];
    fmt_rate(a, sizeof a, dma);
    fmt_rate(b, sizeof b, wr);
    if (warn) {
        ESP_LOGW(TAG, "clock check %" PRIu32 ": %s, wire %s, I2S %s: beyond +-%u ppm (%s), the broadcasts, the "
                 "phones' streams and the laptop run off 48 kHz", h.st.clk_checks, a, b, clk_name(h.st.clk),
                 (unsigned)CLK_CHECK_WARN_PPM, dma.warn && wr.warn ? "both measures" : "two checks in a row");
    } else if (v == CLK_CHECK_SUSPECT && steps != 0 && !dma.warn) {
        ESP_LOGI(TAG, "clock check %" PRIu32 ": %s, wire %s, I2S %s: the wire count is %+" PRId32 " x %u edges off "
                 "the DMA count, a counting glitch, not the clock (no warning)", h.st.clk_checks, a, b,
                 clk_name(h.st.clk), steps, (unsigned)CLK_WS_PCNT_LIMIT);
    } else if (v == CLK_CHECK_SUSPECT) {
        ESP_LOGI(TAG, "clock check %" PRIu32 ": %s, wire %s, I2S %s: %s beyond +-%u ppm in this check only, not "
                 "confirmed (a warning if the next check sees it too)", h.st.clk_checks, a, b,
                 clk_name(h.st.clk), dma.warn ? "DMA" : "wire", (unsigned)CLK_CHECK_WARN_PPM);
    } else {
        ESP_LOGI(TAG, "clock check %" PRIu32 ": %s, wire %s, I2S %s", h.st.clk_checks, a, b,
                 clk_name(h.st.clk));
    }
}

/* dac5122: the PCM5122 at start (monitor task, so the I2C traffic and the wait for its run state never hold up
 * audio_hub_start()): one log line with what it found; no answer = absent, nothing else changes. */
static void line_start(void)
{
    const int level = atomic_load(&s_line.level_want); /* hall-pair: a level or mute set before the DAC started */
    const int muted = atomic_load(&s_line.muted_want);
    const pcm5122_cfg_t cfg = {
        .level_db = level != AUDIO_HUB_LINE_KEEP ? level : LINE_LEVEL_DB,
        .muted = muted != AUDIO_HUB_LINE_KEEP && muted != 0,
        .aofs = PCM5122_AOFS_LINE,
        .bckp = false,
    };
    char where[256];
    char lat[24];
    char what[48];
    fmt_ms(lat, sizeof lat, line_latency_us());
    const hub_line_pick_t pick = hub_line_pick_unpack(atomic_load(&s_line.pick));
    hub_line_pick_text(&pick, what, sizeof what);
    snprintf(where, sizeof where, "plays %s from bus B slots %d/%d: DIN GPIO%d, BCK GPIO%d (bus A's BCLK), LRCK "
             "GPIO%d (bus A's WS); line latency %s (estimate)", what, HUB_LINE_SLOT_L, HUB_LINE_SLOT_R, LINE_DIN_GPIO,
             LINE_BCK_GPIO, s_line.ws_gpio, lat);
    const size_t dma_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    const esp_err_t started = line_dac_start(&cfg, where);
    /* 11-03: what the DAC's I2C bus and device take of the DMA-capable heap (one line at boot) */
    ESP_LOGI(TAG, "line out: the DAC's I2C objects took %d B of the DMA-capable heap (%u B free now)",
             (int)dma_before - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    if (started != ESP_OK) {
        return;
    }
    /* a setter that ran while the DAC started found no DAC yet: take its values now */
    const int level2 = atomic_load(&s_line.level_want);
    const int muted2 = atomic_load(&s_line.muted_want);
    if (level2 != AUDIO_HUB_LINE_KEEP && level2 != cfg.level_db) {
        (void)line_dac_set_level(level2);
    }
    if (muted2 != AUDIO_HUB_LINE_KEEP && (muted2 != 0) != cfg.muted) {
        (void)line_dac_set_mute(muted2 != 0);
    }
}

/* Monitor task (core 1, low priority): prints the audio task's events as they come, and closes a clock
 * window once a minute. The audio task never waits for it or for the console. dac5122: it also sets up the line
 * out's DAC at its start and checks it every 10 s. */
static void hub_mon_task(void *arg)
{
    clk_mon_t m = {0};
    bool clk_started = false;
    unsigned line_tdm_lines = 0; /* dac5122 */
    if (LINE_ON && h.line) {
        line_start();
    }
    int64_t next_us = esp_timer_get_time() + (int64_t)CLK_CHECK_SETTLE_MS * 1000;
#if PAT_ON
    int64_t pat_next_us = esp_timer_get_time() + PAT_LOG_EVERY_US;
#endif
    for (;;) {
        int64_t now = esp_timer_get_time();
        TickType_t wait = 0;
        int64_t due_us = next_us;
#if PAT_ON
        if (pat_next_us < due_us) {
            due_us = pat_next_us;
        }
#endif
        if (due_us > now) {
            wait = pdMS_TO_TICKS((uint32_t)((due_us - now + 999) / 1000));
            if (wait == 0) {
                wait = 1;
            }
        }
        if (TDMTEST_ON) {
            wait = portMAX_DELAY; /* no clock check: events only */
        }
        hub_event_t e;
        bool got = false;
        if (s_events != NULL) {
            got = xQueueReceive(s_events, &e, wait) == pdTRUE;
        } else if (wait) {
            vTaskDelay(wait);
        }
        if (got) {
            log_event(&e);
            if (LINE_ON && h.line && e.is_tdm && ++line_tdm_lines >= LINE_POLL_TDM_LINES) {
                line_tdm_lines = 0;
                line_dac_poll(); /* dac5122: the DAC's check, every 10 s */
            }
        }
        unsigned lost = atomic_exchange_explicit(&s_events_lost, 0, memory_order_relaxed);
        if (lost) {
            ESP_LOGW(TAG, "%u audio events not logged (their queue was full)", lost);
        }
#if PAT_ON
        if (esp_timer_get_time() >= pat_next_us) {
            pattern_log();
            pat_next_us += PAT_LOG_EVERY_US;
            if (pat_next_us <= esp_timer_get_time()) {
                pat_next_us = esp_timer_get_time() + PAT_LOG_EVERY_US;
            }
        }
#endif
        if (got || esp_timer_get_time() < next_us || TDMTEST_ON) {
            continue;
        }
        if (!clk_started) {
            clk_window_begin(&m);
            clk_started = true;
        } else if (atomic_load_explicit(&s_pause_gen, memory_order_relaxed) != m.pause_gen || (m.pause_gen & 1u)) {
            /* tdm-pause: bus A's clock stopped in this window (its frames and WS edges are short by the gap): no
             * verdict, a new window */
            ESP_LOGI(TAG, "clock check: window skipped, bus A's clock was paused in it (S31 restart)");
            clk_window_begin(&m);
        } else {
            clk_window_close(&m);
        }
        next_us += (int64_t)CLK_CHECK_PERIOD_MS * 1000;
        if (next_us <= esp_timer_get_time()) {
            next_us = esp_timer_get_time() + (int64_t)CLK_CHECK_PERIOD_MS * 1000; /* fell behind: no short windows */
        }
    }
}

esp_err_t audio_hub_start(const audio_hub_pins_t *pins, const router_map_t *map)
{
    static void *s_ahead; /* kept across starts: allocated once (the input's frame size is fixed per boot) */
    memset(&h, 0, sizeof h);
    hub_stall_set_dma_blocks(&h.stall, DMA_BLOCKS, BLOCK_US); /* dma-cushion: late and behind for this depth */
    hub_pace_init(&h.pace, BLOCK_US);                         /* pair-cost2: tracked while stereo pairs are sent */
    uint8_t ch = usb_audio_channels();
    h.in_ch = ch;
    h.in_bits = 16;
    h.phone_feeds = ROUTER_PHONE_FEEDS;
    if (WIDE_ON) {
        if (wide_alloc()) {
            h.wide = true;
            h.nar_ch = ch;
#if WIDE_READ24
            h.in_ch = usb_audio_wire_channels();
            h.in_bits = usb_audio_sample_bits();
#else
            h.in_ch = ROUTER_MAX_IN_CH_ALL;
#endif
            h.phone_feeds = ROUTER_PHONE_FEEDS_ALL;
        } else {
            ESP_LOGE(TAG, "wide16: no PSRAM for the wide path's blocks (about 38 KB): the hub runs %u channels x 16 bit",
                     ch);
        }
    }
    if (TDM_ON) {
        /* s31tdm: both buses' TDM blocks (7.5 KB, kept across starts), in internal RAM if WIDE_INTERNAL_RESERVE stays
         * free after them (the router writes them slot by slot, as the wide path's), else PSRAM */
        static int32_t *s_tdm_mem;
        static bool s_tdm_internal;
        if (s_tdm_mem == NULL) {
            const size_t bytes = ROUTER_BUSES * TDM_BLOCK_BYTES;
            if (internal_fits(bytes)) {
                s_tdm_mem = heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                s_tdm_internal = s_tdm_mem != NULL;
            }
            if (s_tdm_mem == NULL) {
                s_tdm_mem = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            }
        }
        if (s_tdm_mem == NULL) {
            ESP_LOGE(TAG, "s31tdm: no memory for the TDM buses' blocks (%u bytes)",
                     (unsigned)(ROUTER_BUSES * TDM_BLOCK_BYTES));
            return ESP_ERR_NO_MEM;
        }
        h.tdm[0] = s_tdm_mem;
        h.tdm[1] = s_tdm_mem + TDM_BLOCK_WORDS;
        h.tdm_internal = s_tdm_internal;
        h.tdm_wide = h.wide;
        if (!h.wide) {
            ESP_LOGE(TAG, "s31tdm: no wide path (no PSRAM for its blocks): the TDM buses carry the 16-bit stereo outputs "
                          "on slots 0-1 (slots 2-3 silent but for the one-board fold)");
        }
    }
    const uint32_t frame_bytes = h.in_ch * (uint32_t)(h.wide ? sizeof(int32_t) : sizeof(int16_t));
    if (s_wide == NULL) {
        s_wide = heap_caps_calloc((size_t)BLOCK_FRAMES * AUDIO_HUB_WIDE_STREAM_CHANNELS, sizeof(int32_t),
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_wide == NULL) {
            ESP_LOGW(TAG, "no PSRAM for the wide stream tap's block (15 KB): wide stream taps get nothing");
        }
    }
    hub_input_init(&h.in, frame_bytes, BLOCK_FRAMES, (uint32_t)CONFIG_HUB_USB_TARGET_MS * (RATE / 1000) * frame_bytes,
                   RATE);
    hub_fb_init(&h.fb, (float)USB_FB_BOOST_HZ);
    if (USB_TRIM_ON) {
        /* core16 (2026-10-09): in PSRAM, also on the wide path (it was internal RAM since the stall fix). A trim reads
         * it once, and trims are rare since sample-true; its 15 KB of internal RAM is DMA-capable RAM the microSD and
         * the encoders' image need (2026-10-09). */
        if (s_ahead == NULL) {
            s_ahead = heap_caps_calloc(BLOCK_FRAMES, frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        h.ahead = s_ahead;
        if (h.ahead) {
            /* at once above the DMA's cushion (dma-cushion: 2 blocks with 3; a lag the DMA covers is not trimmed) */
            hub_input_set_trim(&h.in, BLOCK_FRAMES * frame_bytes, HUB_INPUT_TRIM_HOLD_BLOCKS,
                               hub_input_trim_ceil_blocks(DMA_BLOCKS) * BLOCK_FRAMES * frame_bytes);
        } else {
            ESP_LOGE(TAG, "no PSRAM for the catch-up trim's block: the USB input runs without it");
        }
    }
    if (s_events == NULL) {
        s_events = xQueueCreate(HUB_EVENTS, sizeof(hub_event_t));
    }
    if (s_events == NULL) {
        ESP_LOGW(TAG, "no memory for the event queue: the USB stream lines will not be logged");
    }

    router_cfg_t rc;
    router_default_cfg(&rc, RATE, h.in_ch);
    rc.in_fmt = h.wide ? ROUTER_FMT_S32 : ROUTER_FMT_S16;
    rc.out_fmt = h.wide ? ROUTER_FMT_S32 : ROUTER_FMT_S16;
    rc.phone_feeds = h.phone_feeds;
    rc.bus_slots = h.tdm_wide ? ROUTER_TDM_SLOTS : 0; /* s31tdm: 4 slots a bus */
    rc.xfade_ms = ROUTER_XFADE_MS_DEFAULT; /* routing changes on air never click */
    rc.check_ms = ROUTER_CHECK_MS_DEFAULT; /* routing check: measures only, never changes a route */
    if (!router_init(&h.router, &rc) || (map && !router_set_map(&h.router, map))) {
        return ESP_ERR_INVALID_ARG;
    }
    fold_from_map(map); /* the boot profile's map: the one-board fold before the first block */
    if (LINE_ON) {
        /* dac5122: bus B becomes the DAC's slave bus only when it has no S31 pins (the enc* variants) */
        const bool pinless = pins->bclk_gpio[1] < 0 && pins->ws_gpio[1] < 0 && pins->dout_gpio[1] < 0;
        h.line = TDM_ON && h.tdm_wide && pinless;
        s_line.ws_gpio = pins->ws_gpio[0];
        const hub_line_pick_t first = hub_line_pick_unpack(atomic_load(&s_line.pick)); /* hall-pair: no dip at start */
        hub_line_sel_init(&h.line_sel, &first);
        if (!pinless) {
            ESP_LOGE(TAG, "line out (dac5122): off, bus B has S31 pins (BCLK %d WS %d DOUT %d); it needs the enc* "
                     "variants, which give them to the encoder link", pins->bclk_gpio[1], pins->ws_gpio[1],
                     pins->dout_gpio[1]);
        } else if (!h.line) {
            ESP_LOGE(TAG, "line out (dac5122): off, no 4-slot TDM buses (the wide path has no memory)");
        }
    }
#if PAT_ON
    pattern_start(); /* the identity route replaces the map given */
#endif
    if (TDMTEST_ON) {
        /* Test 3.1a: tdm_test takes the I2S controllers; h.st.clk stays AUDIO_HUB_CLK_NONE. */
        esp_err_t err = tdm_test_start();
        if (err) {
            ESP_LOGE(TAG, "TDM bus test start failed: %s", esp_err_to_name(err));
            return err;
        }
    } else if (TDM_ON) {
        /* s31tdm: both TDM buses on the one APLL, then the clock measured on bus A and logged (no candidates). */
        portENTER_CRITICAL(&s_eof.lock);
        s_eof.blocks = 0;
        s_eof.t_us = 0;
        portEXIT_CRITICAL(&s_eof.lock);
        for (int i = 0; i < ROUTER_BUSES; i++) {
            /* dac5122: the slave bus B first (waiting for bus A's clock), bus A then starts it */
            const int b = h.line ? ROUTER_BUSES - 1 - i : i;
            esp_err_t err = tdm_bus_init(b, pins);
            if (err) {
                ESP_LOGE(TAG, "TDM bus %c (I2S%d) init failed: %s", 'A' + b, b, esp_err_to_name(err));
                return err;
            }
            if (LINE_ON && h.line && b == HUB_LINE_BUS) {
                line_bus_inputs(pins);
            }
        }
        if (LINE_ON && h.line) {
            line_bck_copy();
        }
        if (s_ws_pcnt == NULL) {
            ws_counter_start(pins->ws_gpio[0]);
        }
        h.st.clk = AUDIO_HUB_CLK_APLL; /* monitor_out follows it: its I2S2 on the APLL the buses hold */
        tdm_clock_log();
        /* slot-tag: the restart's silence, tagged (else s_tdm_zero, untagged: the S31 then finds the tags 15 ms later) */
        if (TDM_TAG_ON && s_tdm_silence == NULL) {
            s_tdm_silence = heap_caps_calloc(TDM_BLOCK_WORDS, sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (s_tdm_silence != NULL) {
                hub_tdm_tag_frames(s_tdm_silence, BLOCK_FRAMES, TDM_SLOTS);
            }
        }
        /* tdm-pause: nothing asked yet; the timer that paces the audio task while both buses are stopped */
        hub_pause_init(&s_pause);
        hub_pause_link(&s_pause, LINE_ON && h.line); /* night-1101: the DAC's slave bus B pauses as one with bus A */
        s_pause_pacing = false;
        const esp_timer_create_args_t pa = {.callback = tdm_pace, .name = "hub_pause"};
        if (s_pause_timer == NULL && esp_timer_create(&pa, &s_pause_timer) != ESP_OK) {
            s_pause_timer = NULL;
            ESP_LOGW(TAG, "no memory for the TDM pause timer: audio_hub_tdm_pause() refuses (an S31 restart gets no "
                          "clock gap)");
        }
    } else {
        /* Bus 0 first and alone: the boot probe measures the clock candidates on it (about 0.7 s), then
         * bus 1 starts on the chosen clock. */
        portENTER_CRITICAL(&s_eof.lock);
        s_eof.blocks = 0;
        s_eof.t_us = 0;
        portEXIT_CRITICAL(&s_eof.lock);
        esp_err_t err = i2s_bus_init(0, pins, s_probe_order[0]);
        if (err) {
            ESP_LOGE(TAG, "I2S bus 0 init failed: %s", esp_err_to_name(err));
            return err;
        }
        if (s_ws_pcnt == NULL) {
            ws_counter_start(pins->ws_gpio[0]);
        }
        h.st.clk = clock_probe();
        for (int b = 1; b < ROUTER_BUSES; b++) {
            err = i2s_bus_init(b, pins, h.st.clk);
            if (err) {
                ESP_LOGE(TAG, "I2S bus %d init failed: %s", b, esp_err_to_name(err));
                return err;
            }
        }
    }
#if JOBS_ON
    jobs_start();
#endif
#if COST_ON
    hub_cost_init(&s_cost);
    ESP_LOGI(TAG, "cost line on (AUDIO_HUB_TAP_COST): two 'cost' lines every %d blocks, per job avg/max us by the "
                  "cycle counter at %d MHz",
             HUB_COST_WINDOW_BLOCKS, esp_clk_cpu_freq() / 1000000);
#endif
    if (xTaskCreatePinnedToCore(hub_audio_task, "hub_audio", 6144, NULL, 23, &s_audio_task, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (TDMTEST_ON) {
        static esp_timer_handle_t s_pace;
        const esp_timer_create_args_t ta = {.callback = tdm_pace, .name = "hub_pace"};
        if (s_pace == NULL && esp_timer_create(&ta, &s_pace) != ESP_OK) {
            return ESP_ERR_NO_MEM;
        }
        esp_timer_start_periodic(s_pace, (uint64_t)BLOCK_FRAMES * 1000000u / RATE);
    }
    if (xTaskCreatePinnedToCore(hub_mon_task, "hub_mon", 4096, NULL, 2, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the monitor task: no once-a-minute clock check, no USB stream lines");
    }
#if TDM_CONSOLE_ON
    tdm_console_start();
#endif
    if (TDMTEST_ON) {
        ESP_LOGW(TAG, "%u USB channels, %u phone feeds, FIFO target %d ms: TDM bus test build, no S31 buses; the "
                      "audio task runs on a 5 ms timer (the hub load)", h.in_ch, h.phone_feeds, CONFIG_HUB_USB_TARGET_MS);
    } else if (TDM_ON) {
        ESP_LOGW(TAG, "s31tdm (bench): %u USB channels -> 2 TDM buses (Philips TDM, 4 x 32-bit slots, 24-bit samples "
                      "left-aligned, 48 kHz, BCLK %u Hz, %s) + %u phone feeds, FIFO target %d ms, crossfade %d ms, "
                      "routing check %d ms",
                 h.in_ch, (unsigned)AUDIO_HUB_TDM_BCLK_HZ, clk_name(h.st.clk), h.phone_feeds, CONFIG_HUB_USB_TARGET_MS,
                 ROUTER_XFADE_MS_DEFAULT, ROUTER_CHECK_MS_DEFAULT);
        ESP_LOGW(TAG, "s31tdm: bus A = I2S0 BCLK %d WS %d DOUT %d -> S31 board A slots 0-3; bus B = I2S1 BCLK %d WS %d "
                      "DOUT %d -> S31 board B slots 0-3; one-board fold %s (board B slots 0-1 also on bus A slots 2-3; "
                      "%s); router %s; TDM blocks in %s RAM, DMA %d x %u B a bus in %s",
                 pins->bclk_gpio[0], pins->ws_gpio[0], pins->dout_gpio[0], pins->bclk_gpio[1], pins->ws_gpio[1],
                 pins->dout_gpio[1], atomic_load(&s_tdm_one_board) ? "on" : "off",
                 s_fold.built ? "automatic: on while the profile has board B broadcasts" : "not a one-board build",
                 h.tdm_wide ? "4 slots a bus, 32-bit" : "stereo 16-bit (no wide path)", h.tdm_internal ? "internal" : "PSRAM",
                 TDM_DMA_DESC, (unsigned)TDM_BLOCK_BYTES,
                 s_tdm_dma_internal[0] && s_tdm_dma_internal[1] ? "internal RAM"
                 : s_tdm_dma_internal[0]                         ? "internal RAM (bus A) / PSRAM (bus B)"
                 : s_tdm_dma_internal[1]                         ? "PSRAM (bus A) / internal RAM (bus B)"
                                                                 : "PSRAM");
    } else {
        ESP_LOGI(TAG, "%u USB channels -> 2 I2S buses (%s, 48 kHz, 16-bit) + %u phone feeds, FIFO target %d ms, "
                 "crossfade %d ms, routing check %d ms", h.in_ch, s_plan[h.st.clk].name, h.phone_feeds,
                 CONFIG_HUB_USB_TARGET_MS, ROUTER_XFADE_MS_DEFAULT, ROUTER_CHECK_MS_DEFAULT);
    }
    if (h.wide) {
        ESP_LOGW(TAG, "wide16 (bench): %u USB channels x %u bit into the router (32-bit), %u phone feeds; %s; %s, the "
                 "8-wide stream tap and the delay line get 16 bit, the wide stream tap 32",
                 h.in_ch, h.in_bits, h.phone_feeds,
                 TDM_ON ? "the S31 TDM buses and their delay line get 24 bit" : "the S31 buses",
                 WIDE_READ24 ? "p4-usb's 32-bit read" : "no 32-bit USB read in this build: USB 1-8 widened from 16 bit, "
                                                         "USB 9-16 silent");
        ESP_LOGI(TAG, "wide16: the wide path's buffers (%u bytes) in %s RAM (%u KB internal free after them)",
                 (unsigned)WIDE_BYTES, s_w_internal ? "internal" : "PSRAM",
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024));
    }
    if (CONFIG_HUB_USB_TARGET_MS != 8 || h.ahead || USB_FB_BOOST_HZ > 0) {
        ESP_LOGW(TAG, "USB input cushion (bench): target %d ms (a stream starts at %d ms; the default is 8), "
                 "input latency %" PRIu32 " us counted in T's budget; catch-up trim %s%s; feedback +-240 Hz, up "
                 "to +%d Hz below the target", CONFIG_HUB_USB_TARGET_MS, CONFIG_HUB_USB_TARGET_MS + 5,
                 hub_delay_input_us(CONFIG_HUB_USB_TARGET_MS, BLOCK_FRAMES, RATE),
                 h.ahead ? "above the target +5 ms for 2 s or +" : "off",
                 h.ahead ? (DMA_BLOCKS == 3 ? "10 ms at once" : DMA_BLOCKS == 4 ? "15 ms at once"
                                                         : DMA_BLOCKS == 5 ? "20 ms at once" : "25 ms at once")
                         : "",
                 USB_FB_BOOST_HZ > 240 ? USB_FB_BOOST_HZ : 240);
    }
    if (PACE_ALL_ON || STEREO_PACE_ON) {
        ESP_LOGI(TAG, "USB input pace (hub_pace.h): the catch-up trim and the feedback hold the input less the audio "
                      "task's lag behind its I2S pace, %s (the 5 s 'USB input' line: '; pace: task lag max ...')",
                 PACE_ALL_ON ? "every profile (AUDIO_HUB_PACE_ALL)" : "only while stereo pairs are sent");
    }
    if (DMA_BLOCKS != 3) {
        uint32_t lat[AUDIO_HUB_PATHS];
        lat_est(lat);
        ESP_LOGW(TAG, "DMA cushion (AUDIO_HUB_DMA_BLOCKS): %d blocks of 5 ms on each bus (%d ms; 3 = 15 ms as before): "
                      "the task may lag %d ms before a bus plays silence; late block over %" PRIu32 " us, behind real "
                      "time below %u blocks a second; Auracast path +%d ms (estimate %" PRIu32 " us; a set latency gets "
                      "the same), its delay %d ms shorter at T",
                 DMA_BLOCKS, DMA_BLOCKS * 5, (DMA_BLOCKS - 1) * 5, h.stall.late_us, (unsigned)h.stall.rt_blocks,
                 (DMA_BLOCKS - 3) * 5, lat[AUDIO_HUB_PATH_AURACAST], (DMA_BLOCKS - 3) * 5);
    }
    return ESP_OK;
}

/* s31tdm: the one-board fold for a map the router took (every profile load or apply publishes one; so do a route
 * change and the routing test). Logged once per change of the decision, and when it ends a console override. */
static void fold_from_map(const router_map_t *map)
{
    if (!TDM_ON || map == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_fold_mux);
    const bool log = hub_tdm_fold_map(&s_fold, map);
    const bool on = hub_tdm_fold_on(&s_fold);
    atomic_store(&s_tdm_one_board, on);
    taskEXIT_CRITICAL(&s_fold_mux);
    if (!log) {
        return;
    }
    if (s_fold.built) {
        ESP_LOGW(TAG, "%s", on ? "one-board fold on: profile has board B broadcasts (board B slots 0-1 also on bus A "
                                 "slots 2-3)"
                               : "one-board fold off: all broadcasts on board A");
    } else {
        ESP_LOGW(TAG, "one-board fold off: the console's \"hub fold\" ended at the new map (not a one-board build)");
    }
}

bool audio_hub_set_map(const router_map_t *map)
{
#if PAT_ON
    if (s_pat_on) {
        /* hubpattern24: the identity route stays; a valid map is taken as asked (true), counted, not played */
        if (!router_map_valid(&h.router, map)) {
            return false;
        }
        atomic_fetch_add_explicit(&s_pat_maps_ignored, 1, memory_order_relaxed);
        return true;
    }
#endif
    if (!router_publish_map(&h.router, map)) {
        return false;
    }
    fold_from_map(map);
    return true;
}

bool audio_hub_map_settled(void)
{
    return router_settled(&h.router);
}

static bool add_tap(tap_slot_t *slots, int n, audio_hub_tap_fn fn, void *ctx)
{
    if (fn == NULL) {
        return false;
    }
    for (int t = 0; t < n; t++) {
        bool expected = false;
        if (atomic_compare_exchange_strong(&slots[t].claimed, &expected, true)) {
            slots[t].ctx = ctx;
            atomic_store_explicit(&slots[t].fn, fn, memory_order_release); /* publish after ctx */
            return true;
        }
    }
    return false;
}

bool audio_hub_add_tap(audio_hub_tap_fn fn, void *ctx)
{
    return add_tap(s_tap, AUDIO_HUB_MAX_TAPS, fn, ctx);
}

bool audio_hub_tap_set_idle(audio_hub_tap_fn fn, bool idle)
{
    bool found = false;
    for (int t = 0; fn != NULL && t < AUDIO_HUB_MAX_TAPS; t++) {
        if (atomic_load_explicit(&s_tap[t].fn, memory_order_acquire) == fn) {
            atomic_store_explicit(&s_tap[t].idle, idle, memory_order_relaxed); /* from the next block */
            found = true;
        }
    }
    return found;
}

bool audio_hub_add_feed_tap(audio_hub_tap_fn fn, void *ctx)
{
    return add_tap(s_feed_tap, AUDIO_HUB_MAX_FEED_TAPS, fn, ctx);
}

bool audio_hub_add_stream_tap(audio_hub_tap_fn fn, void *ctx)
{
    return add_tap(s_stream_tap, AUDIO_HUB_MAX_STREAM_TAPS, fn, ctx);
}

bool audio_hub_add_local_stream_tap(audio_hub_tap_fn fn, void *ctx)
{
    return add_tap(s_local_stream_tap, AUDIO_HUB_MAX_LOCAL_STREAM_TAPS, fn, ctx);
}

bool audio_hub_add_wide_stream_tap(audio_hub_tap32_fn fn, void *ctx)
{
    if (fn == NULL) {
        return false;
    }
    for (int t = 0; t < AUDIO_HUB_MAX_WIDE_STREAM_TAPS; t++) {
        bool expected = false;
        if (atomic_compare_exchange_strong(&s_wide_tap[t].claimed, &expected, true)) {
            s_wide_tap[t].ctx = ctx;
            atomic_store_explicit(&s_wide_tap[t].fn, fn, memory_order_release); /* publish after ctx */
            return true;
        }
    }
    return false;
}

bool audio_hub_add_pair_tap(audio_hub_tap32_fn fn, void *ctx)
{
    if (fn == NULL || !WIDE_ON) {
        return false;
    }
    if (atomic_load_explicit(&s_pairs_buf, memory_order_acquire) == NULL) {
        int32_t *buf = heap_caps_calloc((size_t)BLOCK_FRAMES * AUDIO_HUB_PAIR_CHANNELS_MAX, sizeof(int32_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf == NULL) {
            ESP_LOGW(TAG, "no PSRAM for the pair tap's block (%u KB): pair tap refused",
                     (unsigned)(BLOCK_FRAMES * AUDIO_HUB_PAIR_CHANNELS_MAX * sizeof(int32_t) / 1024));
            return false;
        }
        int32_t *expected = NULL;
        if (!atomic_compare_exchange_strong(&s_pairs_buf, &expected, buf)) {
            heap_caps_free(buf); /* another registration was first */
        }
    }
    for (int t = 0; t < AUDIO_HUB_MAX_PAIR_TAPS; t++) {
        bool expected = false;
        if (atomic_compare_exchange_strong(&s_pair_tap[t].claimed, &expected, true)) {
            s_pair_tap[t].ctx = ctx;
            atomic_store_explicit(&s_pair_tap[t].fn, fn, memory_order_release); /* publish after ctx */
            return true;
        }
    }
    return false;
}

bool audio_hub_add_stereo_stream_tap(audio_hub_tap32_fn fn, void *ctx)
{
    if (fn == NULL) {
        return false;
    }
    if (WIDE_ON && atomic_load_explicit(&s_stereo_buf, memory_order_acquire) == NULL) {
        int32_t *buf = heap_caps_calloc((size_t)BLOCK_FRAMES * STEREO_BUF_CHANNELS, sizeof(int32_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf == NULL) {
            ESP_LOGW(TAG, "no PSRAM for the stereo stream tap's block and pairs (%u KB): stereo stream tap refused",
                     (unsigned)(BLOCK_FRAMES * STEREO_BUF_CHANNELS * sizeof(int32_t) / 1024));
            return false;
        }
        int32_t *expected = NULL;
        if (!atomic_compare_exchange_strong(&s_stereo_buf, &expected, buf)) {
            heap_caps_free(buf); /* another registration was first */
        }
    }
    for (int t = 0; t < AUDIO_HUB_MAX_STEREO_STREAM_TAPS; t++) {
        bool expected = false;
        if (atomic_compare_exchange_strong(&s_stereo_tap[t].claimed, &expected, true)) {
            s_stereo_tap[t].ctx = ctx;
            atomic_store_explicit(&s_stereo_tap[t].fn, fn, memory_order_release); /* publish after ctx */
            return true;
        }
    }
    return false;
}

uint32_t audio_hub_stereo_stream_feeds(void)
{
    return atomic_load_explicit(&s_stereo_feeds, memory_order_relaxed);
}

uint32_t audio_hub_feed_stereo(void)
{
    uint32_t bits = 0;
    const unsigned n = router_feeds(&h.router); /* 0 before audio_hub_start(): h is zero */
    for (unsigned k = 0; k < n; k++) {
        if (router_feed_stereo(&h.router, k)) {
            bits |= 1u << k;
        }
    }
    return bits;
}

uint8_t audio_hub_input_channels(void)
{
    return h.in_ch;
}

uint8_t audio_hub_input_bits(void)
{
    return h.in_bits;
}

uint8_t audio_hub_phone_feeds(void)
{
    return h.phone_feeds;
}

void audio_hub_block_pos(audio_hub_block_pos_t *out)
{
    /* h.pos is written by the audio task before its taps run: from a tap callback it is this block's. */
    if (s_audio_task == NULL || xTaskGetCurrentTaskHandle() != s_audio_task) {
        memset(out, 0, sizeof *out);
        return;
    }
    *out = (audio_hub_block_pos_t){.running = h.pos.running, .stream = h.pos.stream, .pos = h.pos.pos,
                                   .read = h.pos.read, .pad = h.pos.pad, .skipped = h.pos.skipped};
}

const char *audio_hub_stall_cause_name(audio_hub_stall_cause_t cause)
{
    switch (cause) {
    case AUDIO_HUB_STALL_INPUT:
        return "input";
    case AUDIO_HUB_STALL_TRIM:
        return "trim";
    case AUDIO_HUB_STALL_ROUTER:
        return "router";
    case AUDIO_HUB_STALL_TAPS:
        return "taps";
    case AUDIO_HUB_STALL_DELAY:
        return "delay line";
    default:
        return "none";
    }
}

const char *audio_hub_tap_kind_name(audio_hub_tap_kind_t kind)
{
    switch (kind) {
    case AUDIO_HUB_TAP_RAW:
        return "raw";
    case AUDIO_HUB_TAP_FEED:
        return "feed";
    case AUDIO_HUB_TAP_LOCAL:
        return "local";
    case AUDIO_HUB_TAP_STREAM:
        return "stream";
    case AUDIO_HUB_TAP_LOCAL_STREAM:
        return "local stream";
    case AUDIO_HUB_TAP_WIDE:
        return "wide";
    default:
        return "none";
    }
}

static void stall_copy(audio_hub_stall_t *dst, const hub_stall_rec_t *r)
{
    *dst = (audio_hub_stall_t){.block_us = r->block_us,
                               .in_us = r->in_us,
                               .trim_us = r->trim_us,
                               .route_us = r->route_us,
                               .taps_us = r->taps_us,
                               .delay_us = r->delay_us,
                               .tap_max_us = r->tap_max_us,
                               .cause = r->cause,
                               .tap = r->tap,
                               .at_ms = r->at_ms};
}

/* The watchdog's records as one block left them (s_stall_pub's sequence count). */
static void stall_read(audio_hub_stats_t *out)
{
    for (int tries = 0; tries < 100; tries++) {
        unsigned seq = atomic_load_explicit(&s_stall_pub.seq, memory_order_acquire);
        if (seq & 1u) {
            continue; /* the audio task is writing (a few dozen stores on the other core) */
        }
        stall_copy(&out->stall, &s_stall_pub.max);
        stall_copy(&out->stall_recent, &s_stall_pub.recent);
        out->slow_blocks = s_stall_pub.slow;
        out->late_blocks = s_stall_pub.late;
        out->blocks_per_s = s_stall_pub.blocks_per_s;
        out->load_pct = s_stall_pub.load_pct;
        out->behind_s = s_stall_pub.behind_s;
        out->held_us_max = s_stall_pub.held_max_us;
        out->held_at_ms = s_stall_pub.held_at_ms;
        out->lean = s_stall_pub.lean;
        out->lean_s = s_stall_pub.lean_s;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s_stall_pub.seq, memory_order_relaxed) == seq) {
            return;
        }
    }
}

void audio_hub_get_stats(audio_hub_stats_t *out)
{
    *out = h.st;
    stall_read(out);
    out->in_channels = h.in_ch;
    out->in_bits = h.in_bits;
    out->phone_feeds = h.phone_feeds;
    out->feeds = router_feeds(&h.router);
    out->feed_stereo = audio_hub_feed_stereo();
    for (unsigned c = 0; c < h.in_ch && c < ROUTER_MAX_IN_CH_ALL; c++) {
        const dsp_meter_t *m = router_meter(&h.router, c);
        out->in16_peak_dbfs[c] = m->peak_dbfs;
        out->in16_hold_dbfs[c] = m->hold_dbfs;
        out->in16_rms_dbfs[c] = m->rms_dbfs;
        out->in16_clips[c] = m->clips;
        out->in16_silent[c] = router_channel_silent(&h.router, c);
        out->in16_clipping[c] = router_channel_clipping(&h.router, c);
        if (c < ROUTER_MAX_IN_CH) {
            out->peak_dbfs[c] = out->in16_peak_dbfs[c];
            out->hold_dbfs[c] = out->in16_hold_dbfs[c];
            out->rms_dbfs[c] = out->in16_rms_dbfs[c];
            out->clips[c] = out->in16_clips[c];
            out->silent[c] = out->in16_silent[c];
            out->clipping[c] = out->in16_clipping[c];
        }
    }
    for (unsigned b = 0; b < ROUTER_BUSES; b++) {
        for (unsigned s = 0; s < ROUTER_SIDES; s++) {
            const dsp_meter_t *m = router_out_meter(&h.router, b, s);
            out->out_peak_dbfs[b][s] = m->peak_dbfs;
            out->out_hold_dbfs[b][s] = m->hold_dbfs;
            out->out_rms_dbfs[b][s] = m->rms_dbfs;
            out->out_clips[b][s] = m->clips;
            out->out_silent[b][s] = router_out_silent(&h.router, b, s);
            out->out_clipping[b][s] = router_out_clipping(&h.router, b, s);
        }
    }
    for (unsigned i = 0; i < h.phone_feeds && i < ROUTER_PHONE_FEEDS_ALL; i++) {
        const unsigned k = ROUTER_OUTPUTS + i;
        const dsp_meter_t *m = router_feed_meter(&h.router, k);
        out->phone12_on[i] = router_feed_on(&h.router, k);
        out->phone12_peak_dbfs[i] = m->peak_dbfs;
        out->phone12_hold_dbfs[i] = m->hold_dbfs;
        out->phone12_rms_dbfs[i] = m->rms_dbfs;
        out->phone12_clips[i] = m->clips;
        out->phone12_silent[i] = router_feed_silent(&h.router, k);
        out->phone12_clipping[i] = router_feed_clipping(&h.router, k);
        if (i < ROUTER_PHONE_FEEDS) {
            out->phone_on[i] = out->phone12_on[i];
            out->phone_peak_dbfs[i] = out->phone12_peak_dbfs[i];
            out->phone_hold_dbfs[i] = out->phone12_hold_dbfs[i];
            out->phone_rms_dbfs[i] = out->phone12_rms_dbfs[i];
            out->phone_clips[i] = out->phone12_clips[i];
            out->phone_silent[i] = out->phone12_silent[i];
            out->phone_clipping[i] = out->phone12_clipping[i];
        }
    }
    out->bus_slots = (uint8_t)audio_hub_bus_slots();
    out->bus_bits = TDM_ON ? HUB_TDM_BITS : 16;
    if (TDM_ON) {
        out->tdm_one_board = atomic_load(&s_tdm_one_board);
        out->tdm_bclk_hz = AUDIO_HUB_TDM_BCLK_HZ;
        for (int b = 0; b < ROUTER_BUSES; b++) {
            out->tdm_underruns[b] = atomic_load_explicit(&s_tdm_underruns[b], memory_order_relaxed);
            out->tdm_overflows[b] = atomic_load_explicit(&s_tdm_overflows[b], memory_order_relaxed);
        }
        hub_tdm_meter_t m;
        tdm_read(&m, &out->tdm_windows);
        hub_tdm_meter_dbfs(&m, out->tdm_rms_dbfs, out->tdm_peak_dbfs);
        for (int b = 0; b < ROUTER_BUSES; b++) {
            out->tdm_pauses[b] = atomic_load_explicit(&s_tdm_pauses[b], memory_order_relaxed);
        }
    }
}

esp_err_t audio_hub_tdm_pause(int bus, uint32_t ms)
{
    if (!TDM_ON) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (ms == 0) {
        ms = AUDIO_HUB_TDM_PAUSE_MS_DEFAULT;
    }
    if (bus < 0 || bus >= ROUTER_BUSES || ms < AUDIO_HUB_TDM_PAUSE_MS_MIN || ms > AUDIO_HUB_TDM_PAUSE_MS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_audio_task == NULL || s_pause_timer == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* dac5122: bus B runs on bus A's clock: both pause together, whichever was asked (hub_pause_link(), night-1101:
     * one request, so the two buses can no longer stop one block apart) */
    hub_pause_request(&s_pause, bus, hub_pause_blocks(ms, BLOCK_US));
    return ESP_OK;
}

uint8_t audio_hub_bus_slots(void)
{
    return TDM_ON ? ROUTER_TDM_SLOTS : ROUTER_SIDES;
}

bool audio_hub_take_check_window(router_check_window_t *out)
{
    return router_take_check_window(&h.router, out);
}

/* ------------------------------------------------------------------------- */
/* Presentation time T (ADR-0015)                                             */
/* ------------------------------------------------------------------------- */

_Static_assert(HUB_DELAY_PATHS == AUDIO_HUB_PATHS && HUB_DELAY_MIN_MS == AUDIO_HUB_PRESENTATION_MIN_MS &&
                   HUB_DELAY_MAX_MS == AUDIO_HUB_PRESENTATION_MAX_MS,
               "hub_delay.h and audio_hub.h must agree");

/* The estimates as audio_hub.h writes them, for the default USB target (8 ms, HUB_DELAY_INPUT_EST_US). */
static const uint32_t s_lat_base[AUDIO_HUB_PATHS] = {
    [AUDIO_HUB_PATH_AURACAST] = AUDIO_HUB_AURACAST_LATENCY_US_EST,
    [AUDIO_HUB_PATH_LOCAL] = AUDIO_HUB_LOCAL_LATENCY_US_EST,
};

/* The estimates with this build's USB target: a deeper input cushion (usbcushion) is part of each path's
 * latency, so the delay line delays the path that much less and the sound stays at T (hub_delay.h). dma-cushion: the
 * same for the Auracast path's extra DMA blocks. */
static void lat_est(uint32_t out[AUDIO_HUB_PATHS])
{
    uint32_t input_us = hub_delay_input_us(CONFIG_HUB_USB_TARGET_MS, BLOCK_FRAMES, RATE);
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        out[i] = hub_delay_est_with_input(s_lat_base[i], input_us);
    }
    out[AUDIO_HUB_PATH_AURACAST] = hub_delay_with_dma(out[AUDIO_HUB_PATH_AURACAST], DMA_BLOCKS, BLOCK_US);
}

/* dma-cushion: the latencies set (0 = none) as the plan takes them: a set Auracast latency (kit.ini, the API, the
 * console) is one measured with 3 DMA blocks, so the extra blocks are added as to the estimate. */
static void lat_set(const uint32_t set_us[AUDIO_HUB_PATHS], uint32_t out[AUDIO_HUB_PATHS])
{
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        out[i] = set_us[i];
    }
    out[AUDIO_HUB_PATH_AURACAST] = hub_delay_with_dma(set_us[AUDIO_HUB_PATH_AURACAST], DMA_BLOCKS, BLOCK_US);
}

static const char *const s_path_name[AUDIO_HUB_PATHS] = {
    [AUDIO_HUB_PATH_AURACAST] = "Auracast",
    [AUDIO_HUB_PATH_LOCAL] = "local output",
};

#define PRES_RELEASE_WAIT_MS 200    /* turning off: the crossfade (20 ms) plus a margin */

/* Setter side (any task, serialized by mx) and the mailbox to the audio task (guarded by lock). */
static struct {
    portMUX_TYPE lock;
    /* mailbox: the audio task takes want at a block where its readers are settled (latest wins) */
    bool pending;
    int16_t *want_mem;                        /* NULL = off */
    int32_t *want_mem32;                      /* s31tdm: the Auracast path's 24-bit line with it; NULL elsewhere */
    uint32_t want_delay[AUDIO_HUB_PATHS];     /* frames */
    uint32_t want_delay_line;                 /* dac5122: the line out reader's (frames) */
    int16_t *attached;                        /* the memory the audio task uses; NULL = none */
    bool changing;                            /* a crossfade runs or a plan waits */
    /* setter side */
    StaticSemaphore_t mx_buf;
    SemaphoreHandle_t mx;
    atomic_int mx_state;                      /* 0 none, 1 being created, 2 ready */
    uint32_t set_us[AUDIO_HUB_PATHS];
    hub_delay_plan_t plan;                    /* guarded by lock for the getter */
    int16_t *mem;                             /* allocated delay line, NULL while off */
    int32_t *mem32;                           /* s31tdm: the 24-bit line, with mem (dac5122: and the line out's) */
    uint32_t ring_bytes;                      /* PSRAM held (guarded by lock) */
} s_pres = {.lock = portMUX_INITIALIZER_UNLOCKED};


/* The delay lines' PSRAM: the 16-bit line of the 8 stream channels, and in s31tdm the Auracast path's 24-bit line of
 * the two buses' 8 TDM slots (32-bit, about 3 MB more; written and read in place, hub_tdm_delay()). */
static size_t pres_bytes16(void)
{
    return (size_t)hub_delay_capacity_frames(RATE, BLOCK_FRAMES) * DL_CH * sizeof(int16_t);
}

static size_t pres_words32(void)
{
    return TDM_ON ? (size_t)hub_delay_capacity_frames(RATE, BLOCK_FRAMES) * HUB_TDM_WIDE : 0;
}

static void pres_lock(void)
{
    if (atomic_load(&s_pres.mx_state) != 2) {
        int expected = 0;
        if (atomic_compare_exchange_strong(&s_pres.mx_state, &expected, 1)) {
            s_pres.mx = xSemaphoreCreateMutexStatic(&s_pres.mx_buf);
            atomic_store(&s_pres.mx_state, 2);
        } else {
            while (atomic_load(&s_pres.mx_state) != 2) {
                vTaskDelay(1);
            }
        }
    }
    xSemaphoreTake(s_pres.mx, portMAX_DELAY);
}

static void pres_unlock(void)
{
    xSemaphoreGive(s_pres.mx);
}

static bool readers_settled(void)
{
    return hub_delay_reader_settled(&h.rd[0]) && hub_delay_reader_settled(&h.rd[1]) &&
           (!h.line || h.dl32.buf == NULL || hub_delay_reader_settled(&h.rd_line));
}

/* Audio task, every block before the feed taps: take a new plan once the readers are settled (a change
 * during a crossfade waits for its end; the latest plan wins). Off -> on attaches the line with both
 * readers at delay 0 (the undelayed path) fading to theirs; on -> off fades them to 0. */
static void presentation_take(void)
{
    if (!readers_settled()) {
        return;
    }
    int16_t *mem = NULL;
    int32_t *mem32 = NULL;
    uint32_t d[AUDIO_HUB_PATHS] = {0};
    uint32_t d_line = 0;
    portENTER_CRITICAL(&s_pres.lock);
    bool take = s_pres.pending;
    if (take) {
        s_pres.pending = false;
        mem = s_pres.want_mem;
        mem32 = s_pres.want_mem32;
        memcpy(d, s_pres.want_delay, sizeof d);
        d_line = s_pres.want_delay_line;
        if (mem != NULL) {
            s_pres.attached = mem;
        }
    }
    portEXIT_CRITICAL(&s_pres.lock);
    if (!take) {
        return;
    }
    if (mem != NULL && !h.dl_on) {
        hub_delay_line_attach(&h.dl, mem, hub_delay_capacity_frames(RATE, BLOCK_FRAMES), DL_CH);
        if (mem32 != NULL) { /* s31tdm: the Auracast reader reads the 24-bit line */
            const uint32_t cap = hub_delay_capacity_frames(RATE, BLOCK_FRAMES);
            if (LINE_ON && h.line) {
                /* dac5122 lock-dac: the same memory: 6 slots a frame, then the line out's pair (pres_words32()) */
                hub_delay_line32_attach(&h.dl32, mem32, cap, HUB_TDM_WIDE_LESS_PAIR);
                hub_delay_line32_attach(&h.dl_line, mem32 + (size_t)cap * HUB_TDM_WIDE_LESS_PAIR, cap, 2);
            } else {
                hub_delay_line32_attach(&h.dl32, mem32, cap, HUB_TDM_WIDE);
            }
        }
        for (int p = 0; p < AUDIO_HUB_PATHS; p++) {
            hub_delay_reader_init(&h.rd[p], 0, AUDIO_HUB_PRESENTATION_XFADE_MS * (RATE / 1000));
        }
        hub_delay_reader_init(&h.rd_line, 0, AUDIO_HUB_PRESENTATION_XFADE_MS * (RATE / 1000)); /* dac5122 */
        h.dl_on = true;
    }
    if (h.dl_on) {
        h.dl_off = mem == NULL;
        for (int p = 0; p < AUDIO_HUB_PATHS; p++) {
            hub_delay_reader_set(&h.rd[p], h.dl_off ? 0 : d[p]);
        }
        if (h.line && h.dl32.buf != NULL) { /* dac5122: the line out's reader, read only with the 24-bit line */
            hub_delay_reader_set(&h.rd_line, h.dl_off ? 0 : d_line);
        }
    }
}

/* Audio task, after the feed taps: the line takes the stream feed (the four outputs and the phone feeds: s_stream when
 * a stream tap had it packed, else packed straight into the line) and delays it for the buses (s_bus, the outputs only:
 * a phone feed never reaches an S31) and the local taps. Once a turn-off has faded both readers to delay 0 (= the
 * undelayed path) the audio task lets the memory go; from the next block the buses keep s_bus as without T. */
static void presentation_run(void)
{
    if (h.dl_on) {
        if (h.stream_packed) {
            hub_delay_line_write(&h.dl, s_stream, BLOCK_FRAMES);
        } else {
            hub_feed_line_streams(&h.dl, s_bus[0], s_bus[1], s_phone, BLOCK_FRAMES);
        }
        if (h.tdm_wide && h.dl32.buf != NULL) {
            /* s31tdm: the two TDM buses' 8 slots through the 24-bit line, in place in the TDM blocks */
            if (LINE_ON && h.line) {
                /* dac5122 lock-dac: 6 of them; the line out's pair at its own delay in its own line */
                hub_tdm_delay_less_pair(&h.dl32, &h.rd[AUDIO_HUB_PATH_AURACAST], h.tdm[0], h.tdm[1], BLOCK_FRAMES);
                line_delay_block();
            } else {
                hub_tdm_delay(&h.dl32, &h.rd[AUDIO_HUB_PATH_AURACAST], h.tdm[0], h.tdm[1], BLOCK_FRAMES);
            }
        } else {
            hub_delay_line_read(&h.dl, &h.rd[AUDIO_HUB_PATH_AURACAST], s_dly, BLOCK_FRAMES);
            hub_feed_unpack_buses(s_dly, s_bus[0], s_bus[1], BLOCK_FRAMES);
        }
        /* read with or without taps, so its crossfades end in step with the buses' */
        hub_delay_line_read(&h.dl, &h.rd[AUDIO_HUB_PATH_LOCAL], s_dly, BLOCK_FRAMES);
        JT(DELAY);
        call_taps(s_local_stream_tap, AUDIO_HUB_MAX_LOCAL_STREAM_TAPS, s_dly, AUDIO_HUB_STREAM_CHANNELS,
                  HUB_TAP_LOCAL_STREAM);
        JT(TAP_LSTREAM);
        if (any_tap(s_local_tap, AUDIO_HUB_MAX_LOCAL_TAPS)) {
            hub_feed_narrow(s_dly, s_feed, BLOCK_FRAMES);
            JT(DELAY);
            call_taps(s_local_tap, AUDIO_HUB_MAX_LOCAL_TAPS, s_feed, AUDIO_HUB_FEED_CHANNELS, HUB_TAP_LOCAL);
            JT(TAP_LOCAL);
        }
    }
    bool settled = readers_settled();
    bool release = h.dl_on && h.dl_off && settled;
    if (release) {
        h.dl_on = false;
        h.dl_off = false;
        memset(&h.dl32, 0, sizeof h.dl32); /* s31tdm: let the 24-bit line go with it */
        memset(&h.dl_line, 0, sizeof h.dl_line); /* dac5122: and the line out's */
    }
    portENTER_CRITICAL(&s_pres.lock); /* uncontended but for a setter or a getter: well under 1 us */
    if (release) {
        s_pres.attached = NULL;
    }
    s_pres.changing = !settled || s_pres.pending;
    portEXIT_CRITICAL(&s_pres.lock);
    JT(DELAY);
}

/* dac5122: the line out's path latency in use (us): `hub dac lat`, else the estimate with this build's USB target and
 * DMA depth (as the Auracast path's: hub_line.h HUB_LINE_LATENCY_US_EST). With the setter's lock or at start. */
static uint32_t line_latency_us(void)
{
    if (s_line.lat_set_us != 0) {
        return s_line.lat_set_us;
    }
    const uint32_t input_us = hub_delay_input_us(CONFIG_HUB_USB_TARGET_MS, BLOCK_FRAMES, RATE);
    return hub_delay_with_dma(hub_delay_est_with_input(HUB_LINE_LATENCY_US_EST, input_us), DMA_BLOCKS, BLOCK_US);
}

static uint32_t line_delay_frames(uint32_t t_ms)
{
    return hub_line_delay_frames(t_ms, line_latency_us(), RATE);
}

/* Hand the audio task a plan (latest wins). mem NULL = off; mem32 (s31tdm) goes with mem. */
static void pres_publish(int16_t *mem, int32_t *mem32, const hub_delay_plan_t *p)
{
    portENTER_CRITICAL(&s_pres.lock);
    s_pres.want_mem = mem;
    s_pres.want_mem32 = mem ? mem32 : NULL;
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        s_pres.want_delay[i] = mem ? p->delay_frames[i] : 0;
    }
    s_pres.want_delay_line = mem ? line_delay_frames(p->t_ms) : 0; /* dac5122 */
    s_pres.pending = true;
    s_pres.changing = true;
    s_pres.plan = *p;
    if (mem != NULL) {
        s_pres.ring_bytes = (uint32_t)(pres_bytes16() + (mem32 ? pres_words32() * sizeof(int32_t) : 0));
    }
    portEXIT_CRITICAL(&s_pres.lock);
}

static int16_t *pres_attached(void)
{
    portENTER_CRITICAL(&s_pres.lock);
    int16_t *a = s_pres.attached;
    portEXIT_CRITICAL(&s_pres.lock);
    return a;
}

/* Free the delay line once the audio task no longer uses it (it fades to delay 0 first). A plan that
 * named it and was not taken yet was replaced by the off plan, so it cannot be attached later. */
static void pres_release(void)
{
    if (s_pres.mem == NULL) {
        return;
    }
    for (int w = 0; pres_attached() == s_pres.mem && w < PRES_RELEASE_WAIT_MS / 5; w++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (pres_attached() == s_pres.mem) {
        ESP_LOGW(TAG, "presentation time off: the audio task still uses the delay line after %d ms; its memory "
                 "is freed at the next change", PRES_RELEASE_WAIT_MS);
        return;
    }
    heap_caps_free(s_pres.mem);
    heap_caps_free(s_pres.mem32); /* s31tdm: attached and let go with mem */
    portENTER_CRITICAL(&s_pres.lock);
    s_pres.ring_bytes = 0;
    portEXIT_CRITICAL(&s_pres.lock);
    s_pres.mem = NULL;
    s_pres.mem32 = NULL;
}

static void fmt_ms(char *buf, size_t len, uint32_t us)
{
    snprintf(buf, len, "%" PRIu32 ".%" PRIu32 " ms", us / 1000, (us % 1000) / 100);
}

static void pres_log(const hub_delay_plan_t *p)
{
    if (p->t_ms == 0) {
        ESP_LOGI(TAG, "presentation time off: the Auracast feed and the local output play undelayed");
        return;
    }
    char part[AUDIO_HUB_PATHS][160];
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        char d[24], l[24];
        fmt_ms(d, sizeof d, p->delay_us[i]);
        fmt_ms(l, sizeof l, p->latency_us[i]);
        snprintf(part[i], sizeof part[i], "%s delay %s (path %s, %s%s)", s_path_name[i], d, l,
                 p->latency_set[i] ? "set" : "estimate",
                 i == AUDIO_HUB_PATH_AURACAST && DMA_BLOCKS != 3 ? " + the DMA cushion's extra blocks" : "");
    }
    ESP_LOGI(TAG, "presentation time T=%" PRIu32 " ms: %s, %s; delay line %u bytes PSRAM%s", p->t_ms, part[0],
             part[1], (unsigned)(pres_bytes16() + pres_words32() * sizeof(int32_t)),
             TDM_ON ? " (the Auracast path's 24-bit line included)" : "");
    if (LINE_ON && h.line) {
        char d[24], l[24];
        fmt_ms(d, sizeof d, (uint32_t)((uint64_t)line_delay_frames(p->t_ms) * 1000000u / RATE));
        fmt_ms(l, sizeof l, line_latency_us());
        ESP_LOGI(TAG, "presentation time T=%" PRIu32 " ms: line out delay %s (path %s, %s; its own reader of the "
                 "line with its 2 channels)", p->t_ms, d, l, s_line.lat_set_us ? "set" : "estimate");
    }
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        if (p->late_us[i]) {
            char l[24], late[24];
            fmt_ms(l, sizeof l, p->latency_us[i]);
            fmt_ms(late, sizeof late, p->late_us[i]);
            ESP_LOGW(TAG, "presentation time T=%" PRIu32 " ms: the %s path takes %s, longer than T: it plays as "
                     "early as it can, %s after T", p->t_ms, s_path_name[i], l, late);
        }
    }
}

/* Apply T with the current latencies. Called with the setter lock held. */
static esp_err_t pres_apply(uint32_t t_ms)
{
    hub_delay_plan_t p;
    uint32_t est[AUDIO_HUB_PATHS], set[AUDIO_HUB_PATHS];
    lat_est(est);
    lat_set(s_pres.set_us, set);
    hub_delay_plan(&p, t_ms, set, est, RATE);
    if (t_ms == 0) {
        bool was_on = s_pres.plan.t_ms != 0;
        pres_publish(NULL, NULL, &p);
        pres_release();
        if (was_on) {
            pres_log(&p);
        }
        return ESP_OK;
    }
    size_t bytes = pres_bytes16();
    const size_t bytes32 = pres_words32() * sizeof(int32_t); /* s31tdm; 0 elsewhere */
    if (s_pres.mem != NULL && pres_attached() != s_pres.mem) {
        memset(s_pres.mem, 0, bytes); /* left from an off that timed out: old audio, not silence */
        if (s_pres.mem32 != NULL) {
            memset(s_pres.mem32, 0, bytes32);
        }
    }
    if (s_pres.mem == NULL) {
        s_pres.mem = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_pres.mem != NULL && bytes32 != 0) {
            s_pres.mem32 = heap_caps_calloc(1, bytes32, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (s_pres.mem32 == NULL) {
                heap_caps_free(s_pres.mem);
                s_pres.mem = NULL;
            }
        }
        if (s_pres.mem == NULL) {
            ESP_LOGE(TAG, "presentation time T=%" PRIu32 " ms: no %u bytes of PSRAM for the delay line: T stays "
                     "off, the paths play undelayed", t_ms, (unsigned)(bytes + bytes32));
            return ESP_ERR_NO_MEM;
        }
    }
    pres_publish(s_pres.mem, s_pres.mem32, &p);
    pres_log(&p);
    return ESP_OK;
}

esp_err_t audio_hub_set_presentation_ms(uint32_t t_ms)
{
    if (!hub_delay_t_valid(t_ms)) {
        return ESP_ERR_INVALID_ARG;
    }
    pres_lock();
    esp_err_t err = pres_apply(t_ms);
    pres_unlock();
    return err;
}

esp_err_t audio_hub_set_path_latency_us(audio_hub_path_t path, uint32_t us)
{
    if ((unsigned)path >= AUDIO_HUB_PATHS || !hub_delay_latency_valid(us)) {
        return ESP_ERR_INVALID_ARG;
    }
    pres_lock();
    s_pres.set_us[path] = us;
    esp_err_t err = ESP_OK;
    if (s_pres.plan.t_ms != 0) {
        err = pres_apply(s_pres.plan.t_ms); /* the path moves to its new delay */
    } else {
        hub_delay_plan_t p;
        uint32_t est[AUDIO_HUB_PATHS], set[AUDIO_HUB_PATHS];
        lat_est(est);
        lat_set(s_pres.set_us, set);
        hub_delay_plan(&p, 0, set, est, RATE);
        portENTER_CRITICAL(&s_pres.lock);
        s_pres.plan = p;
        portEXIT_CRITICAL(&s_pres.lock);
    }
    pres_unlock();
    return err;
}

#if TDM_CONSOLE_ON
/* dac5122: the console's `hub dac lat <us>` (0 = the estimate): the line out's reader moves at once while T is on. */
static esp_err_t line_set_latency_us(uint32_t us)
{
    if (!hub_delay_latency_valid(us)) {
        return ESP_ERR_INVALID_ARG;
    }
    pres_lock();
    s_line.lat_set_us = us;
    esp_err_t err = ESP_OK;
    if (s_pres.plan.t_ms != 0) {
        err = pres_apply(s_pres.plan.t_ms);
    }
    pres_unlock();
    return err;
}
#endif

void audio_hub_get_presentation(audio_hub_presentation_t *out)
{
    hub_delay_plan_t p;
    bool changing;
    uint32_t ring_bytes;
    portENTER_CRITICAL(&s_pres.lock);
    p = s_pres.plan;
    changing = s_pres.changing;
    ring_bytes = s_pres.ring_bytes;
    portEXIT_CRITICAL(&s_pres.lock);
    memset(out, 0, sizeof *out);
    out->presentation_ms = p.t_ms;
    uint32_t est[AUDIO_HUB_PATHS];
    lat_est(est);
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        out->latency_us[i] = p.latency_set[i] ? p.latency_us[i] : est[i]; /* no plan yet: the estimate */
        out->latency_set[i] = p.latency_set[i];
        out->delay_us[i] = p.delay_us[i];
        out->late_us[i] = p.late_us[i];
    }
    out->ring_bytes = ring_bytes;
    out->changing = changing;
}

void audio_hub_get_line_out(audio_hub_line_out_t *out)
{
    memset(out, 0, sizeof *out);
    out->built = LINE_ON;
    out->channel = -1;
    out->state = AUDIO_HUB_LINE_ABSENT;
    if (!LINE_ON || !h.line || !line_dac_present()) {
        return;
    }
    out->present = true;
    snprintf(out->chip, sizeof out->chip, "PCM5122");
    out->outputs = 2;
    const audio_hub_line_state_t st = line_dac_state();
    /* hall-pair: what it was set to play (a dip of 20 ms may still run on the source before) */
    const hub_line_pick_t pick = hub_line_pick_unpack(atomic_load_explicit(&s_line.pick, memory_order_relaxed));
    const bool off = pick.source == HUB_LINE_SRC_OFF ||
                     (pick.source == HUB_LINE_SRC_STREAM && (pick.stream == 0 || pick.stream > HUB_LINE_STREAMS));
    out->usb_l = -1;
    out->usb_r = -1;
    if (st != AUDIO_HUB_LINE_ERROR && off) {
        out->state = AUDIO_HUB_LINE_OFF; /* control-api.md: off reads every other field's default */
        out->source = AUDIO_HUB_LINE_SRC_OFF;
        return;
    }
    pcm5122_cfg_t c;
    line_dac_cfg(&c);
    out->state = (uint8_t)(st == AUDIO_HUB_LINE_ERROR ? AUDIO_HUB_LINE_ERROR : AUDIO_HUB_LINE_ON);
    out->source = off ? AUDIO_HUB_LINE_SRC_OFF : pick.source;
    if (pick.source == HUB_LINE_SRC_STREAM && !off) {
        out->stream = pick.stream;
        out->channel = (int8_t)(pick.stream - 1u);
    } else if (pick.source == HUB_LINE_SRC_USB) {
        out->usb_l = pick.usb_l;
        out->usb_r = pick.usb_r;
        out->mono = pick.usb_r < 0 || pick.mono;
    }
    out->stereo = atomic_load_explicit(&s_line.stereo, memory_order_relaxed);
    out->level_db = (int8_t)c.level_db;
    out->muted = c.muted;
    out->latency_us = line_latency_us();
    portENTER_CRITICAL(&s_pres.lock);
    const uint32_t frames = s_pres.want_delay_line;
    portEXIT_CRITICAL(&s_pres.lock);
    out->delay_us = (uint32_t)(((uint64_t)frames * 1000000u + RATE / 2) / RATE);
}

_Static_assert((int)AUDIO_HUB_LINE_SRC_STREAM == (int)HUB_LINE_SRC_STREAM && (int)AUDIO_HUB_LINE_SRC_USB == (int)HUB_LINE_SRC_USB &&
                   (int)AUDIO_HUB_LINE_SRC_OFF == (int)HUB_LINE_SRC_OFF,
               "hall-pair: the contract's sources are hub_line's");

/* hall-pair (2026-11-04): the source as one word for the audio task (next block); level and mute for the DAC now, and
 * kept for a DAC that starts later (line_start()). */
esp_err_t audio_hub_set_line_out(const audio_hub_line_set_t *set)
{
    if (!LINE_ON) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (set == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const hub_line_pick_t pick = {
        .source = set->source, .stream = set->stream, .usb_l = set->usb_l, .usb_r = set->usb_r, .mono = set->mono};
    const int level = set->level_db == AUDIO_HUB_LINE_LEVEL_DEFAULT ? LINE_LEVEL_DB : set->level_db;
    const bool level_ok = level == AUDIO_HUB_LINE_KEEP || (level >= HUB_LINE_LEVEL_MIN_DB && level <= 0);
    const bool muted_ok = set->muted == AUDIO_HUB_LINE_KEEP || set->muted == 0 || set->muted == 1;
    if (!hub_line_pick_valid(&pick) || !level_ok || !muted_ok) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&s_line.pick, hub_line_pick_pack(&pick));
    esp_err_t err = ESP_OK;
    if (level != AUDIO_HUB_LINE_KEEP) {
        atomic_store(&s_line.level_want, level);
        if (line_dac_present()) {
            err = line_dac_set_level(level);
        }
    }
    if (set->muted != AUDIO_HUB_LINE_KEEP) {
        atomic_store(&s_line.muted_want, set->muted);
        if (line_dac_present()) {
            const esp_err_t e = line_dac_set_mute(set->muted != 0);
            err = err != ESP_OK ? err : e;
        }
    }
    return err;
}

bool audio_hub_add_local_tap(audio_hub_tap_fn fn, void *ctx)
{
    return add_tap(s_local_tap, AUDIO_HUB_MAX_LOCAL_TAPS, fn, ctx);
}

/* ------------------------------------------------------------------------- */
/* s31tdm: the 5 s TDM lines and the UART console (bench variant)            */
/* ------------------------------------------------------------------------- */

/* The last closed 5 s window, as one block left it (s_tdm_pub's sequence count); zero before the first. */
static void tdm_read(hub_tdm_meter_t *m, uint32_t *windows)
{
    memset(m, 0, sizeof *m);
    *windows = 0;
    for (int tries = 0; tries < 100; tries++) {
        unsigned seq = atomic_load_explicit(&s_tdm_pub.seq, memory_order_acquire);
        if (seq & 1u) {
            continue;
        }
        *m = s_tdm_pub.last;
        *windows = s_tdm_pub.windows;
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s_tdm_pub.seq, memory_order_relaxed) == seq) {
            return;
        }
    }
}

/* dBFS in tenths, without float formatting in the log ("-23.1", "-120.0"). */
static void fmt_db(char *buf, size_t len, float db)
{
    long t = lrintf(db * 10.0f);
    t = t < -9999 ? -9999 : t > 9999 ? 9999 : t; /* -999.9 .. 999.9: the meters give -120.0 .. 0.0 */
    const int a = (int)(t < 0 ? -t : t);
    snprintf(buf, len, "%s%d.%d", t < 0 ? "-" : "", a / 10 % 1000, a % 10);
}

/* One line a bus (each well under the kit-log recorder's ~400 characters): the counters since start, a warning when
 * they moved since the last line, and every slot's RMS/peak over the last 5 s as sent. Monitor task (every 5 s) and the
 * console ("hub tdm"). */
static void tdm_log(const char *late)
{
    static uint32_t s_last_under[ROUTER_BUSES], s_last_over[ROUTER_BUSES], s_last_udf[ROUTER_BUSES];
    hub_tdm_meter_t m;
    uint32_t windows;
    tdm_read(&m, &windows);
    float rms[ROUTER_BUSES][TDM_SLOTS], peak[ROUTER_BUSES][TDM_SLOTS];
    hub_tdm_meter_dbfs(&m, rms, peak);
    const bool fold = atomic_load(&s_tdm_one_board);
    for (int b = 0; b < ROUTER_BUSES; b++) {
        const uint32_t under = atomic_load_explicit(&s_tdm_underruns[b], memory_order_relaxed);
        const uint32_t over = atomic_load_explicit(&s_tdm_overflows[b], memory_order_relaxed);
        const uint32_t udf = atomic_load_explicit(&s_tdm_fifo_udf[b], memory_order_relaxed);
        const bool news = under != s_last_under[b] || over != s_last_over[b] || udf != s_last_udf[b];
        s_last_under[b] = under;
        s_last_over[b] = over;
        s_last_udf[b] = udf;
        /* slot-tag (2)(3): the GDMA's TX FIFO underflows (blocks with one) and where the DMA buffers are */
        char fifo[56];
        if (s_tdm_gdma_ch[b] >= 0) {
            snprintf(fifo, sizeof fifo, ", FIFO underflows %" PRIu32 " (DMA in %s)", udf,
                     s_tdm_dma_internal[b] ? "internal RAM" : "PSRAM");
        } else {
            snprintf(fifo, sizeof fifo, " (DMA in %s)", s_tdm_dma_internal[b] ? "internal RAM" : "PSRAM");
        }
        char lv[TDM_SLOTS][40];
        for (int s = 0; s < TDM_SLOTS; s++) {
            char r[16], p[16];
            fmt_db(r, sizeof r, rms[b][s]);
            fmt_db(p, sizeof p, peak[b][s]);
            snprintf(lv[s], sizeof lv[s], "%s/%s", r, p);
        }
        char rec[48] = ""; /* night-1101: only after a recovery */
        const uint32_t recovered = atomic_load_explicit(&s_tdm_recovered[b], memory_order_relaxed);
        if (recovered) {
            snprintf(rec, sizeof rec, ", restarted after a stuck state %" PRIu32, recovered);
        }
        ESP_LOG_LEVEL(news ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                      "TDM bus %c (I2S%d, BCLK %u Hz, 4 x 32-bit, 24-bit%s) window %" PRIu32 ": underruns %" PRIu32
                      ", overflows %" PRIu32 "%s%s%s; slot RMS/peak dBFS over 5 s: 0 %s, 1 %s, 2 %s, 3 %s%s%s",
                      'A' + b, b, (unsigned)AUDIO_HUB_TDM_BCLK_HZ, TDM_TAG_ON ? ", slot tags" : "", windows, under,
                      over, fifo, rec, news ? " (moved since the last line)" : "", lv[0], lv[1], lv[2], lv[3],
                      b == 0 && fold ? " (slots 2-3 + board B 0-1: one-board fold)" : "", late);
    }
}

#if TDM_CONSOLE_ON
#define CON_STACK    4096
#define CON_PRIORITY 4 /* core 0's idle time, as tdm_test's console: it answers while core 1 is busy encoding */
#define CON_CORE     0

/* "hub lat": T and both paths, as audio_hub_get_presentation() has them. */
static void con_lat(void)
{
    audio_hub_presentation_t p;
    audio_hub_get_presentation(&p);
    char part[AUDIO_HUB_PATHS][160];
    for (int i = 0; i < AUDIO_HUB_PATHS; i++) {
        char l[24], d[24], late[24];
        fmt_ms(l, sizeof l, p.latency_us[i]);
        fmt_ms(d, sizeof d, p.delay_us[i]);
        fmt_ms(late, sizeof late, p.late_us[i]);
        snprintf(part[i], sizeof part[i], "%s path %s (%s%s), delay %s, late %s", s_path_name[i], l,
                 p.latency_set[i] ? "set" : "estimate",
                 i == AUDIO_HUB_PATH_AURACAST && DMA_BLOCKS != 3 ? ", with the deeper DMA cushion" : "", d, late);
    }
    ESP_LOGI(TAG, "hub lat: T=%" PRIu32 " ms%s; %s; %s; delay lines %" PRIu32 " bytes%s", p.presentation_ms,
             p.presentation_ms ? "" : " (off)", part[0], part[1], p.ring_bytes, p.changing ? "; changing" : "");
}

static void con_help(void)
{
    ESP_LOGI(TAG, "console (s31tdm, UART, Enter ends a line): hub lat | hub lat auracast <us> | hub lat local <us> "
                  "(0 = back to the estimate; not kept over a restart) | hub tdm | hub fold on|off (overrides the "
                  "automatic one-board fold until the next profile apply or route change) | hub pause a|b [ms] (stop "
                  "that S31 bus's clock, 100 ms by default, as after an S31 restart) | hub dac [level <-60..0> | mute "
                  "on|off | aofs <0..255> | bckp on|off | lat <us> | src off|stream <n>|usb <l> [<r>] [mono]] "
                  "(dac5122: the line out, bench, not kept) | hub help");
}

/* hall-pair: "hub dac src off | stream <1..16> | usb <l> [<r>] [mono]" (USB channels 1-based, as the operator counts
 * them; the bench's way to our layout before the profile key is wired). */
static void con_dac_src(int argc, char **argv)
{
    audio_hub_line_set_t set = {.usb_l = -1, .usb_r = -1, .level_db = AUDIO_HUB_LINE_KEEP, .muted = AUDIO_HUB_LINE_KEEP};
    long v[2] = {0, 0};
    int nums = 0;
    bool mono = false, bad = argc < 1;
    for (int k = 1; k < argc && !bad; k++) {
        char *end = NULL;
        const long x = strtol(argv[k], &end, 10);
        if (end != argv[k] && *end == '\0' && nums < 2) {
            v[nums++] = x;
        } else if (strcmp(argv[k], "mono") == 0) {
            mono = true;
        } else {
            bad = true;
        }
    }
    if (!bad && strcmp(argv[0], "off") == 0 && nums == 0 && !mono) {
        set.source = AUDIO_HUB_LINE_SRC_OFF;
    } else if (!bad && strcmp(argv[0], "stream") == 0 && nums == 1 && !mono && v[0] >= 1 && v[0] <= HUB_LINE_STREAMS) {
        set.source = AUDIO_HUB_LINE_SRC_STREAM;
        set.stream = (uint8_t)v[0];
    } else if (!bad && strcmp(argv[0], "usb") == 0 && nums >= 1 && v[0] >= 1 && v[0] <= HUB_LINE_USB_MAX &&
               (nums == 1 || (v[1] >= 1 && v[1] <= HUB_LINE_USB_MAX))) {
        set.source = AUDIO_HUB_LINE_SRC_USB;
        set.usb_l = (int8_t)(v[0] - 1);
        set.usb_r = nums == 2 ? (int8_t)(v[1] - 1) : -1;
        set.mono = mono;
    } else {
        bad = true;
    }
    const esp_err_t err = bad ? ESP_ERR_INVALID_ARG : audio_hub_set_line_out(&set);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "hub dac src: %s (hub dac src off | stream <1..16> | usb <l> [<r>] [mono], USB 1..16)",
                 esp_err_to_name(err));
        return;
    }
    char what[48];
    const hub_line_pick_t pick = hub_line_pick_unpack(atomic_load(&s_line.pick));
    hub_line_pick_text(&pick, what, sizeof what);
    ESP_LOGW(TAG, "hub dac src: the line out plays %s (console, until the next restart or profile)", what);
}

/* dac5122: "hub dac ..." (argv after "dac"). */
static void con_dac(int argc, char **argv)
{
    if (!LINE_ON || !h.line) {
        ESP_LOGW(TAG, "hub dac: no line out in this build or on this kit (variant dac5122 with bus B pinless)");
        return;
    }
    if (argc == 0) {
        line_dac_print();
        audio_hub_line_out_t lo;
        audio_hub_get_line_out(&lo);
        char l[24], d[24], what[48];
        fmt_ms(l, sizeof l, lo.latency_us);
        fmt_ms(d, sizeof d, lo.delay_us);
        const hub_line_pick_t pick = hub_line_pick_unpack(atomic_load(&s_line.pick));
        hub_line_pick_text(&pick, what, sizeof what);
        ESP_LOGI(TAG, "hub dac: line out %s, plays %s%s, line latency %s (%s), delay at T %s",
                 lo.state == AUDIO_HUB_LINE_ON    ? "on"
                 : lo.state == AUDIO_HUB_LINE_OFF ? "off"
                 : lo.state == AUDIO_HUB_LINE_ERROR ? "error (no answer)"
                                                    : "absent",
                 what, lo.stereo ? " (stereo)" : " (mono)", l, s_line.lat_set_us ? "set" : "estimate", d);
        return;
    }
    if (strcmp(argv[0], "src") == 0) {
        con_dac_src(argc - 1, argv + 1);
        return;
    }
    char *end = NULL;
    const long v = argc == 2 ? strtol(argv[1], &end, 10) : 0;
    const bool num = argc == 2 && end != argv[1] && *end == '\0';
    const bool on = argc == 2 && strcmp(argv[1], "on") == 0;
    const bool onoff = argc == 2 && (on || strcmp(argv[1], "off") == 0);
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (strcmp(argv[0], "level") == 0 && num && v >= HUB_LINE_LEVEL_MIN_DB && v <= 0) {
        err = line_dac_set_level((int)v);
    } else if (strcmp(argv[0], "mute") == 0 && onoff) {
        err = line_dac_set_mute(on);
    } else if (strcmp(argv[0], "aofs") == 0 && num && v >= 0 && v <= 255) {
        err = line_dac_set_aofs((uint8_t)v);
    } else if (strcmp(argv[0], "bckp") == 0 && onoff) {
        err = line_dac_set_bckp(on);
    } else if (strcmp(argv[0], "lat") == 0 && num && v >= 0) {
        err = line_set_latency_us((uint32_t)v);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "hub dac %s: %s (hub dac level <-60..0> | mute on|off | aofs <0..255> | bckp on|off | lat <us>)",
                 argv[0], esp_err_to_name(err));
        return;
    }
    ESP_LOGW(TAG, "hub dac %s %s: done (console, until the next restart)", argv[0], argv[1]);
    line_dac_print();
}

static void con_command(char *line)
{
    char *argv[8]; /* hall-pair: "hub dac src usb 1 2 mono" */
    int argc = 0;
    for (char *p = line; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    for (char *save = NULL, *tok = strtok_r(line, " \t", &save); tok && argc < 8; tok = strtok_r(NULL, " \t", &save)) {
        argv[argc++] = tok;
    }
    int i = (argc > 0 && strcmp(argv[0], "hub") == 0) ? 1 : 0;
    if (i >= argc || strcmp(argv[i], "help") == 0) {
        con_help();
        return;
    }
    const char *c = argv[i];
    if (strcmp(c, "lat") == 0 && argc == i + 1) {
        con_lat();
    } else if (strcmp(c, "lat") == 0 && argc == i + 3) {
        const bool aura = strcmp(argv[i + 1], "auracast") == 0;
        const bool local = strcmp(argv[i + 1], "local") == 0;
        char *end = NULL;
        const unsigned long us = strtoul(argv[i + 2], &end, 10);
        if ((!aura && !local) || end == argv[i + 2] || *end != '\0') {
            ESP_LOGW(TAG, "hub lat: \"hub lat auracast <us>\" or \"hub lat local <us>\", 0 = back to the estimate");
            return;
        }
        const audio_hub_path_t path = aura ? AUDIO_HUB_PATH_AURACAST : AUDIO_HUB_PATH_LOCAL;
        const esp_err_t err = audio_hub_set_path_latency_us(path, (uint32_t)us);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "hub lat %s %lu: %s (1..%u us, or 0)", argv[i + 1], us, esp_err_to_name(err),
                     (unsigned)AUDIO_HUB_PRESENTATION_MAX_MS * 1000u);
            return;
        }
        ESP_LOGW(TAG, "hub lat: the %s path's latency %s %lu us (console, until the next restart)", s_path_name[path],
                 us ? "set to" : "back to the estimate, was set to", us);
        con_lat();
    } else if (strcmp(c, "tdm") == 0) {
        tdm_log(" (console)");
    } else if (strcmp(c, "fold") == 0 && argc == i + 2 && (strcmp(argv[i + 1], "on") == 0 ||
                                                         strcmp(argv[i + 1], "off") == 0)) {
        const bool on = strcmp(argv[i + 1], "on") == 0;
        taskENTER_CRITICAL(&s_fold_mux);
        hub_tdm_fold_override(&s_fold, on);
        atomic_store(&s_tdm_one_board, hub_tdm_fold_on(&s_fold));
        taskEXIT_CRITICAL(&s_fold_mux);
        ESP_LOGW(TAG, "hub fold %s: board B slots 0-1 %s bus A slots 2-3 (the one S31 on bus A); console override "
                      "until the next profile apply or route change", on ? "on" : "off",
                 on ? "also go to" : "no longer go to");
    } else if (strcmp(c, "pause") == 0 && (argc == i + 2 || argc == i + 3) &&
               (strcmp(argv[i + 1], "a") == 0 || strcmp(argv[i + 1], "b") == 0)) {
        unsigned long ms = 0;
        char *end = NULL;
        if (argc == i + 3) {
            ms = strtoul(argv[i + 2], &end, 10);
            if (end == argv[i + 2] || *end != '\0' || ms > AUDIO_HUB_TDM_PAUSE_MS_MAX) {
                ms = AUDIO_HUB_TDM_PAUSE_MS_MAX + 1u; /* refused below */
            }
        }
        const int bus = argv[i + 1][0] - 'a';
        const esp_err_t err = audio_hub_tdm_pause(bus, (uint32_t)ms);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "hub pause %s: %s (%u..%u ms, none = %u)", argv[i + 1], esp_err_to_name(err),
                     (unsigned)AUDIO_HUB_TDM_PAUSE_MS_MIN, (unsigned)AUDIO_HUB_TDM_PAUSE_MS_MAX,
                     (unsigned)AUDIO_HUB_TDM_PAUSE_MS_DEFAULT);
        }
    } else if (strcmp(c, "dac") == 0) {
        con_dac(argc - i - 1, &argv[i + 1]);
    } else {
        ESP_LOGW(TAG, "unknown command \"%s\"", c);
        con_help();
    }
}

static void con_task(void *arg)
{
    const uart_port_t port = (uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM;
    const esp_err_t err = uart_driver_install(port, 512, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "s31tdm console: UART%d input: %s - no console commands", (int)port, esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    /* 2026-10-30 (the film-start burst, docs/p4-enc.md section 10): stdout through the driver too. Without it the VFS
     * writes SPIN on the TX FIFO at 115200 baud while holding the console lock, and a high-priority task that logs
     * meanwhile (TinyUSB 20 at every film start) lends its priority to the holder (net_mcast's log task, priority 1,
     * core 1, in a long stats line): nothing at 19 or below ran on core 1 for 14-90 ms. Through the driver a writer
     * sleeps on the TX-empty interrupt instead: the console is as slow, but the core is free. No TX ring (0 bytes):
     * the hub's DMA-capable heap is the scarce resource. */
    uart_vfs_dev_use_driver(port);
    con_help();
    char line[64];
    size_t len = 0;
    for (;;) {
        uint8_t ch = 0;
        if (uart_read_bytes(port, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (len > 0) {
                line[len] = '\0';
                ESP_LOGI(TAG, "> %s", line);
                con_command(line);
                len = 0;
            }
        } else if (len < sizeof line - 1 && ch >= ' ') {
            line[len++] = (char)ch;
        }
    }
}

static void tdm_console_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = xTaskCreatePinnedToCore(con_task, "hub_con", CON_STACK, NULL, CON_PRIORITY, NULL, CON_CORE) == pdPASS;
    if (!started) {
        ESP_LOGW(TAG, "s31tdm: no memory for the console task: no console commands");
    }
}
#endif
