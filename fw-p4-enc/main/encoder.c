/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The phone-stream encoder over the SPI link (fw-p4-enc's default image; contract p4-enc-link, docs/p4-enc.md
 * section 11; our goal of 2026-10-25: the second P4 encodes all 16 phone streams).
 *
 * - The link task (core 0, the highest priority here) owns the SPI slave: two transactions always queued
 *   (queue_depth 2: B_READY is low again right after a transaction ends), the start-up pin guard of the wire test
 *   (enc_wire.h), and per finished transaction: parse the hub's block, the session tracker (enc_link_b_t), the block's
 *   PCM into the frame being assembled, and the reply of the transaction after the next one (the Opus records ready
 *   now, oldest first).
 * - The frames: aligned to the session (frame k = blocks k * frame_blocks ...), assembled in a ring of three frame
 *   buffers in PSRAM (16 x 960 s16). active_mask, bitrate and complexity are taken at the frame's first block; a
 *   channel newly active, a session start and a restart reset that channel's encoder (record flag RESTART). Up to
 *   ENC_LINK_MAX_GAP_BLOCKS missing blocks are encoded as silence; more, or DISCONT, restart at the next frame.
 * - Two workers, one pinned per core: channel c on core c % 2, so a channel's frames are encoded in order by one
 *   task. A frame with a stereo channel splits its channels by cost (enc_link_stereo_cores(): the stereo ones, then the
 *   mono ones, each to the core with fewer units); a channel that changes core waits until the other worker has
 *   finished the frames before (a layout change: the stereo set or the active streams, between films). The Opus
 *   settings are the hub's phone streams (net_mcast.c, as the capacity bench enccap.c): libopus from
 *   esp_audio_codec, 48 kHz mono, the AUDIO application, CBR at the block's bitrate, the block's complexity, no FEC,
 *   no DTX, the music signal hint; 24-bit samples rounded to 16 bits (as the hub's own encoders get them).
 *   The bench's fast settings (variant encfast's, 2026-10-25: 16 x 128 kbit/s complexity 1 fit with p99 16.4 ms):
 *   256 KB L2 cache, the CELT encode code in IRAM (linker.lf level 1), states in internal RAM while a reserve stays.
 * - A record goes out at most ENC_LINK_MAX_LATENCY_BLOCKS after its frame's last block arrived (minus the two
 *   transactions it waits in the queue); later ones are dropped (enc_dropped, DROPPED, state OVERLOAD for 1 s).
 * - One ENC line every report_s seconds from a low-priority reporter task (never from the link task).
 * - Stereo streams (ADR-0036 S2, docs/p4-enc.md section 12; enc_frame.h): every reply announces stereo_max and
 *   stereo_cost_x10 (K, measured at boot on this chip with a stereo and a mono state at 128k c1, unless Kconfig fixes
 *   them). A frame takes the block's stereo layout at its first block; the lowest stereo_max stereo channels are encoded
 *   by a 2-channel Opus state of their own (the mono settings, interleaved L R, record flag STEREO), any other stereo
 *   channel from rule 3's mix (router_mono_s32). A channel whose stereo or mono changes restarts (RESTART).
 * - 2026-10-31 (bench M1 follow-ups, docs/p4-enc.md section 12 "Free right channels and the encoder's room"): with
 *   ENC_STEREO_MAX -1 every reply also announces stereo_room_x10 (one core's room, ENC_STEREO_CORE_UNITS_X10) and the
 *   frame takes the lowest enc_link_stereo_fit(active streams, K, room) stereo channels instead of stereo_max (8 stereo
 *   of 8 streams, 2 of 14); stereo_caps RIGHT_FREE: right channels anywhere free (enc_link reads both layouts). The
 *   worker stacks are ENC_WORKER_STACK_KB (a stereo CELT encode needs more than 32 KB); worker 0 probes the deepest
 *   settings at boot and every ENC line gives both workers' stack high-water marks.
 * - 2026-11-01 (bench: worker 0 used at most 37268 B in 3 of 3 boots, mono2 free w0 28268 w1 31816 of 65536 B):
 *   48 KB stacks (U + more than 8 KB); the reporter warns when a worker's stack left drops below STACK_LOW_B.
 */
#include "encoder.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/spi_slave.h"
#include "enc_frame.h"
#include "enc_link.h"
#include "enc_wire.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_ENC_ROLE_ENCODER

static const char *TAG = "encoder";

/* libopus, exported by libesp_audio_codec.a (as enccap.c and the hub's PREM ladder). */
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
#define OPUS_RESET_STATE       4028
#define OPUS_SIGNAL_MUSIC      3002

#define STR_(x) #x
#define STR(x)  STR_(x)
#define HOST       SPI2_HOST
#define NCH        ENC_LINK_MAX_CHANNELS
#define FRAME_MAX  960u /* 20 ms at 48 kHz: frame_blocks 4 (a stereo channel takes twice: L R interleaved) */
#define NBUF       3u   /* frame buffers being assembled or encoded */
#define NPKT       96u  /* encoded frames waiting for a reply (6 frames of 16 streams) */
#define PKT_MAX    512u /* bytes of one Opus packet (net_mcast takes up to 512; 128 kbit/s CBR is 320) */
/* 2026-10-31: a stereo 20 ms CELT encode overflowed 32 KB (bench: stack fault in quant_band_stereo); 64 KB booted and
 * ran (2be6212c). The libopus of esp_audio_codec is a prebuilt library: its scratch is on the caller's stack. */
#define WORKER_STACK (CONFIG_ENC_WORKER_STACK_KB * 1024)
#define STACK_LOW_B  8192u /* the boot probe and the reporter warn below this much stack left */
#define DEPTH      ENC_WIRE_SLAVE_DEPTH
/* A record waits up to DEPTH transactions in the queue after it is packed, so it is packed at most this many blocks
 * after its frame's last block arrived. */
#define PACK_LIMIT_BLOCKS (ENC_LINK_MAX_LATENCY_BLOCKS - DEPTH)
/* A worker skips a frame that completed this long ago: its record could not go out in time anyway. */
#define WORKER_LATE_US ((PACK_LIMIT_BLOCKS - 1u) * 5000u)

typedef struct {
    atomic_int pending;   /* workers still busy with this frame (0 = free) */
    uint16_t session;
    uint32_t first_seq;
    uint64_t pos;
    uint16_t active;      /* channels to encode */
    uint16_t stereo;      /* of them, the channels encoded in stereo (ADR-0036 S2) */
    uint16_t restart;     /* channels whose encoder is reset first (record flag RESTART) */
    uint16_t kbps;
    uint8_t cx;
    uint8_t fb;           /* blocks per frame */
    int64_t t_done;       /* esp_timer time the last block arrived */
    uint16_t core1;       /* channels worker 1 encodes (enc_link_stereo_cores()) */
    uint16_t moved;       /* of the active ones, channels whose last frame was encoded by the other worker */
    uint32_t qno;         /* frames handed to the workers since boot, this one included */
    int16_t (*pcm)[2 * FRAME_MAX]; /* NCH x 2 FRAME_MAX (mono: the first FRAME_MAX), PSRAM */
} frame_t;

typedef struct {
    uint16_t session;
    uint8_t ch, flags;
    uint16_t len;
    uint32_t first_seq;
    uint32_t last_seq;    /* the frame's last block */
    uint64_t pos;
    uint8_t data[PKT_MAX];
} pkt_t;

typedef struct {
    int core;
    TaskHandle_t task;
    QueueHandle_t q;      /* frame buffer indices, in order */
    atomic_uint_fast32_t busy_us; /* encode time since the last load sample */
    uint32_t enc_n, enc_err, enc_max, skipped_late, no_pkt;
    uint64_t enc_sum;
    uint32_t st_n, st_max; /* the stereo encodes among them (ADR-0036 S2) */
    uint64_t st_sum;
    atomic_uint_fast32_t done_qno; /* qno of the last frame this worker finished */
    uint32_t moves;        /* frames in which a channel came over from the other worker (it waited for that one) */
} worker_t;

typedef struct {
    OpusEncoder *st;
    uint16_t kbps;
    uint8_t cx;
    bool internal;
} chan_t;

static enc_wire_cfg_t s_cfg;
static frame_t s_frame[NBUF];
static pkt_t *s_pkt;            /* NPKT, PSRAM */
static QueueHandle_t s_free_q;  /* free pkt indices */
static QueueHandle_t s_done_q;  /* encoded pkt indices */
static worker_t s_w[2];
static chan_t s_ch[NCH];
static chan_t s_ch2[NCH];        /* the stereo states (st NULL: none in this image) */
static int s_state_size, s_state2_size;
static unsigned s_states_internal, s_states2_internal;
static uint8_t s_stereo_max;     /* announced in every reply (docs/p4-enc.md section 12) */
static uint8_t s_stereo_k;       /* stereo_cost_x10 announced: 0 = not known */
static uint8_t s_k_measured;     /* the boot measurement (0: not run) */
static uint8_t s_stereo_room;    /* stereo_room_x10 announced: 0 = no room rule (ENC_STEREO_MAX fixed or 0) */
static uint8_t s_stereo_caps;    /* stereo_caps announced (ENC_B2A_CAP_*) */
static uint32_t s_stack_free_boot; /* worker 0's stack left after the boot K measurement and the stack probe (B) */
static uint32_t s_k_mono_us, s_k_stereo_us;
static TaskHandle_t s_k_waiter;   /* encoder_start()'s task, waiting for worker 0's K measurement */
#define MEASURE_K  0xFFu /* a worker queue item: worker 0 runs measure_k() on its own stack (not a frame index) */
static void measure_k(int16_t *buf);
static uint32_t s_mhz;
static uint8_t *s_link_tx[DEPTH], *s_link_rx[DEPTH]; /* DMA, internal: allocated first in encoder_start() */

/* ---- the workers -------------------------------------------------------------------------------------------- */

static void ch_settings(chan_t *c, uint16_t kbps, uint8_t cx)
{
    if (c->kbps != kbps) {
        (void)opus_encoder_ctl(c->st, OPUS_SET_BITRATE, (int32_t)kbps * 1000);
        c->kbps = kbps;
    }
    if (c->cx != cx) {
        (void)opus_encoder_ctl(c->st, OPUS_SET_COMPLEXITY, (int32_t)cx);
        c->cx = cx;
    }
}

static void worker_task(void *arg)
{
    worker_t *w = arg;
    for (;;) {
        uint8_t fi;
        if (xQueueReceive(w->q, &fi, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (fi == MEASURE_K) { /* at boot only, before the link runs (stereo_announce()) */
            measure_k(s_frame[0].pcm[0]);
            xTaskNotifyGive(s_k_waiter);
            continue;
        }
        frame_t *f = &s_frame[fi];
        const int n = (int)f->fb * (int)ENC_LINK_BLOCK_FRAMES;
        const uint16_t mine = (uint16_t)(f->active & (w->core ? f->core1 : (uint16_t)~f->core1));
        if (mine & f->moved) {
            /* A channel's state is used by one worker at a time: wait until the other one has finished every frame
             * before this one (it never waits for this worker, which is past them). Only at a layout change. */
            const worker_t *o = &s_w[w->core ^ 1];
            while ((int32_t)((uint32_t)atomic_load(&o->done_qno) - (f->qno - 1u)) < 0) {
                vTaskDelay(1);
            }
            w->moves++;
        }
        for (unsigned c = 0; c < NCH; c++) {
            if (!(mine & (1u << c))) {
                continue;
            }
            if (esp_timer_get_time() - f->t_done > (int64_t)WORKER_LATE_US) {
                w->skipped_late++;
                continue;
            }
            uint32_t pi;
            if (xQueueReceive(s_free_q, &pi, 0) != pdTRUE) {
                w->no_pkt++;
                continue;
            }
            const bool stereo = (f->stereo & (1u << c)) != 0;
            chan_t *ch = stereo ? &s_ch2[c] : &s_ch[c];
            pkt_t *p = &s_pkt[pi];
            const esp_cpu_cycle_count_t c0 = esp_cpu_get_cycle_count();
            uint8_t flags = stereo ? ENC_REC_F_STEREO : 0;
            if (f->restart & (1u << c)) {
                (void)opus_encoder_ctl(ch->st, OPUS_RESET_STATE);
                flags |= ENC_REC_F_RESTART;
            }
            ch_settings(ch, f->kbps, f->cx);
            /* n frames per channel; a stereo channel's buffer is L R interleaved */
            const int32_t len = opus_encode(ch->st, f->pcm[c], n, p->data, (int32_t)PKT_MAX);
            const uint32_t us = (uint32_t)(esp_cpu_get_cycle_count() - c0) / s_mhz;
            atomic_fetch_add(&w->busy_us, us);
            w->enc_n++;
            w->enc_sum += us;
            w->enc_max = us > w->enc_max ? us : w->enc_max;
            if (stereo) {
                w->st_n++;
                w->st_sum += us;
                w->st_max = us > w->st_max ? us : w->st_max;
            }
            if (len <= 0 || len > (int32_t)ENC_LINK_OPUS_MAX) {
                w->enc_err++;
                (void)xQueueSend(s_free_q, &pi, 0);
                continue;
            }
            p->session = f->session;
            p->ch = (uint8_t)c;
            p->flags = flags;
            p->len = (uint16_t)len;
            p->first_seq = f->first_seq;
            p->last_seq = f->first_seq + f->fb - 1u;
            p->pos = f->pos;
            (void)xQueueSend(s_done_q, &pi, 0); /* holds NPKT: never full */
        }
        atomic_store(&w->done_qno, f->qno);
        atomic_fetch_sub(&f->pending, 1);
    }
}

/* ---- the link task ------------------------------------------------------------------------------------------ */

typedef struct {
    enc_link_b_t b;
    uint16_t boot_id;
    uint32_t reply_seq;
    uint32_t last_len;
    /* the frame being assembled */
    bool assembling;
    uint8_t cur;          /* its buffer */
    uint32_t frame_no;    /* frames started since boot (picks the buffer) */
    uint16_t restart_next; /* channels reset at the next frame start */
    uint16_t prev_active;
    uint16_t prev_stereo;  /* the stereo channels of the frame before (ADR-0036 S2) */
    uint32_t qno;          /* frames handed to the workers */
    uint16_t last_core1;   /* per channel, the worker that encoded its last frame (bit c = worker 1) */
    uint32_t frames_stereo; /* frames with a stereo channel */
    uint16_t kbps;
    uint8_t cx, fb;
    /* records waiting for a reply, oldest first */
    uint8_t pend[NPKT];
    unsigned n_pend;
    /* counters */
    uint32_t enc_dropped;  /* the reply's enc_dropped */
    bool dropped_flag;
    int64_t overload_until;
    uint32_t drop_busy, drop_late_pack, drop_stale, frames, records, carry, releases, gap_blocks;
    uint32_t reply_bytes_max, proc_us_max;
    uint16_t load_permille;
} link_t;

static link_t s_l;

static void pend_add(link_t *l, uint32_t pi)
{
    const pkt_t *p = &s_pkt[pi];
    unsigned i = l->n_pend;
    /* oldest first_seq first, then by channel (records come in nearly sorted: a short insertion) */
    while (i > 0) {
        const pkt_t *q = &s_pkt[l->pend[i - 1]];
        const int32_t d = (int32_t)(q->first_seq - p->first_seq);
        if (d < 0 || (d == 0 && q->ch <= p->ch)) {
            break;
        }
        l->pend[i] = l->pend[i - 1];
        i--;
    }
    l->pend[i] = (uint8_t)pi;
    l->n_pend++;
}

static void pkt_free(uint32_t pi)
{
    (void)xQueueSend(s_free_q, &pi, 0);
}

static void dropped(link_t *l, uint32_t n)
{
    if (n) {
        l->enc_dropped += n;
        l->dropped_flag = true;
        l->overload_until = esp_timer_get_time() + 1000000;
    }
}

/* Start a frame at block seq (its first block) in the next buffer; dropped (not assembled) if that buffer is busy.
 * h: the frame's first block (NULL: missing, the frame keeps the layout before). */
static void frame_begin(link_t *l, uint32_t seq, uint64_t pos, uint16_t active, const enc_link_a2b_hdr_t *h)
{
    l->assembling = false;
    const uint8_t fi = (uint8_t)(l->frame_no % NBUF);
    l->frame_no++;
    frame_t *f = &s_frame[fi];
    if (atomic_load(&f->pending) != 0) {
        l->drop_busy++;
        dropped(l, (uint32_t)__builtin_popcount(active));
        l->restart_next |= active; /* this frame is missing from those streams */
        return;
    }
    f->session = l->b.session;
    f->first_seq = seq;
    f->pos = pos;
    f->active = active;
    f->stereo = h != NULL ? enc_frame_stereo_room_set(h, active, s_stereo_max, s_stereo_k, s_stereo_room)
                          : (uint16_t)(l->prev_stereo & active);
    f->core1 = enc_link_stereo_cores(active, f->stereo, s_stereo_k);
    f->restart = enc_frame_restart(active, l->prev_active, f->stereo, l->prev_stereo, l->restart_next);
    l->restart_next &= (uint16_t)~active;
    l->prev_active = active;
    l->prev_stereo = f->stereo;
    l->frames_stereo += f->stereo ? 1u : 0u;
    f->kbps = l->kbps;
    f->cx = l->cx;
    f->fb = l->fb;
    l->cur = fi;
    l->assembling = true;
}

/* One block of the session (payload NULL = silence: a missing block or IDLE). */
static void feed_block(link_t *l, uint32_t seq, uint64_t pos, const enc_link_a2b_hdr_t *h, const uint8_t *payload)
{
    const uint32_t j = seq % l->fb;
    if (j == 0) {
        if (h != NULL) {
            l->kbps = h->bitrate_kbps ? h->bitrate_kbps : 128u;
            l->cx = h->complexity <= 10 ? h->complexity : 10u;
        }
        frame_begin(l, seq, pos, h != NULL ? h->active_mask : l->prev_active, h);
    }
    if (!l->assembling) {
        return;
    }
    frame_t *f = &s_frame[l->cur];
    for (unsigned c = 0; c < NCH; c++) {
        if (!(f->active & (1u << c))) {
            continue;
        }
        /* 16-bit samples as the hub's own encoders get them; a stereo channel L R interleaved from the block's right
         * channel, a stereo channel over stereo_max as rule 3's mix (enc_frame.h) */
        const bool stereo = (f->stereo & (1u << c)) != 0;
        int16_t *dst = f->pcm[c] + j * ENC_LINK_BLOCK_FRAMES * (stereo ? 2u : 1u);
        enc_frame_block(payload != NULL ? h : NULL, payload, c, stereo, dst);
    }
    if (j == l->fb - 1u) {
        l->assembling = false;
        f->t_done = esp_timer_get_time();
        l->frames++;
        if (f->active == 0) {
            return;
        }
        f->qno = ++l->qno;
        f->moved = (uint16_t)((f->core1 ^ l->last_core1) & f->active);
        l->last_core1 = (uint16_t)((l->last_core1 & ~f->active) | (f->core1 & f->active));
        atomic_store(&f->pending, 2);
        const uint8_t fi = l->cur;
        (void)xQueueSend(s_w[0].q, &fi, 0); /* NBUF deep: never full while a buffer is free */
        (void)xQueueSend(s_w[1].q, &fi, 0);
    }
}

static uint8_t valid_fb(uint8_t fb)
{
    return (fb == 1 || fb == 2 || fb == 4) ? fb : 4;
}

/* Restart at the next frame boundary: the frame being assembled is abandoned, every encoder resets. */
static void restart_frames(link_t *l)
{
    l->assembling = false;
    l->restart_next = 0xFFFFu;
}

static void handle_block(link_t *l, enc_link_b_action_t act, const enc_link_a2b_hdr_t *h, const uint8_t *payload)
{
    const uint8_t *pcm = h->type == ENC_A2B_PCM ? payload : NULL;
    switch (act) {
    case ENC_B_NEW_SESSION:
        l->fb = valid_fb(h->frame_blocks);
        l->prev_active = 0;
        l->prev_stereo = 0;
        restart_frames(l);
        if (h->seq % l->fb == 0) {
            feed_block(l, h->seq, h->pos, h, pcm);
        }
        break;
    case ENC_B_GAP:
        l->gap_blocks += l->b.gap;
        for (uint32_t k = l->b.gap; k > 0; k--) {
            feed_block(l, h->seq - k, h->pos - (uint64_t)k * ENC_LINK_BLOCK_FRAMES, NULL, NULL);
        }
        feed_block(l, h->seq, h->pos, h, pcm);
        break;
    case ENC_B_NEXT:
        feed_block(l, h->seq, h->pos, h, pcm);
        break;
    case ENC_B_RESTART:
        restart_frames(l);
        if (h->seq % l->fb == 0) {
            feed_block(l, h->seq, h->pos, h, pcm);
        }
        break;
    default:
        break;
    }
}

/* The reply of a transaction queued now (it goes out after the one in the hardware). */
static void build_reply(link_t *l, uint8_t *tx)
{
    uint32_t pi;
    while (l->n_pend < NPKT && xQueueReceive(s_done_q, &pi, 0) == pdTRUE) {
        pend_add(l, pi);
    }
    /* Drop what is stale (another session) or too late to be sent within ENC_LINK_MAX_LATENCY_BLOCKS. */
    unsigned keep = 0;
    for (unsigned i = 0; i < l->n_pend; i++) {
        const pkt_t *p = &s_pkt[l->pend[i]];
        if (!l->b.in_session || p->session != l->b.session) {
            l->drop_stale++;
            pkt_free(l->pend[i]);
        } else if ((int32_t)(l->b.last_seq - p->last_seq) > (int32_t)PACK_LIMIT_BLOCKS) {
            l->drop_late_pack++;
            dropped(l, 1);
            pkt_free(l->pend[i]);
        } else {
            l->pend[keep++] = l->pend[i];
        }
    }
    l->n_pend = keep;

    enc_link_b2a_hdr_t rh = {
        .type = ENC_B2A_IDLE,
        .state = l->b.in_session ? ENC_B_STATE_RUNNING : ENC_B_STATE_BOOT,
        .boot_id = l->boot_id,
        .seq = l->reply_seq++,
        .enc_dropped = l->enc_dropped,
        .load_permille = l->load_permille,
        .queue_depth = DEPTH,
        .stereo_max = s_stereo_max,    /* in every reply, BOOT and IDLE too (section 12) */
        .stereo_cost_x10 = s_stereo_k,
        .stereo_room_x10 = s_stereo_room, /* (2026-10-31) */
        .stereo_caps = s_stereo_caps,
    };
    if (l->b.in_session && esp_timer_get_time() < l->overload_until) {
        rh.state = ENC_B_STATE_OVERLOAD;
    }
    if (l->dropped_flag) {
        rh.flags |= ENC_B2A_F_DROPPED;
        l->dropped_flag = false;
    }
    if (l->b.in_session && l->last_len) {
        rh.type = ENC_B2A_OPUS;
        const size_t room = enc_link_payload_room(l->last_len);
        size_t used = 0;
        unsigned sent = 0;
        while (sent < l->n_pend) {
            const pkt_t *p = &s_pkt[l->pend[sent]];
            const enc_link_rec_t r = {.channel = p->ch, .flags = p->flags, .len = p->len, .first_seq = p->first_seq,
                                      .pos = p->pos, .data = p->data};
            if (!enc_link_rec_put(enc_link_payload(tx), room, &used, &r)) {
                break;
            }
            pkt_free(l->pend[sent]);
            sent++;
        }
        rh.n_records = (uint16_t)sent;
        rh.payload_len = (uint16_t)used;
        l->records += sent;
        memmove(l->pend, l->pend + sent, l->n_pend - sent);
        l->n_pend -= sent;
        if (l->n_pend) {
            rh.flags |= ENC_B2A_F_CARRY;
            l->carry++;
        }
        if (used > l->reply_bytes_max) {
            l->reply_bytes_max = (uint32_t)used;
        }
    }
    enc_link_b_fill_reply(&l->b, &rh);
    enc_link_b2a_seal(tx, ENC_LINK_MAX_XFER, &rh);
}

/* ---- the report ------------------------------------------------------------------------------------------------ */

typedef struct {
    int64_t t_s;
    link_t l;
    uint32_t enc_n[2], enc_err[2], enc_avg[2], enc_max[2], skipped[2], no_pkt[2];
    uint32_t st_n[2], st_avg[2], st_max[2];
    uint32_t moves[2], stack_free[2];
    uint32_t heap_int, heap_int_min, heap_psram;
} snap_t;

static snap_t s_snap;
static atomic_bool s_snap_busy;
static TaskHandle_t s_rep_task;

static void reporter_task(void *arg)
{
    uint32_t stack_warned[2] = {STACK_LOW_B, STACK_LOW_B}; /* the stack left last warned about, per worker */
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const snap_t *s = &s_snap;
        const link_t *l = &s->l;
        const enc_link_b_stats_t *b = &l->b.st;
        ESP_LOGI(TAG,
                 "ENC t=%" PRId64 "s boot=%04x session=%u state=%s L=%" PRIu32 " | link blocks_ok=%" PRIu32
                 " bad=%" PRIu32 " (crc %" PRIu32 " magic %" PRIu32 " length %" PRIu32 " format %" PRIu32
                 ") gaps=%" PRIu32 " repeats=%" PRIu32 " sessions=%" PRIu32 " restarts=%" PRIu32 " releases=%" PRIu32
                 " | frames=%" PRIu32 " %uk c%u fb%u | enc0 n=%" PRIu32 " avg=%" PRIu32 " max=%" PRIu32 "us err=%" PRIu32
                 " | enc1 n=%" PRIu32 " avg=%" PRIu32 " max=%" PRIu32 "us err=%" PRIu32 " | load=%u permille"
                 " | records=%" PRIu32 " carry=%" PRIu32 " reply_max=%" PRIu32 "B proc_max=%" PRIu32 "us"
                 " | dropped=%" PRIu32 " (busy %" PRIu32 " late_pack %" PRIu32 " late_enc %" PRIu32 " no_pkt %" PRIu32
                 ") stale=%" PRIu32 " | stereo max=%u K=%u room=%u frames=%" PRIu32 " st0 n=%" PRIu32 " avg=%" PRIu32
                 " max=%" PRIu32 "us st1 n=%" PRIu32 " avg=%" PRIu32 " max=%" PRIu32 "us moves=%" PRIu32
                 " | states int %u psram %u stereo int %u psram %u | stack free w0 %" PRIu32 " w1 %" PRIu32
                 " of %u B | heap int %" PRIu32 " (min %" PRIu32 ") psram %" PRIu32 "%s",
                 s->t_s, l->boot_id, l->b.in_session ? l->b.session : 0,
                 !l->b.in_session ? "boot" : (s->l.overload_until > esp_timer_get_time() ? "OVERLOAD" : "running"),
                 l->last_len, b->blocks_ok, b->rx_bad_total, b->rx_bad[ENC_LINK_E_CRC], b->rx_bad[ENC_LINK_E_MAGIC],
                 b->rx_bad[ENC_LINK_E_LENGTH], b->rx_bad[ENC_LINK_E_FORMAT], b->rx_gaps, b->repeats, b->sessions,
                 b->restarts, l->releases, l->frames, l->kbps, l->cx, l->fb, s->enc_n[0], s->enc_avg[0],
                 s->enc_max[0], s->enc_err[0], s->enc_n[1], s->enc_avg[1], s->enc_max[1], s->enc_err[1],
                 l->load_permille, l->records, l->carry, l->reply_bytes_max, l->proc_us_max, l->enc_dropped,
                 l->drop_busy, l->drop_late_pack, s->skipped[0] + s->skipped[1], s->no_pkt[0] + s->no_pkt[1],
                 l->drop_stale, s_stereo_max, s_stereo_k, s_stereo_room, l->frames_stereo, s->st_n[0], s->st_avg[0],
                 s->st_max[0], s->st_n[1], s->st_avg[1], s->st_max[1], s->moves[0] + s->moves[1], s_states_internal,
                 (unsigned)(NCH - s_states_internal), s_states2_internal,
                 s_ch2[0].st != NULL ? (unsigned)(NCH - s_states2_internal) : 0u, s->stack_free[0], s->stack_free[1],
                 (unsigned)WORKER_STACK, s->heap_int, s->heap_int_min,
                 s->heap_psram, b->rx_bad_total == 0 && l->enc_dropped == 0 && l->b.in_session ? " CLEAN" : "");
        /* The high-water mark only falls: warn when a worker first goes below STACK_LOW_B left and at each new low. */
        for (int c = 0; c < 2; c++) {
            if (s->stack_free[c] < STACK_LOW_B && s->stack_free[c] < stack_warned[c]) {
                stack_warned[c] = s->stack_free[c];
                ESP_LOGW(TAG, "ENC stack LOW: worker %d used at most %" PRIu32 " of %u B, %" PRIu32 " B left (under %u)"
                         " - raise ENC_WORKER_STACK_KB", c, (uint32_t)WORKER_STACK - s->stack_free[c],
                         (unsigned)WORKER_STACK, s->stack_free[c], (unsigned)STACK_LOW_B);
            }
        }
        atomic_store(&s_snap_busy, false);
    }
}

static void report(const link_t *l, int64_t now, int64_t t_start)
{
    if (atomic_load(&s_snap_busy)) {
        return;
    }
    snap_t *s = &s_snap;
    s->t_s = (now - t_start) / 1000000;
    s->l = *l;
    for (int c = 0; c < 2; c++) {
        const worker_t *w = &s_w[c];
        s->enc_n[c] = w->enc_n;
        s->enc_err[c] = w->enc_err;
        s->enc_avg[c] = w->enc_n ? (uint32_t)(w->enc_sum / w->enc_n) : 0;
        s->enc_max[c] = w->enc_max;
        s->skipped[c] = w->skipped_late;
        s->no_pkt[c] = w->no_pkt;
        s->st_n[c] = w->st_n;
        s->st_avg[c] = w->st_n ? (uint32_t)(w->st_sum / w->st_n) : 0;
        s->st_max[c] = w->st_max;
        s->moves[c] = w->moves;
        s->stack_free[c] = (uint32_t)uxTaskGetStackHighWaterMark(w->task); /* bytes (ESP-IDF), the least since start */
    }
    s->heap_int = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s->heap_int_min = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s->heap_psram = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    atomic_store(&s_snap_busy, true);
    xTaskNotifyGive(s_rep_task);
}

/* ENC_LINK_MAX_XFER (a multiple of ENC_LINK_WIRE_ALIGN) into 128-aligned DMA buffers and no
 * SPI_SLAVE_TRANS_DMA_BUFFER_ALIGN_AUTO: the driver never copies. The hub clocks enc_link_wire_len() bytes (L rounded
 * up to 128 since 2026-10-25); the reply's room follows the received length (last_len). */
static void queue_trans(spi_slave_transaction_t *t, uint8_t *tx, uint8_t *rx, int i)
{
    *t = (spi_slave_transaction_t){.length = ENC_LINK_MAX_XFER * 8, .tx_buffer = tx, .rx_buffer = rx,
                                   .user = (void *)(intptr_t)i};
    (void)spi_slave_queue_trans(HOST, t, portMAX_DELAY);
}

static void link_task(void *arg)
{
    const enc_wire_cfg_t *c = &s_cfg;
    link_t *l = &s_l;
    uint8_t *const *tx = s_link_tx, *const *rx = s_link_rx;
    spi_slave_transaction_t t[DEPTH];
    const uint32_t report_us = (c->report_s ? c->report_s : 10u) * 1000000u;
    const int64_t t_start = esp_timer_get_time();
    int64_t next_report = t_start + report_us, next_load = t_start + 1000000;

    for (;;) {
        enc_wire_slave_wait_quiet(c, "ENC");
        esp_err_t err = enc_wire_slave_arm(c);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ENC start FAILED: SPI slave %s", esp_err_to_name(err));
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGI(TAG, "ENC link quiet, SPI slave armed (MISO and B_READY driven), %d transactions queued ahead", DEPTH);
        for (int i = 0; i < DEPTH; i++) {
            memset(rx[i], 0, ENC_LINK_MAX_XFER);
            build_reply(l, tx[i]);
            queue_trans(&t[i], tx[i], rx[i], i);
        }

        bool foreign = false;
        while (!foreign) {
            spi_slave_transaction_t *done = NULL;
            err = spi_slave_get_trans_result(HOST, &done, pdMS_TO_TICKS(5));
            if (err == ESP_ERR_TIMEOUT) {
                if (enc_link_b_tick_idle(&l->b)) {
                    restart_frames(l);
                    ESP_LOGI(TAG, "ENC the hub is silent: session dropped");
                }
                foreign = enc_wire_slave_foreign(c);
            } else if (done != NULL) {
                const int64_t t0 = esp_timer_get_time();
                const int i = (int)(intptr_t)done->user;
                const size_t len = done->trans_len / 8;
                enc_link_a2b_hdr_t h = {0};
                const uint8_t *pl = NULL;
                const enc_link_err_t e =
                    (err != ESP_OK || len == 0) ? ENC_LINK_E_SHORT : enc_link_a2b_parse(rx[i], len, &h, &pl);
                const uint16_t sess_before = l->b.session;
                const bool in_before = l->b.in_session;
                const enc_link_b_action_t act = enc_link_b_rx(&l->b, e, &h);
                if (e == ENC_LINK_OK) {
                    l->last_len = (uint32_t)len;
                    handle_block(l, act, &h, pl);
                    if (act == ENC_B_NEW_SESSION && (!in_before || sess_before != h.session)) {
                        ESP_LOGI(TAG, "ENC session %u: %u channels, L %u, active %04x, %uk c%u, frame_blocks %u",
                                 h.session, h.channels, (unsigned)len, h.active_mask, h.bitrate_kbps, h.complexity,
                                 h.frame_blocks);
                    }
                }
                build_reply(l, tx[i]);
                queue_trans(&t[i], tx[i], rx[i], i);
                const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
                l->proc_us_max = us > l->proc_us_max ? us : l->proc_us_max;
            }

            const int64_t now = esp_timer_get_time();
            if (now >= next_load) {
                const int64_t span = now - next_load + 1000000;
                next_load = now + 1000000;
                const uint64_t busy = (uint64_t)atomic_exchange(&s_w[0].busy_us, 0) +
                                      (uint64_t)atomic_exchange(&s_w[1].busy_us, 0);
                const uint64_t pm = span > 0 ? busy * 1000u / (2u * (uint64_t)span) : 0;
                l->load_permille = (uint16_t)(pm > 1000 ? 1000 : pm);
            }
            if (now >= next_report) {
                next_report += report_us;
                report(l, now, t_start);
            }
        }
        l->releases++;
        ESP_LOGW(TAG, "ENC SCLK moves while CS is high: another image drives the link pins; SPI slave released, pins "
                      "are inputs again");
        enc_wire_slave_release(c);
        l->b.in_session = false;
        l->last_len = 0;
        restart_frames(l);
    }
}

/* ---- start -------------------------------------------------------------------------------------------------------- */

/* One Opus state of `channels` (1 or 2) with the phone streams' settings: internal RAM while the reserve stays free,
 * else PSRAM. */
static bool alloc_state(chan_t *ch, int size, int channels)
{
    OpusEncoder *st = NULL;
    bool internal = false;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= (size_t)size &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >=
            (size_t)size + CONFIG_ENC_STATES_RESERVE_KB * 1024u) {
        st = heap_caps_malloc((size_t)size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        internal = st != NULL;
    }
    if (st == NULL) {
        st = heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (st == NULL || opus_encoder_init(st, 48000, channels, OPUS_APPLICATION_AUDIO) != 0) {
        return false;
    }
    (void)opus_encoder_ctl(st, OPUS_SET_VBR, (int32_t)0);
    (void)opus_encoder_ctl(st, OPUS_SET_SIGNAL, (int32_t)OPUS_SIGNAL_MUSIC);
    (void)opus_encoder_ctl(st, OPUS_SET_INBAND_FEC, (int32_t)0);
    (void)opus_encoder_ctl(st, OPUS_SET_DTX, (int32_t)0);
    (void)opus_encoder_ctl(st, OPUS_SET_BITRATE, (int32_t)128000);
    (void)opus_encoder_ctl(st, OPUS_SET_COMPLEXITY, (int32_t)1);
    *ch = (chan_t){.st = st, .kbps = 128, .cx = 1, .internal = internal};
    return true;
}

/* The mono states first (as before S2), then one stereo state per channel (ADR-0036 S2: a channel's stereo frames are
 * encoded by its own worker, so no state is shared) unless this image announces no stereo. */
static bool alloc_states(void)
{
    s_state_size = opus_encoder_get_size(1);
    if (s_state_size <= 0) {
        return false;
    }
    for (unsigned c = 0; c < NCH; c++) {
        if (!alloc_state(&s_ch[c], s_state_size, 1)) {
            return false;
        }
        s_states_internal += s_ch[c].internal ? 1u : 0u;
    }
    if (CONFIG_ENC_STEREO_MAX == 0) {
        return true;
    }
    s_state2_size = opus_encoder_get_size(2);
    if (s_state2_size <= 0) {
        return false;
    }
    for (unsigned c = 0; c < NCH; c++) {
        if (!alloc_state(&s_ch2[c], s_state2_size, 2)) {
            return false;
        }
        s_states2_internal += s_ch2[c].internal ? 1u : 0u;
    }
    return true;
}

/* ADR-0036 M1's K on this chip, at boot (before the link runs): channel 0's mono and stereo states encode the same
 * 20 ms frames of a test sound (two tones and noise, different on each side) at the card's default 128k c1; K = the
 * stereo encode time over the mono one. The states are reset afterwards. buf: 2 x FRAME_MAX samples. */
static void measure_k(int16_t *buf)
{
    enum { WARM = 4, RUNS = 24 };
    uint32_t rng = 0x1234567u;
    uint64_t sum[2] = {0, 0};
    unsigned char pkt[PKT_MAX];
    for (int stereo = 0; stereo < 2; stereo++) {
        chan_t *ch = stereo ? &s_ch2[0] : &s_ch[0];
        const unsigned width = stereo ? 2u : 1u;
        for (unsigned k = 0; k < WARM + RUNS; k++) {
            for (unsigned i = 0; i < FRAME_MAX; i++) {
                const float t = (float)(k * FRAME_MAX + i) / 48000.0f;
                for (unsigned side = 0; side < width; side++) {
                    rng ^= rng << 13;
                    rng ^= rng >> 17;
                    rng ^= rng << 5;
                    const float v = 6000.0f * sinf(6.2831853f * (side ? 330.0f : 220.0f) * t) +
                                    3000.0f * sinf(6.2831853f * (side ? 2900.0f : 1700.0f) * t) +
                                    (float)((int32_t)(rng & 0x1FFFu) - 0x1000);
                    buf[i * width + side] = (int16_t)v;
                }
            }
            const esp_cpu_cycle_count_t c0 = esp_cpu_get_cycle_count();
            (void)opus_encode(ch->st, buf, (int)FRAME_MAX, pkt, (int32_t)PKT_MAX);
            const uint32_t us = (uint32_t)(esp_cpu_get_cycle_count() - c0) / s_mhz;
            if (k >= WARM) {
                sum[stereo] += us;
            }
        }
        (void)opus_encoder_ctl(ch->st, OPUS_RESET_STATE);
    }
    s_k_mono_us = (uint32_t)(sum[0] / RUNS);
    s_k_stereo_us = (uint32_t)(sum[1] / RUNS);
    s_k_measured = (uint8_t)enc_frame_cost_x10(s_k_mono_us, s_k_stereo_us);

    /* The stack probe (2026-10-31): the deepest settings a block may ask (complexity 10, three bitrates), mono and
     * stereo, on this worker's stack; the high-water mark afterwards is what the stack must hold. The sound of the
     * last K frame is reused; the states are reset and back at 128k c1 afterwards. */
    static const uint16_t kbps[3] = {64, 96, 128};
    for (int stereo = 0; stereo < 2; stereo++) {
        chan_t *ch = stereo ? &s_ch2[0] : &s_ch[0];
        for (unsigned b = 0; b < 3; b++) {
            ch_settings(ch, kbps[b], 10);
            for (unsigned k = 0; k < 3; k++) {
                (void)opus_encode(ch->st, buf, (int)FRAME_MAX, pkt, (int32_t)PKT_MAX);
            }
        }
        ch_settings(ch, 128, 1);
        (void)opus_encoder_ctl(ch->st, OPUS_RESET_STATE);
    }
    s_stack_free_boot = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
}

/* What every reply announces (docs/p4-enc.md section 12): Kconfig's values, or the boot measurement's. */
static void stereo_announce(void)
{
    if (CONFIG_ENC_STEREO_MAX == 0 || s_ch2[0].st == NULL) {
        s_stereo_max = 0;
        s_stereo_k = 0;
        return;
    }
    /* 2026-10-31 (bench: a stack protection fault in "main" at every boot): a stereo Opus encode needs far more stack
     * than the 3.5 KB main task has, so worker 0 measures on its own stack, where the real encodes run. */
    s_k_waiter = xTaskGetCurrentTaskHandle();
    const uint8_t m = MEASURE_K;
    if (xQueueSend(s_w[0].q, &m, pdMS_TO_TICKS(100)) != pdTRUE || ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000)) == 0) {
        ESP_LOGW(TAG, "ENC stereo: the boot K measurement did not answer: stereo off (stereo_max 0)");
        s_stereo_max = 0;
        s_stereo_k = 0;
        return;
    }
    s_stereo_k = CONFIG_ENC_STEREO_COST_X10 ? (uint8_t)CONFIG_ENC_STEREO_COST_X10 : s_k_measured;
    s_stereo_max = CONFIG_ENC_STEREO_MAX > 0
                       ? (uint8_t)CONFIG_ENC_STEREO_MAX
                       : (uint8_t)enc_frame_stereo_max(s_stereo_k, CONFIG_ENC_STEREO_CORE_UNITS_X10);
    /* 2026-10-31: the room rule with the automatic value (stereo_max stays the 16-stream value for hubs that read only
     * it); a fixed ENC_STEREO_MAX keeps the old rule. Right channels anywhere free: enc_link reads both layouts. */
    s_stereo_room = CONFIG_ENC_STEREO_MAX < 0 ? (uint8_t)CONFIG_ENC_STEREO_CORE_UNITS_X10 : 0u;
    s_stereo_caps = ENC_B2A_CAP_RIGHT_FREE;
}

esp_err_t encoder_start(void)
{
    s_cfg = (enc_wire_cfg_t){
        .sclk_gpio = CONFIG_ENC_LINK_SCLK_GPIO,
        .mosi_gpio = CONFIG_ENC_LINK_MOSI_GPIO,
        .miso_gpio = CONFIG_ENC_LINK_MISO_GPIO,
        .cs_gpio = CONFIG_ENC_LINK_CS_GPIO,
        .ready_gpio = CONFIG_ENC_LINK_READY_GPIO,
        .report_s = CONFIG_ENC_WIRE_REPORT_S,
    };
    enc_wire_slave_pins_input(&s_cfg); /* the start-up guard: nothing driven until the link is quiet */
    s_mhz = esp_rom_get_cpu_ticks_per_us();
    link_t *l = &s_l;
    memset(l, 0, sizeof *l);
    enc_link_b_init(&l->b);
    l->boot_id = (uint16_t)esp_random();
    if (l->boot_id == 0) {
        l->boot_id = 1;
    }
    l->fb = 4;
    l->kbps = 128;
    l->cx = 1;
    l->restart_next = 0xFFFFu;
    l->last_core1 = 0xAAAAu; /* channel c on core c % 2 */

    /* The link's DMA buffers come first (the 256 KB L2 cache leaves little DMA-capable internal RAM), then the
     * worker stacks; the states take what internal RAM is left. */
    const size_t dma0 = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    for (int i = 0; i < DEPTH; i++) {
        s_link_tx[i] = enc_wire_dma_buf();
        s_link_rx[i] = enc_wire_dma_buf();
        if (s_link_tx[i] == NULL || s_link_rx[i] == NULL) {
            ESP_LOGE(TAG, "ENC start FAILED: no DMA memory for the link buffers (DMA heap %u, largest %u)",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGI(TAG, "ENC link buffers first: %d x %u B DMA internal (tx0 %p rx0 %p), DMA heap %u -> %u", 2 * DEPTH,
             (unsigned)ENC_LINK_MAX_XFER, (void *)s_link_tx[0], (void *)s_link_rx[0], (unsigned)dma0,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    s_free_q = xQueueCreate(NPKT, sizeof(uint32_t));
    s_done_q = xQueueCreate(NPKT, sizeof(uint32_t));
    s_pkt = heap_caps_calloc(NPKT, sizeof(pkt_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_free_q == NULL || s_done_q == NULL || s_pkt == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (uint32_t i = 0; i < NPKT; i++) {
        (void)xQueueSend(s_free_q, &i, 0);
    }
    for (unsigned i = 0; i < NBUF; i++) {
        s_frame[i].pcm = heap_caps_calloc(NCH, sizeof(int16_t) * 2u * FRAME_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_frame[i].pcm == NULL) {
            return ESP_ERR_NO_MEM;
        }
        atomic_store(&s_frame[i].pending, 0);
    }
    for (int c = 0; c < 2; c++) {
        s_w[c].core = c;
        s_w[c].q = xQueueCreate(NBUF, sizeof(uint8_t));
        if (s_w[c].q == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    const size_t heap0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    for (int c = 0; c < 2; c++) {
        if (xTaskCreatePinnedToCore(worker_task, c == 0 ? "enc_w0" : "enc_w1", WORKER_STACK, &s_w[c],
                                    CONFIG_ENC_WORKER_PRIORITY, &s_w[c].task, c) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreate(reporter_task, "enc_rep", 4096, NULL, 1, &s_rep_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    /* The link buffers are held already: the states go internal only while the kept-free margin stays. */
    if (!alloc_states()) {
        ESP_LOGE(TAG, "ENC start FAILED: no memory for %u Opus states of %d B (stereo %d B)", (unsigned)NCH,
                 s_state_size, s_state2_size);
        return ESP_ERR_NO_MEM;
    }
    stereo_announce(); /* before the link task: the first reply announces it */
    ESP_LOGI(TAG,
             "ENC boot %04x: chip at %" PRIu32 " MHz, L2 cache %s, Opus CELT code %s, %u Opus mono states of %d B (%u "
             "internal, %u PSRAM, %d KB internal kept free), 48 kHz mono AUDIO CBR, settings from the hub's blocks "
             "(default 128k c1), channel c on core c %% 2 (priority %d), link task core 0 priority %d, %d transactions "
             "queued ahead; link SPI2 SCLK %d MOSI %d MISO %d CS %d B_READY %d, CRC selftest %s; heap int %u (was %u "
             "before the workers) psram %u",
             l->boot_id, s_mhz,
#if CONFIG_CACHE_L2_CACHE_256KB
             "256 KB",
#elif CONFIG_CACHE_L2_CACHE_512KB
             "512 KB",
#else
             "128 KB",
#endif
             CONFIG_ENC_CAP_OPUS_IRAM ? "in IRAM" : "in flash", (unsigned)NCH, s_state_size, s_states_internal,
             (unsigned)(NCH - s_states_internal), CONFIG_ENC_STATES_RESERVE_KB, CONFIG_ENC_WORKER_PRIORITY,
             CONFIG_ENC_LINK_PRIORITY, DEPTH, s_cfg.sclk_gpio, s_cfg.mosi_gpio, s_cfg.miso_gpio, s_cfg.cs_gpio,
             s_cfg.ready_gpio, enc_link_crc32_selftest() ? "ok" : "FAILED",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap0,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    /* ADR-0036 S2: what the hub reads in every reply, and the boot measurement behind it (M1's K on this chip). */
    ESP_LOGI(TAG,
             "ENC stereo: %u Opus stereo states of %d B (%u internal, %u PSRAM); boot K at 128k c1: mono %" PRIu32
             " us, stereo %" PRIu32 " us a 20 ms frame -> K %u.%u; announces stereo_max %u (%s) stereo_cost_x10 %u (%s)"
             " stereo_room_x10 %u (%s) caps %02x",
             s_ch2[0].st != NULL ? (unsigned)NCH : 0u, s_state2_size, s_states2_internal,
             s_ch2[0].st != NULL ? (unsigned)(NCH - s_states2_internal) : 0u, s_k_mono_us, s_k_stereo_us,
             s_k_measured / 10u, s_k_measured % 10u, s_stereo_max,
             CONFIG_ENC_STEREO_MAX >= 0 ? "Kconfig" : "from K and the core room " STR(CONFIG_ENC_STEREO_CORE_UNITS_X10),
             s_stereo_k, CONFIG_ENC_STEREO_COST_X10 ? "Kconfig" : "measured", s_stereo_room,
             s_stereo_room ? "the room rule: stereo by the frame's streams" : "none: stereo_max alone", s_stereo_caps);
    if (s_k_measured != 0) {
        /* The stack the encodes need (K at c1 and the probe at c10, 64/96/128k, mono and stereo, on worker 0). */
        ESP_LOG_LEVEL(s_stack_free_boot < STACK_LOW_B ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                      "ENC stack: worker 0 used at most %" PRIu32 " of %u B after the K measurement and the probe "
                      "(complexity 10, 64/96/128k, mono and stereo): %" PRIu32 " B left%s",
                      (uint32_t)WORKER_STACK - s_stack_free_boot, (unsigned)WORKER_STACK, s_stack_free_boot,
                      s_stack_free_boot < STACK_LOW_B ? " - LOW: raise ENC_WORKER_STACK_KB" : "");
    }
    return xTaskCreatePinnedToCore(link_task, "enc_link", 8192, NULL, CONFIG_ENC_LINK_PRIORITY, NULL, 0) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}

#else /* !CONFIG_ENC_ROLE_ENCODER */

esp_err_t encoder_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
