/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_bench - the S31 bench image: 24-bit TDM input check and the LC3/Opus load ladder (see tx_bench.h and
 * docs/runbooks/s31-audio-tdm24-bench.md). Built in every configuration, active only with
 * CONFIG_AURACAST_TX_BENCH (tx_audio_init() calls tx_bench_start()).
 *
 * Real-time rules as in tx_audio.c: the audio tasks hand data over through SPSC rings and never share a
 * lock. Console changes are published as a request plus a generation counter; each audio task applies a
 * new generation itself at the start of its cycle (opening and closing its own encoders: bench only, a
 * show build never allocates on the audio path).
 *
 * Cores (encoder-only S31, docs/research/s31-audio-encmax.md): the Bluetooth controller, NimBLE, the link
 * and the TDM receiver on core 0; LC3 on core 1 (it uses PIE in both codec libraries, and the S31 has PIE
 * on core 1 only). Opus runs in one task per core, the console's split choosing which streams go where;
 * with the PIE library (asm variant) all of them on core 1. 48 -> 24 kHz by the half-band decimator by
 * default (the ASRC cost about a third of core 1 in image A). No audio task can starve its core's idle
 * task: an LC3 cycle over budget and an Opus task with frames still waiting sleep 1 ms first, and an
 * Opus stream that falls behind drops its oldest frames.
 */
#include "tx_bench.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "driver/i2s_tdm.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_asrc.h"
#include "esp_lc3_enc.h"
#include "esp_opus_enc.h"

#include "audio_ring.h"
#include "bcast.h"
#include "tx_bench_util.h"
#include "tx_clip.h"
#include "tx_tdm_check.h"

static const char *TAG = "bench";

#define RATE             48000
#define NCH              4        /* bus A: 4 slots, all received */
#define FB               (NCH * sizeof(int32_t)) /* bytes of one left-aligned 32-bit frame in the rings */
#define TICK_FRAMES      480      /* 10 ms at 48 kHz */
#define TICK_OUT_MAX     (240 + 16)
#define OPUS_FRAMES      960      /* 20 ms */
#define DMA_FRAMES       240      /* 5 ms per DMA buffer */
#define DMA_DESC         4
#define RING_BYTES       32768    /* 2048 frames = 42.7 ms, each ring */
/* TDM input level, read at each tick (the RX task adds 240 frames every 5 ms, so it swings by 240). The
 * P4's clock and the Bluetooth tick differ by some ppm: one frame dropped above HIGH or repeated below
 * LOW keeps the level near TARGET (at most 100 frames/s, against ~5 frames/s at 100 ppm). Above HARD
 * (a stall) the excess goes at once. */
#define IN_TARGET_FRAMES 960
#define IN_LOW_FRAMES    600
#define IN_HIGH_FRAMES   1320
#define IN_HARD_FRAMES   1800
#define QUEUE_TARGET     2        /* LC3 frames kept in flight per on-air slot, as tx_audio.c */
#define DEADLINE_US      10000
#define CLOCK_LOST_US    50000
#define LOG_PERIOD_US    5000000
#define SETTLE_US        2000000  /* after a change, the counters restart this much later */
#define VERDICT_US       (600LL * 1000000)
#define OPUS_STACK       28672    /* one Opus encode takes ~23 KB of stack (P4 measurement, net_mcast) */
#define OPUS_PRIO        5        /* below link (10), NimBLE and the Bluetooth controller on core 0, below LC3 (20) */
#define OPUS_FRAME_BYTES (OPUS_FRAMES * 2) /* 20 ms, 16-bit mono */
#define OPUS_RING_BYTES  8192     /* per stream: 4096 samples = 4.3 frames */
#define MAX_TASKS        40

#if defined(CONFIG_ESP_AUDIO_CODEC_S31_USE_ASM)
#define OPUS_CORE1_ONLY true /* the PIE library: its codec calls run on core 1 only (the S31's PIE is there) */
#else
#define OPUS_CORE1_ONLY false
#endif

#if defined(CONFIG_AURACAST_TX_BENCH_LC3_IRAM_ALL)
#define LC3_IRAM_NAME "all of the LC3 encoder (about 67 KB)"
#elif defined(CONFIG_AURACAST_TX_BENCH_LC3_IRAM_HOT)
#define LC3_IRAM_NAME "LC3 hot part (about 26 KB)"
#else
#define LC3_IRAM_NAME "off (flash)"
#endif

_Static_assert(CONFIG_AURACAST_TX_BENCH_TDM_SLOT_BITS == 24 || CONFIG_AURACAST_TX_BENCH_TDM_SLOT_BITS == 32,
               "TDM slot width must be 24 or 32");
_Static_assert(NCH == TXB_MAX_CH && NCH <= TX_TDM_MAX_SLOTS, "bus A carries 4 slots");
_Static_assert((RING_BYTES & (RING_BYTES - 1)) == 0, "audio_ring needs a power of two");
_Static_assert(RING_BYTES / FB > IN_HARD_FRAMES + DMA_FRAMES, "ring too small for the trim thresholds");
_Static_assert(IN_LOW_FRAMES > TICK_FRAMES && IN_LOW_FRAMES + DMA_FRAMES < IN_TARGET_FRAMES &&
                   IN_TARGET_FRAMES + DMA_FRAMES < IN_HIGH_FRAMES,
               "TDM input thresholds out of order");
_Static_assert((OPUS_RING_BYTES & (OPUS_RING_BYTES - 1)) == 0, "audio_ring needs a power of two");
_Static_assert((TXB_OPUS_SLACK_MAX + 1) * OPUS_FRAME_BYTES + TICK_FRAMES * 2 <= OPUS_RING_BYTES,
               "an Opus ring must hold the frames a stream may queue plus one tick");
_Static_assert(TICK_FRAMES % 2 == 0 && TICK_FRAMES / 2 <= TICK_OUT_MAX, "half-band: 10 ms in, 5 ms worth out");

/* ------------------------------------------------------------------------- */
/* State                                                                      */
/* ------------------------------------------------------------------------- */

/* Written by the console task, read by the audio tasks after the generation that publishes it. */
static struct {
    volatile uint8_t src; /* txb_src_t */
    volatile uint8_t lc3_n, lc3_khz, lc3_bits, lc3_rs; /* lc3_rs: txb_rs_t */
    volatile uint16_t lc3_bytes; /* 0 = auto: the broadcast's SDU at its rate, else 60 (24_2) or 100 (48_2) */
    volatile uint8_t opus_m, opus_kbps, opus_cx, opus_dither;
    volatile uint8_t opus_c1;    /* Opus streams on core 1 (the first ones; tx_opus_core1_mask) */
    volatile uint8_t opus_slack; /* frames a stream may queue besides the one due (read every pass) */
    volatile uint8_t tdm_bits, tdm_ratio, tdm_xtal;
    uint32_t lc3_gen, opus_gen, tdm_gen, reset_gen; /* __atomic */
} req;

static struct {
    tx_audio_cfg_t cfg;
    /* 32-bit esp_timer stamps (wrap every 71 min; differences in uint32): a 64-bit value written on one
     * core could be read torn on the other, and a torn stamp would count as a late frame. */
    volatile uint32_t tick_us;    /* when the current tick was given */
    volatile uint32_t bt_tick_us; /* last tick from the broadcast */
    volatile uint32_t bt_ticks, timer_ticks;
    volatile bool use_tdm;        /* the LC3 task reads the TDM ring (else the RX task does not fill it) */
    volatile uint32_t opus_drop;  /* 10 ms blocks an Opus ring refused (written by the LC3 task) */
    TaskHandle_t lc3_task;
    esp_timer_handle_t metronome;
    volatile uint32_t settle_at;   /* console: restart the counters at this time (32-bit stamp) */
    volatile bool settle_pending;
    volatile bool print_now;
} b;

/* TDM receiver (RX task). */
static struct {
    i2s_chan_handle_t ch;
    uint8_t bits, ratio, bpw;
    bool xtal;
    esp_err_t open_err;
    volatile bool clock;
    volatile uint32_t last_block_us; /* 32-bit stamp, read by the LC3 task */
    tx_tdm_check_t chk;
    volatile uint32_t ovf; /* driver RX queue overflows (ISR) */
    /* Rate: frames since the counters started, between two esp_timer stamps; written by the RX task under
     * `seq` (odd while writing) so the log task reads the three together. */
    volatile uint32_t seq;
    uint32_t frames;
    int64_t t_first, t_last;
    uint32_t gaps;         /* clock lost while running */
    tx_timing_t check;     /* check + convert time per 5 ms block */
    uint32_t applied_gen, reset_applied;
    int64_t window_start;
    bool verdict_done;
} rx;

/* LC3 stage (LC3 task). */
static struct {
    void *h[NCH];
    uint8_t n, khz, bits_used;
    uint16_t bytes;
    txb_pcm_t fmt;
    esp_asrc_handle_t asrc;
    uint8_t asrc_bits;
    uint8_t rs; /* txb_rs_t applied */
    dsp_hb_decim_t hb[NCH];
    bool prefill;
    uint32_t applied_gen, reset_applied;
    tx_timing_t round, frame, rs_t, in_t, feed, delay, done;
    uint32_t late, missed, pushed, queue_full, enc_err, encode_only, ticks;
    uint32_t in_short, in_reset, in_trim, in_insert; /* TDM input: empty, stall, one frame dropped / repeated */
    uint32_t op_rng; /* TPDF dither state of the Opus feed */
} l;

/* Opus stage: one task per core, each encoding the streams the split gives it. Every stream has its own
 * 16-bit mono ring, written by the LC3 task (24 -> 16 bits there) and read by the task that owns it. */
typedef struct {
    int core;
    bool created;            /* written by the creator only (boot, then the console task) */
    TaskHandle_t volatile h; /* set by the task itself */
    void *enc[NCH];
    uint8_t mine; /* bit k: this task encodes stream k */
    uint8_t kbps, cx;
    uint32_t applied_gen; /* __atomic: a task taking a stream waits until the other task applied too */
    uint32_t reset_applied;
    tx_timing_t enc_t, pass; /* encode time per frame, longest pass */
    uint32_t frames, err, dropped, backlog_max;
    uint64_t bytes;
    int16_t in[OPUS_FRAMES];
    uint8_t out[1500];
} opus_ctx_t;

static opus_ctx_t s_ot[2];

/* Audio buffers: static, internal RAM. */
static uint8_t s_dma_blk[DMA_FRAMES * NCH * 4];
static int32_t s_rx32[DMA_FRAMES * NCH];
static uint8_t s_in_ring_mem[RING_BYTES];
static audio_ring_t s_in_ring;
static uint8_t s_opr_mem[NCH][OPUS_RING_BYTES];
static audio_ring_t s_opr[NCH];
static int32_t s_in[TICK_FRAMES * NCH];
static int32_t s_out24[TICK_OUT_MAX * NCH];
static int16_t s_a16_in[TICK_FRAMES * NCH];
static int16_t s_a16_out[TICK_OUT_MAX * NCH];
static float s_hb_work[TICK_FRAMES + TICK_FRAMES / 2];
static uint8_t s_lc3_in[TICK_FRAMES * 4];
static uint8_t s_lc3_out[512];
static int16_t s_op_tick[TICK_FRAMES];
static tx_synth_t s_synth;

/* Clip source (CONFIG_AURACAST_TX_BENCH_CLIP): the clip partition mapped into the data address space (read
 * through the cache: no flash operation, nothing stalls the other core). Loaded once at boot. */
static struct {
    bool ok;
    tx_clip_hdr_t h;
    const uint8_t *base;
    esp_partition_mmap_handle_t mh;
    uint32_t pos;   /* next frame index (LC3 task) */
    uint32_t loops; /* times the clip wrapped */
    uint32_t not_air_logged;
} s_clip;

static inline uint32_t gen_load(uint32_t *g)
{
    return __atomic_load_n(g, __ATOMIC_ACQUIRE);
}

static inline void gen_bump(uint32_t *g)
{
    __atomic_add_fetch(g, 1, __ATOMIC_RELEASE);
}

static inline uint32_t now32(void)
{
    return (uint32_t)esp_timer_get_time();
}

/* Microseconds since a 32-bit stamp (now32()). */
static inline uint32_t us_since(uint32_t t)
{
    return now32() - t;
}

/* ------------------------------------------------------------------------- */
/* TDM slave receiver (core 0)                                                */
/* ------------------------------------------------------------------------- */

static bool on_recv_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    rx.ovf++;
    return false;
}

static void tdm_close(void)
{
    if (rx.ch) {
        i2s_channel_disable(rx.ch);
        i2s_del_channel(rx.ch);
        rx.ch = NULL;
    }
    rx.clock = false;
}

/* ADR-0020/0021 bus A: Philips TDM, 4 slots, 24 bits left-aligned in 32-bit slots at BCLK 6.144 MHz, or the
 * 4 x 24-bit fallback at 4.608 MHz (research integ-tdm-s31.md section 1.3). In slave mode the driver
 * derives its module clock from the nominal rate: module = sample_rate_hz x 4 x slot bits x bclk_div, so
 * the ratio module/BCLK is r = 8 x sample_rate_hz / 48000. r = 8 is the TRM rule (APLL 98.304 MHz at
 * 4 x 32, 73.728 MHz at 4 x 24); r < 8 only as a characterisation (research B0', B0''). */
static esp_err_t tdm_open(uint8_t bits, uint8_t ratio, bool xtal)
{
    tdm_close();
    rx.bits = bits;
    rx.ratio = ratio;
    rx.xtal = xtal;
    rx.bpw = bits == 24 ? 3 : 4;
    tx_tdm_check_init(&rx.chk, NCH, rx.bpw);

    /* The driver's "Clock division info" line (research section 4: copy it per case); printed only with
     * CONFIG_I2S_ENABLE_DEBUG_LOG and CONFIG_LOG_MAXIMUM_LEVEL_DEBUG (the bench variant sets both). */
    esp_log_level_set("i2s_tdm", ESP_LOG_DEBUG);
    esp_log_level_set("i2s_common", ESP_LOG_DEBUG);

    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    cc.dma_desc_num = DMA_DESC;
    cc.dma_frame_num = DMA_FRAMES;
    esp_err_t err = i2s_new_channel(&cc, NULL, &rx.ch);
    if (err) {
        rx.ch = NULL;
        return err;
    }
    const i2s_data_bit_width_t dw = bits == 24 ? I2S_DATA_BIT_WIDTH_24BIT : I2S_DATA_BIT_WIDTH_32BIT;
    i2s_tdm_config_t tc = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)RATE * ratio / 8,
            .clk_src = xtal ? I2S_CLK_SRC_XTAL : I2S_CLK_SRC_APLL,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256, /* master only */
            .bclk_div = 8,
        },
        .slot_cfg = {
            .data_bit_width = dw,
            .slot_bit_width = bits == 24 ? I2S_SLOT_BIT_WIDTH_24BIT : I2S_SLOT_BIT_WIDTH_32BIT,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3,
            .ws_width = I2S_TDM_AUTO_WS_WIDTH,
            .ws_pol = false,
            .bit_shift = true, /* Philips TDM, as the P4's tdmtest */
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
            .skip_mask = false,
            .total_slot = NCH,
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = b.cfg.i2s_bclk_gpio,
            .ws = b.cfg.i2s_ws_gpio,
            .dout = I2S_GPIO_UNUSED,
            .din = b.cfg.i2s_din_gpio,
            .invert_flags = {0},
        },
    };
    err = i2s_channel_init_tdm_mode(rx.ch, &tc);
    if (err == ESP_OK) {
        const i2s_event_callbacks_t cbs = {.on_recv_q_ovf = on_recv_ovf};
        err = i2s_channel_register_event_callback(rx.ch, &cbs, NULL);
    }
    if (err == ESP_OK) {
        err = i2s_channel_enable(rx.ch);
    }
    if (err) {
        i2s_del_channel(rx.ch);
        rx.ch = NULL;
    }
    return err;
}

static inline void seq_begin(void)
{
    rx.seq++;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void seq_end(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    rx.seq++;
}

/* The log task's consistent copy of the rate figures and the window start. */
static void rx_snapshot(uint32_t *frames, int64_t *us, int64_t *window_start)
{
    uint32_t s1;
    uint32_t s2;
    do {
        s1 = rx.seq;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *frames = rx.frames;
        *us = rx.t_last - rx.t_first;
        *window_start = rx.window_start;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        s2 = rx.seq;
    } while ((s1 & 1u) || s1 != s2);
    if (*frames == 0) {
        *us = 0;
    }
}

static void rx_reset_counts(void)
{
    tx_tdm_check_reset_counts(&rx.chk);
    rx.ovf = 0;
    seq_begin();
    rx.frames = 0;
    rx.t_first = 0;
    rx.t_last = 0;
    rx.gaps = 0;
    rx.check = (tx_timing_t){0};
    rx.window_start = esp_timer_get_time();
    seq_end();
    rx.verdict_done = false;
}

static void rx_task(void *arg)
{
    for (;;) {
        const uint32_t g = gen_load(&req.tdm_gen);
        if (g != rx.applied_gen) {
            rx.applied_gen = g;
            rx.open_err = tdm_open(req.tdm_bits, req.tdm_ratio, req.tdm_xtal);
            ESP_LOGI(TAG, "TDM slave: %u x %u-bit slots, ratio %u (sample_rate_hz %u), %s, BCLK %d WS %d DIN %d: %s",
                     NCH, rx.bits, rx.ratio, (unsigned)(RATE * rx.ratio / 8), rx.xtal ? "XTAL" : "APLL",
                     b.cfg.i2s_bclk_gpio, b.cfg.i2s_ws_gpio, b.cfg.i2s_din_gpio, esp_err_to_name(rx.open_err));
            rx_reset_counts();
        }
        const uint32_t rg = gen_load(&req.reset_gen);
        if (rg != rx.reset_applied) {
            rx.reset_applied = rg;
            rx_reset_counts();
        }
        if (rx.ch == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        const size_t want = (size_t)DMA_FRAMES * NCH * rx.bpw;
        size_t got = 0;
        esp_err_t err = i2s_channel_read(rx.ch, s_dma_blk, want, &got, 20);
        const uint32_t now = now32();
        if (err == ESP_OK && got == want) {
            if (!rx.clock) {
                rx.clock = true;
                /* A new clock: the frame counter restarts wherever the P4 is, so relock instead of
                 * counting a slip, and the measurement window (rate, 600 s verdict) starts again. */
                const uint32_t gaps = rx.gaps;
                tx_tdm_check_init(&rx.chk, NCH, rx.bpw);
                rx_reset_counts();
                rx.gaps = gaps;
                ESP_LOGI(TAG, "TDM clock present");
            }
            rx.last_block_us = now;
            seq_begin();
            if (rx.t_first == 0) {
                rx.t_first = esp_timer_get_time(); /* the rate counts from the end of this block */
            } else {
                rx.frames += DMA_FRAMES;
                rx.t_last = esp_timer_get_time();
            }
            seq_end();
            const uint32_t t0 = now32();
            tx_tdm_check_feed(&rx.chk, s_dma_blk, DMA_FRAMES);
            if (b.use_tdm) {
                tx_tdm_to_s32(s_dma_blk, rx.bpw, DMA_FRAMES, NCH, s_rx32);
                audio_ring_write_all(&s_in_ring, s_rx32, sizeof s_rx32); /* full: the LC3 side trims */
            }
            tx_timing_add(&rx.check, us_since(t0));
        } else if (err == ESP_ERR_TIMEOUT && rx.clock) {
            rx.clock = false;
            rx.gaps++;
            ESP_LOGW(TAG, "TDM clock lost (no data for 20 ms)");
        }
    }
}

/* ------------------------------------------------------------------------- */
/* LC3 stage (encoder core), paced by the Bluetooth tick                      */
/* ------------------------------------------------------------------------- */

static void metronome_cb(void *arg)
{
    /* Paces the LC3 task when the broadcast is not on air (no BT tick for 25 ms). */
    const uint32_t now = now32();
    if (now - b.bt_tick_us > 25000 && b.lc3_task) {
        b.tick_us = now;
        b.timer_ticks++;
        xTaskNotifyGive(b.lc3_task);
    }
}

void tx_bench_on_tick(void)
{
    const uint32_t now = now32();
    b.bt_tick_us = now;
    b.tick_us = now;
    b.bt_ticks++;
    if (b.lc3_task) {
        xTaskNotifyGive(b.lc3_task);
    }
}

static void asrc_close(void)
{
    if (l.asrc) {
        esp_asrc_close(l.asrc);
        l.asrc = NULL;
    }
}

/* 48 -> 24 kHz for the 24_2_x broadcast, all 4 channels in one instance: 32-bit first (keeps the 24
 * bits), 16-bit if the library refuses. */
static bool asrc_open(void)
{
    static const uint8_t try_bits[2] = {32, 16};
    for (int i = 0; i < 2; i++) {
        esp_asrc_cfg_t rc = {
            .src_info = {.sample_rate = RATE, .channel = NCH, .bits_per_sample = try_bits[i]},
            .dest_info = {.sample_rate = 24000, .channel = NCH, .bits_per_sample = try_bits[i]},
            .weight = NULL,
            .weight_len = 0,
#if CONFIG_AURACAST_ASRC_HW_ONLY
            .perf_type = ESP_ASRC_PERF_TYPE_HW_ONLY,
#else
            .perf_type = ESP_ASRC_PERF_TYPE_AUTO,
#endif
            .complexity = 3,
            .timeout_ms = 5,
        };
        if (esp_asrc_open(&rc, &l.asrc) == ESP_ASRC_ERR_OK) {
            l.asrc_bits = try_bits[i];
            ESP_LOGI(TAG, "ASRC 48 -> 24 kHz, %u ch, %u-bit%s", NCH, l.asrc_bits,
                     i ? " (the 32-bit open was refused)" : "");
            return true;
        }
        l.asrc = NULL;
    }
    ESP_LOGE(TAG, "ASRC 48 -> 24 kHz refused at 32 and 16 bits: no LC3 at 24 kHz");
    return false;
}

static void lc3_close_all(void)
{
    for (int i = 0; i < NCH; i++) {
        if (l.h[i]) {
            esp_lc3_enc_close(l.h[i]);
            l.h[i] = NULL;
        }
    }
    l.n = 0;
}

static esp_audio_err_t lc3_open_one(void **h, uint8_t bits, int *in_sz)
{
    esp_lc3_enc_config_t c = ESP_LC3_ENC_CONFIG_DEFAULT();
    c.sample_rate = (uint32_t)l.khz * 1000;
    c.bits_per_sample = bits;
    c.channel = 1;
    c.frame_dms = 100;
    c.nbyte = l.bytes;
    c.len_prefixed = 0;
    esp_audio_err_t e = esp_lc3_enc_open(&c, sizeof c, h);
    if (e == ESP_AUDIO_ERR_OK) {
        int out_sz = 0;
        esp_lc3_enc_get_frame_size(*h, in_sz, &out_sz);
    } else {
        *h = NULL;
    }
    return e;
}

static bool slot_on_air(uint8_t s)
{
    return (uint32_t)l.khz * 1000u == bcast_sample_rate_hz() && l.bytes == bcast_sdu_octets() && s < bcast_slot_count() &&
           bcast_on_air();
}

static void lc3_reconfigure(void)
{
    lc3_close_all();
    const uint8_t n = req.lc3_n;
    l.khz = req.lc3_khz;
    /* Auto: the broadcast's SDU when LC3 runs at the broadcast's rate (on air), else 60 B (24_2) or 100 B (48_2). */
    l.bytes = req.lc3_bytes                                           ? req.lc3_bytes
              : (uint32_t)l.khz * 1000u == bcast_sample_rate_hz() ? bcast_sdu_octets()
              : l.khz == 24                                       ? 60
                                                                  : 100;
    l.rs = req.lc3_rs;
    if (l.khz == 24 && n > 0 && l.rs == TXB_RS_ASRC) {
        if (l.asrc == NULL && !asrc_open()) {
            return;
        }
    } else {
        asrc_close(); /* the half-band path or 48 kHz: its memory back to the heap */
    }
    for (int i = 0; i < NCH; i++) {
        dsp_hb_decim_init(&l.hb[i]);
    }
    const int samples = l.khz * 10;
    uint8_t bits = req.lc3_bits;
    for (uint8_t i = 0; i < n; i++) {
        int in_sz = 0;
        esp_audio_err_t e = lc3_open_one(&l.h[i], bits, &in_sz);
        if (e != ESP_AUDIO_ERR_OK && bits != 16) {
            ESP_LOGW(TAG, "LC3 refused %u-bit input (%d): 16-bit input used", bits, (int)e);
            bits = 16;
            e = lc3_open_one(&l.h[i], bits, &in_sz);
        }
        if (e != ESP_AUDIO_ERR_OK) {
            ESP_LOGE(TAG, "LC3 encoder %u open failed (%d), free internal %u", i, (int)e,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            break;
        }
        const txb_pcm_t f = tx_pcm_format(bits, in_sz / samples);
        if (f == TXB_PCM_INVALID || in_sz != samples * tx_pcm_bytes(f)) {
            ESP_LOGE(TAG, "LC3 input frame %d bytes for %d samples at %u bits: unknown layout", in_sz, samples, bits);
            esp_lc3_enc_close(l.h[i]);
            l.h[i] = NULL;
            break;
        }
        l.fmt = f;
        l.n = i + 1;
    }
    l.bits_used = bits;
    static const char *const k_fmt[] = {"?", "s16", "s24 packed", "s24 in 32", "s32"};
    uint8_t air = 0;
    for (uint8_t s = 0; s < l.n; s++) {
        air += slot_on_air(s);
    }
    ESP_LOGI(TAG, "LC3: %u encode(s) at %u kHz%s, %u-bit input (%s), %u B a frame; on air %u (broadcast slots %u, "
                  "SDU %u B, %s)",
             l.n, l.khz, l.khz != 24 ? "" : l.rs == TXB_RS_ASRC ? " via the ASRC" : " via the half-band", bits,
             k_fmt[l.fmt], l.bytes, air, bcast_slot_count(), bcast_sdu_octets(), bcast_on_air() ? "on air" : "not on air");
}

/* The Opus feed: channel k of this tick to stream k's ring at 16 bits; the Opus tasks wake when a ring
 * holds a whole 20 ms frame. Cost: l.feed. */
static void opus_feed(uint8_t m)
{
    const uint32_t t0 = now32();
    const bool dither = req.opus_dither;
    bool frame_ready = false;
    for (uint8_t k = 0; k < m; k++) {
        tx_pcm_to_s16(s_in, NCH, k, TICK_FRAMES, dither, &l.op_rng, s_op_tick);
        if (!audio_ring_write_all(&s_opr[k], s_op_tick, sizeof s_op_tick)) {
            b.opus_drop++;
        }
        frame_ready |= audio_ring_level(&s_opr[k]) >= OPUS_FRAME_BYTES;
    }
    tx_timing_add(&l.feed, us_since(t0));
    for (int c = 0; frame_ready && c < 2; c++) {
        TaskHandle_t t = s_ot[c].h;
        if (t) {
            xTaskNotifyGive(t);
        }
    }
}

/* 10 ms of input, 4 channels, left-aligned 32-bit, into s_in. The synthetic source fills only the channels
 * an encoder reads (the ASRC reads all 4). */
static void input_stage(void)
{
    const uint32_t t_in = now32();
    const txb_src_t want = (txb_src_t)req.src;
    const bool clk = rx.clock && us_since(rx.last_block_us) < CLOCK_LOST_US;
    const bool tdm = want == TXB_SRC_TDM || (want == TXB_SRC_AUTO && clk);
    if (tdm != b.use_tdm) {
        b.use_tdm = tdm;
        if (tdm) {
            audio_ring_flush(&s_in_ring);
            l.prefill = true;
        }
    }
    const uint8_t m = req.opus_m;
    if (!tdm) {
        const bool asrc = l.khz == 24 && l.rs == TXB_RS_ASRC && l.n > 0;
        tx_synth_fill_ch(&s_synth, s_in, TICK_FRAMES, asrc ? NCH : (l.n > m ? l.n : m));
    } else {
        size_t lvl = audio_ring_level(&s_in_ring) / FB;
        if (l.prefill && lvl >= IN_TARGET_FRAMES) {
            l.prefill = false;
        }
        if (l.prefill) {
            memset(s_in, 0, sizeof s_in);
        } else {
            if (lvl > IN_HARD_FRAMES) {
                audio_ring_skip(&s_in_ring, (lvl - IN_TARGET_FRAMES) * FB);
                l.in_reset++;
            } else if (lvl > IN_HIGH_FRAMES) {
                audio_ring_skip(&s_in_ring, FB);
                l.in_trim++;
            }
            size_t take = sizeof s_in;
            if (lvl < IN_LOW_FRAMES && lvl >= TICK_FRAMES) {
                take -= FB; /* one frame short: the last frame is repeated */
                l.in_insert++;
            }
            size_t got = audio_ring_read(&s_in_ring, s_in, take);
            if (got == sizeof s_in - FB && take < sizeof s_in) {
                memcpy(&s_in[(TICK_FRAMES - 1) * NCH], &s_in[(TICK_FRAMES - 2) * NCH], FB);
            } else if (got < sizeof s_in) {
                memset((uint8_t *)s_in + got, 0, sizeof s_in - got);
                l.in_short++;
                l.prefill = true; /* empty: fill up to the target again */
            }
        }
    }
    tx_timing_add(&l.in_t, us_since(t_in));
    if (m > 0) {
        opus_feed(m);
    }
}

static void lc3_round(void)
{
    const int32_t *src = s_in;
    uint32_t frames = TICK_FRAMES;
    if (l.khz == 24 && l.n > 0 && l.rs == TXB_RS_HALF) {
        const uint32_t t0 = now32();
        for (uint8_t s = 0; s < l.n; s++) {
            tx_decim_channel(&l.hb[s], s_in, NCH, s, TICK_FRAMES, s_hb_work, s_out24);
        }
        tx_timing_add(&l.rs_t, us_since(t0));
        src = s_out24;
        frames = TICK_FRAMES / 2;
    } else if (l.khz == 24 && l.n > 0) {
        const uint32_t t0 = now32();
        uint32_t out_n = TICK_OUT_MAX;
        esp_asrc_err_t e;
        if (l.asrc == NULL) {
            e = ESP_ASRC_ERR_INVALID_PARAMETER;
        } else if (l.asrc_bits == 32) {
            e = esp_asrc_process(l.asrc, (uint8_t *)s_in, TICK_FRAMES, (uint8_t *)s_out24, &out_n);
        } else {
            for (int i = 0; i < TICK_FRAMES * NCH; i++) {
                s_a16_in[i] = (int16_t)(s_in[i] >> 16);
            }
            e = esp_asrc_process(l.asrc, (uint8_t *)s_a16_in, TICK_FRAMES, (uint8_t *)s_a16_out, &out_n);
            for (uint32_t i = 0; e == ESP_ASRC_ERR_OK && i < out_n * NCH; i++) {
                s_out24[i] = (int32_t)((uint32_t)(int32_t)s_a16_out[i] << 16);
            }
        }
        if (e != ESP_ASRC_ERR_OK) {
            out_n = 0;
        }
        if (out_n < 240) {
            memset(&s_out24[out_n * NCH], 0, (240 - out_n) * FB);
        }
        tx_timing_add(&l.rs_t, us_since(t0));
        src = s_out24;
        frames = 240;
    }
    for (uint8_t s = 0; s < l.n; s++) {
        const uint32_t t0 = now32();
        const size_t len = tx_pcm_pick(src, NCH, s, frames, l.fmt, s_lc3_in);
        esp_audio_enc_in_frame_t in = {.buffer = s_lc3_in, .len = (uint32_t)len};
        esp_audio_enc_out_frame_t out = {.buffer = s_lc3_out, .len = sizeof s_lc3_out};
        const bool ok = esp_lc3_enc_process(l.h[s], &in, &out) == ESP_AUDIO_ERR_OK && out.encoded_bytes == l.bytes;
        tx_timing_add(&l.frame, us_since(t0));
        if (!ok) {
            l.enc_err++;
        } else if (slot_on_air(s)) {
            if (bcast_push_frame(s, s_lc3_out, l.bytes)) {
                l.pushed++;
            } else {
                l.queue_full++;
            }
        } else {
            l.encode_only++;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Clip source: pre-encoded frames instead of the encoders                    */
/* ------------------------------------------------------------------------- */

static bool clip_active(void)
{
    return s_clip.ok && req.src == TXB_SRC_CLIP;
}

static uint8_t clip_slots(void)
{
    return s_clip.h.channels < BCAST_MAX_SLOTS ? s_clip.h.channels : BCAST_MAX_SLOTS;
}

static bool clip_slot_on_air(uint8_t s)
{
    return s < clip_slots() && s < bcast_slot_count() && bcast_on_air() && bcast_sdu_octets() == s_clip.h.octets &&
           bcast_sample_rate_hz() == s_clip.h.sample_rate && bcast_frame_duration_us() == s_clip.h.frame_us;
}

/* One 10 ms tick of the clip: frame `pos` of every channel to its broadcast slot (channel k = slot k). The
 * position advances even when a slot is not on air, so the channels stay together. */
static void clip_round(void)
{
    const uint8_t n = clip_slots();
    for (uint8_t s = 0; s < n; s++) {
        if (!clip_slot_on_air(s)) {
            l.encode_only++; /* here: frames not sent */
            continue;
        }
        if (bcast_push_frame(s, s_clip.base + tx_clip_frame_offset(&s_clip.h, s_clip.pos, s), s_clip.h.octets)) {
            l.pushed++;
        } else {
            l.queue_full++;
        }
    }
    if (++s_clip.pos >= s_clip.h.frames) {
        s_clip.pos = 0;
        s_clip.loops++;
    }
}

static void clip_load(void)
{
#if defined(CONFIG_AURACAST_TX_BENCH_CLIP)
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "clip");
    if (p == NULL) {
        ESP_LOGE(TAG, "CLIP: no \"clip\" partition (partition table clip/partitions_clip.csv not flashed?)");
        return;
    }
    const void *ptr = NULL;
    esp_err_t err = esp_partition_mmap(p, 0, p->size, ESP_PARTITION_MMAP_DATA, &ptr, &s_clip.mh);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "CLIP: mapping the %u KB partition failed: %s", (unsigned)(p->size / 1024), esp_err_to_name(err));
        return;
    }
    s_clip.base = ptr;
    const tx_clip_err_t e = tx_clip_parse(s_clip.base, p->size, &s_clip.h);
    if (e != TX_CLIP_OK) {
        ESP_LOGE(TAG, "CLIP: partition at 0x%" PRIx32 ": %s", p->address, tx_clip_err_name(e));
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    const bool crc_ok = tx_clip_payload_ok(s_clip.base, &s_clip.h);
    const uint32_t crc_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (!crc_ok) {
        ESP_LOGE(TAG, "CLIP: payload CRC wrong (flash write incomplete?): not used");
        return;
    }
    s_clip.ok = true;
    ESP_LOGI(TAG, "CLIP: %u ch x %" PRIu32 " frames (%" PRIu32 ".%02" PRIu32 " s), %" PRIu32 " Hz, %u us, %u B a frame, "
                  "languages %s %s %s %s (slots 0-3), from %" PRIu32 ".%03" PRIu32 " s of the source, CRC ok (%" PRIu32 " ms)",
             s_clip.h.channels, s_clip.h.frames, s_clip.h.frames / 100, s_clip.h.frames % 100, s_clip.h.sample_rate,
             s_clip.h.frame_us, s_clip.h.octets, s_clip.h.lang[0], s_clip.h.lang[1], s_clip.h.lang[2], s_clip.h.lang[3],
             s_clip.h.start_ms / 1000, s_clip.h.start_ms % 1000, crc_ms);
#endif
}

static bool more_needed(void)
{
    const bool clip = clip_active();
    const uint8_t n = clip ? clip_slots() : l.n;
    for (uint8_t s = 0; s < n; s++) {
        if ((clip ? clip_slot_on_air(s) : slot_on_air(s)) && bcast_queued_frames(s) < QUEUE_TARGET) {
            return true;
        }
    }
    return false;
}

static void lc3_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        const uint32_t cnt = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30));
        esp_task_wdt_reset();
        const uint32_t rg = gen_load(&req.reset_gen);
        if (rg != l.reset_applied) {
            l.reset_applied = rg;
            l.round = l.frame = l.rs_t = l.in_t = l.feed = l.delay = l.done = (tx_timing_t){0};
            l.late = l.missed = l.pushed = l.queue_full = l.enc_err = l.encode_only = 0;
            l.in_short = l.in_reset = l.in_trim = l.in_insert = l.ticks = 0;
        }
        const uint32_t g = gen_load(&req.lc3_gen);
        if (g != l.applied_gen) {
            l.applied_gen = g;
            lc3_reconfigure();
        }
        if (cnt == 0) {
            continue;
        }
        const uint32_t t_tick = b.tick_us;
        tx_timing_add(&l.delay, us_since(t_tick));
        l.ticks++;
        if (cnt > 1) {
            l.missed += cnt - 1; /* ticks that came while the last cycle still ran */
        }
        for (int r = 0; r < QUEUE_TARGET + 1 && (r == 0 || more_needed()); r++) {
            if (clip_active()) {
                const uint32_t t0 = now32();
                clip_round();
                tx_timing_add(&l.round, us_since(t0));
                continue;
            }
            input_stage();
            const uint32_t t0 = now32();
            lc3_round();
            tx_timing_add(&l.round, us_since(t0));
        }
        const uint32_t done = us_since(t_tick);
        tx_timing_add(&l.done, done);
        if (done > DEADLINE_US) {
            l.late++;
            /* Over budget: the next tick is already pending, so without this the task would never block and
             * IDLE1 would starve (task watchdog reboot, which loses the step's figures). 1 ms for the idle
             * task; the step shows FAIL lc3-late either way. */
            vTaskDelay(1);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Opus stage: one task per core                                              */
/* ------------------------------------------------------------------------- */

/* Streams of core `core` under the current request. */
static uint8_t opus_mask(int core)
{
    const uint8_t m = req.opus_m > NCH ? NCH : req.opus_m;
    const uint8_t all = (uint8_t)((1u << m) - 1u);
    const uint8_t on1 = tx_opus_core1_mask(m, req.opus_c1, OPUS_CORE1_ONLY);
    return core ? on1 : (uint8_t)(all & ~on1);
}

static void opus_close_all(opus_ctx_t *t)
{
    for (int k = 0; k < NCH; k++) {
        if (t->enc[k]) {
            esp_opus_enc_close(t->enc[k]);
            t->enc[k] = NULL;
        }
    }
    t->mine = 0;
}

static bool opus_open_one(opus_ctx_t *t, uint8_t k)
{
    esp_opus_enc_config_t c = ESP_OPUS_ENC_CONFIG_DEFAULT();
    c.sample_rate = RATE;
    c.channel = 1;
    c.bits_per_sample = 16; /* the only width the 2.6.2 Opus encoder takes */
    c.bitrate = t->kbps * 1000;
    c.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    c.application_mode = ESP_OPUS_ENC_APPLICATION_AUDIO;
    c.complexity = t->cx;
    c.enable_fec = false;
    c.enable_dtx = false;
    c.enable_vbr = false; /* CBR */
    esp_audio_err_t e = esp_opus_enc_open(&c, sizeof c, &t->enc[k]);
    int in_sz = 0;
    int out_sz = 0;
    if (e == ESP_AUDIO_ERR_OK) {
        esp_opus_enc_get_frame_size(t->enc[k], &in_sz, &out_sz);
    }
    if (e != ESP_AUDIO_ERR_OK || in_sz != OPUS_FRAME_BYTES) {
        ESP_LOGE(TAG, "Opus encoder %u (core %d) open failed (%d, input %d B), free internal %u", k, t->core, (int)e,
                 in_sz, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        if (e == ESP_AUDIO_ERR_OK) {
            esp_opus_enc_close(t->enc[k]);
        }
        t->enc[k] = NULL;
        return false;
    }
    return true;
}

/* Generation g: close everything, then take this core's streams. A stream moving here from the other core
 * is read by that task until it has applied g too, so wait for it (it applies within one pass). */
static void opus_apply(opus_ctx_t *t, uint32_t g)
{
    opus_close_all(t);
    __atomic_store_n(&t->applied_gen, g, __ATOMIC_RELEASE);
    const uint8_t want = opus_mask(t->core);
    if (want == 0) {
        return;
    }
    const opus_ctx_t *other = &s_ot[1 - t->core];
    int waited = 0;
    while (other->h && (int32_t)(__atomic_load_n(&other->applied_gen, __ATOMIC_ACQUIRE) - g) < 0) {
        if (++waited > 500) {
            ESP_LOGE(TAG, "Opus core %d: core %d did not release its streams in 500 ms, none taken", t->core,
                     1 - t->core);
            return;
        }
        vTaskDelay(1);
    }
    t->kbps = req.opus_kbps;
    t->cx = req.opus_cx;
    uint8_t n = 0;
    for (uint8_t k = 0; k < NCH; k++) {
        if (want & (1u << k)) {
            audio_ring_flush(&s_opr[k]); /* this task is its reader now */
            if (!opus_open_one(t, k)) {
                break;
            }
            t->mine |= (uint8_t)(1u << k);
            n++;
        }
    }
    ESP_LOGI(TAG, "Opus core %d: %u stream(s) (mask 0x%x), 48 kHz mono, 20 ms, CBR %u kbit/s, complexity %u, "
                  "24 -> 16 bits by %s, %s library",
             t->core, n, t->mine, t->kbps, t->cx, req.opus_dither ? "TPDF dither + shift" : "plain shift",
             OPUS_CORE1_ONLY ? "PIE" : "plain C");
}

/* Every whole frame waiting, one per stream and pass. A stream more than `slack` frames behind drops its
 * oldest frames; between passes the task sleeps 1 ms so the idle task of its core (watched by the task
 * watchdog) and lower priorities always run, even when the core is overloaded. */
static void opus_run(opus_ctx_t *t, uint32_t g)
{
    for (;;) {
        const uint8_t slack = req.opus_slack;
        bool more = false;
        bool done = false;
        const uint32_t p0 = now32();
        for (uint8_t k = 0; k < NCH; k++) {
            if (!(t->mine & (1u << k))) {
                continue;
            }
            audio_ring_t *r = &s_opr[k];
            const uint32_t waiting = (uint32_t)(audio_ring_level(r) / OPUS_FRAME_BYTES);
            if (waiting > t->backlog_max) {
                t->backlog_max = waiting;
            }
            const uint32_t drop = tx_opus_frames_to_drop(waiting, slack);
            if (drop) {
                audio_ring_skip(r, (size_t)drop * OPUS_FRAME_BYTES);
                t->dropped += drop;
            }
            if (!audio_ring_read_all(r, t->in, OPUS_FRAME_BYTES)) {
                continue;
            }
            const uint32_t t0 = now32();
            esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)t->in, .len = OPUS_FRAME_BYTES};
            esp_audio_enc_out_frame_t out = {.buffer = t->out, .len = sizeof t->out};
            if (esp_opus_enc_process(t->enc[k], &in, &out) == ESP_AUDIO_ERR_OK) {
                t->frames++;
                t->bytes += out.encoded_bytes;
            } else {
                t->err++;
            }
            tx_timing_add(&t->enc_t, us_since(t0));
            done = true;
            more |= audio_ring_level(r) >= OPUS_FRAME_BYTES;
        }
        if (done) {
            tx_timing_add(&t->pass, us_since(p0));
        }
        if (!more || gen_load(&req.opus_gen) != g) {
            return;
        }
        vTaskDelay(1);
    }
}

static void opus_task(void *arg)
{
    opus_ctx_t *t = arg;
    t->h = xTaskGetCurrentTaskHandle();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        const uint32_t rg = gen_load(&req.reset_gen);
        if (rg != t->reset_applied) {
            t->reset_applied = rg;
            t->enc_t = t->pass = (tx_timing_t){0};
            t->frames = t->err = t->dropped = t->backlog_max = 0;
            t->bytes = 0;
        }
        const uint32_t g = gen_load(&req.opus_gen);
        if (g != __atomic_load_n(&t->applied_gen, __ATOMIC_RELAXED)) {
            opus_apply(t, g);
        }
        if (t->mine) {
            opus_run(t, g);
        }
    }
}

/* The Opus task of each core that has streams under the current request (created once, then kept: boot and
 * the console task only). */
static void opus_ensure_tasks(void)
{
    for (int c = 0; c < 2; c++) {
        opus_ctx_t *t = &s_ot[c];
        if (t->created || opus_mask(c) == 0) {
            continue;
        }
        t->core = c;
        if (xTaskCreatePinnedToCore(opus_task, c ? "opus1" : "opus0", OPUS_STACK, t, OPUS_PRIO, NULL, c) == pdPASS) {
            t->created = true;
        } else {
            ESP_LOGE(TAG, "Opus task on core %d: not enough memory (free internal %u)", c,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Log lines every 5 s                                                        */
/* ------------------------------------------------------------------------- */

static struct {
    configRUN_TIME_COUNTER_TYPE idle_prev[2];
    int64_t t_prev;
    uint8_t cpu[2];
    TaskStatus_t ts[MAX_TASKS];
    struct {
        TaskHandle_t h;
        configRUN_TIME_COUNTER_TYPE rt;
    } prev[MAX_TASKS];
    int nprev;
    uint32_t reset_applied;
    int64_t step_start;
    bcast_stats_t base[BCAST_MAX_SLOTS];
    uint64_t opus_bytes_prev[2];
    uint32_t opus_drop_base;
    char buf[400];
} lg;

static void cpu_update(uint32_t dt)
{
    for (int c = 0; c < portNUM_PROCESSORS && c < 2; c++) {
        const configRUN_TIME_COUNTER_TYPE idle = ulTaskGetIdleRunTimeCounterForCore(c);
        const uint32_t d = (uint32_t)(idle - lg.idle_prev[c]);
        lg.idle_prev[c] = idle;
        const int64_t busy = 100 - (int64_t)d * 100 / (dt ? dt : 1);
        lg.cpu[c] = (uint8_t)(busy < 0 ? 0 : busy > 100 ? 100 : busy);
    }
}

/* "name/prio@core pct" for every task above 0.5 % of one core in the window. */
static void tasks_line(uint32_t dt)
{
    configRUN_TIME_COUNTER_TYPE total = 0;
    const int n = (int)uxTaskGetSystemState(lg.ts, MAX_TASKS, &total);
    size_t pos = (size_t)snprintf(lg.buf, sizeof lg.buf, "BENCH tasks (%% of one core, 5 s):");
    for (int i = 0; i < n; i++) {
        configRUN_TIME_COUNTER_TYPE before = lg.ts[i].ulRunTimeCounter;
        for (int k = 0; k < lg.nprev; k++) {
            if (lg.prev[k].h == lg.ts[i].xHandle) {
                before = lg.prev[k].rt;
                break;
            }
        }
        const uint32_t d = (uint32_t)(lg.ts[i].ulRunTimeCounter - before);
        const uint32_t permille = (uint32_t)((uint64_t)d * 1000 / (dt ? dt : 1));
        const BaseType_t core = xTaskGetCoreID(lg.ts[i].xHandle);
        if (permille >= 5 && pos < sizeof lg.buf - 40 && strncmp(lg.ts[i].pcTaskName, "IDLE", 4) != 0) {
            pos += (size_t)snprintf(lg.buf + pos, sizeof lg.buf - pos, " %s/%u@%c %" PRIu32 ".%" PRIu32,
                                    lg.ts[i].pcTaskName, (unsigned)lg.ts[i].uxCurrentPriority,
                                    core == tskNO_AFFINITY ? '*' : (char)('0' + core), permille / 10, permille % 10);
        }
    }
    for (int i = 0; i < n; i++) {
        lg.prev[i].h = lg.ts[i].xHandle;
        lg.prev[i].rt = lg.ts[i].ulRunTimeCounter;
    }
    lg.nprev = n;
    ESP_LOGI(TAG, "%s", lg.buf);
}

static void log_reset_base(void)
{
    for (uint8_t s = 0; s < BCAST_MAX_SLOTS && s < bcast_slot_count(); s++) {
        bcast_get_stats(s, &lg.base[s]);
    }
    lg.opus_bytes_prev[0] = 0;
    lg.opus_bytes_prev[1] = 0;
    lg.opus_drop_base = b.opus_drop;
    lg.step_start = esp_timer_get_time();
}

static void tdm_lines(void)
{
    if (rx.ch == NULL) {
        ESP_LOGW(TAG, "TDM %u-bit r%u %s: not open (%s)", rx.bits, rx.ratio, rx.xtal ? "XTAL" : "APLL",
                 esp_err_to_name(rx.open_err));
        return;
    }
    if (!rx.clock) {
        ESP_LOGI(TAG, "TDM %u-bit r%u %s: no clock (waiting for the P4's bus A on BCLK %d)%s", rx.bits, rx.ratio,
                 rx.xtal ? "XTAL" : "APLL", b.cfg.i2s_bclk_gpio, rx.gaps ? ", lost before" : "");
        return;
    }
    uint32_t frames;
    int64_t span;
    int64_t window_start;
    rx_snapshot(&frames, &span, &window_start);
    const int32_t ppm = tx_tdm_rate_ppm(frames, (uint64_t)span, RATE);
    const uint32_t secs = (uint32_t)((esp_timer_get_time() - window_start) / 1000000);
    size_t pos = (size_t)snprintf(lg.buf, sizeof lg.buf,
                                  "TDM %u-bit r%u %s %" PRIu32 " s: frames %" PRIu32 ", rate %+" PRId32
                                  " ppm, ovf %" PRIu32 ", gaps %" PRIu32 ", check %" PRIu32 " us/blk (max %" PRIu32
                                  ") |",
                                  rx.bits, rx.ratio, rx.xtal ? "XTAL" : "APLL", secs, frames, ppm, rx.ovf, rx.gaps,
                                  tx_timing_avg(&rx.check), rx.check.max_us);
    bool all_pass = true;
    for (int k = 0; k < NCH; k++) {
        const tx_tdm_counts_t *n = &rx.chk.slot[k].n;
        const bool pass = tx_tdm_slot_pass(n, rx.ovf, ppm);
        all_pass &= pass;
        pos += (size_t)snprintf(lg.buf + pos, sizeof lg.buf - pos,
                                " s%d %s bit %" PRIu64 " slot %" PRIu64 " low %" PRIu64 " slip %" PRIu64 " lost %" PRIu32
                                " unl %" PRIu64 ";",
                                k, n->locked ? (pass ? "ok" : "ERR") : "NOT LOCKED", n->bit_err, n->slot_err,
                                n->lowbyte_err, n->slips, n->lock_losses, n->unlocked);
        if (pos >= sizeof lg.buf) {
            break;
        }
    }
    ESP_LOGI(TAG, "%s", lg.buf);
    if (!rx.verdict_done && esp_timer_get_time() - window_start >= VERDICT_US) {
        rx.verdict_done = true;
        if (all_pass) {
            ESP_LOGI(TAG, "VERDICT TDM %u-bit r%u: PASS after %" PRIu32 " s (4 slots bit-exact, 24 bits, rate %+" PRId32
                          " ppm)", rx.bits, rx.ratio, secs, ppm);
        } else {
            ESP_LOGE(TAG, "VERDICT TDM %u-bit r%u: FAIL after %" PRIu32 " s (see the slot counters above)", rx.bits,
                     rx.ratio, secs);
        }
    }
}

static void bench_lines(uint32_t dt)
{
    const uint32_t step_s = (uint32_t)((esp_timer_get_time() - lg.step_start) / 1000000);
    const char *src = clip_active() ? "clip" : b.use_tdm ? (l.prefill ? "tdm(prefill)" : "tdm") : "synth";
    if (clip_active()) {
        uint8_t air = 0;
        for (uint8_t s = 0; s < clip_slots(); s++) {
            air += clip_slot_on_air(s);
        }
        const uint32_t pos = s_clip.pos;
        ESP_LOGI(TAG, "BENCH clip: %u of %u channels on air (broadcast %s, SDU %u B, clip %u B), at %" PRIu32 ".%02" PRIu32
                      " of %" PRIu32 ".%02" PRIu32 " s, loop %" PRIu32 " | sent %" PRIu32 " queue full %" PRIu32
                      " not sent %" PRIu32,
                 air, clip_slots(), bcast_on_air() ? "on air" : "NOT on air", bcast_sdu_octets(), s_clip.h.octets,
                 pos / 100, pos % 100, s_clip.h.frames / 100, s_clip.h.frames % 100, s_clip.loops, l.pushed,
                 l.queue_full, l.encode_only);
        if (bcast_on_air() && air == 0 && s_clip.not_air_logged++ == 0) {
            ESP_LOGE(TAG, "CLIP: the broadcast (%" PRIu32 " Hz, %" PRIu32 " us, SDU %u B) does not match the clip (%" PRIu32
                          " Hz, %u us, %u B): nothing sent",
                     bcast_sample_rate_hz(), bcast_frame_duration_us(), bcast_sdu_octets(),
                     s_clip.h.sample_rate, s_clip.h.frame_us, s_clip.h.octets);
        }
    }
    const char *rs = l.khz != 24 || l.n == 0 ? "none" : l.rs == TXB_RS_ASRC ? "asrc" : "half";
    ESP_LOGI(TAG,
             "BENCH step %" PRIu32 " s, src %s/%s | LC3 %u x %u kHz %u-bit %u B | tick: round avg %" PRIu32
             " max %" PRIu32 " us, frame avg %" PRIu32 " max %" PRIu32 " us, rs %s avg %" PRIu32 " max %" PRIu32
             " us, in avg %" PRIu32 " us, opus feed avg %" PRIu32 " us, done max %" PRIu32 " us, start delay max %" PRIu32
             " us | late %" PRIu32 " missed %" PRIu32 " encerr %" PRIu32 " | tdm in short %" PRIu32 " reset %" PRIu32
             " trim %" PRIu32 " insert %" PRIu32 " | pace bt %" PRIu32 " timer %" PRIu32,
             step_s, tx_bench_src_name((txb_src_t)req.src), src, l.n, l.khz, l.bits_used, l.bytes,
             tx_timing_avg(&l.round), l.round.max_us, tx_timing_avg(&l.frame), l.frame.max_us, rs, tx_timing_avg(&l.rs_t),
             l.rs_t.max_us, tx_timing_avg(&l.in_t), tx_timing_avg(&l.feed), l.done.max_us, l.delay.max_us, l.late, l.missed,
             l.enc_err, l.in_short, l.in_reset, l.in_trim, l.in_insert, b.bt_ticks, b.timer_ticks);

    /* One Opus line per core that has a task: its streams, encode time per frame, the longest pass (one frame
     * of each of its streams), the deepest backlog (frames) and the frames dropped to catch up. */
    const uint32_t drop = b.opus_drop - lg.opus_drop_base;
    uint32_t opus_dropped = 0;
    uint32_t opus_err = 0;
    for (int c = 0; c < 2; c++) {
        const opus_ctx_t *t = &s_ot[c];
        if (!t->created) {
            continue;
        }
        const uint64_t ob = t->bytes;
        const uint64_t ob_d = ob >= lg.opus_bytes_prev[c] ? ob - lg.opus_bytes_prev[c] : ob; /* the task zeroed it */
        const uint32_t kbps_out = (uint32_t)(ob_d * 8000 / (dt ? dt : 1)); /* bytes/us -> kbit/s */
        lg.opus_bytes_prev[c] = ob;
        opus_dropped += t->dropped;
        opus_err += t->err;
        TaskHandle_t h = t->h;
        ESP_LOGI(TAG,
                 "BENCH opus core %d: %u stream(s) mask 0x%x, %u kbit/s cx %u %s, task on core %d, stack free %u | frame "
                 "avg %" PRIu32 " max %" PRIu32 " us, pass max %" PRIu32 " us | backlog max %" PRIu32 " dropped %" PRIu32
                 " (slack %u) err %" PRIu32 " | out %" PRIu32 " kbit/s",
                 c, (unsigned)__builtin_popcount(t->mine), t->mine, t->kbps, t->cx, req.opus_dither ? "dither" : "shift",
                 h ? (int)xTaskGetCoreID(h) : -1, h ? (unsigned)uxTaskGetStackHighWaterMark(h) : 0u,
                 tx_timing_avg(&t->enc_t), t->enc_t.max_us, t->pass.max_us, t->backlog_max, t->dropped, req.opus_slack,
                 t->err, kbps_out);
    }
    if (req.opus_m > 0 || drop) {
        ESP_LOGI(TAG, "BENCH opus %u stream(s), %u on core 1 (%s library): feed refused %" PRIu32 " blocks", req.opus_m,
                 (unsigned)__builtin_popcount(opus_mask(1)), OPUS_CORE1_ONLY ? "PIE, core 1 only" : "plain C", drop);
    }
    /* Bluetooth/ISO counters of the broadcast slots since the step started. */
    size_t pos = (size_t)snprintf(lg.buf, sizeof lg.buf, "BENCH cpu0 %u%% cpu1 %u%% | bt %s:", lg.cpu[0], lg.cpu[1],
                                  bcast_on_air() ? "on air" : "NOT on air");
    uint32_t fed_underrun = 0;
    for (uint8_t s = 0; s < bcast_slot_count() && s < BCAST_MAX_SLOTS; s++) {
        bcast_stats_t st;
        bcast_get_stats(s, &st);
        const uint32_t und = st.sdu_underrun - lg.base[s].sdu_underrun;
        /* Who feeds the slot: the clip, an LC3 encode, or nobody (bcast then sends its silence frame, counted
         * as underrun). */
        const bool clip = clip_active();
        const bool fed = clip ? clip_slot_on_air(s) : s < l.n && slot_on_air(s);
        const char *feed = !fed ? "(silence)" : clip ? "(clip)" : "(LC3)";
        if (fed) {
            fed_underrun += und;
        }
        pos += (size_t)snprintf(lg.buf + pos, sizeof lg.buf - pos,
                                " s%u%s st %d sent %" PRIu32 " underrun %" PRIu32 " err %" PRIu32 " not_sent %" PRIu32
                                " drift %" PRIu32 ";",
                                s, feed, (int)st.state,
                                st.sdu_sent - lg.base[s].sdu_sent, und, st.send_err - lg.base[s].send_err,
                                st.tx_not_sent - lg.base[s].tx_not_sent, st.drift_events - lg.base[s].drift_events);
        if (pos >= sizeof lg.buf) {
            break;
        }
    }
    ESP_LOGI(TAG, "%s", lg.buf);

    /* The step's verdict so far: what failed since the step started. */
    char why[96] = "";
    const struct {
        bool bad;
        const char *text;
    } k_why[] = {
        {l.late != 0, " lc3-late"},
        {l.missed != 0, " lc3-missed"},
        {fed_underrun != 0, " bt-underrun"},
        {l.enc_err != 0 || opus_err != 0, " enc-err"},
        {opus_dropped != 0, " opus-late"},
        {drop != 0, " opus-drop"},
        {b.use_tdm && (l.in_short != 0 || l.in_reset != 0), " tdm-short"},
    };
    for (size_t i = 0; i < sizeof k_why / sizeof k_why[0]; i++) {
        if (k_why[i].bad) {
            strlcat(why, k_why[i].text, sizeof why);
        }
    }
    ESP_LOGI(TAG, "BENCH heap internal %u (min %u, largest %u), dma %u | STEP %s%s",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL), why[0] ? "FAIL:" : "ok", why);
}

static void log_task(void *arg)
{
    lg.t_prev = esp_timer_get_time();
    lg.idle_prev[0] = ulTaskGetIdleRunTimeCounterForCore(0);
#if portNUM_PROCESSORS > 1
    lg.idle_prev[1] = ulTaskGetIdleRunTimeCounterForCore(1);
#endif
    log_reset_base();
    int64_t next = lg.t_prev + LOG_PERIOD_US;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        const int64_t now = esp_timer_get_time();
        if (b.settle_pending && (int32_t)(now32() - b.settle_at) >= 0) {
            b.settle_pending = false;
            gen_bump(&req.reset_gen);
            ESP_LOGI(TAG, "STEP measuring from now: LC3 %u, Opus %u (src %s)", req.lc3_n, req.opus_m,
                     tx_bench_src_name((txb_src_t)req.src));
        }
        const uint32_t rg = gen_load(&req.reset_gen);
        if (rg != lg.reset_applied) {
            lg.reset_applied = rg;
            log_reset_base();
        }
        if (now < next && !b.print_now) {
            continue;
        }
        b.print_now = false;
        const uint32_t dt = (uint32_t)(now - lg.t_prev);
        lg.t_prev = now;
        next = now + LOG_PERIOD_US;
        cpu_update(dt);
        bench_lines(dt);
        tasks_line(dt);
        tdm_lines();
    }
}

/* ------------------------------------------------------------------------- */
/* Console (UART0, the board's USB-to-UART port)                              */
/* ------------------------------------------------------------------------- */

static void print_help(void)
{
    ESP_LOGI(TAG, "commands (Enter ends a line): step <lc3 0-4> <opus 0-4> | lc3 <0-4> | lc3 rate 24|48 | "
                  "lc3 rs half|asrc | lc3 bits 16|24|32 | lc3 bytes <20-400> | opus <0-4> [64|128] | opus kbps 64|128 | "
                  "opus cx <0-10> | opus core 0|1 | opus split <0-4> | opus slack <0-2> | opus dither on|off | "
                  "src auto|synth|tdm|clip | tdm 32|24 | tdm r <3-8> [apll|xtal] | stats | reset | help");
    ESP_LOGI(TAG, "now: src %s, LC3 %u x %u kHz rs %s %u-bit, Opus %u x %u kbit/s cx %u, %u on core 1, slack %u, %s, "
                  "TDM %u-bit r%u %s",
             tx_bench_src_name((txb_src_t)req.src), req.lc3_n, req.lc3_khz, req.lc3_rs == TXB_RS_ASRC ? "asrc" : "half",
             req.lc3_bits, req.opus_m, req.opus_kbps, req.opus_cx, (unsigned)__builtin_popcount(opus_mask(1)),
             req.opus_slack, req.opus_dither ? "dither" : "shift", req.tdm_bits, req.tdm_ratio,
             req.tdm_xtal ? "XTAL" : "APLL");
}

static void changed(void)
{
    b.settle_at = now32() + SETTLE_US;
    b.settle_pending = true;
}

static void handle_line(const char *line)
{
    const tx_bench_cmd_t c = tx_bench_parse(line);
    if (c.type != TXB_CMD_NONE) {
        ESP_LOGI(TAG, "> %s", line);
    }
    switch (c.type) {
        case TXB_CMD_NONE:
            break;
        case TXB_CMD_ERR:
            ESP_LOGW(TAG, "%s", c.err);
            break;
        case TXB_CMD_HELP:
            print_help();
            break;
        case TXB_CMD_STATS:
            b.print_now = true;
            break;
        case TXB_CMD_RESET:
            gen_bump(&req.reset_gen);
            break;
        case TXB_CMD_SRC:
            if (c.a == TXB_SRC_CLIP && !s_clip.ok) {
                ESP_LOGW(TAG, "src clip: no clip in this image (variant clip, or the clip partition was not flashed)");
                break;
            }
            req.src = (uint8_t)c.a;
            changed();
            break;
        case TXB_CMD_STEP:
            req.lc3_n = (uint8_t)c.a;
            req.opus_m = (uint8_t)c.b;
            gen_bump(&req.lc3_gen);
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_LC3:
            req.lc3_n = (uint8_t)c.a;
            gen_bump(&req.lc3_gen);
            changed();
            break;
        case TXB_CMD_LC3_RATE:
            req.lc3_khz = (uint8_t)c.a;
            req.lc3_bytes = 0; /* back to the rate's default */
            gen_bump(&req.lc3_gen);
            changed();
            break;
        case TXB_CMD_LC3_BITS:
            req.lc3_bits = (uint8_t)c.a;
            gen_bump(&req.lc3_gen);
            changed();
            break;
        case TXB_CMD_LC3_BYTES:
            req.lc3_bytes = (uint16_t)c.a;
            gen_bump(&req.lc3_gen);
            changed();
            break;
        case TXB_CMD_OPUS:
            req.opus_m = (uint8_t)c.a;
            if (c.b) {
                req.opus_kbps = (uint8_t)c.b;
            }
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_OPUS_KBPS:
            req.opus_kbps = (uint8_t)c.a;
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_OPUS_CX:
            req.opus_cx = (uint8_t)c.a;
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_OPUS_CORE:
        case TXB_CMD_OPUS_SPLIT:
            req.opus_c1 = (uint8_t)(c.type == TXB_CMD_OPUS_SPLIT ? c.a : c.a ? NCH : 0);
            if (OPUS_CORE1_ONLY && req.opus_c1 < req.opus_m) {
                ESP_LOGW(TAG, "PIE library: Opus runs on core 1 only (build without the asm variant for core 0)");
            }
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_OPUS_SLACK:
            req.opus_slack = (uint8_t)c.a;
            changed();
            break;
        case TXB_CMD_LC3_RS:
            req.lc3_rs = (uint8_t)c.a;
            gen_bump(&req.lc3_gen);
            changed();
            break;
        case TXB_CMD_OPUS_DITHER:
            req.opus_dither = (uint8_t)c.a;
            gen_bump(&req.opus_gen);
            changed();
            break;
        case TXB_CMD_TDM_BITS:
            req.tdm_bits = (uint8_t)c.a;
            gen_bump(&req.tdm_gen);
            changed();
            break;
        case TXB_CMD_TDM_RATIO:
            req.tdm_ratio = (uint8_t)c.a;
            req.tdm_xtal = (uint8_t)c.b;
            gen_bump(&req.tdm_gen);
            changed();
            break;
    }
    /* The Opus tasks see a change of count or split at once (a core that gets its first stream gets its task). */
    opus_ensure_tasks();
    for (int k = 0; k < 2; k++) {
        TaskHandle_t t = s_ot[k].h;
        if (t) {
            xTaskNotifyGive(t);
        }
    }
}

static void console_task(void *arg)
{
#if defined(CONFIG_ESP_CONSOLE_UART_NUM) && CONFIG_ESP_CONSOLE_UART_NUM >= 0
    const uart_port_t port = (uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM;
    if (uart_driver_install(port, 256, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGE(TAG, "console: UART%d driver install failed, no commands", (int)port);
        vTaskDelete(NULL);
    }
    char line[64];
    size_t len = 0;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(port, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            line[len] = '\0';
            if (len) {
                handle_line(line);
            }
            len = 0;
        } else if (ch == 8 || ch == 127) {
            len = len ? len - 1 : 0;
        } else if (len < sizeof line - 1) {
            line[len++] = (char)ch;
        }
    }
#else
    ESP_LOGE(TAG, "console: no UART console in this build, no commands");
    vTaskDelete(NULL);
#endif
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

esp_err_t tx_bench_start(const tx_audio_cfg_t *cfg)
{
    memset(&b, 0, sizeof b);
    b.cfg = *cfg;
    req.src = TXB_SRC_AUTO;
    req.lc3_n = CONFIG_AURACAST_TX_BENCH_LC3_BOOT;
    req.lc3_khz = bcast_sample_rate_hz() == 48000 ? 48 : 24; /* LC3 on air at the broadcast's rate (48 without the ASRC) */
    req.lc3_bits = 24;
    req.lc3_bytes = 0;
    req.opus_m = CONFIG_AURACAST_TX_BENCH_OPUS_BOOT;
    req.opus_kbps = 128;
    req.opus_cx = 1;
    req.opus_c1 = CONFIG_AURACAST_TX_BENCH_OPUS_CORE ? NCH : 0;
    req.opus_slack = CONFIG_AURACAST_TX_BENCH_OPUS_SLACK;
    req.opus_dither = 0;
#if defined(CONFIG_AURACAST_TX_BENCH_RS_ASRC)
    req.lc3_rs = TXB_RS_ASRC;
#else
    req.lc3_rs = TXB_RS_HALF;
#endif
    req.tdm_bits = CONFIG_AURACAST_TX_BENCH_TDM_SLOT_BITS;
    req.tdm_ratio = 8;
    req.tdm_xtal = 0;
    clip_load();
    if (s_clip.ok) {
        req.src = TXB_SRC_CLIP; /* the clip plays at boot; no encoder (src synth|tdm|auto goes back) */
        req.lc3_n = 0;
        req.opus_m = 0;
    }
    req.lc3_gen = req.opus_gen = req.tdm_gen = 1; /* every task applies generation 1 at its start */
    l.op_rng = 0x2545F491u;
    audio_ring_init(&s_in_ring, s_in_ring_mem, sizeof s_in_ring_mem);
    for (int k = 0; k < NCH; k++) {
        audio_ring_init(&s_opr[k], s_opr_mem[k], sizeof s_opr_mem[k]);
    }
    tx_synth_init(&s_synth, NCH, RATE);

    ESP_LOGW(TAG, "S31 BENCH IMAGE (TDM 24-bit check + LC3/Opus load ladder): never use it for a show");
    if (xTaskCreatePinnedToCore(rx_task, "tdm_rx", 4096, NULL, 22, NULL, 0) != pdPASS ||
        xTaskCreatePinnedToCore(lc3_task, "lc3", 8192, NULL, 20, &b.lc3_task, cfg->encoder_core) != pdPASS ||
        xTaskCreatePinnedToCore(log_task, "bench_log", 6144, NULL, 3, NULL, 0) != pdPASS ||
        xTaskCreatePinnedToCore(console_task, "bench_con", 3072, NULL, 4, NULL, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t ta = {.callback = metronome_cb, .name = "bench_tick"};
    esp_err_t err = esp_timer_create(&ta, &b.metronome);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(b.metronome, 10000);
    }
    if (err) {
        return err;
    }
    opus_ensure_tasks();
    ESP_LOGI(TAG, "LC3 task on core %d (CONFIG_AURACAST_ENCODER_CORE; LC3 uses PIE in both codec libraries), Opus "
                  "library %s, LC3 code in internal RAM: %s",
             cfg->encoder_core,
             OPUS_CORE1_ONLY ? "with PIE (core 1 only)" : "plain C (core 0 or 1, \"opus split\")", LC3_IRAM_NAME);
    if (cfg->encoder_core != 1) {
        ESP_LOGW(TAG, "LC3 task not on core 1: its first PIE instruction moves it there (the S31's PIE is on core 1)");
    }
    print_help();
    return ESP_OK;
}

void tx_bench_get_stats(tx_audio_stats_t *out)
{
    memset(out, 0, sizeof *out);
    out->input_state = rx.clock ? TX_IN_LOCKED : TX_IN_NO_CLOCK;
    out->i2s_overruns = rx.ovf;
    out->underruns = l.in_short;
    out->frames_encoded = l.pushed + l.encode_only;
    out->queue_full = l.queue_full;
    out->enc_us_avg = tx_timing_avg(&l.round);
    out->enc_us_max = l.round.max_us;
}
