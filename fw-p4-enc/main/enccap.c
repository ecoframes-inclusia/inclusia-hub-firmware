/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The encoder kit's Opus capacity on its own (variant enccap; 2026-10-25, p4-enc round 3).
 *
 * The question: how many of the hub's phone streams can the second P4 encode when it does nothing else (ADR-0032's
 * P4 B)? The hub measured 1.6-2.3 ms per encode on core 1 and much more on core 0 under its audio path
 * (docs/research/integ-measurements-index.md rows 12, 17, 19, 20); here there is no audio path, no Ethernet and no
 * SPI link: only N encoders and one 20 ms period.
 *
 * - The link pins (GPIO 2, 3, 4, 32, 33) are set as inputs without pulls and never driven: the jumpers to the hub
 *   may stay on (the hub's enctest image leaves them alone too).
 * - The sound: 10 s of a generated test signal (enccap_signal.c: speech-like syllables over a chord pad), made in
 *   PSRAM at boot. Encoder k starts at frame k * 500 / 16 of it and moves one frame per period, wrapping. Real sound
 *   costs about 1.8x silence; on a PC this signal costs libopus within about 10 % of the film clip the bench used
 *   until 2026-12-17, so compare numbers across that date with care.
 * - The encoders: libopus's own API from the prebuilt libesp_audio_codec.a (as the hub's PREM ladder), so this
 *   code places each state (PSRAM; internal RAM where it fits with ENC_CAP_STATES_INTERNAL) and sets the
 *   complexity per point. The settings are the hub's phone streams (net_mcast.c opus_open()): 48 kHz mono, 20 ms
 *   frames, the AUDIO application, CBR, no FEC, no DTX, and the "music" signal hint esp_opus_enc sets.
 * - The schedule: one esp_timer every 20 ms notifies two encoder tasks, one pinned per core, each with half of the
 *   N encoders (encoder k on core k % 2). A period's time on a core runs from the period's nominal start to the
 *   end of that core's last encode. Late frames: every encode of a period that ended after the next period's
 *   start, plus every encode of a period the task skipped because it was still busy.
 * - A point: N x bitrate x complexity, WARMUP_S unmeasured, then POINT_S measured; one ENC_CAP line per point. It
 *   fits when, on each core, late = 0 and the period p99 < 17 ms (and no encode failed). The boot sweep: N 4, 8,
 *   12, 14, 16 x 64 / 96 / 128 kbit/s x complexity 0 and 1 (and 2 at 128k), then the summary tables. The console:
 *   "cap N kbps cx [s]" runs one point, "sweep" the sweep again, "table" prints the tables.
 */
#include "enccap.h"
#include "enccap_signal.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_bit_defs.h"
#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_ENC_ROLE_CAP

static const char *TAG = "enccap";

/* libopus, exported by libesp_audio_codec.a (esp_opus_enc.c wraps it); the hub's PREM ladder declares the same. */
typedef struct OpusEncoder OpusEncoder;
int opus_encoder_get_size(int channels);
int opus_encoder_init(OpusEncoder *st, int32_t fs, int channels, int application);
int opus_encoder_ctl(OpusEncoder *st, int request, ...);
int32_t opus_encode(OpusEncoder *st, const int16_t *pcm, int frame_size, unsigned char *data, int32_t max_data_bytes);
#define OPUS_APPLICATION_AUDIO 2049
#define OPUS_SET_BITRATE       4002
#define OPUS_SET_VBR           4006
#define OPUS_SET_COMPLEXITY    4010
#define OPUS_SET_INBAND_FEC    4012
#define OPUS_SET_DTX           4016
#define OPUS_SET_SIGNAL        4024
#define OPUS_SIGNAL_MUSIC      3002

#define RATE        48000
#define FRAME       960      /* 20 ms at 48 kHz */
#define PERIOD_US   20000
#define FIT_P99_US  17000    /* the pass rule: period p99 under 17 ms on each core */
#define MAX_N       16
#define PKT_MAX     1276     /* Opus's largest packet; 128 kbit/s CBR takes 320 B */
#define BINS        2048
#define ENC_BIN_US  10       /* encode histogram: 10 us bins, 20.48 ms */
#define PER_BIN_US  20       /* period histogram: 20 us bins, 40.96 ms */
#define STACK       32768
#define CLIP_FRAMES 500      /* 10 s of test signal */
#define PERIODS_S   (1000000 / PERIOD_US)

typedef struct {
    uint8_t n;
    uint16_t kbps;
    uint8_t cx;
    uint16_t seconds;
} point_t;

static const uint8_t SWEEP_N[] = {4, 8, 12, 14, 16};
static const struct {
    uint16_t kbps;
    uint8_t cx;
} SWEEP_MODE[] = {{64, 0}, {64, 1}, {96, 0}, {96, 1}, {128, 0}, {128, 1}, {128, 2}};
#define N_COLS  (sizeof SWEEP_N / sizeof SWEEP_N[0])
#define N_MODES (sizeof SWEEP_MODE / sizeof SWEEP_MODE[0])

typedef struct {
    uint32_t enc_n, enc_err, enc_max, per_n, per_max, late, skipped;
    uint64_t enc_sum, per_sum;
    uint32_t enc_hist[BINS];
    uint32_t per_hist[BINS];
} cstats_t;

typedef struct {
    int core;
    TaskHandle_t task;
    unsigned n;
    OpusEncoder *st[MAX_N / 2];
    uint16_t frame[MAX_N / 2]; /* the clip frame of the next encode */
    unsigned n_internal;
    uint32_t tick;             /* periods this task was given in the point (notifications) */
    atomic_bool waiting;
    uint8_t pkt[PKT_MAX];
    cstats_t s;
} worker_t;

typedef struct {
    bool run, fits, nomem;
    uint32_t per_p99;  /* the worse core's */
    uint32_t enc_avg;  /* the worse core's */
    uint32_t late;     /* both cores */
} cell_t;

typedef struct {
    bool sweep;
    point_t pt;
} req_t;

static worker_t s_w[2];
static cell_t s_cells[N_MODES][N_COLS];
static const int16_t *s_clip;
static uint32_t s_clip_frames;
static uint32_t s_mhz;
static uint16_t s_chip_rev;       /* major * 100 + minor */
static int s_state_size;
static esp_timer_handle_t s_timer;
static QueueHandle_t s_req;
static atomic_bool s_busy;
static atomic_bool s_run;
static atomic_uint_fast32_t s_tick;
static uint32_t s_from, s_until; /* measured periods: s_from < tick <= s_until */
static int64_t s_t0;              /* nominal start of period 1 */

static void hist_add(uint32_t *hist, uint32_t us, uint32_t bin_us)
{
    uint32_t b = us / bin_us;
    hist[b < BINS ? b : BINS - 1]++;
}

/* The upper edge of the bin holding the p99 sample; the max when that is the overflow bin. */
static uint32_t hist_p99(const uint32_t *hist, uint32_t n, uint32_t bin_us, uint32_t max)
{
    if (n == 0) {
        return 0;
    }
    const uint32_t want = n - n / 100; /* ceil(0.99 n) for n >= 100; n for fewer */
    uint32_t sum = 0;
    for (uint32_t b = 0; b < BINS - 1; b++) {
        sum += hist[b];
        if (sum >= want) {
            const uint32_t edge = (b + 1) * bin_us;
            return edge < max ? edge : max;
        }
    }
    return max;
}

static void tick_cb(void *arg)
{
    (void)arg;
    const uint32_t k = (uint32_t)atomic_fetch_add(&s_tick, 1) + 1;
    if (k <= s_until) {
        xTaskNotifyGive(s_w[0].task);
        xTaskNotifyGive(s_w[1].task);
    }
}

static void worker_task(void *arg)
{
    worker_t *w = arg;
    for (;;) {
        atomic_store(&w->waiting, true);
        const uint32_t got = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        atomic_store(&w->waiting, false);
        if (!atomic_load(&s_run)) {
            continue;
        }
        w->tick += got;
        const int64_t start = s_t0 + (int64_t)(w->tick - 1) * PERIOD_US;
        const bool count = w->tick > s_from && w->tick <= s_until;
        for (unsigned j = 0; j < w->n; j++) {
            const int16_t *pcm = s_clip + (size_t)w->frame[j] * FRAME;
            const esp_cpu_cycle_count_t c0 = esp_cpu_get_cycle_count();
            const int32_t len = opus_encode(w->st[j], pcm, FRAME, w->pkt, PKT_MAX);
            const uint32_t us = (uint32_t)(esp_cpu_get_cycle_count() - c0) / s_mhz;
            w->frame[j] = (uint16_t)((w->frame[j] + 1u) % s_clip_frames);
            if (count) {
                w->s.enc_n++;
                w->s.enc_sum += us;
                w->s.enc_max = us > w->s.enc_max ? us : w->s.enc_max;
                hist_add(w->s.enc_hist, us, ENC_BIN_US);
                if (len <= 0) {
                    w->s.enc_err++;
                }
            }
        }
        if (count) {
            const int64_t d = esp_timer_get_time() - start;
            const uint32_t per = d > 0 ? (uint32_t)d : 0;
            w->s.per_n++;
            w->s.per_sum += per;
            w->s.per_max = per > w->s.per_max ? per : w->s.per_max;
            hist_add(w->s.per_hist, per, PER_BIN_US);
            if (got > 1) {
                w->s.skipped += got - 1;
                w->s.late += (got - 1) * w->n;
            }
            if (per > PERIOD_US) {
                w->s.late += w->n;
            }
        }
    }
}

static void free_states(void)
{
    for (int c = 0; c < 2; c++) {
        for (unsigned j = 0; j < MAX_N / 2; j++) {
            heap_caps_free(s_w[c].st[j]);
            s_w[c].st[j] = NULL;
        }
        s_w[c].n = 0;
        s_w[c].n_internal = 0;
    }
}

/* The point's N states, encoder k on core k % 2, all or none. */
static bool alloc_states(const point_t *pt)
{
    free_states();
    for (unsigned k = 0; k < pt->n; k++) {
        worker_t *w = &s_w[k % 2];
        const unsigned j = k / 2;
        OpusEncoder *st = NULL;
        bool internal = false;
#if CONFIG_ENC_CAP_STATES_INTERNAL
        if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= (size_t)s_state_size &&
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >=
                (size_t)s_state_size + CONFIG_ENC_CAP_INTERNAL_RESERVE_KB * 1024u) {
            st = heap_caps_malloc((size_t)s_state_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            internal = st != NULL;
        }
#endif
        if (st == NULL) {
            st = heap_caps_malloc((size_t)s_state_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (st == NULL || opus_encoder_init(st, RATE, 1, OPUS_APPLICATION_AUDIO) != 0) {
            heap_caps_free(st);
            free_states();
            return false;
        }
        (void)opus_encoder_ctl(st, OPUS_SET_BITRATE, (int32_t)pt->kbps * 1000);
        (void)opus_encoder_ctl(st, OPUS_SET_VBR, (int32_t)0);
        (void)opus_encoder_ctl(st, OPUS_SET_COMPLEXITY, (int32_t)pt->cx);
        (void)opus_encoder_ctl(st, OPUS_SET_SIGNAL, (int32_t)OPUS_SIGNAL_MUSIC);
        (void)opus_encoder_ctl(st, OPUS_SET_INBAND_FEC, (int32_t)0);
        (void)opus_encoder_ctl(st, OPUS_SET_DTX, (int32_t)0);
        w->st[j] = st;
        w->frame[j] = (uint16_t)((k * s_clip_frames) / MAX_N);
        w->n = j + 1;
        w->n_internal += internal ? 1u : 0u;
    }
    return true;
}

static uint64_t idle_counter(int core)
{
    return (uint64_t)ulTaskGetIdleRunTimeCounterForCore((BaseType_t)core);
}

/* Waits (sleeping, then in 1 ms steps) until the timer has counted `tick` periods. */
static void wait_tick(uint32_t tick)
{
    const uint32_t now = (uint32_t)atomic_load(&s_tick);
    if (tick > now + 2) {
        vTaskDelay(pdMS_TO_TICKS((tick - now - 2) * (PERIOD_US / 1000)));
    }
    while ((uint32_t)atomic_load(&s_tick) < tick) {
        vTaskDelay(1);
    }
}

/* Runs one point and prints its ENC_CAP line; `cell` (may be NULL) gets the summary. */
static void run_point(const point_t *pt, unsigned idx, unsigned total, cell_t *cell)
{
    char where[24];
    if (total > 0) {
        snprintf(where, sizeof where, "pt %u/%u", idx, total);
    } else {
        snprintf(where, sizeof where, "single");
    }
    if (!alloc_states(pt)) {
        printf("ENC_CAP %s %s N=%u %uk c%u: NO MEMORY for %u states of %d B (internal free %u, PSRAM free %u): "
               "not run\n",
               CONFIG_ENC_CAP_IMAGE, where, pt->n, pt->kbps, pt->cx, pt->n, s_state_size,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        if (cell != NULL) {
            *cell = (cell_t){.run = true, .nomem = true};
        }
        return;
    }
    for (int c = 0; c < 2; c++) {
        memset(&s_w[c].s, 0, sizeof s_w[c].s);
        s_w[c].tick = 0;
        (void)ulTaskNotifyValueClear(s_w[c].task, UINT32_MAX);
    }
    atomic_store(&s_tick, 0);
    s_from = (uint32_t)CONFIG_ENC_CAP_WARMUP_S * PERIODS_S;
    s_until = s_from + (uint32_t)pt->seconds * PERIODS_S;
    atomic_store(&s_run, true);
    s_t0 = esp_timer_get_time() + PERIOD_US;
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_timer, PERIOD_US));

    wait_tick(s_from);
    const int64_t ta = esp_timer_get_time();
    const uint64_t ia[2] = {idle_counter(0), idle_counter(1)};
    wait_tick(s_until + 1);
    const int64_t tb = esp_timer_get_time();
    const uint64_t ib[2] = {idle_counter(0), idle_counter(1)};
    ESP_ERROR_CHECK(esp_timer_stop(s_timer));
    /* The last measured period may still be encoding: wait for both tasks to block. */
    for (int i = 0; i < 1000 && !(atomic_load(&s_w[0].waiting) && atomic_load(&s_w[1].waiting)); i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    atomic_store(&s_run, false);
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int i = 0; i < 1000 && !(atomic_load(&s_w[0].waiting) && atomic_load(&s_w[1].waiting)); i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    char core_txt[2][320];
    bool fits = true;
    uint32_t worst_p99 = 0, worst_avg = 0, late = 0;
    unsigned n_int = 0;
    for (int c = 0; c < 2; c++) {
        const cstats_t *s = &s_w[c].s;
        const uint32_t enc_avg = s->enc_n ? (uint32_t)(s->enc_sum / s->enc_n) : 0;
        const uint32_t enc_p99 = hist_p99(s->enc_hist, s->enc_n, ENC_BIN_US, s->enc_max);
        const uint32_t per_avg = s->per_n ? (uint32_t)(s->per_sum / s->per_n) : 0;
        const uint32_t per_p99 = hist_p99(s->per_hist, s->per_n, PER_BIN_US, s->per_max);
        const int64_t span = tb - ta;
        const uint64_t idle = ib[c] - ia[c];
        const unsigned idle_pm = span > 0 ? (unsigned)(idle * 1000u / (uint64_t)span) : 0; /* per mille */
        snprintf(core_txt[c], sizeof core_txt[c],
                 "core%d %u enc: n %" PRIu32 " avg %" PRIu32 " p99 %" PRIu32 " max %" PRIu32 " us err %" PRIu32
                 ", period avg %" PRIu32 " p99 %" PRIu32 " max %" PRIu32 " us, late %" PRIu32 " (skipped %" PRIu32
                 "), idle %u.%u%%",
                 c, s_w[c].n, s->enc_n, enc_avg, enc_p99, s->enc_max, s->enc_err, per_avg, per_p99, s->per_max,
                 s->late, s->skipped, idle_pm / 10, idle_pm % 10);
        if (s->late != 0 || per_p99 >= FIT_P99_US || s->enc_err != 0 || s->per_n == 0) {
            fits = false;
        }
        worst_p99 = per_p99 > worst_p99 ? per_p99 : worst_p99;
        worst_avg = enc_avg > worst_avg ? enc_avg : worst_avg;
        late += s->late;
        n_int += s_w[c].n_internal;
    }
    printf("ENC_CAP %s %s N=%u %uk c%u %us | %s | %s | states int %u psram %u (%d B) | heap int %u (min %u) psram %u "
           "(min %u) | %s\n",
           CONFIG_ENC_CAP_IMAGE, where, pt->n, pt->kbps, pt->cx, pt->seconds, core_txt[0], core_txt[1], n_int,
           (unsigned)(pt->n - n_int), s_state_size, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM), fits ? "FITS" : "DOES NOT FIT");
    if (cell != NULL) {
        *cell = (cell_t){.run = true, .fits = fits, .per_p99 = worst_p99, .enc_avg = worst_avg, .late = late};
    }
    free_states();
}

/* The sweep cell of a point, or NULL. */
static cell_t *cell_of(const point_t *pt)
{
    for (unsigned m = 0; m < N_MODES; m++) {
        for (unsigned c = 0; c < N_COLS; c++) {
            if (SWEEP_MODE[m].kbps == pt->kbps && SWEEP_MODE[m].cx == pt->cx && SWEEP_N[c] == pt->n) {
                return &s_cells[m][c];
            }
        }
    }
    return NULL;
}

static void print_tables(void)
{
    printf("ENC_CAP summary %s (chip v%u.%u, %" PRIu32 " MHz, L2 cache %s, Opus code %s, states %s): fits = late 0 "
           "and period p99 < 17 ms on each core\n",
           CONFIG_ENC_CAP_IMAGE, s_chip_rev / 100u, s_chip_rev % 100u, s_mhz,
#if CONFIG_CACHE_L2_CACHE_256KB
           "256 KB",
#elif CONFIG_CACHE_L2_CACHE_512KB
           "512 KB",
#else
           "128 KB",
#endif
           CONFIG_ENC_CAP_OPUS_IRAM ? "IRAM" : "flash",
#if CONFIG_ENC_CAP_STATES_INTERNAL
           "internal where they fit"
#else
           "PSRAM"
#endif
    );
    for (int t = 0; t < 2; t++) {
        printf("ENC_CAP table %s: %s\n", CONFIG_ENC_CAP_IMAGE,
               t == 0 ? "period p99 ms of the worse core ('*' does not fit, '-' not run, 'mem' no memory)"
                      : "encode avg us of the worse core");
        char line[160];
        int o = snprintf(line, sizeof line, "ENC_CAP   rate cx |");
        for (unsigned c = 0; c < N_COLS; c++) {
            o += snprintf(line + o, sizeof line - (size_t)o, "  N=%-4u", SWEEP_N[c]);
        }
        if (t == 0) {
            snprintf(line + o, sizeof line - (size_t)o, "| fits up to");
        }
        printf("%s\n", line);
        for (unsigned m = 0; m < N_MODES; m++) {
            o = snprintf(line, sizeof line, "ENC_CAP   %3uk c%u |", SWEEP_MODE[m].kbps, SWEEP_MODE[m].cx);
            unsigned best = 0;
            for (unsigned c = 0; c < N_COLS; c++) {
                const cell_t *x = &s_cells[m][c];
                char v[24];
                if (!x->run) {
                    snprintf(v, sizeof v, "-");
                } else if (x->nomem) {
                    snprintf(v, sizeof v, "mem");
                } else if (t == 0) {
                    snprintf(v, sizeof v, "%" PRIu32 ".%" PRIu32 "%s", x->per_p99 / 1000, (x->per_p99 % 1000) / 100,
                             x->fits ? "" : "*");
                } else {
                    snprintf(v, sizeof v, "%" PRIu32, x->enc_avg);
                }
                o += snprintf(line + o, sizeof line - (size_t)o, "  %-6s", v);
                if (x->run && x->fits) {
                    best = SWEEP_N[c];
                }
            }
            if (t == 0) {
                if (best > 0) {
                    snprintf(line + o, sizeof line - (size_t)o, "| N=%u", best);
                } else {
                    snprintf(line + o, sizeof line - (size_t)o, "| none");
                }
            }
            printf("%s\n", line);
        }
    }
}

static void run_sweep(void)
{
    const unsigned total = (unsigned)(N_MODES * N_COLS);
    printf("ENC_CAP %s sweep start: %u points x (%u + %u) s\n", CONFIG_ENC_CAP_IMAGE, total,
           (unsigned)CONFIG_ENC_CAP_WARMUP_S, (unsigned)CONFIG_ENC_CAP_POINT_S);
    const int64_t t0 = esp_timer_get_time();
    unsigned idx = 0;
    for (unsigned m = 0; m < N_MODES; m++) {
        for (unsigned c = 0; c < N_COLS; c++) {
            const point_t pt = {.n = SWEEP_N[c], .kbps = SWEEP_MODE[m].kbps, .cx = SWEEP_MODE[m].cx,
                                .seconds = CONFIG_ENC_CAP_POINT_S};
            run_point(&pt, ++idx, total, &s_cells[m][c]);
        }
    }
    printf("ENC_CAP %s sweep done in %u s\n", CONFIG_ENC_CAP_IMAGE, (unsigned)((esp_timer_get_time() - t0) / 1000000));
    print_tables();
}

static void control_task(void *arg)
{
    (void)arg;
    req_t r;
    for (;;) {
        if (xQueueReceive(s_req, &r, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        atomic_store(&s_busy, true);
        if (r.sweep) {
            run_sweep();
        } else {
            run_point(&r.pt, 0, 0, cell_of(&r.pt));
        }
        atomic_store(&s_busy, false);
    }
}

static bool submit(const req_t *r)
{
    if (atomic_load(&s_busy) || xQueueSend(s_req, r, 0) != pdTRUE) {
        printf("ENC_CAP busy: a sweep or point is running\n");
        return false;
    }
    return true;
}

static int cmd_cap(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: cap N kbps complexity [seconds]   (N even 2-16, kbps 6-510, complexity 0-10)\n");
        return 1;
    }
    const int n = atoi(argv[1]), kbps = atoi(argv[2]), cx = atoi(argv[3]);
    const int s = argc > 4 ? atoi(argv[4]) : CONFIG_ENC_CAP_POINT_S;
    if (n < 2 || n > MAX_N || (n % 2) != 0 || kbps < 6 || kbps > 510 || cx < 0 || cx > 10 || s < 1 || s > 600) {
        printf("cap: out of range (N even 2-16, kbps 6-510, complexity 0-10, seconds 1-600)\n");
        return 1;
    }
    const req_t r = {.sweep = false, .pt = {.n = (uint8_t)n, .kbps = (uint16_t)kbps, .cx = (uint8_t)cx,
                                            .seconds = (uint16_t)s}};
    if (submit(&r)) {
        printf("ENC_CAP point N=%d %dk c%d %ds queued (%d s)\n", n, kbps, cx, s, s + CONFIG_ENC_CAP_WARMUP_S);
    }
    return 0;
}

static int cmd_sweep(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const req_t r = {.sweep = true};
    (void)submit(&r);
    return 0;
}

static int cmd_table(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    print_tables();
    return 0;
}

static void start_console(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "enccap>";
    esp_console_dev_uart_config_t uc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    if (esp_console_new_repl_uart(&uc, &rc, &repl) != ESP_OK) {
        ESP_LOGW(TAG, "no console: the sweep runs, commands are not available");
        return;
    }
    const esp_console_cmd_t cmds[] = {
        {.command = "cap", .help = "run one point: cap N kbps complexity [seconds]", .func = cmd_cap},
        {.command = "sweep", .help = "run the whole sweep again", .func = cmd_sweep},
        {.command = "table", .help = "print the summary tables", .func = cmd_table},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

esp_err_t enccap_start(void)
{
    /* The link pins: inputs, no pulls, never driven (the jumpers to the hub may stay on). */
    const gpio_config_t io = {
        .pin_bit_mask = BIT64(CONFIG_ENC_LINK_SCLK_GPIO) | BIT64(CONFIG_ENC_LINK_MOSI_GPIO) |
                        BIT64(CONFIG_ENC_LINK_MISO_GPIO) | BIT64(CONFIG_ENC_LINK_CS_GPIO) |
                        BIT64(CONFIG_ENC_LINK_READY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    s_mhz = esp_rom_get_cpu_ticks_per_us();
    s_state_size = opus_encoder_get_size(1);
    const size_t clip_len = (size_t)CLIP_FRAMES * FRAME * sizeof(int16_t);
    s_clip_frames = CLIP_FRAMES;
    int16_t *clip = heap_caps_malloc(clip_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (clip == NULL || s_state_size <= 0) {
        ESP_LOGE(TAG, "no PSRAM for the test signal (%u B) or a bad state size (%d B)", (unsigned)clip_len,
                 s_state_size);
        heap_caps_free(clip);
        return ESP_ERR_NO_MEM;
    }
    enccap_signal_fill(clip, (size_t)CLIP_FRAMES * FRAME, RATE);
    s_clip = clip;

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    s_chip_rev = chip.revision;
    char states[80];
#if CONFIG_ENC_CAP_STATES_INTERNAL
    snprintf(states, sizeof states, "internal RAM where they fit (%d KB kept free), else PSRAM",
             CONFIG_ENC_CAP_INTERNAL_RESERVE_KB);
#else
    snprintf(states, sizeof states, "PSRAM");
#endif
    printf("ENC_CAP %s boot: chip v%u.%u, CPU %" PRIu32 " MHz, L2 cache %s, Opus CELT code %s (level %d), states %s, "
           "Opus mono state %d B, clip %" PRIu32 " frames (%u B, 48 kHz mono s16, generated speech-like signal + chords) in PSRAM; "
           "link pins GPIO %d %d %d %d %d are inputs without pulls (no SPI); Opus 48 kHz mono 20 ms AUDIO CBR, "
           "encoder k on core k %% 2, priority %d\n",
           CONFIG_ENC_CAP_IMAGE, s_chip_rev / 100u, s_chip_rev % 100u, s_mhz,
#if CONFIG_CACHE_L2_CACHE_256KB
           "256 KB",
#elif CONFIG_CACHE_L2_CACHE_512KB
           "512 KB",
#else
           "128 KB",
#endif
           CONFIG_ENC_CAP_OPUS_IRAM ? "in IRAM" : "in flash", CONFIG_ENC_CAP_OPUS_IRAM, states, s_state_size, s_clip_frames, (unsigned)clip_len, CONFIG_ENC_LINK_SCLK_GPIO, CONFIG_ENC_LINK_MOSI_GPIO,
           CONFIG_ENC_LINK_MISO_GPIO, CONFIG_ENC_LINK_CS_GPIO, CONFIG_ENC_LINK_READY_GPIO, CONFIG_ENC_CAP_PRIORITY);
    printf("ENC_CAP %s heap at boot: internal %u (largest block %u), PSRAM %u\n", CONFIG_ENC_CAP_IMAGE,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    for (int c = 0; c < 2; c++) {
        s_w[c].core = c;
        atomic_store(&s_w[c].waiting, false);
        if (xTaskCreatePinnedToCore(worker_task, c == 0 ? "enc_cap0" : "enc_cap1", STACK, &s_w[c],
                                    CONFIG_ENC_CAP_PRIORITY, &s_w[c].task, c) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    const esp_timer_create_args_t ta = {.callback = tick_cb, .name = "enc_cap_tick"};
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_timer));
    s_req = xQueueCreate(1, sizeof(req_t));
    if (s_req == NULL ||
        xTaskCreatePinnedToCore(control_task, "enc_cap_ctl", 8192, NULL, CONFIG_ENC_CAP_PRIORITY + 1, NULL, 1) !=
            pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    const req_t r = {.sweep = true};
    (void)xQueueSend(s_req, &r, 0);
    start_console();
    return ESP_OK;
}

#else /* !CONFIG_ENC_ROLE_CAP */

esp_err_t enccap_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
