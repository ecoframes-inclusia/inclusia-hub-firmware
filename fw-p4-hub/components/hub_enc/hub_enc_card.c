/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_enc, the encoder card (CONFIG_HUB_ENC_MODE_CARD; docs/p4-enc.md section 10, docs/multicast.md "Encoder-card
 * streams", ADR-0035; our goal of 2026-10-25: the second P4 encodes all 16 phone streams).
 *
 * - net_mcast is the clock: its tap hands every 5 ms block (net_mcast_enc_block_t, audio task) to block_cb(), which
 *   takes one of NSLOT slots (hub_enc_feed.h), writes its header and wakes the copier task (CONFIG_HUB_ENC_FEED_TASK,
 *   the link task's core, above it): the copier packs the samples the wire needs (24 bit, per active channel) into the
 *   slot's PSRAM buffer and wakes the link task. Without the copier (variant enccpu) block_cb packs it itself. Nothing
 *   else happens in the audio task (docs/p4-enc.md section 10 "The feed").
 * - The link task (SPI2 master, 16 link channels: link channel c = stream c + 1) takes the slots in order. Each block
 *   gets one enc_link seq (a block it could not clock is "not ready": the encoder sees the gap), so seq and the tap
 *   position stay in step; more than HUB_ENC_BACKLOG_BLOCKS blocks behind, the oldest is not clocked (backlog_skip),
 *   up to it a late block is still sent (backlog_late: above the old limit of 2); a session starts only at a block
 *   whose position is a multiple of frame_blocks x 240 (net_mcast's frame grid). The block carries the tap position
 *   (`pos`); the encoder returns it in each record and hub_enc hands it to net_mcast unchanged (positions round trip,
 *   no time conversion).
 * - B_READY is read no sooner than ENC_WIRE_READY_SETTLE_US after a transaction (the encoder keeps two transactions
 *   queued, so it is low again at once) and polled for up to ENC_LINK_READY_WAIT_US while the encoder is present.
 * - The link's state goes to net_mcast_enc_set_link() on every change of up / boot_id / state and once a second:
 *   up = present (enc_link_a_t) with a reply of the current session in state RUNNING or OVERLOAD. net_mcast does the
 *   adoption, the fallback to the hub's own encoders and the mid-show rule (np_encsrc_rule).
 * - One ENC_LINK line every report_s seconds from a low-priority reporter task. The link task, the copier and
 *   block_cb never log: the reporter prints the link's UP/DOWN changes too (docs/p4-enc.md section 10 "Priorities
 *   and the console").
 * - Stereo streams (ADR-0036 S2, docs/p4-enc.md section 12, hub_enc_stereo.h): block_cb latches the frame's active
 *   streams and stereo layout at each frame start (hub_enc_stereo_block, every block, also one without a slot); the
 *   copier packs left and right (or rule 3's mix where the card cannot take a stream); the link task sends the layout,
 *   checks each record against its frame's stereo bits and TOC, and tells net_mcast the card's stereo_max, K and the
 *   streams it encodes in stereo. The stereo bits go only to an encoder whose replies say stereo_max >= 1.
 * - 2026-10-31 (bench M1 follow-ups, section 12 "Free right channels and the encoder's room"): an encoder that
 *   announces stereo_room_x10 gets as many stereo streams as fit the frame's streams (net_mcast is told that as
 *   stereo_max), one with stereo_caps RIGHT_FREE gets right channels anywhere free; the streams sent mono although
 *   asked stereo, by reason, go in the ENC_LINK line (mono_cap / mono_room) and, with NET_MCAST_STEREO_ROOM, to
 *   net_mcast.
 */
#include "hub_enc_card.h"

#include "sdkconfig.h"

#if CONFIG_HUB_ENC_MODE_CARD

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "enc_link.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub_enc_feed.h"
#include "hub_enc_stereo.h"
#include "net_mcast.h"
#if CONFIG_HUB_ENC_FEED_TASK
#define FEED_MODE "task"
#else
#define FEED_MODE "cpu"
#endif
#define STR_(x) #x
#define STR(x)  STR_(x)

#ifndef NET_MCAST_ENCODER
#error "hub_enc (encoder card) needs net_mcast's encoder-card source (contract multicast-encoder-source)"
#endif
#if CONFIG_HUB_ENC_FEED_TASK && CONFIG_HUB_ENC_FEED_PRIORITY <= CONFIG_HUB_ENC_PRIORITY
#error "HUB_ENC_FEED_PRIORITY must be above HUB_ENC_PRIORITY: the copier hands each block to the link task"
#endif

static const char *TAG = "hub_enc";

#define HOST     SPI2_HOST
#define NCH      ENC_LINK_MAX_CHANNELS
#define NSLOT    HUB_ENC_FEED_SLOTS
#define BLK      ENC_LINK_BLOCK_FRAMES
#define TAPHIST  64u /* tap times of the last blocks, for the frames' latency */
#define MAX_RECS 64u
#define PCM_BYTES ((size_t)NCH * ENC_LINK_CHANNEL_BYTES) /* 11,520: the payload's samples in wire format */

/* The slot headers in internal RAM; the samples in wire format (enc_link_pcm_put: 24 bit, channel after channel) in
 * PSRAM, only the active channels written. */
typedef struct {
    uint64_t pos;
    int64_t t_us;
    uint16_t active, kbps; /* active: the block's (net_mcast's); the frame's latched one is lay.active */
    uint8_t cx, fb, channels, n_frames;
    uint8_t chan[NCH];
    uint8_t chan_r[NCH];  /* a stereo stream's right channel (net_mcast_enc_block_t.chan_r) */
    hub_enc_layout_t lay; /* the link layout of this block (hub_enc_stereo_block) */
    const int32_t *src; /* the tap's samples: valid until the next block is packed into them (hub_enc_feed.h) */
    uint8_t *pcm;       /* PCM_BYTES */
} slot_t;

static enc_wire_cfg_t s_cfg;
static slot_t s_slot[NSLOT];
static hub_enc_feed_t s_feed;
static TaskHandle_t s_task;
#if CONFIG_HUB_ENC_FEED_TASK
static TaskHandle_t s_cp_task;
#endif
static hub_enc_stereo_t s_stereo; /* block_cb's (the audio task); the reporter reads its counters */
static atomic_uint s_card;        /* the encoder's stereo fields while the link is up, else 0 (set by the link task):
                                     stereo_max | K << 8 | room << 16 | caps << 24 (hub_enc_card_t) */
static atomic_uint s_told_max;    /* block_cb: hub_enc_stereo_told_max() of the last block (net_mcast's stereo_max) */
static atomic_uint s_mono;        /* block_cb: the last frame start's mono_cap | mono_room << 16 */

/* The bytes the wire needs, straight from the tap's samples: each channel of the frame once (with the right channels
 * of its stereo streams, and rule 3's mix where the card cannot take one), 24 bit. */
static void slot_pack(slot_t *s)
{
    hub_enc_stereo_pack(s->pcm, s->src, s->channels, BLK, s->chan, s->chan_r, &s->lay);
}

#if CONFIG_HUB_ENC_FEED_TASK
/* The copier (the link task's core, above the link task): packs each due slot while its samples are valid, then wakes
 * the link task. A copy that ends after the guard, or after the next tap call, is torn (hub_enc_feed.h). */
static void copier_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int i;
        while ((i = hub_enc_feed_copy_take(&s_feed, (uint32_t)esp_timer_get_time())) >= 0) {
            slot_pack(&s_slot[i]);
            (void)hub_enc_feed_copy_done(&s_feed, i, (uint32_t)esp_timer_get_time());
        }
        xTaskNotifyGive(s_task);
    }
}
#endif

/* net_mcast's tap, in the audio task: hand the block on and return, never block or log. */
static void block_cb(void *ctx, const net_mcast_enc_block_t *b)
{
    (void)ctx;
#if CONFIG_HUB_ENC_FEED_STATS
    const uint32_t c0 = esp_cpu_get_cycle_count();
#endif
    hub_enc_feed_next_block(&s_feed);
    /* Every block, with a slot or not: the frame's layout is latched at its first block (hub_enc_stereo.h). */
    hub_enc_layout_t lay;
    const unsigned cv = atomic_load_explicit(&s_card, memory_order_relaxed);
    const hub_enc_card_t card = {.stereo_max = (uint8_t)cv, .cost_x10 = (uint8_t)(cv >> 8),
                                 .room_x10 = (uint8_t)(cv >> 16), .caps = (uint8_t)(cv >> 24)};
    hub_enc_stereo_block_card(&s_stereo, b->pos, b->frame_blocks, b->active, b->stereo, &card, &lay);
    atomic_store_explicit(&s_told_max, hub_enc_stereo_told_max(&s_stereo, &card), memory_order_relaxed);
    atomic_store_explicit(&s_mono, (unsigned)s_stereo.mono_cap | (unsigned)s_stereo.mono_room << 16,
                          memory_order_relaxed);
#if CONFIG_HUB_ENC_FEED_TASK
    const bool running = s_task != NULL && s_cp_task != NULL;
#else
    const bool running = s_task != NULL;
#endif
    const int i = running ? hub_enc_feed_claim(&s_feed) : -1;
    /* (audio_hub's stereo stream tap is up to 32 wide: 16 + 2 x the stereo feeds) */
    if (!running ||
        (i >= 0 && (b->n_frames != BLK || b->channels == 0 || b->channels > HUB_ENC_TAP_CHANNELS_MAX))) {
        atomic_fetch_add_explicit(&s_feed.full, 1u, memory_order_relaxed); /* (never with net_mcast's tap) */
    } else if (i >= 0) {
        slot_t *s = &s_slot[i];
        s->pos = b->pos;
        s->t_us = b->t_us;
        s->active = b->active;
        s->kbps = b->kbps;
        s->cx = b->complexity;
        s->fb = b->frame_blocks;
        s->channels = b->channels;
        s->n_frames = (uint8_t)b->n_frames;
        memcpy(s->chan, b->chan, NCH);
        memcpy(s->chan_r, b->chan_r, NCH);
        s->lay = lay;
        s->src = b->frames;
#if CONFIG_HUB_ENC_FEED_TASK
        hub_enc_feed_copy_due(&s_feed, i, (uint32_t)esp_timer_get_time());
        hub_enc_feed_publish(&s_feed);
        xTaskNotifyGive(s_cp_task);
#else
        slot_pack(s);
        hub_enc_feed_cpu_copied(&s_feed, i);
        hub_enc_feed_publish(&s_feed);
        xTaskNotifyGive(s_task);
#endif
    }
#if CONFIG_HUB_ENC_FEED_STATS
    hub_enc_feed_cb_time(&s_feed, esp_cpu_get_cycle_count() - c0);
#endif
}

/* ---- the report --------------------------------------------------------------------------------------------- */

typedef struct {
    int64_t t_s;
    bool present, up;
    uint16_t boot_id, session;
    uint8_t b_state, depth;
    enc_link_a_stats_t st;
    uint32_t bad, spi_err, overflow, align_skip, backlog_skip, torn_skip, pos_gaps, records, stale, mcast_err, rec_late;
    uint32_t backlog_late, backlog_max;
    uint32_t xfer_avg, xfer_max, lat_avg, lat_max, b_rx_bad, b_rx_gaps, b_dropped, b_load, link_reports;
    uint16_t active, kbps;
    uint8_t cx;
    /* stereo (ADR-0036 S2) */
    uint8_t stereo_max, stereo_k, stereo_room, stereo_caps;
    uint16_t stereo_now, mono_cap, mono_room;
    uint32_t st_frames, st_free, st_over_max, st_no_room, st_layout_bad, st_rec_not_asked, st_rec_toc;
    hub_enc_feed_window_t feed; /* the last report window */
    uint32_t feed_torn;         /* total */
    uint32_t window_errors;     /* new errors in the window (hub_enc_clean_window) */
    bool clean;
} snap_t;

static snap_t s_snap;
static atomic_bool s_snap_busy;
static TaskHandle_t s_rep_task;
static hub_enc_events_t s_events;

/* The reporter's notification bits. */
#define REP_SNAP  (1u << 0) /* s_snap is ready */
#define REP_EVENT (1u << 1) /* s_events has a link change */

#if CONFIG_HUB_ENC_FEED_STATS
/* CPU cycles -> tenths of a microsecond */
static uint32_t cyc_to_us10(uint32_t cycles)
{
    return (uint32_t)(((uint64_t)cycles * 10u) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
}
#endif

static void reporter_task(void *arg)
{
    for (;;) {
        uint32_t bits = 0;
        (void)xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        hub_enc_event_t ev;
        while (hub_enc_events_take(&s_events, &ev)) {
            ESP_LOGI(TAG, "encoder card link %s (boot %04x, state %u); changed at %" PRId64 " ms",
                     ev.up ? "UP" : "DOWN", ev.boot_id, ev.state, ev.t_us / 1000);
        }
        const uint32_t lost = hub_enc_events_lost(&s_events);
        if (lost) {
            ESP_LOGW(TAG, "encoder card link: %" PRIu32 " more UP/DOWN change(s) not printed", lost);
        }
        if (!(bits & REP_SNAP)) {
            continue;
        }
        const snap_t *s = &s_snap;
        const uint64_t errors = (uint64_t)s->bad + s->spi_err + s->st.ack_miss + s->b_rx_bad + s->overflow +
                                s->mcast_err + s->torn_skip;
#if CONFIG_HUB_ENC_FEED_STATS
        /* docs/p4-enc.md section 10 "The feed": what hub_enc costs the audio task per 5 ms block (cb_us), the
         * copier's copies (tap call to the copy's end; torn above HUB_ENC_FEED_GUARD_US), in this window. */
        const hub_enc_feed_window_t *f = &s->feed;
        const uint32_t avg10 = cyc_to_us10(f->cb_avg_cycles), max10 = cyc_to_us10(f->cb_max_cycles);
        ESP_LOGI(TAG,
                 "ENC_FEED t=%" PRId64 "s mode=%s blocks=%" PRIu32 " | cb_us avg=%" PRIu32 ".%" PRIu32 " max=%" PRIu32
                 ".%" PRIu32 " | task=%" PRIu32 " copy_us avg=%" PRIu32 " max=%" PRIu32 " guard=%u | cpu=%" PRIu32
                 " | torn next=%" PRIu32 " guard=%" PRIu32 " full=%" PRIu32 " | totals torn=%" PRIu32
                 " full=%" PRIu32,
                 s->t_s, FEED_MODE, f->blocks, avg10 / 10, avg10 % 10, max10 / 10, max10 % 10, f->copies_task,
                 f->copy_avg_us, f->copy_max_us, HUB_ENC_FEED_GUARD_US, f->copies_cpu, f->torn_next, f->torn_guard,
                 f->full, s->feed_torn, s->overflow);
#endif
        ESP_LOGI(TAG,
                 "ENC_LINK t=%" PRId64 "s khz=%" PRIu32 " state=%s up=%d boot=%04x enc_state=%u depth=%u session=%u"
                 " | active=%04x %uk c%u | blocks=%" PRIu32 " not_ready=%" PRIu32 " align_skip=%" PRIu32
                 " backlog_skip=%" PRIu32 " backlog_late=%" PRIu32 " backlog_max=%" PRIu32 " torn_skip=%" PRIu32
                 " overflow=%" PRIu32 " pos_gaps=%" PRIu32
                 " spi_err=%" PRIu32 " bad=%" PRIu32
                 " (magic %" PRIu32 " crc %" PRIu32 " length %" PRIu32 " format %" PRIu32 ") ack_miss=%" PRIu32
                 " reply_gaps=%" PRIu32 " b_restarts=%" PRIu32 " sessions=%" PRIu32 " absent=%" PRIu32
                 " | records=%" PRIu32 " stale=%" PRIu32 " mcast_err=%" PRIu32 " lat_ms avg=%" PRIu32 ".%" PRIu32
                 " max=%" PRIu32 ".%" PRIu32 " over_budget=%" PRIu32 " | encoder load=%" PRIu32 " dropped=%" PRIu32
                 " rx_bad=%" PRIu32 " rx_gaps=%" PRIu32 " | xfer_us avg=%" PRIu32 " max=%" PRIu32
                 " | stereo max=%u K=%u room=%u caps=%02x streams=%04x frames=%" PRIu32 " free=%" PRIu32
                 " over_max=%" PRIu32 " no_room=%" PRIu32 " mono_cap=%04x mono_room=%04x"
                 " layout_bad=%" PRIu32 " rec_not_asked=%" PRIu32 " rec_toc=%" PRIu32
                 " | link_reports=%" PRIu32 " | errors=%" PRIu64 " window=%" PRIu32 "%s",
                 s->t_s, s_cfg.clock_hz / 1000u, s->present ? "present" : "absent", s->up ? 1 : 0, s->boot_id,
                 s->b_state, s->depth, s->session, s->active, s->kbps, s->cx, s->st.blocks, s->st.not_ready,
                 s->align_skip, s->backlog_skip, s->backlog_late, s->backlog_max, s->torn_skip, s->overflow,
                 s->pos_gaps, s->spi_err, s->bad,
                 s->st.replies_bad[ENC_LINK_E_MAGIC], s->st.replies_bad[ENC_LINK_E_CRC],
                 s->st.replies_bad[ENC_LINK_E_LENGTH], s->st.replies_bad[ENC_LINK_E_FORMAT], s->st.ack_miss,
                 s->st.reply_gaps, s->st.b_restarts, s->st.sessions, s->st.absent_events, s->records, s->stale,
                 s->mcast_err, s->lat_avg / 1000, (s->lat_avg % 1000) / 100, s->lat_max / 1000,
                 (s->lat_max % 1000) / 100, s->rec_late, s->b_load, s->b_dropped, s->b_rx_bad, s->b_rx_gaps,
                 s->xfer_avg, s->xfer_max, s->stereo_max, s->stereo_k, s->stereo_room, s->stereo_caps,
                 s->stereo_now, s->st_frames, s->st_free, s->st_over_max, s->st_no_room, s->mono_cap, s->mono_room,
                 s->st_layout_bad, s->st_rec_not_asked, s->st_rec_toc, s->link_reports, errors,
                 s->window_errors, s->clean ? " CLEAN" : "");
        atomic_store(&s_snap_busy, false);
    }
}

/* ---- the link task ------------------------------------------------------------------------------------------- */

typedef struct {
    enc_link_a_t a;
    spi_device_handle_t dev;
    uint8_t *tx, *rx;
    size_t L, W; /* the frame length and the bytes clocked (L rounded up to 128) */
    int64_t last_end;
    bool have_pos;
    uint64_t next_pos;
    /* the last good reply */
    bool have_reply;
    enc_link_b2a_hdr_t r;
    /* what net_mcast was told */
    bool told_up;
    uint16_t told_boot;
    uint8_t told_state;
    int64_t next_tell;
    /* tap times by block position */
    uint64_t tap_pos[TAPHIST];
    int64_t tap_t[TAPHIST];
    /* counters */
    uint32_t spi_err, align_skip, backlog_skip, torn_skip, pos_gaps, records, stale, mcast_err, rec_late, link_reports;
    uint32_t backlog_late; /* sent with more than HUB_ENC_FEED_BACKLOG_DEFAULT published (skipped before 10-28) */
    uint32_t backlog_max;  /* the most published and not released at a peek, in this report window */
    hub_enc_feed_totals_t feed_prev;
    hub_enc_clean_t clean;
    uint64_t xfer_sum, lat_sum;
    uint32_t xfer_n, xfer_max, lat_n, lat_max;
    uint16_t active, kbps;
    uint8_t cx, fb;
    /* stereo (ADR-0036 S2) */
    hub_enc_stereo_hist_t hist; /* each frame's stereo bits, for its records */
    uint16_t stereo_now;        /* the stereo_mask of the last block sent: the streams the card encodes in stereo */
    uint8_t told_stereo_max;
    uint16_t told_stereo;
    uint32_t told_mono; /* mono_cap | mono_room << 16 told */
    uint32_t layout_bad, rec_not_asked, rec_toc;
} link_t;

static link_t s_l;
static net_mcast_enc_frame_t s_frames[MAX_RECS];

static bool link_up(const link_t *l)
{
    return l->a.state == ENC_A_PRESENT && l->have_reply && l->r.session == l->a.session &&
           (l->r.state == ENC_B_STATE_RUNNING || l->r.state == ENC_B_STATE_OVERLOAD);
}

static void tell(link_t *l, bool force)
{
    const bool up = link_up(l);
    const uint16_t boot = l->have_reply ? l->r.boot_id : 0;
    const uint8_t state = l->have_reply ? l->r.state : 0;
    /* Stereo only to an encoder that says it can, while the link is up (docs/p4-enc.md section 12). With the room rule
     * (2026-10-31) net_mcast's stereo_max is the frame's cap for its streams (block_cb's), else the reply's. */
    const unsigned cv = up ? (unsigned)l->r.stereo_max | (unsigned)l->r.stereo_cost_x10 << 8 |
                                 (unsigned)l->r.stereo_room_x10 << 16 | (unsigned)l->r.stereo_caps << 24
                           : 0u;
    atomic_store_explicit(&s_card, cv, memory_order_relaxed);
    const unsigned told = atomic_load_explicit(&s_told_max, memory_order_relaxed);
    const uint8_t stereo_max = up ? (uint8_t)(l->r.stereo_room_x10 ? told : l->r.stereo_max) : 0;
    const uint16_t stereo = up ? l->stereo_now : 0;
    const uint32_t mono = up ? atomic_load_explicit(&s_mono, memory_order_relaxed) : 0u;
    const int64_t now = esp_timer_get_time();
    if (!force && up == l->told_up && boot == l->told_boot && state == l->told_state &&
        stereo_max == l->told_stereo_max && stereo == l->told_stereo && mono == l->told_mono && now < l->next_tell) {
        return;
    }
    const net_mcast_enc_link_t x = {
        .up = up,
        .boot_id = boot,
        .state = state,
        .channels = NCH,
        .load_permille = l->have_reply ? l->r.load_permille : 0,
        .dropped = l->have_reply ? l->r.enc_dropped : 0,
#ifdef NET_MCAST_STEREO
        .stereo_max = stereo_max,
        .stereo_cost_x10 = up ? l->r.stereo_cost_x10 : 0,
        .enc_stereo = stereo, /* link channel c = stream c + 1: the same bits */
#endif
#ifdef NET_MCAST_STEREO_ROOM /* (2026-10-31: these three at the end of net_mcast_enc_link_t) */
        .stereo_room_x10 = up ? l->r.stereo_room_x10 : 0,
        .enc_mono_cap = (uint16_t)mono,
        .enc_mono_room = (uint16_t)(mono >> 16),
#endif
    };
    (void)net_mcast_enc_set_link(&x);
    if (up != l->told_up || boot != l->told_boot) {
        const hub_enc_event_t ev = {.up = up, .boot_id = boot, .state = state, .t_us = now};
        (void)hub_enc_events_put(&s_events, &ev); /* the reporter prints it (this task never logs) */
        if (s_rep_task != NULL) {
            xTaskNotify(s_rep_task, REP_EVENT, eSetBits);
        }
    }
    l->told_up = up;
    l->told_boot = boot;
    l->told_state = state;
    l->told_stereo_max = stereo_max;
    l->told_stereo = stereo;
    l->told_mono = mono;
    l->next_tell = now + 1000000;
    l->link_reports++;
}

static int64_t tap_time(const link_t *l, uint64_t pos)
{
    const unsigned i = (unsigned)((pos / BLK) % TAPHIST);
    return l->tap_pos[i] == pos ? l->tap_t[i] : 0;
}

static void take_records(link_t *l, const uint8_t *payload, const enc_link_b2a_hdr_t *r)
{
    if (r->type != ENC_B2A_OPUS || r->n_records == 0) {
        return;
    }
    if (r->session != l->a.session) {
        l->stale += r->n_records; /* frames of a session the hub has left */
        return;
    }
    enc_link_rec_iter_t it;
    enc_link_rec_iter_init(&it, payload, r);
    enc_link_rec_t rec;
    size_t n = 0;
    const int64_t now = esp_timer_get_time();
    while (n < MAX_RECS && enc_link_rec_next(&it, &rec)) {
        /* A stereo frame only where its frame's first block asked, a TOC that agrees with the record (section 12). */
        const hub_enc_rec_check_t chk = hub_enc_stereo_rec_check(&l->hist, &rec);
        if (chk != HUB_ENC_REC_OK) {
            if (chk == HUB_ENC_REC_NOT_ASKED) {
                l->rec_not_asked++;
            } else {
                l->rec_toc++;
            }
            continue;
        }
        s_frames[n] = (net_mcast_enc_frame_t){
            .stream = (uint8_t)(rec.channel + 1u),
            .flags = (rec.flags & ENC_REC_F_RESTART) ? NET_MCAST_ENC_FLAG_RESTART : 0,
            .len = rec.len,
            .pos = rec.pos,
            .data = rec.data,
        };
        n++;
        /* From the tap time of the frame's last block to now. */
        const int64_t t_last = tap_time(l, rec.pos + (uint64_t)(l->fb - 1u) * BLK);
        if (t_last > 0) {
            const uint32_t lat = (uint32_t)(now - t_last);
            l->lat_sum += lat;
            l->lat_n++;
            l->lat_max = lat > l->lat_max ? lat : l->lat_max;
            if (lat > (uint32_t)CONFIG_HUB_ENC_BUDGET_MS * 1000u) {
                l->rec_late++;
            }
        }
    }
    l->records += (uint32_t)n;
    if (n > 0 && net_mcast_enc_frames(s_frames, n) != ESP_OK) {
        l->mcast_err++;
    }
}

/* One block numbered (enc_link_a_next already called): B_READY, the transaction, the reply. */
static void clock_block(link_t *l)
{
    while (esp_timer_get_time() - l->last_end < ENC_WIRE_READY_SETTLE_US) {
        esp_rom_delay_us(10);
    }
    bool ready = gpio_get_level(s_cfg.ready_gpio) == 0;
    if (!ready && l->a.state == ENC_A_PRESENT) {
        const int64_t t0 = esp_timer_get_time();
        while (!ready && esp_timer_get_time() - t0 < ENC_LINK_READY_WAIT_US) {
            esp_rom_delay_us(10);
            ready = gpio_get_level(s_cfg.ready_gpio) == 0;
        }
    }
    if (!ready) {
        const enc_link_a_state_t before = l->a.state;
        enc_link_a_not_ready(&l->a);
        if (before != l->a.state) {
            tell(l, true);
        }
        return;
    }
    /* W bytes (a multiple of the cache line) into 128-aligned DMA buffers: the driver never copies them, and with
     * ALIGN_MANUAL it would refuse (spi_err) rather than allocate a private RX buffer per transaction. */
    spi_transaction_t t = {.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL, .length = l->W * 8, .tx_buffer = l->tx,
                           .rx_buffer = l->rx};
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err = spi_device_transmit(l->dev, &t);
    l->last_end = esp_timer_get_time();
    const uint32_t us = (uint32_t)(l->last_end - t0);
    l->xfer_sum += us;
    l->xfer_n++;
    l->xfer_max = us > l->xfer_max ? us : l->xfer_max;

    enc_link_b2a_hdr_t r = {0};
    const uint8_t *pl = NULL;
    enc_link_err_t e = ENC_LINK_E_SHORT;
    if (err != ESP_OK) {
        l->spi_err++;
    } else {
        e = enc_link_b2a_parse(l->rx, l->W, &r, &pl); /* the encoder may fill its reply up to W */
    }
    const bool changed = enc_link_a_sent(&l->a, e, e == ENC_LINK_OK ? &r : NULL);
    if (e == ENC_LINK_OK) {
        l->r = r;
        l->have_reply = true;
        take_records(l, pl, &r);
    }
    tell(l, changed);
}

static void do_block(link_t *l, const slot_t *s)
{
    /* Every tap block gets one seq; one the ring lost counts as not clocked. */
    if (l->have_pos && s->pos != l->next_pos) {
        const uint64_t d = s->pos > l->next_pos ? (s->pos - l->next_pos) / BLK : 0;
        l->pos_gaps++;
        if (d > 0 && d <= 4 * ENC_LINK_MAX_GAP_BLOCKS && !l->a.new_session) {
            for (uint64_t k = 0; k < d; k++) {
                enc_link_a2b_hdr_t g = {0};
                enc_link_a_next(&l->a, &g);
                enc_link_a_not_ready(&l->a);
            }
        } else if (!l->a.new_session) {
            l->a.new_session = true; /* far off: a new session at the next frame boundary */
            l->a.numbered_start = false;
        }
    }
    l->have_pos = true;
    l->next_pos = s->pos + BLK;
    const unsigned ti = (unsigned)((s->pos / BLK) % TAPHIST);
    l->tap_pos[ti] = s->pos;
    l->tap_t[ti] = s->t_us;
    l->active = s->lay.active;
    l->kbps = s->kbps;
    l->cx = s->cx;

    const uint8_t fb = s->fb ? s->fb : 4u;
    l->fb = fb;
    if (l->a.new_session && (s->pos % ((uint64_t)fb * BLK)) != 0) {
        l->align_skip++; /* a session starts on the frame grid */
        return;
    }
    const uint16_t active = s->lay.active; /* the frame's, latched at its first block */
    enc_link_a2b_hdr_t h = {
        .type = active ? ENC_A2B_PCM : ENC_A2B_IDLE,
        .channels = NCH,
        .frames = active ? BLK : 0,
        .payload_len = active ? (uint16_t)(NCH * ENC_LINK_CHANNEL_BYTES) : 0,
        .active_mask = active,
        .bitrate_kbps = s->kbps,
        .complexity = s->cx,
        .frame_blocks = fb,
        .pos = s->pos,
        .pts_us = 0, /* the card does not use it (docs/multicast.md) */
        .stereo_mask = active ? s->lay.stereo_mask : 0,
        .right_base = active ? s->lay.right_base : 0,
        .stereo_flags = active ? s->lay.stereo_flags : 0,
    };
    if (!enc_link_stereo_ok(&h)) { /* (never: hub_enc_stereo places them) mono rather than a bad block */
        l->layout_bad++;
        h.stereo_mask = 0;
        h.right_base = 0;
        h.stereo_flags = 0;
    }
    l->stereo_now = h.stereo_mask;
    enc_link_a_next(&l->a, &h);
    if (active) {
        /* The slot is in wire format already (slot_pack): the frame's channels' bytes (its stereo streams' right
         * channels too) into the DMA buffer. */
        const uint16_t wire = h.stereo_mask ? s->lay.wire : active;
        uint8_t *payload = enc_link_payload(l->tx);
        for (unsigned c = 0; c < NCH; c++) {
            if (wire & (1u << c)) {
                const size_t o = (size_t)c * ENC_LINK_CHANNEL_BYTES;
                memcpy(payload + o, s->pcm + o, ENC_LINK_CHANNEL_BYTES);
            }
        }
    }
    enc_link_a2b_seal(l->tx, l->L, &h);
    clock_block(l);
}

static void report(link_t *l, int64_t now, int64_t t_start)
{
    if (atomic_load(&s_snap_busy)) {
        return;
    }
    snap_t *s = &s_snap;
    *s = (snap_t){
        .t_s = (now - t_start) / 1000000,
        .present = l->a.state == ENC_A_PRESENT,
        .up = link_up(l),
        .boot_id = l->have_reply ? l->r.boot_id : 0,
        .session = l->a.session,
        .b_state = l->have_reply ? l->r.state : 0,
        .depth = l->have_reply ? l->r.queue_depth : 0,
        .st = l->a.st,
        .spi_err = l->spi_err,
        .overflow = atomic_load(&s_feed.full),
        .align_skip = l->align_skip,
        .backlog_skip = l->backlog_skip,
        .backlog_late = l->backlog_late,
        .backlog_max = l->backlog_max,
        .torn_skip = l->torn_skip,
        .feed_torn = atomic_load(&s_feed.torn_next) + atomic_load(&s_feed.torn_guard),
        .pos_gaps = l->pos_gaps,
        .records = l->records,
        .stale = l->stale,
        .mcast_err = l->mcast_err,
        .rec_late = l->rec_late,
        .xfer_avg = l->xfer_n ? (uint32_t)(l->xfer_sum / l->xfer_n) : 0,
        .xfer_max = l->xfer_max,
        .lat_avg = l->lat_n ? (uint32_t)(l->lat_sum / l->lat_n) : 0,
        .lat_max = l->lat_max,
        .b_rx_bad = l->have_reply ? l->r.rx_bad : 0,
        .b_rx_gaps = l->have_reply ? l->r.rx_gaps : 0,
        .b_dropped = l->have_reply ? l->r.enc_dropped : 0,
        .b_load = l->have_reply ? l->r.load_permille : 0,
        .link_reports = l->link_reports,
        .active = l->active,
        .kbps = l->kbps,
        .cx = l->cx,
        .stereo_max = l->told_stereo_max,
        .stereo_k = l->have_reply ? l->r.stereo_cost_x10 : 0,
        .stereo_room = l->have_reply ? l->r.stereo_room_x10 : 0,
        .stereo_caps = l->have_reply ? l->r.stereo_caps : 0,
        .stereo_now = l->told_stereo,
        .mono_cap = (uint16_t)l->told_mono,
        .mono_room = (uint16_t)(l->told_mono >> 16),
        .st_frames = s_stereo.frames_stereo,
        .st_free = s_stereo.frames_free,
        .st_over_max = s_stereo.over_max,
        .st_no_room = s_stereo.no_room,
        .st_layout_bad = l->layout_bad,
        .st_rec_not_asked = l->rec_not_asked,
        .st_rec_toc = l->rec_toc,
    };
    for (int i = 1; i < ENC_LINK_E_COUNT; i++) {
        s->bad += l->a.st.replies_bad[i];
    }
    /* CLEAN = this window: the counts of the hub's start-up and the encoder's earlier sessions stay in errors=. */
    const hub_enc_health_t h = {
        .up = s->up,
        .boot_id = s->boot_id,
        .hub_errors = s->bad + s->spi_err + s->st.ack_miss + s->overflow + s->mcast_err + s->torn_skip,
        .b_rx_bad = s->b_rx_bad,
        .b_dropped = s->b_dropped,
    };
    s->window_errors = hub_enc_clean_window(&l->clean, &h, &s->clean);
    hub_enc_feed_window(&s_feed, &l->feed_prev, &s->feed);
    l->xfer_max = 0;
    l->lat_max = 0;
    l->backlog_max = 0;
    atomic_store(&s_snap_busy, true);
    xTaskNotify(s_rep_task, REP_SNAP, eSetBits);
}

static void link_task(void *arg)
{
    link_t *l = &s_l;
    const uint32_t report_us = (s_cfg.report_s ? s_cfg.report_s : 10u) * 1000000u;
    const int64_t t_start = esp_timer_get_time();
    int64_t next_report = t_start + report_us;
    tell(l, true); /* down until the first good reply */
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
        for (;;) {
            hub_enc_feed_state_t st = HUB_ENC_FEED_FREE;
            unsigned backlog = 0;
            const int i = hub_enc_feed_peek(&s_feed, &st, &backlog);
            if (i < 0) {
                break;
            }
            const slot_t *s = &s_slot[i];
            if (s->lay.frame_start) { /* sent or not: the frame's stereo bits, for its records */
                hub_enc_stereo_hist_put(&l->hist, s->pos, s->lay.stereo_mask);
            }
            if (backlog > l->backlog_max) {
                l->backlog_max = backlog;
            }
            /* More than HUB_ENC_BACKLOG_BLOCKS behind: the oldest is not clocked (the encoder fills it with silence).
             * A torn block (its copy too late, docs/p4-enc.md section 10 "The feed") is not clocked either. */
            const bool skip = hub_enc_feed_backlog_skip(&s_feed, backlog) && !l->a.new_session;
            if (st == HUB_ENC_FEED_COPYING && !skip) {
                break; /* the copier wakes this task */
            }
            if (skip || st == HUB_ENC_FEED_TORN) {
                if (!l->a.new_session) { /* (a session not started yet has nothing to number) */
                    enc_link_a2b_hdr_t g = {0};
                    enc_link_a_next(&l->a, &g);
                    enc_link_a_not_ready(&l->a);
                }
                if (skip) {
                    l->backlog_skip++;
                } else {
                    l->torn_skip++;
                }
                l->have_pos = true;
                l->next_pos = s->pos + BLK;
            } else {
                if (backlog > HUB_ENC_FEED_BACKLOG_DEFAULT) {
                    l->backlog_late++;
                }
                do_block(l, s);
            }
            hub_enc_feed_release(&s_feed);
        }
        tell(l, false);
        const int64_t now = esp_timer_get_time();
        if (now >= next_report) {
            next_report += report_us;
            report(l, now, t_start);
        }
    }
}

esp_err_t hub_enc_card_start(const enc_wire_cfg_t *cfg)
{
    s_cfg = *cfg;
    link_t *l = &s_l;
    memset(l, 0, sizeof *l);
    l->L = enc_link_xfer_len(NCH);
    l->W = enc_link_wire_len(NCH);
    /* The hub's internal RAM is short: only the two DMA buffers (W bytes each) are internal. */
    l->tx = heap_caps_aligned_calloc(ENC_LINK_WIRE_ALIGN, 1, l->W, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    l->rx = heap_caps_aligned_calloc(ENC_LINK_WIRE_ALIGN, 1, l->W, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    /* The slots' samples in wire format: NSLOT x 11,520 B (90 cache lines each, 128-aligned), PSRAM first. */
    uint8_t *pcm = heap_caps_aligned_calloc(ENC_LINK_WIRE_ALIGN, NSLOT, PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const bool slots_internal = pcm == NULL;
    if (pcm == NULL) {
        pcm = heap_caps_aligned_calloc(ENC_LINK_WIRE_ALIGN, NSLOT, PCM_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (l->tx == NULL || l->rx == NULL || pcm == NULL) {
        return ESP_ERR_NO_MEM;
    }
    hub_enc_feed_init(&s_feed, NSLOT, HUB_ENC_FEED_BACKLOG);
    hub_enc_events_init(&s_events);
    hub_enc_stereo_init(&s_stereo);
    hub_enc_stereo_hist_init(&l->hist);
    atomic_store(&s_card, 0u);
    atomic_store(&s_told_max, 0u);
    atomic_store(&s_mono, 0u);
    for (unsigned i = 0; i < NSLOT; i++) {
        s_slot[i].pcm = pcm + (size_t)i * PCM_BYTES;
    }
#if CONFIG_HUB_ENC_FEED_TASK
    const char *feed = "copier task priority " STR(CONFIG_HUB_ENC_FEED_PRIORITY);
#else
    const char *feed = "CPU copy in the audio task";
#endif
    const spi_bus_config_t bus = {
        .sclk_io_num = cfg->sclk_gpio,
        .mosi_io_num = cfg->mosi_gpio,
        .miso_io_num = cfg->miso_gpio,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ENC_LINK_MAX_XFER,
    };
    const spi_device_interface_config_t dc = {
        .mode = 0,
        .clock_speed_hz = (int)cfg->clock_hz,
        .spics_io_num = cfg->cs_gpio,
        .queue_size = 1,
        .input_delay_ns = (int)cfg->input_delay_ns,
    };
    esp_err_t err = spi_bus_initialize(HOST, &bus, SPI_DMA_CH_AUTO);
    if (err == ESP_OK) {
        err = spi_bus_add_device(HOST, &dc, &l->dev);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "encoder card: SPI master not started: %s", esp_err_to_name(err));
        return err;
    }
    const gpio_config_t rc = {.pin_bit_mask = 1ull << cfg->ready_gpio, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&rc);
    enc_link_a_init(&l->a, NCH, (uint16_t)esp_random());

    const net_mcast_enc_source_t src = {
        .block = block_cb,
        .ctx = NULL,
        .lookahead = 0, /* the same esp_audio_codec Opus as the hub's own encoders */
        .budget_us = (uint32_t)CONFIG_HUB_ENC_BUDGET_MS * 1000u,
        .name = "encoder P4 (SPI)",
    };
    err = net_mcast_enc_register(&src);
    if (err == ESP_OK &&
        (xTaskCreate(reporter_task, "hub_enc_rep", 4096, NULL, 1, &s_rep_task) != pdPASS ||
#if CONFIG_HUB_ENC_FEED_TASK
         xTaskCreatePinnedToCore(copier_task, "hub_enc_cp", 3072, NULL, CONFIG_HUB_ENC_FEED_PRIORITY, &s_cp_task,
                                 cfg->core) != pdPASS ||
#endif
         xTaskCreatePinnedToCore(link_task, "hub_enc", 6144, NULL, cfg->priority, &s_task, cfg->core) != pdPASS)) {
        (void)net_mcast_enc_unregister();
        err = ESP_ERR_NO_MEM;
    }
    int khz = 0;
    spi_device_get_actual_freq(l->dev, &khz);
    ESP_LOGI(TAG,
             "encoder card: SPI2 SCLK %d MOSI %d MISO %d CS %d B_READY %d, %" PRIu32 " Hz asked, %d kHz real, %u "
             "channels, L %u bytes (%u on the wire), CRC selftest %s, %u block slots %s, backlog limit %u blocks, feed "
             "%s, budget %d ms, link task core %d priority %" PRIu32 "; internal free %u B (DMA %u B); net_mcast "
             "registration: %s",
             cfg->sclk_gpio, cfg->mosi_gpio, cfg->miso_gpio, cfg->cs_gpio, cfg->ready_gpio, cfg->clock_hz, khz,
             (unsigned)NCH, (unsigned)l->L, (unsigned)l->W, enc_link_crc32_selftest() ? "ok" : "FAILED",
             (unsigned)NSLOT, slots_internal ? "internal" : "PSRAM", (unsigned)s_feed.backlog, feed,
             CONFIG_HUB_ENC_BUDGET_MS, cfg->core, cfg->priority,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL), esp_err_to_name(err));
    return err;
}

#else

esp_err_t hub_enc_card_start(const enc_wire_cfg_t *cfg)
{
    (void)cfg;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
