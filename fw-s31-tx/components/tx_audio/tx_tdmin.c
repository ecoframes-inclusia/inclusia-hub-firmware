/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_tdmin - the TDM show input (see tx_tdmin.h; tx_audio.h, the additions of 2026-10-24; runbook
 * docs/runbooks/s31-audio-tdmin.md, budget docs/research/s31-audio-tdmin.md).
 *
 * Tasks and cores. No locks between the audio tasks: SPSC rings, sequence numbers and atomic counters only.
 *   core 0  tdm_rx  (22) the TDM slave's 5 ms blocks: per-slot meters, then the input ring
 *           enc0    (9)  the liblc3 encoders of CONFIG_AURACAST_TX_TDM_CORE0_ENCODERS, one job per 10 ms block
 *           tdm_log (3)  the 5 s lines
 *           tdm_con (4)  the bench console on UART0 (split, map, input, stats; this variant is bench-only)
 *   core 1  enc     (20) paced by the Bluetooth tick. Per 10 ms block: the ADR-0004 drift controller and the
 *                        stretch of all 4 slots, the core-0 job, its own encoders (esp_audio_codec with the PIE,
 *                        or liblc3), and every bcast_push_frame (one producer per slot).
 *
 * Drift (ADR-0004): the P4's clock fills the ring, the Bluetooth tick empties it. drift_tick() decides 480 +-1
 * frames per block from the ring level plus the part of the DMA chunk already captured, and txt_stretch_s32()
 * turns them into 480 (a bit-exact delayed copy when no correction is due). Its target is two blocks + one
 * chunk + a quarter block, so a tick that needs two blocks at once (a late cycle) still finds them.
 *
 * Core 0 (liblc3) and core 1 stay in step through the block number: core 1 hands block n to core 0 and pushes
 * core 0's frame of block n - LAG; with CONFIG_AURACAST_TX_TDM_ALIGN_SLOTS its own frames wait LAG blocks too.
 */
#include "tx_tdmin.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "driver/i2s_tdm.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_lc3_enc.h"
#include "lc3_names.h" /* before lc3.h: liblc3 under its txlc3_ names */
#include "lc3.h"

#include "audio_ring.h"
#include "bcast.h"
#include "drift.h"
#include "dsp_halfband.h"
#include "dsp_tone.h"
#include "tx_bench_util.h"
#include "tx_tdm_check.h"
#include "tx_tdmin_util.h"

static const char *TAG = "tdmin";

#define RATE            48000
#define NCH             TX_AUDIO_TDM_SLOTS
#define FB              (NCH * sizeof(int32_t)) /* one frame of the ring: 4 left-aligned 32-bit words */
#define TICK            480                     /* 10 ms at 48 kHz */
#define DMA_FRAMES      CONFIG_AURACAST_TX_TDM_DMA_FRAMES
#define DMA_DESC        ((2 * TICK + DMA_FRAMES - 1) / DMA_FRAMES) /* about 20 ms in flight */
#define SLOT_BITS       CONFIG_AURACAST_TX_TDM_SLOT_BITS
#define RING_FRAMES     2048
#define RING_BYTES      (RING_FRAMES * FB)
#define TARGET_FRAMES   (2 * TICK + DMA_FRAMES + TICK / 4)
#define HIGH_FRAMES     (TARGET_FRAMES + TICK)
#define LOCK_BLOCKS     20         /* 100 ms of clean input before "locked" */
#define QUEUE_TARGET    2          /* LC3 frames kept in flight per slot (study p.32: 1-2), as tx_audio.c */
#define DEADLINE_US     10000
#define IDLE_RESTART_US 100000     /* no tick for this long (off air): the next one starts the input afresh */
#define WINDOW_MS       5000
#define WINDOW_BLOCKS   (WINDOW_MS * (RATE / 1000) / DMA_FRAMES)
#define LOG_PERIOD_US   5000000
#define IDENT_LEVEL_DBFS (-12.0f)
#define N_ENC           TX_AUDIO_MAX_ENCODERS
#define N_OPEN_MAX      CONFIG_AURACAST_TX_TDM_ENCODERS
#define N0_CFG          CONFIG_AURACAST_TX_TDM_CORE0_ENCODERS
#define N0_ARR          (N0_CFG ? N0_CFG : 1)
#define LAG             CONFIG_AURACAST_TX_TDM_CORE0_LAG
#define JOBS            (N0_CFG ? LAG + 2 : 1)
#define RESULTS         (N0_CFG ? LAG + 2 : 1)
#define DL              (LAG + 1)  /* the core-1 delay line, blocks */
#define ENC_PRIO        20
#define ENC0_PRIO       9          /* below link (10), NimBLE, iso_task and the controller; above tx_app's loop */
#define ENC0_BURST_US   8000       /* enc0 runs this long at most before it lets lower tasks of core 0 run */
#define MAX_TASKS       40
#define FRAME_CAP       (BCAST_MAX_SDU + 16) /* an encoder may be given this much room (esp_audio_codec) */

#if defined(CONFIG_AURACAST_TX_TDM_ALIGN_SLOTS) && N0_CFG > 0
#define ALIGN_SLOTS 1
#else
#define ALIGN_SLOTS 0
#endif

#if defined(CONFIG_AURACAST_TX_TDM_SLOT_TAGS) && CONFIG_AURACAST_TX_TDM_SLOT_BITS == 32
#define SLOT_TAGS 1
#else
#define SLOT_TAGS 0
#endif

#if defined(CONFIG_AURACAST_TX_TDM_LIBLC3_ALL)
#define LIBLC3_ALL 1
#else
#define LIBLC3_ALL 0
#endif

#if defined(CONFIG_AURACAST_TX_BENCH_LC3_IRAM_ALL)
#define LC3_IRAM_NAME "all in RAM"
#elif defined(CONFIG_AURACAST_TX_BENCH_LC3_IRAM_HOT)
#define LC3_IRAM_NAME "hot part in RAM"
#else
#define LC3_IRAM_NAME "in flash"
#endif

_Static_assert(SLOT_BITS == 24 || SLOT_BITS == 32, "TDM slot width must be 24 or 32");
_Static_assert(NCH == TXT_TDM_SLOTS && N_ENC == TXT_MAX_OUT && TX_AUDIO_SLOT_NOT_FED == TXT_NONE,
               "tx_tdmin_util mirrors the tx_audio.h constants");
_Static_assert(NCH == TXB_MAX_CH && NCH <= TX_TDM_MAX_SLOTS, "bus A carries 4 slots");
_Static_assert(N_ENC >= BCAST_MAX_SLOTS && N_ENC == BCAST_CTRL_MAX_BIS, "an encoder per BIS the controller allows");
_Static_assert(N0_CFG <= N_OPEN_MAX, "AURACAST_TX_TDM_CORE0_ENCODERS is part of AURACAST_TX_TDM_ENCODERS");
_Static_assert((RING_BYTES & (RING_BYTES - 1)) == 0, "audio_ring needs a power of two");
_Static_assert(HIGH_FRAMES + DMA_FRAMES < RING_FRAMES, "the ring holds the drift controller's high limit and a chunk");
_Static_assert(WINDOW_BLOCKS * DMA_FRAMES == WINDOW_MS * (RATE / 1000), "the meter window is whole DMA chunks");
_Static_assert(sizeof(txt_slot_figures_t) == sizeof(tx_audio_slot_health_t), "the figures are the health fields");
_Static_assert(DMA_FRAMES * NCH * 4 <= 4092, "one DMA buffer is one descriptor (ESP-IDF's I2S_DMA_BUFFER_MAX_SIZE)");
_Static_assert(NCH <= TXT_TAG_SLOTS, "a tag names each slot of bus A");

/* ------------------------------------------------------------------------- */
/* State                                                                      */
/* ------------------------------------------------------------------------- */

/* One LC3 codec instance; used by one task only. */
typedef struct {
    bool open;
    bool lib;               /* liblc3, else esp_audio_codec */
    void *esp;
    lc3_encoder_t lc3;
    void *lc3_mem;
    txb_pcm_t fmt;          /* its input format */
    dsp_hb_decim_t *hb;     /* 48 -> 24 kHz: allocated for 24 kHz broadcasts only (NULL at 48 kHz) */
    tx_timing_t t;          /* encode time per frame */
    uint32_t err;
} codec_t;

/* An encoder (one per distinct source): c[1] for core 1 (esp_audio_codec, or liblc3 with LIBLC3_ALL) and, for the
 * last CORE0_ENCODERS encoders, c[0] for core 0 (liblc3), so the console's split moves an encoder between the cores
 * at a block boundary without allocating (each core keeps its own codec state). */
typedef struct {
    codec_t c[2];
    uint8_t src1;           /* TDM slot c[1]'s half-band follows (enc task) */
} enc_t;

/* Core 1 -> core 0: one 10 ms block of the core-0 encoders' sources (48 kHz, left-aligned). */
typedef struct {
    uint32_t seq;
    uint8_t n;
    uint8_t enc[N0_ARR];
    uint8_t src[N0_ARR];
    bool fresh[N0_ARR];     /* the encoder just came to core 0: its half-band starts again */
    int32_t pcm[N0_ARR][TICK];
} job_t;

/* Core 0 -> core 1: the frames of one block. */
typedef struct {
    uint32_t seq;
    uint8_t n;
    uint8_t enc[N0_ARR];
    uint8_t ok[N0_ARR];
    uint8_t frame[N0_ARR][FRAME_CAP];
} result_t;

static struct {
    tx_audio_cfg_t cfg;
    uint32_t rate_out;       /* the broadcast's (encoders') rate */
    uint16_t sdu;
    uint8_t n_out;           /* on-air slots (bcast_slot_count()) */
    uint8_t n_open;          /* encoders opened */
    uint8_t n0_max;          /* the last n0_max of them have a core-0 codec */
    uint8_t n1;              /* the split, applied by the enc task: core 1 [0, n1), core 0 [n1, n_open) */
    volatile uint8_t n0_req; /* the console's split (encoders on core 0) */
    uint32_t split_gen;      /* __atomic */
    uint32_t split_applied;
    bool fresh0[N_ENC];      /* enc task: the encoder moved to core 0, tell enc0 with its next job */
    TaskHandle_t enc_task, enc0_task;
    volatile tx_input_t input;
    uint8_t silence[FRAME_CAP];

    /* Slot map: written by tx_audio_set_slot_source (one caller, tx_app), applied by the enc task. */
    volatile uint8_t req_map[N_ENC];
    uint32_t map_gen;        /* __atomic */
    uint32_t map_applied;
    txt_plan_t plan;         /* the enc task's (the log task reads it: bytes, a torn copy only misprints) */
    volatile uint32_t plan_gen;

    /* Enc task (core 1). */
    txt_feed_t feed;         /* the ADR-0004 controller, the stretch and the concealment (enc task) */
    bool restart;
    uint32_t seq;            /* next block number */
    uint32_t last_tick_us;
    volatile uint32_t tick_us;
    dsp_idtone_t ident[NCH];
    uint8_t dl[DL][N_ENC][FRAME_CAP]; /* core-1 frames by block (ALIGN_SLOTS) */
    uint32_t dl_seq[DL][N_ENC];
    bool dl_ok[DL][N_ENC];
    tx_timing_t work, done, delay, in_t;
    volatile uint32_t late, missed, encerr, pushed, queue_full, blocks, ticks;
    volatile uint32_t c0_late, c0_stale, c0_jobfull;

    /* enc0 (core 0). */
    tx_timing_t job_t0;
    volatile uint32_t c0_skipped, c0_resfull;
    uint8_t c0_src[N_ENC];   /* source each core-0 encoder's half-band followed */
} t;

/* TDM receiver (tdm_rx task). */
static struct {
    i2s_chan_handle_t ch;
    uint8_t bpw;
    volatile bool clock;
    volatile tx_input_state_t state;
    volatile uint32_t last_block_us;
    uint32_t lock_blocks;
    volatile uint32_t dma_ovf, ring_ovf, clock_losses;
    txt_rx_t ck;             /* the clock state and the slot-order guard (tx_tdmin_util.h, "Slot order") */
    volatile uint32_t restarts, restart_fail, unsure_starts;
    txt_align_t align;       /* slot tags (SLOT_TAGS; words 0 = pass through) */
    txt_rot_t rot;           /* the level-rotation detector */
    uint32_t align_moves;    /* moves already logged */
    txt_meter_t meter;
    uint32_t win_blocks;
    /* Published under `seq` (odd while writing): the rate figures and the last window. */
    volatile uint32_t seq;
    uint32_t frames;
    int64_t t_first, t_last;
    txt_slot_figures_t fig[NCH];
    uint32_t windows;
} rx;

static job_t s_job[JOBS];
static result_t s_res[RESULTS];
static uint32_t s_job_head, s_job_tail, s_res_head, s_res_tail; /* __atomic, counts */
static enc_t s_enc[N_ENC];

/* Audio buffers: static, internal RAM. */
static int32_t s_dma[DMA_FRAMES * NCH];
static int32_t s_rx32[DMA_FRAMES * NCH];
static uint8_t s_ring_mem[RING_BYTES];
static audio_ring_t s_ring;
static int32_t s_in[(TICK + 1) * NCH];
static int32_t s_str[TICK * NCH];
static int16_t s_tone16[TICK];
/* Per task scratch: [0] enc0 (core 0), [1] enc (core 1). The half-band's two are allocated for 24 kHz only. */
static int32_t *s_out24[2];
static float *s_hb_work[2];
static uint8_t s_lc3_in[2][TICK * 4];
static uint8_t s_frame1[FRAME_CAP];

static inline uint32_t now32(void)
{
    return (uint32_t)esp_timer_get_time();
}

static inline uint32_t us_since(uint32_t t0)
{
    return now32() - t0;
}

static inline uint32_t ld(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void st(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------------- */
/* Encoders                                                                   */
/* ------------------------------------------------------------------------- */

/* The half-band state of a codec of a 24 kHz broadcast (48 kHz encoders take the input as it is). */
static esp_err_t codec_hb(codec_t *e)
{
    if (t.rate_out != 24000) {
        return ESP_OK;
    }
    e->hb = heap_caps_malloc(sizeof *e->hb, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (e->hb == NULL) {
        return ESP_ERR_NO_MEM;
    }
    dsp_hb_decim_init(e->hb);
    return ESP_OK;
}

static esp_err_t codec_open(codec_t *e, bool lib)
{
    memset(e, 0, sizeof *e);
    e->lib = lib;
    const int samples = (int)(t.rate_out / 100);
    if (lib) {
        const unsigned sz = lc3_encoder_size(10000, (int)t.rate_out);
        e->lc3_mem = heap_caps_malloc(sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        e->lc3 = e->lc3_mem ? lc3_setup_encoder(10000, (int)t.rate_out, (int)t.rate_out, e->lc3_mem) : NULL;
        if (e->lc3 == NULL) {
            ESP_LOGE(TAG, "liblc3 encoder (%u B) failed, free internal %u", sz,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            free(e->lc3_mem);
            e->lc3_mem = NULL;
            return ESP_ERR_NO_MEM;
        }
        e->fmt = TXB_PCM_S24_IN32; /* liblc3's LC3_PCM_FORMAT_S24 */
        e->open = true;
        return codec_hb(e);
    }
    static const uint8_t try_bits[2] = {24, 16};
    for (int i = 0; i < 2; i++) {
        esp_lc3_enc_config_t c = ESP_LC3_ENC_CONFIG_DEFAULT();
        c.sample_rate = t.rate_out;
        c.bits_per_sample = try_bits[i];
        c.channel = 1;
        c.frame_dms = 100;
        c.nbyte = t.sdu;
        c.len_prefixed = 0;
        if (esp_lc3_enc_open(&c, sizeof c, &e->esp) != ESP_AUDIO_ERR_OK) {
            e->esp = NULL;
            continue;
        }
        int in_sz = 0;
        int out_sz = 0;
        esp_lc3_enc_get_frame_size(e->esp, &in_sz, &out_sz);
        const txb_pcm_t f = tx_pcm_format(try_bits[i], in_sz / samples);
        if (f != TXB_PCM_INVALID && in_sz == samples * tx_pcm_bytes(f)) {
            e->fmt = f;
            e->open = true;
            return codec_hb(e);
        }
        ESP_LOGE(TAG, "LC3 input frame %d bytes for %d samples at %u bits: unknown layout", in_sz, samples, try_bits[i]);
        esp_lc3_enc_close(e->esp);
        e->esp = NULL;
    }
    ESP_LOGE(TAG, "LC3 encoder open failed, free internal %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_FAIL;
}

/* One 10 ms frame of channel `ch` of `in` (48 kHz, `stride` left-aligned words a frame) into out[t.sdu]. Scratch
 * `k`: 0 for enc0, 1 for the enc task. */
static bool enc_frame(codec_t *e, const int32_t *in, uint8_t stride, uint8_t ch, int k, uint8_t *out)
{
    const int32_t *src = in;
    uint32_t n = TICK;
    if (t.rate_out == 24000) {
        tx_decim_channel(e->hb, in, stride, ch, TICK, s_hb_work[k], s_out24[k]);
        src = s_out24[k];
        n = TICK / 2;
    }
    const size_t len = tx_pcm_pick(src, stride, ch, n, e->fmt, s_lc3_in[k]);
    const uint32_t t0 = now32();
    bool ok;
    if (e->lib) {
        ok = lc3_encode(e->lc3, LC3_PCM_FORMAT_S24, s_lc3_in[k], 1, t.sdu, out) == 0;
    } else {
        esp_audio_enc_in_frame_t fi = {.buffer = s_lc3_in[k], .len = (uint32_t)len};
        esp_audio_enc_out_frame_t fo = {.buffer = out, .len = t.sdu + 16u};
        ok = esp_lc3_enc_process(e->esp, &fi, &fo) == ESP_AUDIO_ERR_OK && fo.encoded_bytes == t.sdu;
    }
    tx_timing_add(&e->t, us_since(t0));
    if (!ok) {
        e->err++;
    }
    return ok;
}

/* ------------------------------------------------------------------------- */
/* TDM slave receiver (core 0)                                                */
/* ------------------------------------------------------------------------- */

static bool on_recv_ovf(i2s_chan_handle_t h, i2s_event_data_t *ev, void *ctx)
{
    rx.dma_ovf++;
    return false;
}

/* ADR-0021 bus A as the bench received it bit-exact (2026-10-23): Philips TDM, 4 slots, 24 bits left-aligned in
 * 32-bit slots at BCLK 6.144 MHz (or 4 x 24 at 4.608 MHz), module clock / BCLK = 8 from the APLL. */
static esp_err_t tdm_open(void)
{
    rx.bpw = SLOT_BITS == 24 ? 3 : 4;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    cc.dma_desc_num = DMA_DESC;
    cc.dma_frame_num = DMA_FRAMES;
    esp_err_t err = i2s_new_channel(&cc, NULL, &rx.ch);
    if (err) {
        rx.ch = NULL;
        return err;
    }
    i2s_tdm_config_t tc = {
        .clk_cfg = {
            .sample_rate_hz = RATE,
            .clk_src = I2S_CLK_SRC_APLL,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256, /* master only */
            .bclk_div = 8,
        },
        .slot_cfg = {
            .data_bit_width = SLOT_BITS == 24 ? I2S_DATA_BIT_WIDTH_24BIT : I2S_DATA_BIT_WIDTH_32BIT,
            .slot_bit_width = SLOT_BITS == 24 ? I2S_SLOT_BIT_WIDTH_24BIT : I2S_SLOT_BIT_WIDTH_32BIT,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3,
            .ws_width = I2S_TDM_AUTO_WS_WIDTH,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
            .skip_mask = false,
            .total_slot = NCH,
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = t.cfg.i2s_bclk_gpio,
            .ws = t.cfg.i2s_ws_gpio,
            .dout = I2S_GPIO_UNUSED,
            .din = t.cfg.i2s_din_gpio,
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
        return err;
    }
    /* tdm_rx reads one DMA buffer at a time and takes its first word as slot 0: the driver must have kept the
     * buffer at the read size (it rounds the frame count to its cache-line alignment). A mismatch still moves
     * whole frames (txt_rx_words checks every read), but a read then spans buffers and is logged here. */
    i2s_chan_info_t info;
    const uint32_t want = (uint32_t)DMA_FRAMES * NCH * rx.bpw;
    if (i2s_channel_get_info(rx.ch, &info) == ESP_OK && info.total_dma_buf_size != (uint32_t)DMA_DESC * want) {
        ESP_LOGW(TAG, "TDM DMA: the driver allocated %" PRIu32 " B for %u buffers of %" PRIu32 " B (frame count changed "
                      "for alignment): set AURACAST_TX_TDM_DMA_FRAMES to a multiple of 8",
                 info.total_dma_buf_size, (unsigned)DMA_DESC, want);
    }
    return ESP_OK;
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

/* Slot order (tx_tdmin_util.h): the DMA keeps no frame mark, so the channel starts again in every clock gap; the next
 * BCLK start's first word is then slot 0. A channel started into a running clock (the S31 booting while the hub sends)
 * may be any number of slots off until the next gap. */
static bool rx_restart(void)
{
    esp_err_t err = i2s_channel_disable(rx.ch);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        err = i2s_channel_enable(rx.ch);
    }
    rx.restarts++;
    if (err != ESP_OK) {
        rx.restart_fail++;
    }
    txt_rx_restarted(&rx.ck, err == ESP_OK);
    return err == ESP_OK;
}

static void rx_task(void *arg)
{
    const size_t want = (size_t)DMA_FRAMES * NCH * rx.bpw;
    esp_task_wdt_add(NULL);
    for (;;) {
        size_t got = 0;
        const esp_err_t err = i2s_channel_read(rx.ch, s_dma, want, &got, 20);
        esp_task_wdt_reset();
        const bool full = err == ESP_OK && got == want;
        if (err == ESP_OK && !full) {
            /* Not seen (a short read times out). Its words are gone from the stream, so it must be whole frames. */
            if (!txt_rx_words(&rx.ck, got, (size_t)NCH * rx.bpw)) {
                ESP_LOGW(TAG, "TDM read of %u B is not whole frames: slot order NOT SURE until the next clock gap",
                         (unsigned)got);
            }
            continue;
        }
        const bool had = rx.ck.clock;
        const txt_rx_action_t act = txt_rx_on_read(&rx.ck, full, err == ESP_ERR_TIMEOUT);
        if (!full) {
            rx.clock = false;
            rx.state = TX_IN_NO_CLOCK;
            rx.lock_blocks = 0;
            if (had) {
                rx.clock_losses++;
            }
            if (act == TXT_RX_RESTART) {
                const bool ok = rx_restart();
                if (had) {
                    ESP_LOGW(TAG, "TDM clock lost (no data for 20 ms): receiver restarted in the gap (restart %" PRIu32 " %s)",
                             rx.restarts, ok ? "ok" : "FAILED");
                } else if (!ok && (rx.restart_fail == 1 || rx.restart_fail % 500u == 0)) {
                    ESP_LOGE(TAG, "TDM receiver restart failed (%s, failures %" PRIu32 ")", esp_err_to_name(err),
                             rx.restart_fail);
                }
                if (err != ESP_ERR_TIMEOUT) {
                    vTaskDelay(pdMS_TO_TICKS(20)); /* a read of a stopped channel returns at once */
                }
            }
            continue;
        }
        {
            const uint32_t now = now32();
            if (act == TXT_RX_CLOCK_BACK) {
                rx.clock = true;
                rx.lock_blocks = 0;
                seq_begin();
                rx.frames = 0;
                rx.t_first = 0;
                seq_end();
                txt_align_reset(&rx.align);
                txt_rot_reset(&rx.rot);
                if (rx.ck.sure) {
                    ESP_LOGI(TAG, "TDM clock present (receiver started in a gap: slot order = the hub's frame; only "
                                  "slot tags can check it later)");
                } else {
                    rx.unsure_starts++;
                    ESP_LOGW(TAG, "TDM clock present, but the receiver started into a running clock: slot order NOT "
                                  "sure until the next clock gap (hub restart or bus pause) or the hub's slot tags");
                }
            }
            if (!txt_rx_words(&rx.ck, got, (size_t)NCH * rx.bpw)) {
                ESP_LOGW(TAG, "TDM read of %u B is not whole frames: slot order NOT SURE until the next clock gap",
                         (unsigned)got);
            }
            rx.last_block_us = now;
            if (rx.lock_blocks < LOCK_BLOCKS) {
                rx.lock_blocks++;
                rx.state = TX_IN_LOCKING;
            } else {
                rx.state = TX_IN_LOCKED;
            }
            int32_t *w = s_dma;
            if (rx.bpw == 3) {
                tx_tdm_to_s32(s_dma, 3, DMA_FRAMES, NCH, s_rx32);
                w = s_rx32;
            }
            /* Slot tags first (they re-frame the stream and clear the low bytes), then the checks on the result. */
            txt_align_block(&rx.align, w, DMA_FRAMES);
            if (rx.align.moves != rx.align_moves) {
                rx.align_moves = rx.align.moves;
                ESP_LOGW(TAG, "slot tags: the frame moved on the wires (slot 0 now at word %u, moves %" PRIu32
                              "): re-framed, the slots keep the hub's order", (unsigned)rx.align.last_raw, rx.align.moves);
            }
            const uint8_t rot = txt_rot_block(&rx.rot, w, DMA_FRAMES);
            if (rot && !(rx.align.words && rx.align.last == TXT_TAGS_OK)) {
                ESP_LOGW(TAG, "slot order: the slot levels now look rotated by %u (wire slot n -> slot n+%u): NOT SURE "
                              "until the next clock gap (hub restart or bus pause); check the quick slot test",
                         (unsigned)rot, (unsigned)rot);
            }
            txt_meter_block(&rx.meter, w, DMA_FRAMES);
            const bool window = ++rx.win_blocks >= WINDOW_BLOCKS;
            seq_begin();
            if (rx.t_first == 0) {
                rx.t_first = esp_timer_get_time(); /* the rate counts from the end of this block */
            } else {
                rx.frames += DMA_FRAMES;
                rx.t_last = esp_timer_get_time();
            }
            if (window) {
                txt_meter_finish(&rx.meter, RATE, rx.fig);
                rx.windows++;
            }
            seq_end();
            if (window) {
                rx.win_blocks = 0;
            }
            if (!audio_ring_write_all(&s_ring, w, DMA_FRAMES * FB)) {
                rx.ring_ovf++; /* full: the enc task is not reading (off air) or stalled; it restarts the input */
            }
        }
    }
}

typedef struct {
    uint32_t frames;
    int64_t us;
    uint32_t windows;
    txt_slot_figures_t fig[NCH];
} rx_snap_t;

static void rx_snapshot(rx_snap_t *s)
{
    uint32_t s1;
    uint32_t s2;
    do {
        s1 = rx.seq;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        s->frames = rx.frames;
        s->us = rx.t_first ? rx.t_last - rx.t_first : 0;
        s->windows = rx.windows;
        memcpy(s->fig, rx.fig, sizeof s->fig);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        s2 = rx.seq;
    } while ((s1 & 1u) || s1 != s2);
    if (s->frames == 0) {
        s->us = 0;
    }
}

/* TDM frame rate against the S31's clock, milli-ppm of 48 kHz (0 until a second is counted). */
static int32_t rate_mppm(const rx_snap_t *s)
{
    return txt_rate_mppm(s->frames, s->us > 0 ? (uint64_t)s->us : 0u, RATE);
}

/* ------------------------------------------------------------------------- */
/* Encoder task (core 1), paced by the Bluetooth tick                         */
/* ------------------------------------------------------------------------- */

static inline bool enc_on_core0(uint8_t e)
{
    return e >= t.n1 && e < t.n_open;
}

static void plan_apply(void)
{
    uint8_t map[N_ENC];
    for (int k = 0; k < N_ENC; k++) {
        map[k] = t.req_map[k];
    }
    txt_plan_t p;
    txt_plan_make(&p, t.n_out, t.n_open, map);
    for (uint8_t e = 0; e < p.n_enc; e++) {
        if (s_enc[e].src1 != p.enc_src[e]) {
            if (s_enc[e].c[1].hb) {
                dsp_hb_decim_init(s_enc[e].c[1].hb); /* enc0 resets c[0]'s itself (the job names the source) */
            }
            s_enc[e].src1 = p.enc_src[e];
        }
    }
    t.plan = p;
    t.plan_gen++;
    ESP_LOGI(TAG, "slot map: %u on-air slot(s), %u fed by %u encoder(s) (%u on core 1, %u on core 0)", p.n_out, p.n_fed,
             p.n_enc, p.n_enc < t.n1 ? p.n_enc : t.n1, p.n_enc > t.n1 ? p.n_enc - t.n1 : 0);
}

/* The console's split, at a block boundary: encoders [n1, n_open) on core 0. Each core has its own codec state, so a
 * moved encoder needs no allocation; its first frame on the other core starts from that core's older state. */
static void split_apply(void)
{
    const uint8_t n0 = t.n0_req > t.n0_max ? t.n0_max : t.n0_req;
    const uint8_t n1 = (uint8_t)(t.n_open - n0);
    for (uint8_t e = n1; e < t.n_open && e < t.n1; e++) {
        t.fresh0[e] = true; /* from core 1 to core 0 */
    }
    for (uint8_t e = t.n1; e < n1; e++) {
        if (s_enc[e].c[1].hb) {
            dsp_hb_decim_init(s_enc[e].c[1].hb); /* from core 0 back to core 1 */
        }
    }
    t.n1 = n1;
    ESP_LOGI(TAG, "split: %u encoder(s) on core 1, %u on core 0 (at most %u)", n1, n0, t.n0_max);
}

/* 10 ms of input, 4 slots at 48 kHz, into s_str. */
static void input_stage(void)
{
    const uint32_t t0 = now32();
    const tx_input_t in = t.input;
    if (in != TX_INPUT_I2S) {
        audio_ring_flush(&s_ring);
        t.restart = true;
        if (in == TX_INPUT_TONE) {
            for (int c = 0; c < NCH; c++) {
                dsp_idtone_fill_s16(&t.ident[c], s_tone16, TICK, 1);
                for (int i = 0; i < TICK; i++) {
                    s_str[i * NCH + c] = (int32_t)((uint32_t)(int32_t)s_tone16[i] << 16);
                }
            }
        } else {
            memset(s_str, 0, sizeof s_str);
        }
        tx_timing_add(&t.in_t, us_since(t0));
        return;
    }
    if (t.restart) {
        /* Back to the live input (start, after an off-air pause, after tone/silence): what the ring holds is old. */
        t.restart = false;
        audio_ring_flush(&s_ring);
        txt_feed_restart(&t.feed);
    }
    /* ADR-0004 drift correction, with a short block concealed (txt_feed_block, tx_tdmin_util.h). */
    const uint32_t since = now32() - rx.last_block_us;
    const uint32_t us_since_chunk = (rx.state == TX_IN_LOCKED && since < 1000000u) ? since : 0;
    txt_feed_block(&t.feed, &s_ring, us_since_chunk, s_in, s_str);
    tx_timing_add(&t.in_t, us_since(t0));
}

/* Block n's sources of the core-0 encoders to enc0. */
static void core0_hand(uint32_t n)
{
    if (t.plan.n_enc <= t.n1) {
        return;
    }
    const uint32_t head = s_job_head;
    if (head - ld(&s_job_tail) >= JOBS) {
        t.c0_jobfull++; /* core 0 stalled: its slots get the silence frame for this block */
        return;
    }
    job_t *j = &s_job[head % JOBS];
    j->seq = n;
    j->n = 0;
    for (uint8_t e = t.n1; e < t.plan.n_enc && j->n < N0_ARR; e++) {
        const uint8_t src = t.plan.enc_src[e];
        j->enc[j->n] = e;
        j->src[j->n] = src;
        j->fresh[j->n] = t.fresh0[e];
        t.fresh0[e] = false;
        for (int i = 0; i < TICK; i++) {
            j->pcm[j->n][i] = s_str[i * NCH + src];
        }
        j->n++;
    }
    st(&s_job_head, head + 1);
    if (t.enc0_task) {
        xTaskNotifyGive(t.enc0_task);
    }
}

/* Core 0's result for block `want`, or NULL (late or never handed). Older results are dropped. */
static const result_t *core0_result(uint32_t want)
{
    while (s_res_tail != ld(&s_res_head)) {
        const result_t *r = &s_res[s_res_tail % RESULTS];
        if ((int32_t)(r->seq - want) < 0) {
            st(&s_res_tail, s_res_tail + 1);
            t.c0_stale++; /* finished after its block had gone on air */
            continue;
        }
        return r->seq == want ? r : NULL;
    }
    return NULL;
}

static void push(uint8_t slot, const uint8_t *frame)
{
    if (bcast_push_frame(slot, frame, t.sdu)) {
        t.pushed++;
    } else {
        t.queue_full++;
    }
}

static void produce_block(void)
{
    const uint32_t n = t.seq++;
    t.blocks++;
    input_stage();
    core0_hand(n);

    /* Core 1's encoders: block n, into the delay line. */
    const txt_plan_t *p = &t.plan;
    const uint8_t n1 = p->n_enc < t.n1 ? p->n_enc : t.n1;
    for (uint8_t e = 0; e < n1; e++) {
        const bool ok = enc_frame(&s_enc[e].c[1], s_str, NCH, p->enc_src[e], 1, s_frame1);
        const int i = (int)(n % DL);
        t.dl_ok[i][e] = ok;
        t.dl_seq[i][e] = n;
        if (ok) {
            memcpy(t.dl[i][e], s_frame1, t.sdu);
        } else {
            t.encerr++;
        }
    }

    /* Every on-air slot gets one frame of this block: core 1's of block n - d1, core 0's of block n - LAG. */
    const uint32_t d1 = ALIGN_SLOTS ? LAG : 0;
    const bool c0_used = p->n_enc > t.n1;
    const result_t *r = NULL;
    if (c0_used) {
        r = n >= LAG ? core0_result(n - LAG) : NULL;
        if (r == NULL && n >= LAG) {
            t.c0_late++;
        }
    }
    for (uint8_t k = 0; k < p->n_out; k++) {
        const uint8_t e = p->out_enc[k];
        const uint8_t *frame = t.silence;
        if (e == TXT_NONE) {
            /* not fed: the silence frame */
        } else if (!enc_on_core0(e)) {
            const int i = (int)((n - d1) % DL);
            if (n >= d1 && t.dl_ok[i][e] && t.dl_seq[i][e] == n - d1) {
                frame = t.dl[i][e];
            }
        } else if (r) {
            for (uint8_t j = 0; j < r->n; j++) {
                if (r->enc[j] == e && r->ok[j]) {
                    frame = r->frame[j];
                }
            }
        }
        push(k, frame);
    }
    if (r) {
        st(&s_res_tail, s_res_tail + 1);
    }
}

static bool frames_needed(void)
{
    for (uint8_t k = 0; k < t.plan.n_out; k++) {
        if (bcast_queued_frames(k) < QUEUE_TARGET) {
            return true;
        }
    }
    return false;
}

static void enc_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        const uint32_t cnt = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        esp_task_wdt_reset();
        const uint32_t sg = __atomic_load_n(&t.split_gen, __ATOMIC_ACQUIRE);
        if (sg != t.split_applied) {
            t.split_applied = sg;
            split_apply();
        }
        const uint32_t g = __atomic_load_n(&t.map_gen, __ATOMIC_ACQUIRE);
        if (g != t.map_applied) {
            t.map_applied = g;
            plan_apply();
        }
        if (cnt == 0) {
            continue;
        }
        const uint32_t t_tick = t.tick_us;
        tx_timing_add(&t.delay, us_since(t_tick));
        t.ticks++;
        if (cnt > 1) {
            t.missed += cnt - 1; /* ticks that came while the last cycle still ran */
        }
        if (t_tick - t.last_tick_us > IDLE_RESTART_US) {
            t.restart = true; /* first tick after a pause (off air): the ring holds old audio */
        }
        t.last_tick_us = t_tick;
        const uint32_t w0 = now32();
        for (int r = 0; r < QUEUE_TARGET + 1 && frames_needed(); r++) {
            produce_block();
        }
        tx_timing_add(&t.work, us_since(w0));
        const uint32_t done = us_since(t_tick);
        tx_timing_add(&t.done, done);
        if (done > DEADLINE_US) {
            t.late++;
            /* Over budget: the next tick is already pending; let IDLE1 run (the task watchdog watches it). */
            vTaskDelay(1);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Core-0 encoders (liblc3)                                                   */
/* ------------------------------------------------------------------------- */

static void enc0_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        esp_task_wdt_reset();
        uint32_t burst0 = now32();
        while (s_job_tail != ld(&s_job_head)) {
            esp_task_wdt_reset();
            const job_t *j = &s_job[s_job_tail % JOBS];
            /* The block core 1 is working on: a job whose frames it has already sent is skipped. */
            const uint32_t newest = s_job[(ld(&s_job_head) - 1u) % JOBS].seq;
            if ((int32_t)(j->seq + LAG - newest) < 0) {
                t.c0_skipped++;
                st(&s_job_tail, s_job_tail + 1);
                continue;
            }
            const uint32_t rh = s_res_head;
            if (rh - ld(&s_res_tail) >= RESULTS) {
                t.c0_resfull++; /* core 1 is not taking results (off air): drop this job */
                st(&s_job_tail, s_job_tail + 1);
                continue;
            }
            const uint32_t t0 = now32();
            result_t *r = &s_res[rh % RESULTS];
            r->seq = j->seq;
            r->n = j->n;
            for (uint8_t i = 0; i < j->n; i++) {
                codec_t *e = &s_enc[j->enc[i]].c[0];
                if (j->fresh[i] || t.c0_src[j->enc[i]] != j->src[i]) {
                    t.c0_src[j->enc[i]] = j->src[i];
                    if (e->hb) {
                        dsp_hb_decim_init(e->hb);
                    }
                }
                r->enc[i] = j->enc[i];
                r->ok[i] = enc_frame(e, j->pcm[i], 1, 0, 0, r->frame[i]);
            }
            st(&s_res_head, rh + 1);
            st(&s_job_tail, s_job_tail + 1);
            tx_timing_add(&t.job_t0, us_since(t0));
            if (us_since(burst0) > ENC0_BURST_US) {
                vTaskDelay(1); /* jobs still waiting: lower tasks and IDLE0 run first */
                burst0 = now32();
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 5 s lines                                                                  */
/* ------------------------------------------------------------------------- */

static struct {
    configRUN_TIME_COUNTER_TYPE idle_prev[2];
    uint8_t cpu[2];
    TaskStatus_t ts[MAX_TASKS];
    struct {
        TaskHandle_t h;
        configRUN_TIME_COUNTER_TYPE rt;
    } prev[MAX_TASKS];
    int nprev;
    bcast_stats_t base[BCAST_MAX_SLOTS];
    txt_feed_totals_t tot;
    uint32_t late, missed, encerr, c0_late, c0_stale, c0_jobfull, c0_skipped, dma_ovf, ring_ovf, clock_losses, moves;
    uint32_t low[NCH], clips[NCH];
    uint32_t windows;
    volatile bool print_now; /* the console's stats */
    char buf[480];
} lg;

/* "-18.2": tenths, without the printf float support. */
static const char *fmt1(char *b, size_t n, float v)
{
    v = v > 99999.0f ? 99999.0f : v < -99999.0f ? -99999.0f : v;
    const int x = (int)(v * 10.0f + (v < 0 ? -0.5f : 0.5f));
    const int a = abs(x);
    snprintf(b, n, "%s%d.%d", x < 0 ? "-" : "", a / 10, a % 10);
    return b;
}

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

static void tasks_line(uint32_t dt)
{
    configRUN_TIME_COUNTER_TYPE total = 0;
    const int n = (int)uxTaskGetSystemState(lg.ts, MAX_TASKS, &total);
    size_t pos = (size_t)snprintf(lg.buf, sizeof lg.buf, "TDMIN tasks (%% of one core, 5 s):");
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

static const char *input_name(tx_input_t in)
{
    return in == TX_INPUT_I2S ? "live" : in == TX_INPUT_TONE ? "tone" : "silence";
}

static void log_lines(uint32_t dt)
{
    char a[16];
    char b[16];
    char c[16];
    char e[16];
    char g[16];
    rx_snap_t s;
    rx_snapshot(&s);
    drift_stats_t ds;
    drift_get_stats(&t.feed.drift, &ds);
    const int32_t rmp = rate_mppm(&s);
    const bool locked = rx.state == TX_IN_LOCKED;

    /* Bus and drift. */
    txt_feed_totals_t tot;
    txt_feed_totals(&t.feed, &tot);
    const uint32_t d_slips = tot.slips - lg.tot.slips;
    const uint32_t d_ins = tot.inserts - lg.tot.inserts;
    const uint32_t d_short = tot.shorts - lg.tot.shorts;
    const uint32_t d_part = tot.part - lg.tot.part;
    const uint32_t d_silent = tot.silent - lg.tot.silent;
    const uint32_t d_slow = tot.slow - lg.tot.slow;
    const uint32_t d_over = tot.overflows - lg.tot.overflows;
    const uint32_t d_dma = rx.dma_ovf - lg.dma_ovf;
    const uint32_t d_ring = rx.ring_ovf - lg.ring_ovf;
    const uint32_t d_lost = rx.clock_losses - lg.clock_losses;
    const float level_ms = ds.level_frames * 1000.0f / RATE;
    /* Slot order: the verdict, then the tags (SLOT_TAGS) and the guards' counters. A torn read of rx's fields only
     * misprints one line. */
    const txt_order_t order = txt_order(&rx.ck, SLOT_TAGS ? &rx.align : NULL, &rx.rot);
    const uint32_t d_moves = rx.align.moves - lg.moves;
    char tags[64];
    if (SLOT_TAGS) {
        snprintf(tags, sizeof tags, "tags %s, slot 0 at word %u, moves %" PRIu32 ", ",
                 rx.align.last == TXT_TAGS_OK ? "ok" : rx.align.last == TXT_TAGS_BAD ? "BAD" : "none",
                 rx.align.known ? rx.align.last_raw : 0u, rx.align.moves);
    } else {
        snprintf(tags, sizeof tags, "tags off, ");
    }
    ESP_LOGI(TAG,
             "TDMIN in %s %u-bit, input %s | rate %s ppm, drift %s ppm (%s%s) | level %s ms (target %s) err %s fr | "
             "5 s: slips %" PRIu32 " inserts %" PRIu32 " short %" PRIu32 " (concealed %" PRIu32 ", silent blocks %" PRIu32
             ", 1%%-slow blocks %" PRIu32 ") overflow %" PRIu32 " ring-ovf %" PRIu32 " dma-ovf %" PRIu32
             " clock-lost %" PRIu32 " | slot order %s (%srotation suspects %" PRIu32 ", odd reads %" PRIu32
             ", rx restarts %" PRIu32 ", started into a running clock %" PRIu32 ")",
             rx.state == TX_IN_LOCKED ? "LOCKED" : rx.state == TX_IN_LOCKING ? "locking" : "NO CLOCK", SLOT_BITS,
             input_name(t.input), fmt1(a, sizeof a, (float)rmp / 1000.0f), fmt1(b, sizeof b, (float)ds.ppm_milli / 1000.0f),
             ds.state == DRIFT_STATE_RUN ? "run" : "prefill", txt_feed_refilling(&t.feed) ? ", refilling" : "", fmt1(c, sizeof c, level_ms),
             fmt1(e, sizeof e, (float)TARGET_FRAMES * 1000.0f / RATE), fmt1(g, sizeof g, ds.error_frames), d_slips, d_ins,
             d_short, d_part, d_silent, d_slow, d_over, d_ring, d_dma, d_lost,
             order == TXT_ORDER_NO_CLOCK   ? "-"
             : order == TXT_ORDER_VERIFIED ? "VERIFIED"
             : order == TXT_ORDER_UNVERIFIED ? "unverified"
                                             : "NOT SURE",
             tags, rx.rot.suspects, rx.ck.odd_reads, rx.restarts, rx.unsure_starts);

    /* Per TDM slot: the last 5 s window of tdm_rx. */
    size_t pos = (size_t)snprintf(lg.buf, sizeof lg.buf, "TDMIN slots (5 s):");
    bool low_err = false;
    char notes[96] = "";
    for (int k = 0; k < NCH; k++) {
        const txt_slot_figures_t *f = &s.fig[k];
        const uint32_t dl = f->low_byte - lg.low[k];
        const uint32_t dc = f->clips - lg.clips[k];
        lg.low[k] = f->low_byte;
        lg.clips[k] = f->clips;
        low_err |= dl != 0;
        const char *what = f->zero_ms >= WINDOW_MS ? "ZERO" : f->quiet_ms >= WINDOW_MS ? "quiet" : "live";
        pos += (size_t)snprintf(lg.buf + pos, sizeof lg.buf - pos,
                                " s%d %s rms %s pk %s dBFS quiet %" PRIu32 " zero %" PRIu32 " ms clip %" PRIu32
                                " low %" PRIu32 ";",
                                k, what, fmt1(a, sizeof a, f->rms_dbfs), fmt1(b, sizeof b, f->peak_dbfs), f->quiet_ms,
                                f->zero_ms, dc, dl);
        if (dc && strlen(notes) < sizeof notes - 12) {
            snprintf(notes + strlen(notes), sizeof notes - strlen(notes), " clip-s%d", k);
        }
        if (f->zero_ms >= WINDOW_MS && strlen(notes) < sizeof notes - 12) {
            snprintf(notes + strlen(notes), sizeof notes - strlen(notes), " zero-s%d", k);
        }
        if (pos >= sizeof lg.buf) {
            break;
        }
    }
    if (s.windows != lg.windows) {
        lg.windows = s.windows;
        ESP_LOGI(TAG, "%s", lg.buf);
    } else {
        ESP_LOGI(TAG, "TDMIN slots: no new window (no clock)");
    }

    /* Encoders: core 1 per frame and per tick (the budget), core 0 per frame and per job. */
    tx_timing_t f1 = {0};
    tx_timing_t f0 = {0};
    uint32_t err = 0;
    for (uint8_t i = 0; i < t.n_open; i++) {
        for (int k = 0; k < 2; k++) {
            codec_t *cd = &s_enc[i].c[k];
            tx_timing_t *dst = k == 0 ? &f0 : &f1;
            dst->sum_us += cd->t.sum_us;
            dst->count += cd->t.count;
            dst->max_us = cd->t.max_us > dst->max_us ? cd->t.max_us : dst->max_us;
            err += cd->err;
            cd->t = (tx_timing_t){0}; /* a torn reset only blurs one 5 s figure */
        }
    }
    const uint32_t d_late = t.late - lg.late;
    const uint32_t d_missed = t.missed - lg.missed;
    const uint32_t d_err = err - lg.encerr;
    const uint32_t d_c0late = t.c0_late - lg.c0_late;
    const uint32_t d_c0stale = t.c0_stale - lg.c0_stale;
    const uint32_t d_c0full = t.c0_jobfull - lg.c0_jobfull;
    const uint32_t d_c0skip = t.c0_skipped - lg.c0_skipped;
    const txt_plan_t p = t.plan;
    const uint8_t on1 = p.n_enc < t.n1 ? p.n_enc : t.n1;
    const uint8_t on0 = p.n_enc > t.n1 ? p.n_enc - t.n1 : 0;
    ESP_LOGI(TAG,
             "TDMIN enc %u x LC3 %u kHz %u B: %u on core 1 (%s, %s) + %u on core 0 (liblc3, of %u; lag %u, slots %s) | core 1 "
             "frame avg %" PRIu32 " max %" PRIu32 " us, tick work avg %" PRIu32 " max %" PRIu32 " us, done max %" PRIu32
             " us, start delay max %" PRIu32 " us | core 0 frame avg %" PRIu32 " max %" PRIu32 " us, job avg %" PRIu32
             " max %" PRIu32 " us | 5 s: late %" PRIu32 " missed %" PRIu32 " encerr %" PRIu32 " c0-late %" PRIu32
             " c0-stale %" PRIu32 " c0-jobfull %" PRIu32 " c0-skip %" PRIu32 " | cpu0 %u%% cpu1 %u%% | heap internal %u "
             "(min %u)",
             p.n_enc, (unsigned)(t.rate_out / 1000), t.sdu, on1, LIBLC3_ALL ? "liblc3" : "esp_audio_codec",
             LC3_IRAM_NAME, on0, t.n0_max, LAG, ALIGN_SLOTS ? "aligned" : "core 0 later", tx_timing_avg(&f1), f1.max_us,
             tx_timing_avg(&t.work), t.work.max_us, t.done.max_us, t.delay.max_us, tx_timing_avg(&f0), f0.max_us,
             tx_timing_avg(&t.job_t0), t.job_t0.max_us, d_late, d_missed, d_err, d_c0late, d_c0stale, d_c0full, d_c0skip,
             lg.cpu[0], lg.cpu[1], (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    t.work = t.done = t.delay = t.in_t = t.job_t0 = (tx_timing_t){0};

    /* On-air slots: their source, encoder and the broadcast's counters in the window. */
    pos = (size_t)snprintf(lg.buf, sizeof lg.buf, "TDMIN air %s (%s, %u BIG):", bcast_on_air() ? "on air" : "NOT on air",
                           bcast_preset_name(), bcast_big_count());
    uint32_t fed_under = 0;
    for (uint8_t k = 0; k < p.n_out && k < BCAST_MAX_SLOTS; k++) {
        bcast_stats_t bs;
        bcast_get_stats(k, &bs);
        const uint32_t und = bs.sdu_underrun - lg.base[k].sdu_underrun;
        const uint8_t en = p.out_enc[k];
        if (en != TXT_NONE) {
            fed_under += und;
        }
        char who[16];
        if (en == TXT_NONE) {
            snprintf(who, sizeof who, "silence");
        } else {
            snprintf(who, sizeof who, "s%u e%u@%d", p.out_src[k], en, enc_on_core0(en) ? 0 : 1);
        }
        pos += (size_t)snprintf(lg.buf + pos, sizeof lg.buf - pos,
                                " k%u<-%s st %d sent %" PRIu32 " under %" PRIu32 " err %" PRIu32 " not_sent %" PRIu32 ";",
                                k, who, (int)bs.state, bs.sdu_sent - lg.base[k].sdu_sent, und,
                                bs.send_err - lg.base[k].send_err, bs.tx_not_sent - lg.base[k].tx_not_sent);
        lg.base[k] = bs;
        if (pos >= sizeof lg.buf) {
            break;
        }
    }
    ESP_LOGI(TAG, "%s", lg.buf);

    /* The window's verdict. */
    char why[128] = "";
    const struct {
        bool bad;
        const char *text;
    } k_why[] = {
        {!locked, " no-clock"},
        {!bcast_on_air(), " not-on-air"},
        {t.input != TX_INPUT_I2S, " not-live"},
        {d_late != 0, " enc-late"},
        {d_missed != 0, " missed"},
        {d_err != 0, " encerr"},
        {d_short != 0, " short"},
        {d_over != 0, " overflow"},
        {d_ring != 0 || d_dma != 0, " input-ovf"},
        {d_lost != 0, " clock-lost"},
        {low_err, " low-byte"},
        {fed_under != 0, " bt-underrun"},
        {d_c0late != 0 || d_c0stale != 0 || d_c0full != 0, " core0-late"},
        {locked && (ds.state != DRIFT_STATE_RUN || ds.error_frames > 48.0f || ds.error_frames < -48.0f), " drift"},
    };
    for (size_t i = 0; i < sizeof k_why / sizeof k_why[0]; i++) {
        if (k_why[i].bad) {
            strlcat(why, k_why[i].text, sizeof why);
        }
    }
    if (locked && order == TXT_ORDER_NOT_SURE && strlen(notes) < sizeof notes - 20) {
        strlcat(notes, " slot-order-unsure", sizeof notes); /* see the runbook, "Slot order" */
    }
    if (d_moves != 0 && strlen(notes) < sizeof notes - 20) {
        strlcat(notes, " slot-order-moved", sizeof notes); /* the tags re-framed the stream in this window */
    }
    ESP_LOGI(TAG, "TDMIN STATE %s%s%s%s", why[0] ? "FAIL:" : "ok", why, notes[0] ? " | note:" : "", notes);

    lg.tot = tot;
    lg.late = t.late;
    lg.missed = t.missed;
    lg.encerr = err;
    lg.c0_late = t.c0_late;
    lg.c0_stale = t.c0_stale;
    lg.c0_jobfull = t.c0_jobfull;
    lg.c0_skipped = t.c0_skipped;
    lg.dma_ovf = rx.dma_ovf;
    lg.ring_ovf = rx.ring_ovf;
    lg.clock_losses = rx.clock_losses;
    lg.moves += d_moves;
    (void)dt;
}

static void log_task(void *arg)
{
    int64_t t_prev = esp_timer_get_time();
    lg.idle_prev[0] = ulTaskGetIdleRunTimeCounterForCore(0);
#if portNUM_PROCESSORS > 1
    lg.idle_prev[1] = ulTaskGetIdleRunTimeCounterForCore(1);
#endif
    int64_t next = t_prev + LOG_PERIOD_US;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        const int64_t now = esp_timer_get_time();
        if (now < next && !lg.print_now) {
            continue;
        }
        lg.print_now = false;
        next = now + LOG_PERIOD_US;
        const uint32_t dt = (uint32_t)(now - t_prev);
        t_prev = now;
        cpu_update(dt);
        log_lines(dt);
        tasks_line(dt);
    }
}

/* ------------------------------------------------------------------------- */
/* Bench console (UART0, the board's USB-to-UART port; the P4 link is UART1)  */
/* ------------------------------------------------------------------------- */

static void print_help(void)
{
    ESP_LOGI(TAG, "commands (Enter ends a line): split <0-%u> (encoders on core 0) | map <slot 0-%u> <tdm slot 0-3|-> | "
                  "input live|tone|silence | stats | help; now: split %u, input %s",
             t.n0_max, (unsigned)(t.n_out ? t.n_out - 1 : 0), t.n0_req, input_name(t.input));
}

static void handle_line(char *line)
{
    for (char *p = line; *p; p++) {
        *p = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    }
    ESP_LOGI(TAG, "> %s", line);
    char *save = NULL;
    const char *cmd = strtok_r(line, " \t", &save);
    const char *a1 = strtok_r(NULL, " \t", &save);
    const char *a2 = strtok_r(NULL, " \t", &save);
    if (cmd == NULL || strcmp(cmd, "help") == 0) {
        print_help();
    } else if (strcmp(cmd, "stats") == 0) {
        lg.print_now = true;
    } else if (strcmp(cmd, "split") == 0 && a1) {
        const long n = strtol(a1, NULL, 10);
        if (n < 0 || n > t.n0_max) {
            ESP_LOGW(TAG, "split %ld: 0..%u in this image (CONFIG_AURACAST_TX_TDM_CORE0_ENCODERS)", n, t.n0_max);
            return;
        }
        t.n0_req = (uint8_t)n;
        __atomic_add_fetch(&t.split_gen, 1, __ATOMIC_RELEASE);
    } else if (strcmp(cmd, "map") == 0 && a1 && a2) {
        const long k = strtol(a1, NULL, 10);
        const long s = a2[0] == '-' ? TXT_NONE : strtol(a2, NULL, 10);
        if (k < 0 || k > 255 || s < 0 || s > 255 || tx_tdmin_set_slot_source((uint8_t)k, (uint8_t)s) != ESP_OK) {
            ESP_LOGW(TAG, "map %s %s: slot 0..%u, TDM slot 0..3 or -", a1, a2, (unsigned)(t.n_out ? t.n_out - 1 : 0));
        }
    } else if (strcmp(cmd, "input") == 0 && a1) {
        if (strcmp(a1, "live") == 0) {
            tx_tdmin_set_input(TX_INPUT_I2S);
        } else if (strcmp(a1, "tone") == 0) {
            tx_tdmin_set_input(TX_INPUT_TONE);
        } else if (strcmp(a1, "silence") == 0) {
            tx_tdmin_set_input(TX_INPUT_SILENCE);
        } else {
            ESP_LOGW(TAG, "input live|tone|silence");
        }
    } else {
        ESP_LOGW(TAG, "not understood (help lists the commands)");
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
    char line[48];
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
/* API (tx_tdmin.h)                                                           */
/* ------------------------------------------------------------------------- */

esp_err_t tx_tdmin_start(const tx_audio_cfg_t *cfg)
{
    memset(&t, 0, sizeof t);
    memset(&rx, 0, sizeof rx);
    t.cfg = *cfg;
    t.input = cfg->input;
    t.rate_out = cfg->out_rate_hz;
    t.sdu = cfg->sdu_octets;
    /* Every slot bcast carries: it may be more than tx_app's (the bench option layoutslots). */
    const uint8_t bslots = bcast_slot_count();
    t.n_out = bslots > cfg->slot_count ? bslots : cfg->slot_count;
    if (t.n_out > N_ENC) {
        t.n_out = N_ENC;
    }
    t.restart = true;
    t.last_tick_us = now32();
    for (int k = 0; k < N_ENC; k++) {
        t.req_map[k] = cfg->slot_map_set ? cfg->slot_tdm[k] : k < NCH ? (uint8_t)k : TXT_NONE;
        t.c0_src[k] = TXT_NONE;
    }
    for (int c = 0; c < NCH; c++) {
        dsp_idtone_init(&t.ident[c], (unsigned)c, IDENT_LEVEL_DBFS, RATE);
    }
    audio_ring_init(&s_ring, s_ring_mem, sizeof s_ring_mem);
    drift_cfg_t dcfg;
    drift_default_cfg(&dcfg, RATE, TICK, DMA_FRAMES);
    dcfg.target_frames = TARGET_FRAMES;
    dcfg.high_limit_frames = HIGH_FRAMES;
    if (!txt_feed_init(&t.feed, &dcfg, NCH)) {
        return ESP_ERR_INVALID_STATE;
    }
    txt_meter_init(&rx.meter, NCH, SLOT_BITS == 32);
    txt_align_init(&rx.align, SLOT_TAGS ? NCH : 0, 0); /* words 0: every chunk passes unchanged */
    txt_rot_init(&rx.rot, NCH);

    /* 24 kHz broadcasts: the half-band's scratch for each encoder task. */
    if (t.rate_out == 24000) {
        for (int k = 0; k < 2; k++) {
            s_out24[k] = heap_caps_malloc((TICK / 2) * NCH * sizeof(int32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            s_hb_work[k] = heap_caps_malloc((TICK + TICK / 2) * sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (s_out24[k] == NULL || s_hb_work[k] == NULL) {
                return ESP_ERR_NO_MEM;
            }
        }
    }
    /* Encoders: a core-1 codec each (esp_audio_codec, or liblc3), and a core-0 one (liblc3) for the last N0_CFG. */
    const uint8_t want = N_OPEN_MAX < t.n_out ? N_OPEN_MAX : t.n_out;
    const uint32_t heap0 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint8_t opened = 0;
    for (uint8_t e = 0; e < want; e++) {
        s_enc[e].src1 = TXT_NONE;
        if (codec_open(&s_enc[e].c[1], LIBLC3_ALL) != ESP_OK) {
            ESP_LOGE(TAG, "encoder %u of %u not opened: slots beyond send the silence frame", e, want);
            break;
        }
        opened++;
    }
    t.n_open = opened;
    if (opened == 0) {
        return ESP_ERR_NO_MEM;
    }
    const uint8_t n0_want = N0_CFG < opened ? N0_CFG : opened;
    for (uint8_t e = (uint8_t)(opened - n0_want); e < opened; e++) {
        if (codec_open(&s_enc[e].c[0], true) == ESP_OK) {
            t.n0_max++;
        } else {
            t.n0_max = 0; /* the core-0 encoders must be the last ones: count the open tail only */
        }
    }
    t.n0_req = t.n0_max;
    t.n1 = opened; /* split_apply moves the last n0_req to core 0 before the first block */
    __atomic_store_n(&t.split_gen, 1, __ATOMIC_RELEASE);
    /* The silence frame: two frames of zeros through encoder 0 (it is in the zero state afterwards). */
    memset(s_str, 0, sizeof s_str);
    uint8_t tmp[FRAME_CAP];
    if (!enc_frame(&s_enc[0].c[1], s_str, NCH, 0, 1, tmp) || !enc_frame(&s_enc[0].c[1], s_str, NCH, 0, 1, t.silence)) {
        ESP_LOGE(TAG, "silence frame not encoded");
        return ESP_FAIL;
    }
    s_enc[0].c[1].t = (tx_timing_t){0};
    __atomic_store_n(&t.map_gen, 1, __ATOMIC_RELEASE); /* the enc task applies the map first */

    esp_err_t err = tdm_open();
    ESP_LOGI(TAG, "TDM slave: %u x %u-bit slots, 48 kHz, APLL r8, BCLK %d WS %d DIN %d, DMA %u x %u frames: %s", NCH,
             SLOT_BITS, cfg->i2s_bclk_gpio, cfg->i2s_ws_gpio, cfg->i2s_din_gpio, DMA_DESC, DMA_FRAMES,
             esp_err_to_name(err));
    if (err) {
        return err;
    }
    if (xTaskCreatePinnedToCore(rx_task, "tdm_rx", 4096, NULL, 22, NULL, 0) != pdPASS ||
        xTaskCreatePinnedToCore(enc_task, "enc", 8192, NULL, ENC_PRIO, &t.enc_task, cfg->encoder_core) != pdPASS ||
        (t.n0_max > 0 &&
         xTaskCreatePinnedToCore(enc0_task, "enc0", 8192, NULL, ENC0_PRIO, &t.enc0_task, 0) != pdPASS) ||
        xTaskCreatePinnedToCore(log_task, "tdm_log", 4096, NULL, 3, NULL, 0) != pdPASS ||
        xTaskCreatePinnedToCore(console_task, "tdm_con", 3072, NULL, 4, NULL, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "%u on-air slot(s), %u LC3 encoder(s) at %u Hz / %u B: %u on core %d (%s, code %s), %u on core 0 "
                  "(liblc3, up to %u; lag %u block(s), slots %s); input %s; encoders took %u B of internal RAM, %u left",
             t.n_out, opened, (unsigned)t.rate_out, t.sdu, (unsigned)(opened - t.n0_req), cfg->encoder_core,
             LIBLC3_ALL ? "liblc3" : "esp_audio_codec", LC3_IRAM_NAME, t.n0_req, t.n0_max, LAG,
             ALIGN_SLOTS ? "aligned" : "core 0 later", input_name(t.input),
             (unsigned)(heap0 - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    print_help();
    if (cfg->encoder_core != 1 && !LIBLC3_ALL) {
        ESP_LOGW(TAG, "enc task not on core 1: its first PIE instruction moves it there (the S31's PIE is on core 1)");
    }
    return ESP_OK;
}

void tx_tdmin_on_tick(void)
{
    t.tick_us = now32();
    if (t.enc_task) {
        xTaskNotifyGive(t.enc_task);
    }
}

void tx_tdmin_set_input(tx_input_t input)
{
    t.input = input;
    ESP_LOGI(TAG, "input -> %s", input_name(input));
}

esp_err_t tx_tdmin_set_slot_source(uint8_t slot, uint8_t tdm_slot)
{
    if (slot >= t.n_out || (tdm_slot >= NCH && tdm_slot != TXT_NONE)) {
        return ESP_ERR_INVALID_ARG;
    }
    t.req_map[slot] = tdm_slot;
    __atomic_add_fetch(&t.map_gen, 1, __ATOMIC_RELEASE);
    return ESP_OK;
}

void tx_tdmin_get_stats(tx_audio_stats_t *out)
{
    drift_stats_t ds;
    drift_get_stats(&t.feed.drift, &ds);
    txt_feed_totals_t tot;
    txt_feed_totals(&t.feed, &tot);
    memset(out, 0, sizeof *out);
    out->input_state = rx.state;
    out->ring_level_us = (uint32_t)((uint64_t)(audio_ring_level(&s_ring) / FB) * 1000000u / RATE);
    out->drift_mppm = ds.ppm_milli;
    out->slips = tot.slips;
    out->inserts = tot.inserts;
    out->resets = tot.shorts + tot.overflows;
    out->i2s_overruns = rx.ring_ovf + rx.dma_ovf;
    out->underruns = tot.shorts;
    out->frames_encoded = t.pushed;
    out->queue_full = t.queue_full;
    out->enc_us_avg = tx_timing_avg(&t.work);
    out->enc_us_max = t.work.max_us;
}

void tx_tdmin_get_tdm_stats(tx_audio_tdm_stats_t *out)
{
    rx_snap_t s;
    rx_snapshot(&s);
    drift_stats_t ds;
    drift_get_stats(&t.feed.drift, &ds);
    memset(out, 0, sizeof *out);
    const txt_plan_t p = t.plan;
    out->input_state = rx.state;
    out->input = t.input;
    out->slot_bits = SLOT_BITS;
    out->slots_fed = p.n_fed;
    out->encoders = p.n_enc;
    for (int k = 0; k < N_ENC; k++) {
        out->slot_src[k] = k < p.n_out && p.out_enc[k] != TXT_NONE ? p.out_src[k] : TX_AUDIO_SLOT_NOT_FED;
    }
    out->rate_mppm = rate_mppm(&s);
    out->drift_mppm = ds.ppm_milli;
    out->window_ms = WINDOW_MS;
    out->dma_overflows = rx.dma_ovf;
    out->ring_overflows = rx.ring_ovf;
    txt_feed_totals_t tot;
    txt_feed_totals(&t.feed, &tot);
    out->shorts = tot.shorts;
    out->overflow_resets = tot.overflows;
    out->clock_losses = rx.clock_losses;
    for (int k = 0; k < NCH; k++) {
        const txt_slot_figures_t *f = &s.fig[k];
        out->slot[k] = (tx_audio_slot_health_t){
            .rms_dbfs = f->rms_dbfs,
            .peak_dbfs = f->peak_dbfs,
            .quiet_ms = f->quiet_ms,
            .zero_ms = f->zero_ms,
            .clips = f->clips,
            .low_byte = f->low_byte,
        };
    }
}
