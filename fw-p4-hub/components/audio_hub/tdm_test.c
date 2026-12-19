/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tdm_test - Test 3.1a, the P4 half of ADR-0021 (variant tdmtest; bench only, never in a show build).
 * Runbook: docs/runbooks/tdm-bus-test.md. Research: docs/research/integ-tdm-s31.md sections 4.0-4.1, 6.
 *
 * The three TDM buses of ADR-0021 on one APLL at 98.304 MHz, 24 valid bits left-aligned in 32-bit
 * slots (data_bit_width 32, the pattern << 8, left_align true):
 *   bus A  I2S0  4 x 32, 6.144 MHz, Philips TDM  BCLK 20, WS 21, DOUT 22, ADC input 23 (slots 0-1)
 *   bus B  I2S1  4 x 32, 6.144 MHz, Philips TDM  BCLK 2,  WS 3,  DOUT 4   (test receive line: 33)
 *   bus C  I2S2  8 x 32, 12.288 MHz, LJ TDM      BCLK 26, WS 27, DOUT 6   (test receive line: 32)
 * every one at mclk_multiple 1024 (MCLK 49.152 MHz = APLL / 2; bclk_div 8 on A/B, 4 on C).
 *
 * Cases (one at a time; the UART console chooses: "tdm t1" ... "tdm t7", "tdm stop"):
 *   T1-T3  one bus, its pattern looped back over a jumper into its own controller (full-duplex RX)
 *   T4     all three at once, bus C started first (the first channel sets the APLL)
 *   T5     bus A's pins into I2S1 as an external RX slave at ratio r (default 8): an S31 stand-in
 *   T6     bus C plus CLKOUT_SIG_I2S2 on GPIO 5 at divider 4 (or 2), counted by PCNT on GPIO 32
 *   T7     the ES8311 suspend sequence over I2C and GPIO53 low, read back (runs beside any case)
 *   T0     no bus: the hub's own load (USB, router, multicast) with the CPU and msync lines, the baseline
 * Every receiver checks the pattern (tdm_pattern.c); every bus counts its frames against esp_timer. One
 * line per bus every 5 s, then the CPU lines; a VERDICT line per bus 10 minutes after the settle second.
 *
 * TX DMA (what the show's buses will carry): by default 15 ms per direction in PSRAM, buses A/B 3 x 240
 * frames (one 5 ms hub block a descriptor), bus C 6 x 120 (a descriptor holds at most 4092 B = 127 frames
 * of 8 x 32); bench 2026-10-06, bus C's 46 KB did not fit the ~32 KB of DMA-capable internal RAM left
 * beside the hub. "int [desc] [frames]" after t1-t4 puts the TX buffers in internal RAM with that geometry
 * (default 2 x 120 = 2 x 2.5 ms), the comparison asked for after T4b. The test's RX (only the loopback
 * check; the show receives only bus A's ADC) is always in PSRAM, 6 x 120 frames.
 *
 * Where it runs (T4b, run 3 of 2026-10-06: the old checker took ~40 % of core 1, the encoder's time per 20 ms
 * went 6.9 -> 14.8 ms with the three buses idle, and with speech core 1 starved, the task watchdog fired and
 * its register dumps, printed with interrupts off at 115200 baud, cost the buses their DMA): core 0 = the
 * measured real-time side, as in the show: every channel is created there (so the DMA interrupts are on core
 * 0, as audio_hub's), the TX refill tasks run there at priority 24 (above hub_audio: the show's bus writes),
 * and the console and the stats task only take its idle time (priorities 4 and 3). The checker is on core 1
 * at priority 9 (just above net_mcast) and checks in place, without copying: the RX interrupt hands it a
 * pointer to the finished DMA block (1 block in N, "tdm check N"; T4 default 4, else every block), it checks
 * the block where the DMA left it and drops the result when the DMA may have rewritten it meanwhile ("late");
 * the frames between two checked blocks are counted past, so every lost or doubled frame is still a slip.
 * Each 5 s: per-task CPU from FreeRTOS run-time stats (sdkconfig.variant.tdmtest turns them on) and the time
 * spent in esp_cache_msync() on each core (a link-time wrapper, this build only).
 */
#include "tdm_test.h"

#include "sdkconfig.h"

#if CONFIG_AUDIO_HUB_TDMTEST

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include "audio_hub.h"
#include "clock_check.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_tdm.h"
#include "driver/pulse_cnt.h"
#include "driver/uart.h"
#include "esp_attr.h"
#include "esp_clk_tree.h"
#include "esp_clock_output.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "soc/hp_sys_clkrst_struct.h"
#include "tdm_pattern.h"

#if CONFIG_HUB_MONITOR_OUT
#error "tdmtest: monitor_out must be off (I2S2 is bus C, and the ES8311 stays silent): CONFIG_HUB_MONITOR_OUT=n"
#endif
#if CONFIG_BOARD_LINK0_TX_GPIO >= 0 || CONFIG_BOARD_LINK0_RX_GPIO >= 0 || CONFIG_BOARD_LINK1_TX_GPIO >= 0 || \
    CONFIG_BOARD_LINK1_RX_GPIO >= 0
#error "tdmtest: the control links must leave GPIO 23/5/32/33 to the test (CONFIG_BOARD_LINK*_GPIO=-1)"
#endif
/* Bench 2026-10-06: the first tdmtest image (162fb99, branched before p4-usb's sdkconfig.d/p4-usb.defaults)
 * boot-looped with a stack protection fault in task main (3584 bytes) in hub_storage's microSD scan. */
#if CONFIG_ESP_MAIN_TASK_STACK_SIZE < 6144
#error "tdmtest: the main task needs at least 6144 bytes (fw-p4-hub/sdkconfig.d/p4-usb.defaults; rebase on main)"
#endif

static const char *TAG = "tdm_test";

#define RATE          TDM_PAT_RATE_HZ
#define DMA_FRAMES_4  240  /* TX of buses A, B (4 x 32 = 16 B a frame): 5 ms = one hub block, 3840 B */
#define DMA_DESC_4    3    /* 15 ms of DMA per direction, as the show's buses today */
#define DMA_FRAMES_8  120  /* TX of bus C (8 x 32 = 32 B a frame): 2.5 ms, 3840 B (at most 127 frames) */
#define DMA_DESC_8    6    /* 15 ms */
#define RX_FRAMES     120  /* every test receiver (PSRAM): 2.5 ms a block, checked in place */
#define RX_DESC       6    /* a checked block stays valid for 4 more blocks (10 ms; tdm_block_stale) */
#define INT_DESC      2    /* "int": TX in internal RAM, default 2 x 120 frames (2 x 2.5 ms) */
#define INT_FRAMES    120
#define INT_FRAMES_MAX 127 /* a descriptor's limit at 8 x 32 bits */
#define INT_DESC_MAX  8
#define WORDS_MAX     (DMA_FRAMES_8 * TDM_PAT_MAX_SLOTS) /* one block of any geometry: at most 3840 B */
_Static_assert(DMA_FRAMES_4 * 4 == WORDS_MAX && DMA_DESC_4 * DMA_FRAMES_4 == DMA_DESC_8 * DMA_FRAMES_8,
               "both geometries: 3840 B a block, 15 ms per direction");
_Static_assert(RX_FRAMES <= DMA_FRAMES_8 && INT_FRAMES_MAX * 4 <= WORDS_MAX, "blocks fit the task buffers");
_Static_assert((RX_FRAMES * 2 * 4) % 64 == 0, "an RX block (2, 4 or 8 slots) must be whole 64 B cache lines");
/* TX blocks of 4 x 32 must be whole 64 B cache lines too: "int" frames are a multiple of 4. */
#define INT_FRAMES_STEP 4
#define IO_TIMEOUT_MS 100
#define SETTLE_MS     1000 /* locking, DMA start-up: the counters and the rate start after this */
#define STATS_MS      5000
#define UNITS         3
#define CHANS_MAX     6
#define TEST_STACK    3072 /* tdm_tx / tdm_chk */
#define MON_STACK     4096 /* tdm_mon: the stats lines */
#define CON_STACK     6144 /* tdm_con: the commands, case start and stop */
#define STACK_WARN    512  /* fewer bytes never used than this: the stacks line is a warning */
/* Where the test runs (header comment): core 0 is measured, the checker sits on core 1. */
#define CORE_RT       0
#define CORE_CHK      1
#define PRIO_TX       24   /* the TX refill: the highest audio priority (hub_audio 23, esp_timer 22, tinyusb 20) */
#define PRIO_CHK      9    /* core 1: above net_mcast (8), below EMAC (15) and lwIP (18) */
#define PRIO_CON      4    /* core 0 idle time */
#define PRIO_MON      3
#define CHK_QUEUE     8    /* blocks handed to the checker, waiting */
#define CHK_COVER_PCT 90   /* a verdict needs the checker to have checked this much of what it was handed */
#define SAMPLE_T4     4    /* T4 checks 1 RX block in 4 by default; the other cases every block */

/* ADR-0021 pin map (Waveshare P6 header); the receive lines 23, 33, 32 and the clock output 5 are
 * the control UART's pins in the show build (the variant takes the links off them). */
#define PIN_CLKOUT      5
#define PIN_CLKOUT_IN   32
#define I2C_PORT        0  /* shared with the touch controller and the backlight: take it, create it if absent */
#define I2C_SDA         7
#define I2C_SCL         8
#define ES8311_ADDR     0x18
#define PIN_PA_CTRL     53 /* NS4150B speaker amplifier enable (R58 10 k pull-down on the kit) */

typedef struct {
    const char *name;
    int port;
    int bclk, ws, dout, din; /* din: the test's receive line (bus A: the ADC input) */
    const char *jumper;      /* dout -> din with P6 header pins */
    uint8_t total;           /* slots per frame */
    uint8_t rx_mask;         /* slots the loopback receiver checks */
    bool lj;                 /* LJ TDM (the PA DAC's format, ws_pol high, no bit shift); else Philips TDM */
} bus_def_t;

static const bus_def_t BUS_A = {"A", I2S_NUM_0, 20, 21, 22, 23, "22->23 (P6 11->8)", 4, 0x03, false};
static const bus_def_t BUS_B = {"B", I2S_NUM_1, 2, 3, 4, 33, "4->33 (P6 17->30)", 4, 0x0F, false};
static const bus_def_t BUS_C = {"C", I2S_NUM_2, 26, 27, 6, 32, "6->32 (P6 16->25)", 8, 0xFF, true};

/* One finished RX DMA block, handed by the interrupt to the checker. */
typedef struct {
    const uint32_t *buf;
    uint32_t seq;            /* blocks completed before it */
    uint32_t frames;
} blk_t;

typedef struct {
    char label[24];
    uint8_t total;
    uint32_t frames;         /* TX: frames per DMA descriptor (and per write) */
    uint32_t desc;           /* TX: DMA descriptors */
    bool tx_internal;        /* TX DMA buffers in internal RAM ("int"); else PSRAM */
    uint32_t rx_desc;        /* RX (always PSRAM): RX_DESC x RX_FRAMES */
    i2s_chan_handle_t tx;    /* the pattern's master; NULL = none */
    i2s_chan_handle_t rx;    /* the checking receiver; NULL = none */
    uint32_t *tx_buf;
    size_t tx_bytes;         /* one DMA block */
    uint32_t tx_fb;          /* bytes per frame in memory */
    uint32_t rx_fb;
    size_t tx_pending_off;   /* preload: bytes of tx_buf already queued (tx_bytes = none pending) */
    uint32_t tx_next;        /* the frame number of tx_buf */
    tdm_check_t chk;         /* checker task only */
    QueueHandle_t chk_q;     /* RX interrupt -> checker: blk_t */
    /* shared with the ISRs, the test tasks and the monitor: under lock */
    portMUX_TYPE lock;
    volatile uint32_t rx_seq; /* RX blocks completed (the checker reads it without the lock) */
    uint32_t sample;         /* the interrupt hands the checker 1 block in this many */
    uint64_t rx_frames;
    uint64_t tx_frames;
    int64_t rx_t_us;
    int64_t tx_t_us;
    uint32_t tx_ovf;         /* TX queue overflows: the DMA found no new block = an underrun of the refill */
    uint32_t rx_timeouts;    /* the checker got no block for IO_TIMEOUT_MS */
    uint32_t tx_timeouts;
    uint32_t handed;         /* blocks handed to the checker */
    uint32_t skipped;        /* ... not taken: its queue was full */
    uint32_t late;           /* ... checked too late (the DMA may have rewritten them): results dropped */
    uint32_t checked;        /* ... checked in time */
    int32_t margin_min_us;   /* TX refill: the least time left before the DMA needed the block (INT32_MAX none) */
    int32_t margin_win_us;   /* the same over the last 5 s window */
    tdm_check_counts_t counts;
    bool reset_req;          /* monitor -> checker: zero the checker's counts (the settle is over) */
    /* monitor only */
    uint64_t base_frames;
    int64_t base_t;
    uint64_t win_frames;
    int64_t win_t;
} unit_t;

typedef struct {
    i2s_chan_handle_t h;
    bool enabled;
} chan_t;

static struct {
    SemaphoreHandle_t mutex; /* one case at a time; held by the console, the boot and the monitor */
    SemaphoreHandle_t done;  /* given by every test task as it ends */
    int case_no;             /* the running case, T0-T6 */
    bool active;             /* a case is running */
    char case_name[8];
    int64_t start_us;
    bool settled;
    int64_t settle_us;
    int64_t next_stats_us;
    bool verdict_done;
    volatile bool stop;
    bool tx_internal;        /* this case's TX DMA buffers in internal RAM ("int"); else PSRAM */
    uint32_t int_desc;       /* ... with this geometry */
    uint32_t int_frames;
    uint32_t sample_cmd;     /* "tdm check N": 1 block in N for the next cases (0 = the case's default) */
    int tasks;
    TaskHandle_t task_h[2 * UNITS]; /* the running case's test tasks (alive while the mutex is held) */
    /* stacks: the bytes never used (FreeRTOS high-water mark) */
    TaskHandle_t main_task;  /* hub_app's start sequence, which never returns */
    UBaseType_t main_free;   /* its lowest so far */
    TaskHandle_t mon_h, con_h;
    UBaseType_t test_free;   /* the lowest of every tdm_tx / tdm_rx since boot */
    unit_t *u[UNITS];
    int nu;
    chan_t chans[CHANS_MAX];
    int nchans;
    /* T6 */
    esp_clock_output_mapping_handle_t clkout;
    pcnt_unit_handle_t pcnt;
    pcnt_channel_handle_t pchan;
    bool pcnt_on;
    uint32_t clk_div;
    bool clk_force_oe;       /* the clock output's pad needed its output enable forced (T6 check 2) */
    int clk_last;
    int64_t clk_last_t;
    uint64_t clk_edges;      /* since the settle */
    int64_t clk_t0;
    /* T7 */
    i2c_master_dev_handle_t codec;
} s;

static unit_t s_units[UNITS];

/* ------------------------------------------------------------------------- */
/* ISR counters                                                               */
/* ------------------------------------------------------------------------- */

/* The driver has synced the block from PSRAM before this call; the checker reads it in place. Nobody
 * calls i2s_channel_read(), so the driver's own queue is always full (it drops its oldest entry: no
 * on_recv_q_ovf callback is registered, that count would mean nothing). */
static IRAM_ATTR bool on_rx_block(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    unit_t *u = ctx;
    const int64_t now = esp_timer_get_time();
    const uint32_t frames = (uint32_t)(e->size / u->rx_fb);
    portENTER_CRITICAL_ISR(&u->lock);
    const uint32_t seq = u->rx_seq;
    u->rx_seq = seq + 1u;
    u->rx_frames += frames;
    u->rx_t_us = now;
    const bool hand = u->sample <= 1u || seq % u->sample == 0u;
    portEXIT_CRITICAL_ISR(&u->lock);
    if (!hand) {
        return false;
    }
    const blk_t b = {.buf = e->dma_buf, .seq = seq, .frames = frames};
    BaseType_t woken = pdFALSE;
    const bool taken = xQueueSendFromISR(u->chk_q, &b, &woken) == pdTRUE;
    portENTER_CRITICAL_ISR(&u->lock);
    u->handed++;
    u->skipped += taken ? 0u : 1u;
    portEXIT_CRITICAL_ISR(&u->lock);
    return woken == pdTRUE;
}

static IRAM_ATTR bool on_tx_block(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    unit_t *u = ctx;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&u->lock);
    u->tx_frames += e->size / u->tx_fb;
    u->tx_t_us = now;
    portEXIT_CRITICAL_ISR(&u->lock);
    return false;
}

static IRAM_ATTR bool on_tx_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    unit_t *u = ctx;
    portENTER_CRITICAL_ISR(&u->lock);
    u->tx_ovf++;
    portEXIT_CRITICAL_ISR(&u->lock);
    return false;
}

/* ------------------------------------------------------------------------- */
/* Test tasks                                                                 */
/* ------------------------------------------------------------------------- */

static void task_end(void)
{
    xSemaphoreGive(s.done);
    vTaskDelete(NULL);
}

/* The refill (the show's bus writes): one block at a time into the DMA's free descriptor. Its margin: the
 * descriptor freed by the latest TX interrupt is sent again (desc - 1) blocks later, so a block written d us
 * after that interrupt had (desc - 1) x block - d us to spare; negative = an underrun (counted as ovf). */
static void tx_task(void *arg)
{
    unit_t *u = arg;
    const int32_t ahead_us = (int32_t)((u->desc - 1u) * u->frames * 1000000u / RATE);
    size_t off = u->tx_pending_off;
    while (!s.stop) {
        if (off >= u->tx_bytes) {
            tdm_pat_fill(u->tx_buf, u->frames, u->total, u->tx_next);
            off = 0;
        }
        size_t w = 0;
        const esp_err_t err = i2s_channel_write(u->tx, (uint8_t *)u->tx_buf + off, u->tx_bytes - off, &w,
                                                IO_TIMEOUT_MS);
        off += w;
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&u->lock);
        if (off >= u->tx_bytes && u->tx_t_us != 0) {
            const int64_t m = ahead_us - (now - u->tx_t_us);
            const int32_t margin = m < INT32_MIN ? INT32_MIN : (int32_t)m;
            u->margin_min_us = MIN(u->margin_min_us, margin);
            u->margin_win_us = MIN(u->margin_win_us, margin);
        }
        u->tx_timeouts += err != ESP_OK ? 1u : 0u;
        portEXIT_CRITICAL(&u->lock);
        if (off >= u->tx_bytes) {
            u->tx_next += u->frames;
        }
    }
    task_end();
}

/* Checks the blocks the RX interrupt hands over, in place in the DMA ring. A block checked after the DMA
 * may have started rewriting it is undone (late); the frames of every block not checked are counted past
 * (tdm_check_skip), so the next checked block shows any frame lost or doubled since. */
static void chk_task(void *arg)
{
    unit_t *u = arg;
    bool have_last = false;
    uint32_t last_seq = 0;
    while (!s.stop) {
        blk_t b;
        const bool got = xQueueReceive(u->chk_q, &b, pdMS_TO_TICKS(IO_TIMEOUT_MS)) == pdTRUE;
        portENTER_CRITICAL(&u->lock);
        u->rx_timeouts += got || s.stop ? 0u : 1u;
        const bool reset = u->reset_req;
        u->reset_req = false;
        portEXIT_CRITICAL(&u->lock);
        if (reset) {
            tdm_check_reset_counts(&u->chk);
        }
        if (!got || s.stop) {
            continue;
        }
        if (have_last && b.seq - last_seq > 1u) {
            tdm_check_skip(&u->chk, (b.seq - last_seq - 1u) * b.frames);
        }
        const tdm_check_t before = u->chk;
        tdm_check_feed(&u->chk, b.buf, b.frames);
        const bool stale = tdm_block_stale(u->rx_seq, b.seq, u->rx_desc);
        if (stale) {
            u->chk = before; /* the next block counts this one past */
        } else {
            have_last = true;
            last_seq = b.seq;
        }
        portENTER_CRITICAL(&u->lock);
        if (stale) {
            u->late++;
        } else {
            u->checked++;
        }
        u->counts = u->chk.n;
        portEXIT_CRITICAL(&u->lock);
    }
    task_end();
}

/* ------------------------------------------------------------------------- */
/* Channels                                                                   */
/* ------------------------------------------------------------------------- */

static void track(i2s_chan_handle_t h)
{
    if (h != NULL && s.nchans < CHANS_MAX) {
        s.chans[s.nchans++] = (chan_t){h, false};
    }
}

static esp_err_t enable(i2s_chan_handle_t h)
{
    const esp_err_t err = i2s_channel_enable(h);
    for (int i = 0; i < s.nchans; i++) {
        if (s.chans[i].h == h) {
            s.chans[i].enabled = err == ESP_OK;
        }
    }
    return err;
}

static i2s_tdm_config_t tdm_cfg(const bus_def_t *b, uint8_t mask, uint32_t rate, int dout, int din)
{
    const i2s_tdm_config_t c = {
        .clk_cfg =
            {
                .sample_rate_hz = rate,
                .clk_src = I2S_CLK_SRC_APLL,
                .ext_clk_freq_hz = 0,
                .mclk_multiple = I2S_MCLK_MULTIPLE_1024,
                .bclk_div = 8, /* slaves only */
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_32BIT, /* 24 valid bits << 8 */
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT,
                .slot_mode = I2S_SLOT_MODE_STEREO, /* with a mask: "these slots" */
                .slot_mask = (i2s_tdm_slot_mask_t)mask,
                .ws_width = I2S_TDM_AUTO_WS_WIDTH, /* half a frame */
                .ws_pol = b->lj,
                .bit_shift = !b->lj,
                .left_align = true, /* always, with 24 valid bits in a wider slot (research 2) */
                .big_endian = false,
                .bit_order_lsb = false,
                .skip_mask = false,
                .total_slot = b->total,
            },
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = (gpio_num_t)b->bclk,
                .ws = (gpio_num_t)b->ws,
                .dout = (gpio_num_t)dout,
                .din = (gpio_num_t)din,
                .invert_flags = {0},
            },
    };
    return c;
}

/* One direction's channel. No fallback: the driver fails rather than taking another memory
 * (CONFIG_I2S_ISR_IRAM_SAFE is off, so auto_clear stays allowed with PSRAM buffers). */
static i2s_chan_config_t chan_cfg(int port, i2s_role_t role, uint32_t desc, uint32_t frames, bool psram)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(port, role);
    cc.dma_desc_num = desc;
    cc.dma_frame_num = frames;
    cc.auto_clear = true; /* a TX underflow sends zeros: the receiver counts it */
    cc.dma_buffer_in_psram = psram;
    return cc;
}

/* The refill's own block (3840 B a unit): PSRAM first, so the test takes no internal RAM the hub needs (a
 * plain malloc under 16 KB would land in internal RAM, CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL). */
static esp_err_t alloc_bufs(unit_t *u)
{
    if (u->tx_buf == NULL) {
        u->tx_buf = heap_caps_malloc(WORDS_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (u->tx_buf == NULL) {
        u->tx_buf = heap_caps_malloc(WORDS_MAX * sizeof(uint32_t), MALLOC_CAP_8BIT);
    }
    if (u->chk_q == NULL) {
        u->chk_q = xQueueCreate(CHK_QUEUE, sizeof(blk_t));
    }
    return u->tx_buf && u->chk_q ? ESP_OK : ESP_ERR_NO_MEM;
}

/* Internal RAM split by what DMA can use (the hub_app "heap=" figure counts LP RAM and TCM too, which
 * no DMA can reach), and PSRAM. */
static void mem_line(const char *when)
{
    const uint32_t dcaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    const size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t dma = heap_caps_get_free_size(dcaps);
    ESP_LOGI(TAG, "memory %s: internal %u B free = DMA-capable %u (largest block %u, lowest since boot %u) + "
                  "not DMA-capable %u (LP RAM, TCM); PSRAM %u B free (largest DMA-capable block %u)",
             when, (unsigned)internal, (unsigned)dma, (unsigned)heap_caps_get_largest_free_block(dcaps),
             (unsigned)heap_caps_get_minimum_free_size(dcaps), (unsigned)(internal > dma ? internal - dma : 0),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA));
}

/* One channel's DMA, as the driver allocated it: blocks, size, where, the interrupt rate. */
static int dma_desc(char *dst, size_t n, const char *dir, i2s_chan_handle_t h, uint32_t desc, uint32_t frames,
                    bool internal)
{
    i2s_chan_info_t info;
    if (h == NULL || i2s_channel_get_info(h, &info) != ESP_OK) {
        return 0;
    }
    return snprintf(dst, n, "%s%s %" PRIu32 " x %" PRIu32 " B (%" PRIu32 " frames = %" PRIu32 " us, %" PRIu32
                            " interrupts/s) in %s",
                    dst[0] ? "; " : "", dir, desc, info.total_dma_buf_size / desc, frames, frames * 1000000u / RATE,
                    RATE / frames, internal ? "internal RAM" : "PSRAM");
}

static void dma_line(const unit_t *u)
{
    char d[200] = "";
    int len = dma_desc(d, sizeof d, "TX", u->tx, u->desc, u->frames, u->tx_internal);
    dma_desc(d + len, sizeof d - (size_t)len, "RX", u->rx, u->rx_desc, RX_FRAMES, false);
    ESP_LOGI(TAG, "%s %s DMA: %s; TX %" PRIu32 " us ahead at most", s.case_name, u->label, d,
             u->desc * u->frames * 1000000u / RATE);
}

static unit_t *unit_new(const char *label, uint8_t total, uint8_t rx_mask)
{
    unit_t *u = &s_units[s.nu];
    uint32_t *tb = u->tx_buf;
    QueueHandle_t q = u->chk_q;
    memset(u, 0, sizeof *u);
    u->tx_buf = tb;
    u->chk_q = q;
    if (q) {
        xQueueReset(q);
    }
    portMUX_INITIALIZE(&u->lock);
    snprintf(u->label, sizeof u->label, "%s", label);
    u->total = total;
    u->tx_internal = s.tx_internal;
    if (s.tx_internal) {
        u->frames = s.int_frames;
        u->desc = s.int_desc;
    } else {
        u->frames = total > 4 ? DMA_FRAMES_8 : DMA_FRAMES_4;
        u->desc = total > 4 ? DMA_DESC_8 : DMA_DESC_4;
    }
    u->rx_desc = RX_DESC;
    u->sample = s.sample_cmd ? s.sample_cmd : (s.case_no == 4 ? SAMPLE_T4 : 1u);
    u->margin_min_us = INT32_MAX;
    u->margin_win_us = INT32_MAX;
    u->tx_fb = total * 4u;
    tdm_check_init(&u->chk, rx_mask, total);
    u->rx_fb = u->chk.nslots * 4u;
    u->tx_bytes = (size_t)u->frames * u->tx_fb;
    u->tx_pending_off = u->tx_bytes;
    s.u[s.nu++] = u;
    return u;
}

static esp_err_t callbacks(unit_t *u)
{
    esp_err_t err = ESP_OK;
    if (u->rx) {
        const i2s_event_callbacks_t cb = {.on_recv = on_rx_block};
        err = i2s_channel_register_event_callback(u->rx, &cb, u);
    }
    if (err == ESP_OK && u->tx) {
        const i2s_event_callbacks_t cb = {.on_sent = on_tx_block, .on_send_q_ovf = on_tx_ovf};
        err = i2s_channel_register_event_callback(u->tx, &cb, u);
    }
    return err;
}

static void tx_preload(unit_t *u)
{
    for (uint32_t i = 0; i <= u->desc; i++) {
        tdm_pat_fill(u->tx_buf, u->frames, u->total, u->tx_next);
        size_t loaded = 0;
        if (i2s_channel_preload_data(u->tx, u->tx_buf, u->tx_bytes, &loaded) != ESP_OK) {
            u->tx_pending_off = 0; /* nothing of this block queued: the task writes all of it */
            return;
        }
        if (loaded < u->tx_bytes) {
            u->tx_pending_off = loaded; /* the DMA is full: the task writes the rest first */
            return;
        }
        u->tx_next += u->frames;
    }
    u->tx_pending_off = u->tx_bytes;
}

static esp_err_t spawn(TaskFunction_t fn, const char *name, unit_t *u, UBaseType_t prio, BaseType_t core)
{
    if (xTaskCreatePinnedToCore(fn, name, TEST_STACK, u, prio, &s.task_h[s.tasks], core) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s.tasks++;
    return ESP_OK;
}

/* Registers the callbacks, enables the receiver, preloads and enables the master, starts the tasks: the
 * refill on core 0 at the highest audio priority (the show's bus writes), the checker on core 1. */
static esp_err_t unit_run(unit_t *u)
{
    esp_err_t err = callbacks(u);
    if (err == ESP_OK && u->rx) {
        err = enable(u->rx);
    }
    if (err == ESP_OK && u->tx) {
        tx_preload(u);
        err = enable(u->tx);
    }
    if (err == ESP_OK && u->tx) {
        err = spawn(tx_task, "tdm_tx", u, PRIO_TX, CORE_RT);
    }
    if (err == ESP_OK && u->rx) {
        err = spawn(chk_task, "tdm_chk", u, PRIO_CHK, CORE_CHK);
    }
    return err;
}

/* A bus's master TX and, unless tx_only, an RX on the same controller reading the test receive line (the
 * jumper from DOUT). Two channels made one by one, each with its own DMA (TX as the case asks, RX always
 * in PSRAM); the driver makes the later one the internal slave of a full-duplex pair. */
static esp_err_t loop_unit(const bus_def_t *b, bool tx_only)
{
    char label[24];
    snprintf(label, sizeof label, "bus %s", b->name);
    unit_t *u = unit_new(label, b->total, b->rx_mask);
    if (alloc_bufs(u) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    i2s_chan_config_t cc = chan_cfg(b->port, I2S_ROLE_MASTER, u->desc, u->frames, !u->tx_internal);
    esp_err_t err = i2s_new_channel(&cc, &u->tx, NULL);
    if (err != ESP_OK) {
        return err;
    }
    track(u->tx);
    if (!tx_only) {
        i2s_chan_config_t rcc = chan_cfg(b->port, I2S_ROLE_MASTER, u->rx_desc, RX_FRAMES, true);
        err = i2s_new_channel(&rcc, NULL, &u->rx);
        if (err != ESP_OK) {
            return err;
        }
        track(u->rx);
    }
    const int din = tx_only ? I2S_GPIO_UNUSED : b->din;
    i2s_tdm_config_t tc = tdm_cfg(b, (uint8_t)((1u << b->total) - 1u), RATE, b->dout, din);
    err = i2s_channel_init_tdm_mode(u->tx, &tc);
    if (err == ESP_OK && u->rx) {
        i2s_tdm_config_t rc = tdm_cfg(b, b->rx_mask, RATE, b->dout, din);
        err = i2s_channel_init_tdm_mode(u->rx, &rc);
    }
    if (err == ESP_OK) {
        err = unit_run(u);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%s bus %s: I2S%d master, %u x 32, BCLK %" PRIu32 " Hz (%s TDM, 24 bits left-aligned) on BCLK %d, WS %d, "
                      "DOUT %d%s%s%s", s.case_name, b->name, (int)b->port, b->total,
                 (uint32_t)(RATE * b->total * 32u), b->lj ? "LJ" : "Philips", b->bclk, b->ws, b->dout,
                 tx_only ? "" : "; RX on ", tx_only ? "" : b->jumper, tx_only ? " (no receiver)" : "");
        dma_line(u);
    }
    return err;
}

/* T5: bus A's master sends on its pins; I2S1 receives them as an EXTERNAL slave over jumpers
 * 20->2, 21->3, 22->4 at ratio r (sample_rate_hz 6000 x r: the slave's internal clock is r x BCLK). */
static esp_err_t slave_unit(uint32_t r)
{
    char label[24];
    snprintf(label, sizeof label, "A->I2S1 r=%" PRIu32, r);
    unit_t *u = unit_new(label, 4, 0x0F);
    if (alloc_bufs(u) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    i2s_chan_config_t mc = chan_cfg(BUS_A.port, I2S_ROLE_MASTER, u->desc, u->frames, !u->tx_internal);
    esp_err_t err = i2s_new_channel(&mc, &u->tx, NULL);
    if (err != ESP_OK) {
        return err;
    }
    track(u->tx);
    i2s_chan_config_t sc = chan_cfg(BUS_B.port, I2S_ROLE_SLAVE, u->rx_desc, RX_FRAMES, true);
    err = i2s_new_channel(&sc, NULL, &u->rx);
    if (err != ESP_OK) {
        return err;
    }
    track(u->rx);
    i2s_tdm_config_t tc = tdm_cfg(&BUS_A, 0x0F, RATE, BUS_A.dout, I2S_GPIO_UNUSED);
    err = i2s_channel_init_tdm_mode(u->tx, &tc); /* first: it sets the APLL to 98.304 MHz */
    if (err == ESP_OK) {
        /* bus A's format on bus B's pins as inputs */
        i2s_tdm_config_t rc = tdm_cfg(&BUS_A, 0x0F, RATE * r / 8u, I2S_GPIO_UNUSED, BUS_B.dout);
        rc.gpio_cfg.bclk = (gpio_num_t)BUS_B.bclk;
        rc.gpio_cfg.ws = (gpio_num_t)BUS_B.ws;
        rc.clk_cfg.bclk_div = 8;
        err = i2s_channel_init_tdm_mode(u->rx, &rc);
    }
    if (err == ESP_OK) {
        err = unit_run(u);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "T5: bus A (I2S0 master, 4 x 32 at 6.144 MHz on 20/21/22) -> I2S1 external RX slave on 2/3/4, "
                      "sample_rate_hz %" PRIu32 " (ratio %" PRIu32 ": slave clock %" PRIu32 " Hz), jumpers 20->2, 21->3, "
                      "22->4 (P6 14->22, 12->20, 11->17)",
                 RATE * r / 8u, r, 6144000u * r);
        dma_line(u);
        if (r != 8) {
            /* Bench 2026-10-06 (ratio 4): the driver re-tuned the shared APLL to 49151992 Hz and bus A's master
             * ran at half rate (-500000 ppm, 0 bit errors). The show has no I2S slave on the P4. */
            ESP_LOGW(TAG, "T5 ratio %" PRIu32 ": the slave's set-up re-tunes the shared APLL, so bus A's master now runs "
                          "at about %" PRIu32 "/8 of 48 kHz (expected, record only; the rate line shows it)",
                     r, r);
        }
    }
    return err;
}

/* ------------------------------------------------------------------------- */
/* T6: the clock output and its counter                                       */
/* ------------------------------------------------------------------------- */

/* Bench 2026-10-06 (d2eeb63): CLKOUT_SIG_I2S2 counted 0 Hz at /4, /2 and /64 with the jumper found. So
 * the case now checks its own path before it counts, one link at a time, and logs what failed:
 *   check 1  PCNT and the jumper: software pulses on GPIO 5, counted on 32
 *   check 2  the clock-output channel itself: CLKOUT_SIG_XTAL / 200 (200 kHz), first as ESP-IDF sets
 *            the pad up (output enable from the "peripheral", the debug-clock signal 184), then with the
 *            pad's output enable forced on by the GPIO_ENABLE bit
 *   check 3  CLKOUT_SIG_I2S2 / 64 (768 kHz or 1.536 MHz: PCNT follows either), forcing too if needed
 * The pad's matrix settings and the two debug-clock registers are logged with each. */
#define CLK_PULSES     1000
#define CLK_XTAL_DIV   200  /* 40 MHz / 200 = 200 kHz */
#define CLK_XTAL_HZ    200000u
#define CLK_PROBE_DIV  64
#define CLK_MEASURE_MS 200
#define CLK_SEEN_HZ    1000u /* below this: no clock */

static esp_err_t pcnt_open(void)
{
    pcnt_unit_config_t uc = {.low_limit = -1, .high_limit = 30000, .flags.accum_count = 1};
    pcnt_chan_config_t chc = {.edge_gpio_num = PIN_CLKOUT_IN, .level_gpio_num = -1};
    esp_err_t err = pcnt_new_unit(&uc, &s.pcnt);
    if (err == ESP_OK) {
        err = pcnt_new_channel(s.pcnt, &chc, &s.pchan);
    }
    if (err == ESP_OK) {
        err = pcnt_channel_set_edge_action(s.pchan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
    }
    if (err == ESP_OK) {
        err = pcnt_unit_add_watch_point(s.pcnt, 30000); /* accum_count needs the limit watched */
    }
    if (err == ESP_OK) {
        err = pcnt_unit_enable(s.pcnt);
    }
    if (err == ESP_OK) {
        s.pcnt_on = true;
        err = pcnt_unit_clear_count(s.pcnt); /* before it starts: nothing can be pending yet */
    }
    if (err == ESP_OK) {
        err = pcnt_unit_start(s.pcnt);
    }
    return err;
}

static int pcnt_now(void)
{
    int n = 0;
    pcnt_unit_get_count(s.pcnt, &n);
    return n;
}

/* Rising edges on GPIO 32 per second over CLK_MEASURE_MS. */
static uint32_t measure_hz(void)
{
    const int n0 = pcnt_now();
    const int64_t t0 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(CLK_MEASURE_MS));
    const int n1 = pcnt_now();
    const int64_t t1 = esp_timer_get_time();
    return (uint32_t)((uint64_t)clk_check_count_delta(n1, n0) * 1000000u / (uint64_t)(t1 - t0));
}

static void clkout_pad(const char *what)
{
    gpio_io_config_t io;
    gpio_ll_get_io_config(&GPIO, PIN_CLKOUT, &io);
    ESP_LOGI(TAG, "T6 %s: GPIO%d fun_sel %u, sig_out %u, oe %u, oe from peripheral %u; dbg_clk_ctrl0 0x%08" PRIx32
                  ", dbg_clk_ctrl1 0x%08" PRIx32,
             what, PIN_CLKOUT, (unsigned)io.fun_sel, (unsigned)io.sig_out, (unsigned)io.oe,
             (unsigned)io.oe_ctrl_by_periph, (uint32_t)HP_SYS_CLKRST.dbg_clk_ctrl0.val,
             (uint32_t)HP_SYS_CLKRST.dbg_clk_ctrl1.val);
}

/* The pad drives whenever its GPIO_ENABLE bit is set, whatever the routed signal says. */
static void force_oe(void)
{
    gpio_ll_set_output_enable_ctrl(&GPIO, PIN_CLKOUT, false, false);
    gpio_ll_output_enable(&GPIO, PIN_CLKOUT);
}

static esp_err_t clkout_on(soc_clkout_sig_id_t sig, uint32_t div)
{
    esp_err_t err = esp_clock_output_start(sig, (gpio_num_t)PIN_CLKOUT, &s.clkout);
    if (err == ESP_OK) {
        err = esp_clock_output_set_divider(s.clkout, div);
    }
    if (err == ESP_OK && s.clk_force_oe) {
        force_oe();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "T6: clock output %d on GPIO %d, divider %" PRIu32 ": %s", (int)sig, PIN_CLKOUT, div,
                 esp_err_to_name(err));
    }
    return err;
}

static void clkout_off(void)
{
    if (s.clkout) {
        esp_clock_output_stop(s.clkout);
    }
    s.clkout = NULL;
}

static esp_err_t clkout_start(uint32_t div)
{
    s.clk_force_oe = false;
    esp_err_t err = pcnt_open();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "T6: PCNT on GPIO %d: %s", PIN_CLKOUT_IN, esp_err_to_name(err));
        return err;
    }

    /* check 1 */
    gpio_set_direction((gpio_num_t)PIN_CLKOUT, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)PIN_CLKOUT, 0);
    esp_rom_delay_us(10);
    const int p0 = pcnt_now();
    for (int i = 0; i < CLK_PULSES; i++) {
        gpio_set_level((gpio_num_t)PIN_CLKOUT, 1);
        esp_rom_delay_us(2);
        gpio_set_level((gpio_num_t)PIN_CLKOUT, 0);
        esp_rom_delay_us(2);
    }
    esp_rom_delay_us(10);
    const uint32_t pulses = clk_check_count_delta(pcnt_now(), p0);
    const bool count_ok = pulses == CLK_PULSES;
    gpio_reset_pin((gpio_num_t)PIN_CLKOUT); /* output off again: check 2 starts from ESP-IDF's own set-up */
    ESP_LOG_LEVEL(count_ok ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG,
                  "T6 check 1 (PCNT on %d, jumper 5->32): %d software pulses on GPIO %d, counted %" PRIu32 ": %s",
                  PIN_CLKOUT_IN, CLK_PULSES, PIN_CLKOUT, pulses, count_ok ? "OK" : "FAIL");

    /* check 2 */
    uint32_t xtal = 0;
    uint32_t xtal_forced = 0;
    if (clkout_on(CLKOUT_SIG_XTAL, CLK_XTAL_DIV) == ESP_OK) {
        xtal = measure_hz();
        clkout_pad("check 2 pad (as ESP-IDF sets it)");
        if (xtal < CLK_SEEN_HZ) {
            force_oe();
            xtal_forced = measure_hz();
            s.clk_force_oe = xtal_forced >= CLK_SEEN_HZ;
            clkout_pad("check 2 pad (output enable forced)");
        }
    }
    clkout_off();
    char forced[48] = "";
    if (xtal < CLK_SEEN_HZ) {
        snprintf(forced, sizeof forced, ", %" PRIu32 " Hz with the output enable forced", xtal_forced);
    }
    ESP_LOG_LEVEL(xtal >= CLK_SEEN_HZ || xtal_forced >= CLK_SEEN_HZ ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG,
                  "T6 check 2 (clock output, XTAL / %d, expected %" PRIu32 " Hz): %" PRIu32 " Hz as ESP-IDF sets "
                  "the pad%s",
                  CLK_XTAL_DIV, CLK_XTAL_HZ, xtal, forced);

    /* check 3 */
    err = clkout_on(CLKOUT_SIG_I2S2, CLK_PROBE_DIV);
    if (err != ESP_OK) {
        return err;
    }
    uint32_t probe = measure_hz();
    if (probe < CLK_SEEN_HZ && !s.clk_force_oe) {
        force_oe();
        const uint32_t f = measure_hz();
        if (f >= CLK_SEEN_HZ) {
            s.clk_force_oe = true;
            probe = f;
        }
    }
    clkout_pad("check 3 pad");
    int32_t ppm = 0;
    const int m = tdm_clk_match(probe, CLK_PROBE_DIV, &ppm);
    ESP_LOG_LEVEL(probe >= CLK_SEEN_HZ ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG,
                  "T6 check 3 (CLKOUT_SIG_I2S2 / %d%s): %" PRIu32 " Hz; x%d = %" PRIu64 " Hz = %s %+" PRId32 " ppm "
                  "(%d ms, coarse)",
                  CLK_PROBE_DIV, s.clk_force_oe ? ", output enable forced" : "", probe, CLK_PROBE_DIV,
                  (uint64_t)probe * CLK_PROBE_DIV, m >= 0 ? TDM_CLK_CANDIDATES[m].name : "no known clock", ppm,
                  CLK_MEASURE_MS);

    const bool xtal_seen = xtal >= CLK_SEEN_HZ || xtal_forced >= CLK_SEEN_HZ;
    const char *why = !count_ok ? "the count path fails (jumper 5->32 or PCNT): fix the wiring, checks 2-3 mean nothing"
                      : !xtal_seen ? "no clock-output channel reaches GPIO 5, even with the output forced on (DBG_CH0_CLK, "
                                     "matrix signal 184): the clock output cannot work on this chip with this ESP-IDF"
                      : probe < CLK_SEEN_HZ ? "the clock-output channel works (XTAL counted) but CLKOUT_SIG_I2S2 carries no "
                                              "clock on this chip: no clock-output fallback for the DAC's SCKI; SCKI = bus "
                                              "C's BCLK (ADR-0021 point 4)"
                      : s.clk_force_oe ? "the clock output needs its pad's output enable forced (ESP-IDF leaves it to "
                                         "the debug-clock signal): this image forces it, and I2S2 counts"
                                       : "the clock output works as ESP-IDF sets it up, and I2S2 counts";
    ESP_LOG_LEVEL(probe >= CLK_SEEN_HZ ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG, "T6 diagnosis: %s", why);

    /* the run: the requested divider, counted from the settle */
    err = esp_clock_output_set_divider(s.clkout, div);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "T6: divider %" PRIu32 ": %s", div, esp_err_to_name(err));
        return err;
    }
    s.clk_div = div;
    s.clk_last = pcnt_now();
    s.clk_last_t = esp_timer_get_time();
    ESP_LOGI(TAG, "T6: CLKOUT_SIG_I2S2 / %" PRIu32 " on GPIO %d (P6 15)%s, counted on GPIO %d (P6 25): jumper 5->32",
             div, PIN_CLKOUT, s.clk_force_oe ? " (output enable forced)" : "", PIN_CLKOUT_IN);
    return ESP_OK;
}

static void clkout_stop(void)
{
    if (s.pcnt) {
        if (s.pcnt_on) {
            pcnt_unit_stop(s.pcnt);
            pcnt_unit_disable(s.pcnt);
        }
        if (s.pchan) {
            pcnt_del_channel(s.pchan);
        }
        pcnt_del_unit(s.pcnt);
    }
    clkout_off();
    if (s.clk_force_oe) {
        gpio_reset_pin((gpio_num_t)PIN_CLKOUT); /* the forced output enable outlives esp_clock_output_stop() */
        s.clk_force_oe = false;
    }
    s.pcnt = NULL;
    s.pchan = NULL;
    s.pcnt_on = false;
}

/* Edges since the last reading and the time of this one. */
static bool clk_take(uint32_t *edges, int64_t *t_us)
{
    if (!s.pcnt_on) {
        return false;
    }
    int n = 0;
    vTaskSuspendAll();
    const int64_t t1 = esp_timer_get_time();
    const esp_err_t err = pcnt_unit_get_count(s.pcnt, &n);
    const int64_t t2 = esp_timer_get_time();
    xTaskResumeAll();
    if (err != ESP_OK) {
        return false;
    }
    *edges = clk_check_count_delta(n, s.clk_last);
    s.clk_last = n;
    *t_us = t1 + (t2 - t1) / 2;
    return true;
}

/* ------------------------------------------------------------------------- */
/* T7: the ES8311 and its amplifier                                           */
/* ------------------------------------------------------------------------- */

/* esp_codec_dev's es8311_suspend() (ADR-0021 point 2, research 6.4), in its order. */
static const uint8_t ES8311_SUSPEND[][2] = {
    {0x32, 0x00}, {0x17, 0x00}, {0x0E, 0xFF}, {0x12, 0x02}, {0x14, 0x00}, {0x0D, 0xFA}, {0x15, 0x00}, {0x02, 0x10},
    {0x00, 0x00}, {0x00, 0x1F}, {0x01, 0x30}, {0x01, 0x00}, {0x45, 0x00}, {0x0D, 0xFC}, {0x02, 0x00},
};

/* What must read back afterwards (the registers written after the digital reset, and the chip id). */
static const uint8_t ES8311_EXPECT[][2] = {
    {0x0D, 0xFC}, {0x01, 0x00}, {0x02, 0x00}, {0x45, 0x00}, {0xFD, 0x83}, {0xFE, 0x11},
};
/* Read and logged, not judged: written before the reset of register 0x00. */
static const uint8_t ES8311_INFO[] = {0x32, 0x0E, 0x12};

static esp_err_t codec_open(void)
{
    if (s.codec) {
        return ESP_OK;
    }
    i2c_master_bus_handle_t bus = NULL;
    /* The lookup logs an error when the port is still free (as monitor_out and hub_ui do: silenced). */
    const esp_log_level_t lvl = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    const esp_err_t found = i2c_master_get_bus_handle((i2c_port_num_t)I2C_PORT, &bus);
    esp_log_level_set("i2c.master", lvl);
    if (found != ESP_OK || bus == NULL) {
        const i2c_master_bus_config_t cfg = {
            .i2c_port = I2C_PORT,
            .sda_io_num = (gpio_num_t)I2C_SDA,
            .scl_io_num = (gpio_num_t)I2C_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        const esp_err_t err = i2c_new_master_bus(&cfg, &bus);
        if (err != ESP_OK) {
            return err;
        }
    }
    const i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ES8311_ADDR,
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(bus, &dc, &s.codec);
}

/* GPIO53 low, the suspend sequence, the read-back. A NACK only logs (ADR-0021: never stops the boot). */
static void codec_silence(const char *why)
{
    gpio_set_level((gpio_num_t)PIN_PA_CTRL, 0);
    const gpio_config_t io = {.pin_bit_mask = 1ULL << PIN_PA_CTRL, .mode = GPIO_MODE_INPUT_OUTPUT};
    esp_err_t gerr = gpio_config(&io);
    if (gerr == ESP_OK) {
        gerr = gpio_set_level((gpio_num_t)PIN_PA_CTRL, 0);
    }
    const int pa = gpio_get_level((gpio_num_t)PIN_PA_CTRL);

    const esp_err_t oerr = codec_open();
    int nacks = 0;
    int bad = 0;
    char got[160] = "";
    size_t len = 0;
    if (oerr == ESP_OK) {
        for (size_t i = 0; i < sizeof ES8311_SUSPEND / sizeof ES8311_SUSPEND[0]; i++) {
            if (i2c_master_transmit(s.codec, ES8311_SUSPEND[i], 2, 50) != ESP_OK) {
                nacks++;
            }
        }
        for (size_t i = 0; i < sizeof ES8311_EXPECT / sizeof ES8311_EXPECT[0]; i++) {
            uint8_t v = 0;
            const bool ok = i2c_master_transmit_receive(s.codec, &ES8311_EXPECT[i][0], 1, &v, 1, 50) == ESP_OK;
            if (!ok || v != ES8311_EXPECT[i][1]) {
                bad++;
            }
            len += (size_t)snprintf(got + len, sizeof got - len, "%s%02X=%s%02X", i ? " " : "", ES8311_EXPECT[i][0],
                                    ok ? "" : "nack/", v);
        }
        for (size_t i = 0; i < sizeof ES8311_INFO && len < sizeof got; i++) {
            uint8_t v = 0;
            const bool ok = i2c_master_transmit_receive(s.codec, &ES8311_INFO[i], 1, &v, 1, 50) == ESP_OK;
            len += (size_t)snprintf(got + len, sizeof got - len, " (%02X=%s%02X)", ES8311_INFO[i], ok ? "" : "nack/", v);
        }
    }
    const bool pass = gerr == ESP_OK && pa == 0 && oerr == ESP_OK && nacks == 0 && bad == 0;
    if (pass) {
        ESP_LOGI(TAG, "%sT7 ES8311 silent (%s): PASS: PA_CTRL GPIO%d low (reads %d), suspend sequence written "
                      "(%u registers acknowledged), read back %s", why[0] ? "" : "VERDICT ", why[0] ? why : "tdm t7",
                 PIN_PA_CTRL, pa, (unsigned)(sizeof ES8311_SUSPEND / sizeof ES8311_SUSPEND[0]), got);
    } else {
        ESP_LOGE(TAG, "%sT7 ES8311 silent (%s): FAIL: PA_CTRL GPIO%d %s (reads %d); I2C 0x%02X %s; %d of %u writes "
                      "not acknowledged; read back %s (expected 0D=FC 01=00 02=00 45=00 FD=83 FE=11)",
                 why[0] ? "" : "VERDICT ", why[0] ? why : "tdm t7", PIN_PA_CTRL, esp_err_to_name(gerr), pa,
                 ES8311_ADDR, esp_err_to_name(oerr), nacks, (unsigned)(sizeof ES8311_SUSPEND / sizeof ES8311_SUSPEND[0]),
                 got);
    }
}

/* ------------------------------------------------------------------------- */
/* Statistics                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    tdm_check_counts_t n;
    uint64_t frames; /* the rate's count: received frames, or sent ones on a bus without a receiver */
    int64_t t_us;
    uint32_t ovf;    /* TX underruns (queue overflows) */
    uint32_t timeouts;
    uint32_t handed, skipped, late, checked, sample;
    int32_t margin_min_us, margin_win_us;
} snap_t;

/* window: also restart the 5 s refill margin */
static snap_t snap(unit_t *u, bool window)
{
    snap_t v;
    portENTER_CRITICAL(&u->lock);
    v.n = u->counts;
    v.frames = u->rx ? u->rx_frames : u->tx_frames;
    v.t_us = u->rx ? u->rx_t_us : u->tx_t_us;
    v.ovf = u->tx_ovf;
    v.timeouts = u->rx_timeouts + u->tx_timeouts;
    v.handed = u->handed;
    v.skipped = u->skipped;
    v.late = u->late;
    v.checked = u->checked;
    v.sample = u->sample;
    v.margin_min_us = u->margin_min_us;
    v.margin_win_us = u->margin_win_us;
    if (window) {
        u->margin_win_us = INT32_MAX;
    }
    portEXIT_CRITICAL(&u->lock);
    return v;
}

static int margin_str(char *dst, size_t n, int32_t us)
{
    return us == INT32_MAX ? snprintf(dst, n, "none") : snprintf(dst, n, "%" PRId32 " us", us);
}

static bool rate_of(uint64_t f1, int64_t t1, uint64_t f0, int64_t t0, int32_t *ppm)
{
    *ppm = 0;
    if (t1 <= t0 || f1 <= f0) {
        return false;
    }
    *ppm = clk_check_ppm(f1 - f0, t1 - t0, RATE);
    return true;
}

/* One bus's line; *pass: the 4.0 pass rule for what it has so far. */
static void unit_line(unit_t *u, const char *verdict_prefix, bool *pass)
{
    const snap_t v = snap(u, true);
    char mm[24];
    char mw[24];
    margin_str(mm, sizeof mm, v.margin_min_us);
    margin_str(mw, sizeof mw, v.margin_win_us);
    int32_t ppm = 0;
    int32_t ppm_win = 0;
    const bool measured = rate_of(v.frames, v.t_us, u->base_frames, u->base_t, &ppm);
    const bool win = rate_of(v.frames, v.t_us, u->win_frames, u->win_t, &ppm_win);
    u->win_frames = v.frames;
    u->win_t = v.t_us;
    const uint32_t secs = (uint32_t)((esp_timer_get_time() - s.settle_us) / 1000000);
    const uint32_t mag = ppm < 0 ? (uint32_t)-ppm : (uint32_t)ppm;
    char rate[48];
    if (measured) {
        snprintf(rate, sizeof rate, "%+" PRId32 " ppm (5 s %s%+" PRId32 ")", ppm, win ? "" : "none ", ppm_win);
    } else {
        snprintf(rate, sizeof rate, "not measured (no frames)");
    }
    if (u->rx) {
        /* The checker's own shortfall (skipped, late) is no bus error, but a verdict needs it to have looked. */
        const bool covered = (uint64_t)v.checked * 100u >= (uint64_t)v.handed * CHK_COVER_PCT && v.checked > 0;
        *pass = tdm_check_pass(&v.n, v.ovf, measured, ppm) && v.timeouts == 0 && covered;
        const uint32_t pct = v.handed ? (uint32_t)((uint64_t)v.checked * 100u / v.handed) : 0u;
        ESP_LOG_LEVEL(verdict_prefix[0] && !*pass ? ESP_LOG_ERROR : ESP_LOG_INFO, TAG,
                      "%s%s %s: %s%" PRIu32 " s, %" PRIu64 " frames, bit %" PRIu64 ", slot %" PRIu64 ", low %" PRIu64
                      ", slip %" PRIu64 ", lost %" PRIu32 ", unlocked %" PRIu64 "%s, ovf %" PRIu32 ", timeouts %" PRIu32
                      ", rate %s; checked 1 block in %" PRIu32 ": %" PRIu32 " of %" PRIu32 " (%" PRIu32 " %%%s), late %" PRIu32
                      ", skipped %" PRIu32 "; refill margin min %s (5 s %s)",
                      verdict_prefix, s.case_name, u->label, verdict_prefix[0] ? (*pass ? "PASS after " : "FAIL after ") : "",
                      secs, v.n.frames, v.n.bit_err, v.n.slot_err, v.n.lowbyte_err, v.n.slips, v.n.lock_losses,
                      v.n.unlocked, v.n.locked ? "" : " (NOT LOCKED)", v.ovf, v.timeouts, rate, v.sample, v.checked,
                      v.handed, pct, covered ? "" : ": TOO FEW, the checker did not keep up", v.late, v.skipped, mm, mw);
    } else {
        *pass = measured && mag <= TDM_PAT_PASS_PPM && v.ovf == 0 && v.timeouts == 0;
        ESP_LOG_LEVEL(verdict_prefix[0] && !*pass ? ESP_LOG_ERROR : ESP_LOG_INFO, TAG,
                      "%s%s %s: %s%" PRIu32 " s, sent only (no receiver), ovf %" PRIu32 ", timeouts %" PRIu32
                      ", rate %s; refill margin min %s (5 s %s)",
                      verdict_prefix, s.case_name, u->label, verdict_prefix[0] ? (*pass ? "PASS after " : "FAIL after ") : "",
                      secs, v.ovf, v.timeouts, rate, mm, mw);
    }
}

static void clk_line(const char *verdict_prefix)
{
    uint32_t edges = 0;
    int64_t t = 0;
    if (!clk_take(&edges, &t)) {
        ESP_LOGE(TAG, "%s%s clock out: not counted", verdict_prefix, s.case_name);
        return;
    }
    const int64_t span = t - s.clk_last_t;
    s.clk_last_t = t;
    s.clk_edges += edges;
    const uint64_t hz_win = span > 0 ? (uint64_t)edges * 1000000u / (uint64_t)span : 0;
    const int64_t total_span = t - s.clk_t0;
    const uint64_t hz = total_span > 0 ? (uint64_t)((double)s.clk_edges * 1e6 / (double)total_span + 0.5) : 0;
    int32_t ppm = 0;
    const int i = tdm_clk_match(hz, s.clk_div, &ppm);
    const uint32_t mag = ppm < 0 ? (uint32_t)-ppm : (uint32_t)ppm;
    const bool pass = i >= 0 && mag <= TDM_PAT_PASS_PPM;
    const uint32_t secs = (uint32_t)((esp_timer_get_time() - s.settle_us) / 1000000);
    ESP_LOG_LEVEL(verdict_prefix[0] && !pass ? ESP_LOG_ERROR : ESP_LOG_INFO, TAG,
                  "%s%s clock out /%" PRIu32 " GPIO%d->GPIO%d: %s%" PRIu32 " s, %" PRIu64 " Hz (5 s %" PRIu64
                  " Hz); x%" PRIu32 " = %" PRIu64 " Hz = %s %+" PRId32 " ppm",
                  verdict_prefix, s.case_name, s.clk_div, PIN_CLKOUT, PIN_CLKOUT_IN,
                  verdict_prefix[0] ? (pass ? "PASS after " : "FAIL after ") : "", secs, hz, hz_win, s.clk_div,
                  hz * s.clk_div, i >= 0 ? TDM_CLK_CANDIDATES[i].name : "no known clock (see the T6 checks at the start)",
                  ppm);
}

static const char *in_state(audio_hub_in_state_t st)
{
    switch (st) {
    case HUB_IN_IDLE:
        return "idle";
    case HUB_IN_PREFILL:
        return "prefill";
    case HUB_IN_RUN:
        return "playing";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Where the time goes: esp_cache_msync() and per-task CPU                    */
/* ------------------------------------------------------------------------- */

/* Link-time wrapper (CMakeLists.txt: -Wl,--wrap=esp_cache_msync, this build only): every caller's time in
 * the cache sync, per core, in CPU cycles (the I2S driver calls it per DMA block with PSRAM or cached
 * buffers, inside its interrupt; other drivers, e.g. Ethernet, call it too: T0 is their baseline). */
esp_err_t __real_esp_cache_msync(void *addr, size_t size, int flags);
static uint64_t s_msync_cycles[2];
static uint32_t s_msync_calls[2];

esp_err_t IRAM_ATTR __wrap_esp_cache_msync(void *addr, size_t size, int flags)
{
    const uint32_t t0 = esp_cpu_get_cycle_count();
    const esp_err_t err = __real_esp_cache_msync(addr, size, flags);
    const uint32_t dt = esp_cpu_get_cycle_count() - t0;
    const int core = esp_cpu_get_core_id() & 1;
    const UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR(); /* a task's update can be interrupted by an ISR's */
    s_msync_cycles[core] += dt;
    s_msync_calls[core]++;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return err;
}

static uint64_t s_msync_last_cycles[2];
static uint32_t s_msync_last_calls[2];
static int64_t s_msync_last_t;

static void msync_take(bool print)
{
    uint64_t cyc[2];
    uint32_t calls[2];
    for (int c = 0; c < 2; c++) {
        /* 64 bits on a 32-bit core, written by either core: read until two readings agree */
        do {
            cyc[c] = *(volatile uint64_t *)&s_msync_cycles[c];
            calls[c] = *(volatile uint32_t *)&s_msync_calls[c];
        } while (cyc[c] != *(volatile uint64_t *)&s_msync_cycles[c]);
    }
    const int64_t now = esp_timer_get_time();
    const int64_t span = now - s_msync_last_t;
    if (print && s_msync_last_t != 0 && span > 0) {
        uint32_t mhz = 0;
        esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &mhz);
        mhz = mhz ? mhz / 1000000u : 360u;
        char part[2][80];
        for (int c = 0; c < 2; c++) {
            const uint64_t us = (cyc[c] - s_msync_last_cycles[c]) / mhz;
            const uint32_t n = calls[c] - s_msync_last_calls[c];
            const uint64_t per_s = us * 1000000u / (uint64_t)span;
            snprintf(part[c], sizeof part[c], "core %d %" PRIu32 " calls/s, %" PRIu64 " us/s (%" PRIu64 ".%" PRIu64
                                              " %%), %" PRIu64 " us a call",
                     c, (uint32_t)((uint64_t)n * 1000000u / (uint64_t)span), per_s, per_s / 10000u, (per_s / 1000u) % 10u,
                     n ? us / n : 0u);
        }
        ESP_LOGI(TAG, "%s msync (esp_cache_msync, every caller, inside the interrupts too): %s; %s", s.case_name, part[0],
                 part[1]);
    }
    for (int c = 0; c < 2; c++) {
        s_msync_last_cycles[c] = cyc[c];
        s_msync_last_calls[c] = calls[c];
    }
    s_msync_last_t = now;
}

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#define CPU_TASKS_MAX 48
typedef struct {
    UBaseType_t num;
    configRUN_TIME_COUNTER_TYPE rt;
} cpu_prev_t;
typedef struct {
    char name[configMAX_TASK_NAME_LEN];
    int core;          /* 0, 1, or 2 = not pinned */
    UBaseType_t prio;
    uint32_t count;    /* tasks of this name on this core */
    uint64_t delta;
} cpu_group_t;

static TaskStatus_t *s_ts;
static cpu_prev_t s_cpu_prev[CPU_TASKS_MAX];
static int s_cpu_nprev;
static configRUN_TIME_COUNTER_TYPE s_cpu_prev_total;
static cpu_group_t s_cpu_groups[CPU_TASKS_MAX];

/* Per task since the last call, grouped by name and core, one line per core (and one for unpinned
 * tasks), the largest first. FreeRTOS counts an interrupt's time in the task it interrupted: IDLEn's
 * share is the core's idle time minus the interrupts that came while it idled. */
static void cpu_take(bool print)
{
    if (s_ts == NULL) {
        s_ts = heap_caps_malloc(sizeof(TaskStatus_t) * CPU_TASKS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_ts == NULL) {
            return;
        }
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t n = uxTaskGetSystemState(s_ts, CPU_TASKS_MAX, &total);
    if (n == 0) {
        ESP_LOGW(TAG, "cpu: more than %d tasks, no CPU line", CPU_TASKS_MAX);
        return;
    }
    const uint64_t span = (uint64_t)(total - s_cpu_prev_total);
    int ng = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (int j = 0; j < s_cpu_nprev; j++) {
            if (s_cpu_prev[j].num == s_ts[i].xTaskNumber) {
                prev = s_cpu_prev[j].rt;
                break;
            }
        }
        const uint64_t d = (uint64_t)(s_ts[i].ulRunTimeCounter - prev);
        const BaseType_t pin = xTaskGetCoreID(s_ts[i].xHandle);
        const int core = (pin == 0 || pin == 1) ? (int)pin : 2;
        int g = 0;
        while (g < ng && !(s_cpu_groups[g].core == core && strcmp(s_cpu_groups[g].name, s_ts[i].pcTaskName) == 0)) {
            g++;
        }
        if (g == ng) {
            ng++;
            snprintf(s_cpu_groups[g].name, sizeof s_cpu_groups[g].name, "%s", s_ts[i].pcTaskName);
            s_cpu_groups[g].core = core;
            s_cpu_groups[g].prio = s_ts[i].uxBasePriority;
            s_cpu_groups[g].count = 0;
            s_cpu_groups[g].delta = 0;
        }
        s_cpu_groups[g].count++;
        s_cpu_groups[g].delta += d;
    }
    for (UBaseType_t i = 0; i < n; i++) {
        s_cpu_prev[i].num = s_ts[i].xTaskNumber;
        s_cpu_prev[i].rt = s_ts[i].ulRunTimeCounter;
    }
    s_cpu_nprev = (int)n;
    s_cpu_prev_total = total;
    if (!print || span == 0) {
        return;
    }
    for (int core = 0; core < 3; core++) {
        char line[400];
        size_t len = 0;
        uint64_t idle = 0;
        uint64_t rest = 0;
        uint64_t busy = 0;
        bool any = false;
        /* the largest first: a selection over the few groups */
        bool done[CPU_TASKS_MAX] = {false};
        for (;;) {
            int best = -1;
            for (int g = 0; g < ng; g++) {
                if (!done[g] && s_cpu_groups[g].core == core &&
                    (best < 0 || s_cpu_groups[g].delta > s_cpu_groups[best].delta)) {
                    best = g;
                }
            }
            if (best < 0) {
                break;
            }
            done[best] = true;
            any = true;
            const cpu_group_t *gr = &s_cpu_groups[best];
            const uint32_t pm = (uint32_t)(gr->delta * 1000u / span); /* per mille of one core */
            if (strncmp(gr->name, "IDLE", 4) == 0) {
                idle += gr->delta;
                continue;
            }
            busy += gr->delta;
            if (pm < 5 || len >= sizeof line - 48) {
                rest += gr->delta;
                continue;
            }
            char cnt[16] = "";
            if (gr->count > 1) {
                snprintf(cnt, sizeof cnt, " x%" PRIu32, gr->count);
            }
            len += (size_t)snprintf(line + len, sizeof line - len, "%s%s/%u%s %" PRIu32 ".%" PRIu32, len ? ", " : "",
                                    gr->name, (unsigned)gr->prio, cnt, pm / 10u, pm % 10u);
        }
        if (!any) {
            continue;
        }
        const uint32_t rp = (uint32_t)(rest * 1000u / span);
        if (core < 2) {
            const uint32_t ip = (uint32_t)(idle * 1000u / span);
            const uint32_t bp = (uint32_t)(busy * 1000u / span);
            ESP_LOGI(TAG, "%s cpu %d over %" PRIu64 " ms: busy %" PRIu32 ".%" PRIu32 " %%, idle %" PRIu32 ".%" PRIu32
                          " %% (%%, task/priority): %s; the rest %" PRIu32 ".%" PRIu32,
                     s.case_name, core, span / 1000u, bp / 10u, bp % 10u, ip / 10u, ip % 10u, line, rp / 10u, rp % 10u);
        } else {
            ESP_LOGI(TAG, "%s cpu not pinned (%% of one core): %s; the rest %" PRIu32 ".%" PRIu32, s.case_name, line,
                     rp / 10u, rp % 10u);
        }
    }
}
#else
static void cpu_take(bool print)
{
    if (print) {
        ESP_LOGW(TAG, "%s cpu: no per-task CPU in this build (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS off)",
                 s.case_name);
    }
}
#endif

static void stats_lines(const char *verdict_prefix)
{
    for (int i = 0; i < s.nu; i++) {
        bool pass = false;
        unit_line(s.u[i], verdict_prefix, &pass);
    }
    if (s.pcnt_on) {
        clk_line(verdict_prefix);
    }
    audio_hub_stats_t st;
    audio_hub_get_stats(&st);
    ESP_LOGI(TAG, "%s hub load: USB %s, %" PRIu32 " blocks, block max %" PRIu32 " us, underruns %" PRIu32
                  ", FIFO %" PRIu32 " us",
             s.case_name, in_state(st.state), st.blocks, st.block_us_max, st.underruns, st.fifo_us);
    cpu_take(true);
    msync_take(true);
}

static void settle(int64_t now)
{
    for (int i = 0; i < s.nu; i++) {
        unit_t *u = s.u[i];
        portENTER_CRITICAL(&u->lock);
        u->reset_req = true;
        u->base_frames = u->rx ? u->rx_frames : u->tx_frames;
        u->base_t = u->rx ? u->rx_t_us : u->tx_t_us;
        u->win_frames = u->base_frames;
        u->win_t = u->base_t;
        u->handed = 0;
        u->skipped = 0;
        u->late = 0;
        u->checked = 0;
        u->margin_min_us = INT32_MAX; /* the start-up's own (preload, first blocks) do not count */
        u->margin_win_us = INT32_MAX;
        portEXIT_CRITICAL(&u->lock);
    }
    cpu_take(false);
    msync_take(false);
    if (s.pcnt_on) {
        uint32_t edges;
        int64_t t;
        if (clk_take(&edges, &t)) {
            s.clk_t0 = t;
            s.clk_last_t = t;
            s.clk_edges = 0;
        }
    }
    s.settled = true;
    s.settle_us = now;
    s.next_stats_us = now + (int64_t)STATS_MS * 1000;
    ESP_LOGI(TAG, "%s: settled after %d ms, counting from now; a line every %d s, the verdict after %u s", s.case_name,
             SETTLE_MS, STATS_MS / 1000, TDM_PAT_PASS_S);
}

static void main_stack_log(const char *when)
{
    ESP_LOG_LEVEL(s.main_free < STACK_WARN ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                  "main task stack: %u of %d bytes never used %s (bench check)", (unsigned)s.main_free,
                  CONFIG_ESP_MAIN_TASK_STACK_SIZE, when);
}

/* Mutex held (the test tasks stay alive): every stack of the test, as bytes never used since its start. */
static void stacks_line(void)
{
    UBaseType_t tx = TEST_STACK, chk = TEST_STACK;
    for (int i = 0; i < s.tasks; i++) {
        const UBaseType_t f = uxTaskGetStackHighWaterMark(s.task_h[i]);
        UBaseType_t *m = strcmp(pcTaskGetName(s.task_h[i]), "tdm_tx") == 0 ? &tx : &chk;
        *m = f < *m ? f : *m;
        s.test_free = f < s.test_free ? f : s.test_free;
    }
    const UBaseType_t mon = uxTaskGetStackHighWaterMark(s.mon_h);
    const UBaseType_t con = s.con_h ? uxTaskGetStackHighWaterMark(s.con_h) : CON_STACK;
    const UBaseType_t low = MIN(MIN(MIN(tx, chk), MIN(mon, con)), MIN(s.main_free, s.test_free));
    ESP_LOG_LEVEL(low < STACK_WARN ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                  "%s stacks, bytes never used: main %u of %d, tdm_tx %u and tdm_chk %u of %d (all cases %u), "
                  "tdm_mon %u of %d, tdm_con %u of %d%s",
                  s.case_name, (unsigned)s.main_free, CONFIG_ESP_MAIN_TASK_STACK_SIZE, (unsigned)tx, (unsigned)chk,
                  TEST_STACK, (unsigned)s.test_free, (unsigned)mon, MON_STACK, (unsigned)con, CON_STACK,
                  low < STACK_WARN ? " - LOW, report it" : "");
}

static void mon_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(250));
        const UBaseType_t main_free = uxTaskGetStackHighWaterMark(s.main_task);
        if (main_free < s.main_free) {
            s.main_free = main_free;
            main_stack_log("since boot");
        }
        xSemaphoreTake(s.mutex, portMAX_DELAY);
        const int64_t now = esp_timer_get_time();
        if (s.active) {
            if (!s.settled && now - s.start_us >= (int64_t)SETTLE_MS * 1000) {
                settle(now);
            } else if (s.settled && now >= s.next_stats_us) {
                s.next_stats_us += (int64_t)STATS_MS * 1000;
                const bool verdict = !s.verdict_done && now - s.settle_us >= (int64_t)TDM_PAT_PASS_S * 1000000;
                stats_lines(verdict ? "VERDICT " : "");
                if (verdict) {
                    stacks_line();
                }
                s.verdict_done = s.verdict_done || verdict;
            }
        }
        xSemaphoreGive(s.mutex);
    }
}

/* ------------------------------------------------------------------------- */
/* Cases                                                                      */
/* ------------------------------------------------------------------------- */

/* Mutex held. */
static void case_stop(bool summary)
{
    if (!s.active) {
        return;
    }
    if (summary && s.settled) {
        const int64_t ran = esp_timer_get_time() - s.settle_us;
        stats_lines("");
        stacks_line();
        if (!s.verdict_done && ran < (int64_t)TDM_PAT_PASS_S * 1000000) {
            ESP_LOGW(TAG, "%s stopped after %" PRId64 " s: no verdict (it needs %u s)", s.case_name, ran / 1000000,
                     TDM_PAT_PASS_S);
        }
    }
    s.stop = true;
    for (int i = 0; i < s.tasks; i++) {
        if (xSemaphoreTake(s.done, pdMS_TO_TICKS(2000)) != pdTRUE) {
            ESP_LOGE(TAG, "a test task did not end: restart the hub before the next case");
            break;
        }
    }
    clkout_stop();
    for (int i = 0; i < s.nchans; i++) {
        if (s.chans[i].enabled) {
            i2s_channel_disable(s.chans[i].h);
        }
    }
    for (int i = 0; i < s.nchans; i++) {
        i2s_del_channel(s.chans[i].h);
    }
    ESP_LOGI(TAG, "%s stopped", s.case_name);
    mem_line("after the case");
    s.nchans = 0;
    s.nu = 0;
    s.tasks = 0;
    s.active = false;
    s.stop = false;
}

static void log_apll(void)
{
    uint32_t hz = 0;
    if (esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_APLL, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &hz) == ESP_OK) {
        ESP_LOGI(TAG, "%s: APLL %" PRIu32 " Hz (expected 98304000)", s.case_name, hz);
    }
}

/* The jumpers of the cases, probed with plain GPIO before a case starts (all test pins are free then):
 * the driven pin high with the other one pulled down, then low with it pulled up; a jumper is there when
 * the other pin follows both (also right on 32/33, which have the board's 2.2 k pull-ups). */
typedef struct {
    int out, in;
    const char *name;
} jumper_t;

enum { J_A, J_B, J_C, J_T5_BCLK, J_T5_WS, J_T5_DATA, J_CLK, J_COUNT };

static const jumper_t JUMPERS[J_COUNT] = {
    [J_A] = {22, 23, "22->23 (P6 11->8)"},       [J_B] = {4, 33, "4->33 (P6 17->30)"},
    [J_C] = {6, 32, "6->32 (P6 16->25)"},        [J_T5_BCLK] = {20, 2, "20->2 (P6 14->22)"},
    [J_T5_WS] = {21, 3, "21->3 (P6 12->20)"},    [J_T5_DATA] = {22, 4, "22->4 (P6 11->17)"},
    [J_CLK] = {5, 32, "5->32 (P6 15->25)"},
};

#define JB(j) (1u << (j))
#define J_T5  (JB(J_T5_BCLK) | JB(J_T5_WS) | JB(J_T5_DATA))

/* Per case: the jumpers it needs, and the ones that would join two outputs while it runs (T4: buses
 * A and B both drive their pins; T6: bus C's DOUT 6 and the clock output 5 both reach 32). */
static const struct {
    uint32_t need, harm;
} CASE_JUMPERS[7] = {
    [1] = {JB(J_A), 0},
    [2] = {JB(J_B), 0},
    [3] = {JB(J_C), 0},
    [4] = {JB(J_A) | JB(J_B) | JB(J_C), J_T5},
    [5] = {J_T5, 0},
    [6] = {JB(J_CLK), JB(J_C)},
};

static bool probe_jumper(const jumper_t *j)
{
    const gpio_num_t o = (gpio_num_t)j->out;
    const gpio_num_t i = (gpio_num_t)j->in;
    gpio_reset_pin(o);
    gpio_reset_pin(i);
    gpio_set_direction(o, GPIO_MODE_OUTPUT);
    gpio_set_direction(i, GPIO_MODE_INPUT);
    gpio_set_level(o, 1);
    gpio_set_pull_mode(i, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(50);
    const int hi = gpio_get_level(i);
    gpio_set_level(o, 0);
    gpio_set_pull_mode(i, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(50);
    const int lo = gpio_get_level(i);
    gpio_reset_pin(o);
    gpio_reset_pin(i);
    return hi == 1 && lo == 0;
}

/* False when a jumper would join two outputs in case k (the case must not start). */
static bool jumpers_ok(int k)
{
    uint32_t found = 0;
    char list[160] = "";
    size_t len = 0;
    for (int j = 0; j < J_COUNT; j++) {
        if (probe_jumper(&JUMPERS[j])) {
            found |= JB(j);
        }
        if ((found & JB(j)) && len < sizeof list) {
            len +=(size_t)snprintf(list + len, sizeof list - len, "%s%s", len ? ", " : "", JUMPERS[j].name);
        }
    }
    ESP_LOGI(TAG, "T%d jumpers found: %s", k, found ? list : "none");
    const uint32_t harm = found & CASE_JUMPERS[k].harm;
    const uint32_t missing = CASE_JUMPERS[k].need & ~found;
    for (int j = 0; j < J_COUNT; j++) {
        if (harm & JB(j)) {
            ESP_LOGE(TAG, "T%d NOT STARTED: jumper %s would join two outputs in this case - remove it", k,
                     JUMPERS[j].name);
        } else if (missing & JB(j)) {
            ESP_LOGW(TAG, "T%d: jumper %s not found - the case runs, but expect it to fail", k, JUMPERS[j].name);
        }
    }
    return harm == 0;
}

/* Mutex held. arg: T5 the ratio (default 8), T6 the divider (default 4); 0 = default. internal: the TX DMA
 * buffers in internal RAM (else PSRAM), then arg = descriptors (default 2) and arg2 = frames each (default
 * 120) for T1-T4. */
static void case_start(int k, long arg, long arg2, bool internal)
{
    if (k == 7) {
        codec_silence("");
        return;
    }
    uint32_t ratio = 8;
    uint32_t div = 4;
    uint32_t idesc = INT_DESC;
    uint32_t iframes = INT_FRAMES;
    if (internal && (k == 0 || k > 4)) {
        ESP_LOGE(TAG, "T%d: \"int\" is for T1-T4", k);
        return;
    }
    if (internal) {
        idesc = arg ? (uint32_t)arg : INT_DESC;
        iframes = arg2 ? (uint32_t)arg2 : INT_FRAMES;
        if (arg < 0 || arg2 < 0 || idesc < 2 || idesc > INT_DESC_MAX || iframes < INT_FRAMES_STEP ||
            iframes > INT_FRAMES_MAX || iframes % INT_FRAMES_STEP != 0) {
            ESP_LOGE(TAG, "T%d int %ld %ld: descriptors 2..%d, frames %d..%d in steps of %d (whole cache lines)", k, arg,
                     arg2, INT_DESC_MAX, INT_FRAMES_STEP, INT_FRAMES_MAX - INT_FRAMES_MAX % INT_FRAMES_STEP,
                     INT_FRAMES_STEP);
            return;
        }
    }
    if (k == 5 && arg != 0) {
        if (arg < 3 || arg > 8) {
            ESP_LOGE(TAG, "T5 ratio %ld: 3..8 (8 = an S31 at 6.144 MHz in the TRM rule)", arg);
            return;
        }
        ratio = (uint32_t)arg;
    }
    if (k == 6 && arg != 0) {
        if (arg < 2 || arg > 255) {
            ESP_LOGE(TAG, "T6 divider %ld: 2..255 (the runbook uses 4, then 2)", arg);
            return;
        }
        div = (uint32_t)arg;
    }
    case_stop(true);
    if (k != 0 && !jumpers_ok(k)) {
        return;
    }
    snprintf(s.case_name, sizeof s.case_name, "T%d", k);
    s.case_no = k;
    s.active = true;
    s.start_us = esp_timer_get_time();
    s.settled = false;
    s.verdict_done = false;
    s.stop = false;
    s.nu = 0;
    s.nchans = 0;
    s.tasks = 0;
    s.clk_edges = 0;
    s.tx_internal = internal;
    s.int_desc = idesc;
    s.int_frames = iframes;
    if (k == 0) {
        ESP_LOGI(TAG, "T0 starting: no TDM bus, the hub's own load (baseline for the CPU and msync lines)");
    } else if (internal) {
        ESP_LOGI(TAG, "T%d starting (TX DMA in internal RAM, %" PRIu32 " x %" PRIu32 " frames = %" PRIu32 " us ahead; RX in "
                      "PSRAM)", k, idesc, iframes, idesc * iframes * 1000000u / RATE);
    } else {
        ESP_LOGI(TAG, "T%d starting (TX and RX DMA in PSRAM)", k);
    }
    mem_line("before the case");
    esp_err_t err = ESP_OK;
    switch (k) {
    case 0:
        break;
    case 1:
        err = loop_unit(&BUS_A, false);
        break;
    case 2:
        err = loop_unit(&BUS_B, false);
        break;
    case 3:
        err = loop_unit(&BUS_C, false);
        break;
    case 4: /* bus C first: the first channel sets the APLL */
        err = loop_unit(&BUS_C, false);
        if (err == ESP_OK) {
            err = loop_unit(&BUS_A, false);
        }
        if (err == ESP_OK) {
            err = loop_unit(&BUS_B, false);
        }
        break;
    case 5:
        err = slave_unit(ratio);
        break;
    case 6:
        err = loop_unit(&BUS_C, true);
        if (err == ESP_OK) {
            err = clkout_start(div);
        }
        break;
    default:
        err = ESP_ERR_INVALID_ARG;
        break;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "VERDICT T%d FAIL: start failed: %s (the driver's error line above says why)", k,
                 esp_err_to_name(err));
        mem_line("at the failure");
        case_stop(false);
        return;
    }
    log_apll();
    mem_line("with the case running");
}

/* ------------------------------------------------------------------------- */
/* Console                                                                    */
/* ------------------------------------------------------------------------- */

static void help(void)
{
    ESP_LOGI(TAG, "commands (UART console, Enter ends a line): tdm t0 (no bus: the baseline) | t1 | t2 | t3 | t4 | "
                  "t5 [ratio 3-8, default 8] | t6 [divider 2-255, default 4] | t7 | check N (1 RX block in N; 0 = the "
                  "default: T4 %d, else 1) | stats | mem | stop | help. \"int [desc] [frames]\" after t1-t4: TX DMA in "
                  "internal RAM, default 2 x 120 frames (else PSRAM, 15 ms). A new case stops the running one; t7 "
                  "runs beside it. Runbook docs/runbooks/tdm-bus-test.md",
             SAMPLE_T4);
}

static void command(char *line)
{
    char *argv[6];
    int argc = 0;
    for (char *p = line; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    for (char *tok = strtok(line, " \t"); tok && argc < 6; tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    int i = (argc > 0 && strcmp(argv[0], "tdm") == 0) ? 1 : 0;
    if (i >= argc) {
        help();
        return;
    }
    const char *c = argv[i];
    long nums[2] = {0, 0};
    int nn = 0;
    bool internal = false;
    for (int j = i + 1; j < argc; j++) {
        if (strcmp(argv[j], "int") == 0) {
            internal = true;
        } else if (nn < 2) {
            nums[nn++] = strtol(argv[j], NULL, 10);
        }
    }
    xSemaphoreTake(s.mutex, portMAX_DELAY);
    if (strcmp(c, "stop") == 0) {
        if (!s.active) {
            ESP_LOGI(TAG, "no case running");
        }
        case_stop(true);
    } else if (strcmp(c, "mem") == 0) {
        mem_line("now");
        heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);
    } else if (strcmp(c, "stats") == 0) {
        if (s.active && s.settled) {
            stats_lines("");
            stacks_line();
        } else {
            ESP_LOGI(TAG, "no case running (or still settling)");
        }
    } else if (strcmp(c, "check") == 0) {
        if (nums[0] < 0 || nums[0] > 64) {
            ESP_LOGE(TAG, "check %ld: 1..64 (1 RX block in N checked; 0 = each case's default: T4 %d, else 1)", nums[0],
                     SAMPLE_T4);
        } else {
            s.sample_cmd = (uint32_t)nums[0];
            for (int k = 0; s.active && k < s.nu; k++) {
                portENTER_CRITICAL(&s.u[k]->lock);
                s.u[k]->sample = s.sample_cmd ? s.sample_cmd : (s.case_no == 4 ? SAMPLE_T4 : 1u);
                portEXIT_CRITICAL(&s.u[k]->lock);
            }
            ESP_LOGI(TAG, "the checker takes 1 RX block in %ld from now on (0 = each case's default)", nums[0]);
        }
    } else if (c[0] == 't' && c[1] >= '0' && c[1] <= '7' && c[2] == '\0') {
        case_start(c[1] - '0', nums[0], nums[1], internal);
    } else {
        ESP_LOGW(TAG, "unknown command \"%s\"", c);
        help();
    }
    xSemaphoreGive(s.mutex);
}

#ifdef CONFIG_ESP_CONSOLE_UART_NUM
static void console_task(void *arg)
{
    const uart_port_t port = (uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM;
    const esp_err_t err = uart_driver_install(port, 512, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART%d console input: %s - only the boot case (CONFIG_AUDIO_HUB_TDMTEST_BOOT_CASE) runs",
                 (int)port, esp_err_to_name(err));
        s.con_h = NULL; /* the stacks line skips it */
        vTaskDelete(NULL);
        return;
    }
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
                command(line);
                len = 0;
            }
        } else if (len < sizeof line - 1 && ch >= ' ') {
            line[len++] = (char)ch;
        }
    }
}
#endif

esp_err_t tdm_test_start(void)
{
    s.mutex = xSemaphoreCreateMutex();
    s.done = xSemaphoreCreateCounting(2 * UNITS, 0);
    if (s.mutex == NULL || s.done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGW(TAG, "TDM BUS TEST BUILD (Test 3.1a, ADR-0021; bench only, no show): no S31 buses, the control links "
                  "have no pins, no local monitor output");
    /* Called from hub_app's start sequence on task main, after the microSD start-up and usb_audio_start();
     * tdm_mon logs the main stack again whenever it shrinks (the front ends start after audio_hub). */
    s.main_task = xTaskGetCurrentTaskHandle();
    s.main_free = uxTaskGetStackHighWaterMark(s.main_task);
    s.test_free = TEST_STACK;
    main_stack_log("after the microSD start-up");
    mem_line("at boot (the hub's front ends start after this)");
    codec_silence("boot");
    ESP_LOGI(TAG, "layout: channels and DMA interrupts on core %d, TX refill core %d priority %d; checker core %d "
                  "priority %d (in place, 1 block in N); console and stats core %d priorities %d/%d (idle time)",
             CORE_RT, CORE_RT, PRIO_TX, CORE_CHK, PRIO_CHK, CORE_RT, PRIO_CON, PRIO_MON);
    if (xTaskCreatePinnedToCore(mon_task, "tdm_mon", MON_STACK, NULL, PRIO_MON, &s.mon_h, CORE_RT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_ESP_CONSOLE_UART_NUM
    if (xTaskCreatePinnedToCore(console_task, "tdm_con", CON_STACK, NULL, PRIO_CON, &s.con_h, CORE_RT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
#else
    ESP_LOGW(TAG, "no UART console in this build: only the boot case (CONFIG_AUDIO_HUB_TDMTEST_BOOT_CASE) runs");
#endif
    help();
#if CONFIG_AUDIO_HUB_TDMTEST_BOOT_CASE > 0
    xSemaphoreTake(s.mutex, portMAX_DELAY);
    case_start(CONFIG_AUDIO_HUB_TDMTEST_BOOT_CASE, 0, 0, false);
    xSemaphoreGive(s.mutex);
#endif
    return ESP_OK;
}

#else /* !CONFIG_AUDIO_HUB_TDMTEST */

esp_err_t tdm_test_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
