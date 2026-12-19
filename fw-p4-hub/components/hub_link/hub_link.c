/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_link.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "audio_hub.h"
#include "hub_link_sm.h"
#include "link_uart.h"

static const char *TAG = "hub_link";

#define MGR_PERIOD_MS 50

/* RX FIFO full threshold of the S31 link UARTs (2026-10-28, bench-c6: 1-2 link drops per 10 min with CRC
 * and COBS errors on the hub's RX under the show's load, none with the USB interrupt at level 1). The
 * P4's UART FIFO holds 128 bytes; the driver's default threshold of 120 leaves 8 bytes, 87 us at 921600
 * baud, for its interrupt (level 1, in flash) to start, while the level-3 USB interrupt runs about every
 * 83 us on the same core for 5-30 us each. On an overflow the driver resets the whole FIFO (up to 128
 * bytes of frames lost, counted nowhere). 32 leaves 96 bytes, about 1 ms; the S31 sends ~200 bytes/s, so
 * the extra interrupts cost nothing. */
#define LINK_UART_RX_FULL_THRESH 32

_Static_assert(SHOW_MAX_BROADCASTS <= 32, "hub_link_sm_input_t.bcast_mask has one bit per profile broadcast");
_Static_assert((int)HUB_S31_OFFLINE == (int)HUB_LINK_SM_OFFLINE && (int)HUB_S31_HANDSHAKE == (int)HUB_LINK_SM_HANDSHAKE &&
                   (int)HUB_S31_CONFIGURING == (int)HUB_LINK_SM_CONFIGURING &&
                   (int)HUB_S31_READY == (int)HUB_LINK_SM_READY,
               "hub_s31_state_t mirrors hub_link_sm_state_t");
_Static_assert((int)HUB_LINK_PUSH_WAITING == (int)HUB_LINK_SM_PUSH_WAITING &&
                   (int)HUB_LINK_PUSH_SENDING == (int)HUB_LINK_SM_PUSH_SENDING &&
                   (int)HUB_LINK_PUSH_DONE == (int)HUB_LINK_SM_PUSH_DONE &&
                   (int)HUB_LINK_PUSH_REJECTED == (int)HUB_LINK_SM_PUSH_REJECTED,
               "hub_link_push_t mirrors hub_link_sm_push_t");
_Static_assert(SHOW_SLOT_MAX <= LINK_MAX_SLOTS && SHOW_SLOT_MAX <= LINK_TDM_SLOTS,
               "a profile slot is a SET_BROADCAST slot, a START/STOP mask bit and a TDM slot");

#define ALL_SLOTS ((uint8_t)((1u << LINK_MAX_SLOTS) - 1u)) /* START/STOP: every slot of the board */

typedef struct {
    int idx;
    link_uart_t lu;
    /* info: the link task writes what the S31 reports, the manager task the link and push state */
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_buf;
    hub_s31_info_t info;
    int64_t status_ts_ms;
    uint32_t status_count; /* STATUS messages received (hub_link_sm_input_t.status_seq) */
    int64_t event_ts_ms;
    link_rx_stats_t rx_at_up; /* decoder counters at the last link up (manager task) */
    /* events from the link task (atomic flags consumed by the manager task) */
    atomic_bool ev_up, ev_down, ev_hello_ack, ev_mismatch, ev_ack_done, ev_ack_failed;
    atomic_bool hello_version_ok;
    atomic_uint ack_result;
    /* the S31's boot event and controller-assert report (fw-s31-tx 0x8100 / 0x8103, added 2026-10-26) */
    atomic_bool ev_boot, ev_bt_assert;
    int32_t bt_assert_id;                        /* lock */
    char bt_assert_text[LINK_EVENT_TEXT_LEN + 1]; /* lock */
    /* push state machine (manager task only) */
    hub_link_sm_t sm;
} s31_link_t;

static struct {
    atomic_bool started;
    s31_link_t link[HUB_LINKS];
    /* What the boards should have: written by any task, read by the manager task. */
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_buf;
    show_profile_t profile;
    uint32_t profile_seq; /* push number of `profile` */
    bool want_on_air;
    uint32_t on_air_seq;  /* one more per hub_link_set_on_air() */
    uint8_t chan_map[LINK_CHAN_MAP_LEN]; /* the channel map for every S31 */
    uint32_t chan_map_seq; /* one more per new map; 1 = all 37 from hub_link_start() */
} m;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

const char *hub_link_state_name(hub_s31_state_t s)
{
    switch (s) {
        case HUB_S31_OFFLINE:
            return "offline";
        case HUB_S31_HANDSHAKE:
            return "handshake";
        case HUB_S31_CONFIGURING:
            return "configuring";
        case HUB_S31_READY:
            return "ready";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Link task callbacks (never block)                                          */
/* ------------------------------------------------------------------------- */

static void on_frame(void *ctx, const link_header_t *hdr, const uint8_t *p, size_t len)
{
    s31_link_t *l = ctx;
    switch (hdr->type) {
        case LINK_MSG_HELLO_ACK: {
            link_hello_ack_t ack;
            if (link_unpack_hello_ack(p, len, &ack)) {
                xSemaphoreTake(l->lock, portMAX_DELAY);
                l->info.info = ack;
                l->info.have_info = true;
                xSemaphoreGive(l->lock);
                atomic_store(&l->hello_version_ok, link_header_version_ok(hdr) && ack.proto_ver == LINK_PROTO_VERSION);
                atomic_store(&l->ev_hello_ack, true);
            }
            break;
        }
        case LINK_MSG_STATUS: {
            link_status_t st;
            if (link_unpack_status(p, len, &st)) {
                xSemaphoreTake(l->lock, portMAX_DELAY);
                l->info.status = st;
                l->info.have_status = true;
                l->status_ts_ms = now_ms();
                l->status_count++;
                xSemaphoreGive(l->lock);
            }
            break;
        }
        case LINK_MSG_EVENT: {
            link_event_t ev;
            if (link_unpack_event(p, len, &ev)) {
#define EVENT_FMT "S31 #%d event 0x%04x %s (slots 0x%02x, value %" PRId32 "): %s"
#define EVENT_ARGS l->idx + 1, ev.code, hub_link_event_name(ev.code), ev.slot_mask, ev.value, ev.text
                if (ev.code == HUB_LINK_SM_EVT_S31_BT_ASSERT) {
                    /* logged by the manager task, with its count (s31_restart_check()) */
                } else if (ev.level >= LINK_EVT_ERROR) {
                    ESP_LOGE(TAG, EVENT_FMT, EVENT_ARGS);
                } else if (ev.level == LINK_EVT_WARN) {
                    ESP_LOGW(TAG, EVENT_FMT, EVENT_ARGS);
                } else {
                    ESP_LOGI(TAG, EVENT_FMT, EVENT_ARGS);
                }
#undef EVENT_FMT
#undef EVENT_ARGS
                xSemaphoreTake(l->lock, portMAX_DELAY);
                memcpy(l->info.last_event, ev.text, sizeof l->info.last_event);
                l->info.last_event_level = ev.level;
                l->info.last_event_code = ev.code;
                l->info.last_event_slot_mask = ev.slot_mask;
                l->info.last_event_value = ev.value;
                l->event_ts_ms = now_ms();
                if (ev.level == LINK_EVT_WARN) {
                    l->info.events_warn++;
                } else if (ev.level >= LINK_EVT_ERROR) {
                    l->info.events_error++;
                }
                if (ev.code == HUB_LINK_SM_EVT_S31_BT_ASSERT) {
                    l->bt_assert_id = ev.value;
                    memcpy(l->bt_assert_text, ev.text, sizeof ev.text);
                    l->bt_assert_text[sizeof l->bt_assert_text - 1] = '\0';
                }
                xSemaphoreGive(l->lock);
                if (ev.code == HUB_LINK_SM_EVT_S31_BOOT) {
                    atomic_store(&l->ev_boot, true);
                } else if (ev.code == HUB_LINK_SM_EVT_S31_BT_ASSERT) {
                    atomic_store(&l->ev_bt_assert, true);
                }
            }
            break;
        }
        default:
            if (hdr->flags & LINK_FLAG_ACK_REQUESTED) {
                link_uart_send_ack(&l->lu, hdr, LINK_ACK_UNSUPPORTED);
            }
            break;
    }
}

static void on_event(void *ctx, uint32_t act)
{
    s31_link_t *l = ctx;
    if (act & LINK_ACT_LINK_UP) {
        atomic_store(&l->ev_up, true);
    }
    if (act & LINK_ACT_LINK_DOWN) {
        atomic_store(&l->ev_down, true);
    }
    if (act & LINK_ACT_ACK_DONE) {
        /* Delivered from link_session_on_rx(), with link_uart's lock held. */
        atomic_store(&l->ack_result, l->lu.sess.last_ack_result);
        atomic_store(&l->ev_ack_done, true);
    }
    if (act & LINK_ACT_ACK_FAILED) {
        atomic_store(&l->ev_ack_failed, true);
    }
    if (act & LINK_ACT_VERSION_MISMATCH) {
        atomic_store(&l->ev_mismatch, true);
    }
}

/* ------------------------------------------------------------------------- */
/* Manager task: handshake and configuration push (hub_link_sm)               */
/* ------------------------------------------------------------------------- */

/* Copies a text field, cut to what fits (cap - 1 bytes) at a UTF-8 character boundary, never half a
 * character. Returns the bytes left out. */
static size_t copy_field(char *dst, size_t cap, const char *src)
{
    return hub_link_sm_utf8_copy(dst, cap, src, cap - 1);
}

static void send_hello(s31_link_t *l)
{
    const esp_app_desc_t *d = esp_app_get_description();
    link_hello_t h = {.proto_ver = LINK_PROTO_VERSION};
    copy_field(h.fw_version, sizeof h.fw_version, d->version);
    uint8_t buf[LINK_HELLO_SIZE];
    int n = link_pack_hello(&h, buf, sizeof buf);
    if (n > 0) {
        link_uart_send(&l->lu, LINK_MSG_HELLO, buf, (size_t)n);
    }
}

/* This board's broadcasts in the profile (bit i = profile broadcast i). m.lock held. */
static uint32_t board_mask(int idx)
{
    const char board = (char)('A' + idx);
    uint32_t mask = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &m.profile.bcast[i];
        if (b->board == board && (b->enabled || b->name[0])) {
            mask |= 1u << i;
        }
    }
    return mask;
}

/* The push (m.profile_seq) in which broadcast i's cut text was last logged. m.lock held. */
static uint32_t s_cut_logged[SHOW_MAX_BROADCASTS];

/* SET_BROADCAST for profile broadcast i. m.lock held. */
static int pack_broadcast(int i, uint8_t *buf, size_t cap)
{
    const show_broadcast_t *b = &m.profile.bcast[i];
    link_set_broadcast_t sb = {0};
    sb.slot = b->slot;
    sb.enabled = b->enabled;
    copy_field(sb.preset, sizeof sb.preset, b->preset);
    sb.rtn = b->rtn;
    sb.presentation_delay_us = 40000; /* the only value every Auracast receiver supports (p.12) */
    sb.broadcast_id = b->broadcast_id;
    sb.encrypted = b->encrypted;
    memcpy(sb.broadcast_code, b->broadcast_code, strnlen(b->broadcast_code, sizeof sb.broadcast_code));
    /* The S31 refuses a longer name or program_info with ACK 2 and then keeps the old text on air (bench
     * 2026-10-25: a 41-byte Greek program_info). So the hub cuts them to its limits, at a character
     * boundary, and says so once per broadcast and profile load. */
    const size_t cut_name = hub_link_sm_utf8_copy(sb.name, sizeof sb.name, b->name, HUB_LINK_SM_S31_NAME_MAX);
    copy_field(sb.lang, sizeof sb.lang, b->lang);
    const size_t cut_info = hub_link_sm_utf8_copy(sb.program_info, sizeof sb.program_info, b->program_info,
                                                  HUB_LINK_SM_S31_PROGRAM_INFO_MAX);
    if ((cut_name || cut_info) && s_cut_logged[i] != m.profile_seq) {
        s_cut_logged[i] = m.profile_seq;
        if (cut_name) {
            ESP_LOGW(TAG, "broadcast %d name cut to %d bytes for the S31: \"%s\"", i + 1, HUB_LINK_SM_S31_NAME_MAX,
                     sb.name);
        }
        if (cut_info) {
            ESP_LOGW(TAG, "broadcast %d program_info cut to %d bytes for the S31: \"%s\"", i + 1,
                     HUB_LINK_SM_S31_PROGRAM_INFO_MAX, sb.program_info);
        }
    }
    sb.tx_power_dbm = m.profile.tx_power_dbm;
    /* Slot s of board A is slot s of bus A (router_map_from_profile_slots()): the TDM slot 0..3 on a TDM
     * build, left (0) / right (1) on the stereo I2S builds. */
    sb.i2s_channel = b->slot;
    return link_pack_set_broadcast(&sb, buf, cap);
}

/* Warns once per push when the profile gives this S31 a slot it did not announce (HELLO_ACK slot_count),
 * e.g. slots 2-3 to a board that sends two broadcasts: it will refuse them (ACK 2). */
static void check_slot(s31_link_t *l, int bcast, uint8_t slot)
{
    xSemaphoreTake(l->lock, portMAX_DELAY);
    const bool have = l->info.have_info;
    const unsigned count = l->info.info.slot_count;
    xSemaphoreGive(l->lock);
    if (have && slot >= count) {
        ESP_LOGW(TAG, "S31 #%d: broadcast.%d is on slot %u, but this S31 sends %u slot(s)", l->idx + 1, bcast + 1,
                 slot, count);
    }
}

/* Builds and sends what the state machine asked for. false = not sent (it is tried again). `map` is the
 * channel map of the same snapshot as the poll's input. */
static bool send_action(s31_link_t *l, const hub_link_sm_action_t *a, const uint8_t map[LINK_CHAN_MAP_LEN])
{
    uint8_t buf[LINK_MAX_PAYLOAD];
    int n = -1;
    uint8_t type = 0;

    switch (a->what) {
        case HUB_LINK_SM_SEND_NONE:
            return true;
        case HUB_LINK_SM_SEND_HELLO:
            send_hello(l);
            return true;
        case HUB_LINK_SM_SEND_BROADCAST:
        case HUB_LINK_SM_SEND_MODE: {
            xSemaphoreTake(m.lock, portMAX_DELAY);
            /* Only from the profile of this push; a newer one restarts the push at the next poll. */
            const bool current = m.profile_seq == a->seq;
            uint8_t slot = 0;
            if (current && a->what == HUB_LINK_SM_SEND_BROADCAST) {
                n = pack_broadcast(a->bcast, buf, sizeof buf);
                type = LINK_MSG_SET_BROADCAST;
                slot = m.profile.bcast[a->bcast].slot;
            } else if (current) {
                link_set_mode_t mode = {.mode = m.profile.mode == SHOW_MODE_SHOW ? LINK_MODE_SHOW : LINK_MODE_NORMAL};
                n = link_pack_set_mode(&mode, buf, sizeof buf);
                type = LINK_MSG_SET_MODE;
            }
            xSemaphoreGive(m.lock);
            if (!current) {
                return false;
            }
            if (a->what == HUB_LINK_SM_SEND_BROADCAST) {
                check_slot(l, a->bcast, slot);
            }
            break;
        }
        case HUB_LINK_SM_SEND_CHAN_MAP: {
            /* Always NEXT_START: the S31 applies it when its broadcasts next start from idle, never on
             * air (in a push the START follows at once, so an idle board takes it there). */
            link_set_chan_map_t cm = {.flags = LINK_CHAN_MAP_NEXT_START};
            memcpy(cm.chan_map, map, sizeof cm.chan_map);
            n = link_pack_set_chan_map(&cm, buf, sizeof buf);
            type = LINK_MSG_SET_CHAN_MAP;
            break;
        }
        case HUB_LINK_SM_SEND_INPUT: {
            link_set_input_t si = {.source = LINK_INPUT_I2S};
            n = link_pack_set_input(&si, buf, sizeof buf);
            type = LINK_MSG_SET_INPUT;
            break;
        }
        case HUB_LINK_SM_SEND_START:
        case HUB_LINK_SM_SEND_STOP: {
            link_slot_mask_t sm = {.slot_mask = ALL_SLOTS};
            n = link_pack_slot_mask(&sm, buf, sizeof buf);
            type = a->what == HUB_LINK_SM_SEND_START ? LINK_MSG_START : LINK_MSG_STOP;
            break;
        }
    }
    if (n < 0) {
        ESP_LOGE(TAG, "S31 #%d: cannot build %s", l->idx + 1, hub_link_sm_send_name(a->what));
        return false;
    }
    return link_uart_send_reliable(&l->lu, type, buf, (size_t)n) >= 0;
}

static void log_changes(s31_link_t *l, const hub_link_sm_t *was)
{
    const hub_link_sm_t *sm = &l->sm;
    const int no = l->idx + 1;

    if (sm->version_mismatch && !was->version_mismatch) {
        xSemaphoreTake(l->lock, portMAX_DELAY);
        const unsigned peer = l->info.info.proto_ver;
        xSemaphoreGive(l->lock);
        ESP_LOGE(TAG, "S31 #%d speaks link protocol v%u, P4 v%u: update its firmware", no, peer, LINK_PROTO_VERSION);
    }
    if (was->state == HUB_LINK_SM_HANDSHAKE && sm->state == HUB_LINK_SM_CONFIGURING) {
        xSemaphoreTake(l->lock, portMAX_DELAY);
        const link_hello_ack_t info = l->info.info;
        xSemaphoreGive(l->lock);
        ESP_LOGI(TAG, "S31 #%d: fw %s, role %c, %u slot(s)", no, info.fw_version,
                 info.board_role == LINK_ROLE_B ? 'B' : 'A', info.slot_count);
    }
    if (sm->push_active && (!was->push_active || sm->push_seq != was->push_seq)) {
        ESP_LOGI(TAG, "S31 #%d: sending profile push %" PRIu32, no, sm->push_seq);
    }
    if (sm->state == HUB_LINK_SM_READY && was->state != HUB_LINK_SM_READY) {
        ESP_LOGI(TAG, "S31 #%d ready: push %" PRIu32 " applied, %" PRIu32 " setting(s) refused", no, sm->applied_seq,
                 sm->applied_rejects);
    }
}

/* Where the S31 stands with `wanted` from its last STATUS. l->lock held. */
static hub_link_chan_map_t chan_map_state(const s31_link_t *l, const uint8_t wanted[LINK_CHAN_MAP_LEN])
{
    static const uint8_t none[LINK_CHAN_MAP_LEN] = {0};
    const link_status_t *st = &l->info.status;
    if (l->sm.chan_map_unsupported) {
        return HUB_LINK_CHAN_MAP_UNSUPPORTED;
    }
    if (!l->info.have_status || memcmp(st->chan_map, none, sizeof none) == 0) {
        return HUB_LINK_CHAN_MAP_UNKNOWN;
    }
    if (memcmp(st->chan_map, wanted, LINK_CHAN_MAP_LEN) == 0) {
        return HUB_LINK_CHAN_MAP_IN_USE;
    }
    return (st->chan_map_flags & LINK_CHAN_MAP_PENDING) ? HUB_LINK_CHAN_MAP_PENDING : HUB_LINK_CHAN_MAP_DIFFERENT;
}

/* Logged at a link drop (bench REQUEST of 2026-10-24: a P4-side drop the S31 never saw): what the
 * decoder got since the link came up. CRC/COBS errors point at the wires or at bytes the UART lost; none
 * with an old last STATUS points at a silent peer or a receiver that did not run. */
static void log_link_down(s31_link_t *l)
{
    link_rx_stats_t rx;
    uint32_t downs = 0;
    link_uart_get_stats(&l->lu, &rx, &downs, NULL);
    const link_rx_stats_t *was = &l->rx_at_up;
    xSemaphoreTake(l->lock, portMAX_DELAY);
    const bool have = l->info.have_status;
    const int64_t status_ms = l->status_ts_ms;
    xSemaphoreGive(l->lock);
    ESP_LOGW(TAG, "S31 #%d link down (it keeps broadcasting with its last settings)", l->idx + 1);
    ESP_LOGW(TAG,
             "S31 #%d: last STATUS %" PRId64 " ms ago; since link up: frames %" PRIu32 ", errors crc %" PRIu32
             " cobs %" PRIu32 " overflow %" PRIu32 " short %" PRIu32 " length %" PRIu32 "; link downs %" PRIu32,
             l->idx + 1, have ? now_ms() - status_ms : (int64_t)-1, rx.frames_ok - was->frames_ok,
             rx.err_crc - was->err_crc, rx.err_cobs - was->err_cobs, rx.err_overflow - was->err_overflow,
             rx.err_short - was->err_short, rx.err_length - was->err_length, downs);
}

/* An S31 that reboots faster than the link timeout (bench 2026-10-26: back on air in 1.9 s) keeps the
 * link up but has lost what the hub pushed (names, map, power): its STATUS uptime going backwards or its
 * boot event make hub_link_sm handshake and push again. The STATUS first, then the events (hub_link_sm.h):
 * a STATUS of the old boot read in the same poll as the boot event only sets the base. */
static void s31_restart_check(s31_link_t *l, int64_t now)
{
    hub_link_sm_t *sm = &l->sm;
    const int no = l->idx + 1;

    xSemaphoreTake(l->lock, portMAX_DELAY);
    const bool have_status = l->info.have_status;
    const uint32_t status_seq = l->status_count;
    const uint32_t uptime = l->info.status.uptime_ms;
    xSemaphoreGive(l->lock);
    const uint32_t was_ms = sm->uptime_ms;
    const bool up_check = sm->up_check;
    const bool base_known = sm->base_known;
    const int64_t base_age_ms = now - sm->uptime_at_ms;
    const hub_link_sm_restart_t r = have_status ? hub_link_sm_status(sm, status_seq, uptime, now)
                                                : HUB_LINK_SM_RESTART_NONE;
    if (r == HUB_LINK_SM_RESTART_UPTIME) {
        ESP_LOGW(TAG,
                 "S31 #%d restarted (STATUS uptime %" PRIu32 " ms, was %" PRIu32
                 " ms): handshake and settings pushed again (restart %" PRIu32 " on this link)",
                 no, uptime, was_ms, sm->s31_restarts);
    } else if (up_check && !sm->up_check && base_known) {
        /* 2026-10-28: the first STATUS after a link up decides the TDM clock pause (hub_link_sm.h). */
        if (r == HUB_LINK_SM_RESTART_WHILE_DOWN) {
            ESP_LOGW(TAG,
                     "S31 #%d restarted while the link was down (STATUS uptime %" PRIu32 " ms, last known running %" PRId64
                     " ms ago): TDM clock pause after its push",
                     no, uptime, base_age_ms);
        } else {
            ESP_LOGI(TAG,
                     "S31 #%d kept running while the link was down (STATUS uptime %" PRIu32 " ms, was %" PRIu32
                     " ms %" PRId64 " ms ago): no TDM clock pause",
                     no, uptime, was_ms, base_age_ms);
        }
    } else if (up_check && !sm->up_check) {
        ESP_LOGI(TAG, "S31 #%d first STATUS since the hub's start: uptime %" PRIu32 " ms, %s", no, uptime,
                 r == HUB_LINK_SM_RESTART_WHILE_DOWN ? "started after the hub: TDM clock pause after its push"
                                                     : "started before the hub: no TDM clock pause");
    }

    if (atomic_exchange(&l->ev_boot, false)) {
        const bool known = sm->uptime_known;
        const uint32_t up_ms = sm->uptime_ms;
        if (hub_link_sm_event(sm, HUB_LINK_SM_EVT_S31_BOOT, now) == HUB_LINK_SM_RESTART_BOOT_EVENT) {
            if (known) {
                ESP_LOGW(TAG,
                         "S31 #%d restarted (event 0x%04x, last uptime %" PRIu32
                         " ms): handshake and settings pushed again (restart %" PRIu32 " on this link)",
                         no, HUB_LINK_SM_EVT_S31_BOOT, up_ms, sm->s31_restarts);
            } else {
                ESP_LOGW(TAG,
                         "S31 #%d restarted (event 0x%04x): handshake and settings pushed again (restart %" PRIu32
                         " on this link)",
                         no, HUB_LINK_SM_EVT_S31_BOOT, sm->s31_restarts);
            }
        }
    }

    if (atomic_exchange(&l->ev_bt_assert, false)) {
        char text[LINK_EVENT_TEXT_LEN + 1];
        xSemaphoreTake(l->lock, portMAX_DELAY);
        const int32_t id = l->bt_assert_id;
        memcpy(text, l->bt_assert_text, sizeof text);
        xSemaphoreGive(l->lock);
        (void)hub_link_sm_event(sm, HUB_LINK_SM_EVT_S31_BT_ASSERT, now);
        /* The S31's own report after its reboot (its controller aborted): not a link error. */
        ESP_LOGE(TAG,
                 "S31 #%d event 0x%04x: Bluetooth controller assert %" PRId32 " before its last reboot (%" PRIu32
                 " reported on this link): %s",
                 no, (unsigned)HUB_LINK_SM_EVT_S31_BT_ASSERT, id, sm->bt_asserts, text);
    }
}

/* tdm-pause (2026-10-27, bench: the four languages of an S31 rotated after it restarted into the running
 * clock): once the push after an S31 restart is applied (also a restart while the link was down, found by
 * its first STATUS after the link up; never a link blip of a running S31, 2026-10-28), that board's TDM bus
 * (board A = bus A = 0, B = 1) stops its clock for 100 ms, so the S31's receiver restarts in the gap and knows the slot order again (hub_link_sm.h). audio_hub_tdm_pause() returns at
 * once. ESP_ERR_NOT_SUPPORTED: a stereo-bus build, nothing to realign. */
static void tdm_pause_check(s31_link_t *l)
{
    if (!hub_link_sm_take_tdm_pause(&l->sm)) {
        return;
    }
    const esp_err_t err = audio_hub_tdm_pause(l->idx, AUDIO_HUB_TDM_PAUSE_MS_DEFAULT);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "S31 #%d: TDM bus %c clock paused %u ms so the S31 realigns its slot order", l->idx + 1,
                 'A' + l->idx, (unsigned)AUDIO_HUB_TDM_PAUSE_MS_DEFAULT);
    } else if (err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "S31 #%d: no TDM clock pause: %s", l->idx + 1, esp_err_to_name(err));
    }
}

static void manage(s31_link_t *l, const hub_link_sm_input_t *common, uint32_t bcast_mask,
                   const uint8_t map[LINK_CHAN_MAP_LEN])
{
    hub_link_sm_t *sm = &l->sm;
    const hub_link_sm_t was = *sm;
    const int64_t now = common->now_ms;

    const bool down = atomic_exchange(&l->ev_down, false);
    const bool up = atomic_exchange(&l->ev_up, false);
    if (down) {
        log_link_down(l);
        hub_link_sm_link_down(sm);
    }
    if (up && (!down || link_uart_is_up(&l->lu))) {
        ESP_LOGI(TAG, "S31 #%d link up", l->idx + 1);
        link_uart_get_stats(&l->lu, &l->rx_at_up, NULL, NULL);
        hub_link_sm_link_up(sm);
    }
    if (atomic_exchange(&l->ev_mismatch, false)) {
        hub_link_sm_version_mismatch(sm);
    }
    if (atomic_exchange(&l->ev_hello_ack, false)) {
        hub_link_sm_hello_ack(sm, atomic_load(&l->hello_version_ok));
    }
    s31_restart_check(l, now);
    if (atomic_exchange(&l->ev_ack_done, false)) {
        const unsigned r = atomic_load(&l->ack_result);
        const bool chan_map = sm->awaiting && sm->inflight.what == HUB_LINK_SM_SEND_CHAN_MAP;
        if (r == LINK_ACK_UNSUPPORTED && chan_map) {
            ESP_LOGI(TAG, "S31 #%d does not know SET_CHAN_MAP (older firmware): it keeps its own channel map",
                     l->idx + 1);
        } else if (r != LINK_ACK_OK && sm->awaiting) {
            ESP_LOGW(TAG, "S31 #%d refused %s (result %u)", l->idx + 1, hub_link_sm_send_name(sm->inflight.what), r);
        }
        if (r == LINK_ACK_UNSUPPORTED) {
            hub_link_sm_ack_unsupported(sm);
        } else {
            hub_link_sm_ack(sm, r == LINK_ACK_OK);
        }
    }
    if (atomic_exchange(&l->ev_ack_failed, false)) {
        if (sm->awaiting && sm->state == HUB_LINK_SM_CONFIGURING) {
            ESP_LOGW(TAG, "S31 #%d: no ACK for %s, sending it again", l->idx + 1,
                     hub_link_sm_send_name(sm->inflight.what));
        }
        hub_link_sm_ack_failed(sm, now);
    }

    hub_link_sm_input_t in = *common;
    in.bcast_mask = bcast_mask;
    in.busy = link_uart_busy(&l->lu);
    /* After the events: a STATUS that came before the map's ACK is counted with it (hub_link_sm.h). */
    xSemaphoreTake(l->lock, portMAX_DELAY);
    in.status_seq = l->status_count;
    in.status_map_differs = chan_map_state(l, map) == HUB_LINK_CHAN_MAP_DIFFERENT;
    xSemaphoreGive(l->lock);
    const hub_link_sm_action_t a = hub_link_sm_poll(sm, &in);
    if (!send_action(l, &a, map)) {
        hub_link_sm_send_failed(sm, now);
    }

    link_rx_stats_t rx;
    link_uart_get_stats(&l->lu, &rx, NULL, NULL);
    xSemaphoreTake(l->lock, portMAX_DELAY);
    l->info.state = (hub_s31_state_t)sm->state;
    l->info.link_up = sm->link_up;
    l->info.version_mismatch = sm->version_mismatch;
    l->info.config_rejects = sm->config_rejects;
    l->info.applied_seq = sm->applied_seq;
    l->info.applied_rejects = sm->applied_rejects;
    memcpy(l->info.chan_map_wanted, map, sizeof l->info.chan_map_wanted);
    l->info.chan_map_state = (uint8_t)chan_map_state(l, map);
    l->info.rx = rx;
    xSemaphoreGive(l->lock);

    log_changes(l, &was);
    tdm_pause_check(l);
}

static void mgr_task(void *arg)
{
    for (;;) {
        hub_link_sm_input_t in = {.now_ms = now_ms()};
        uint32_t mask[HUB_LINKS];
        uint8_t map[LINK_CHAN_MAP_LEN];
        xSemaphoreTake(m.lock, portMAX_DELAY);
        in.profile_seq = m.profile_seq;
        in.on_air_seq = m.on_air_seq;
        in.want_on_air = m.want_on_air;
        in.chan_map_seq = m.chan_map_seq;
        memcpy(map, m.chan_map, sizeof map);
        for (int i = 0; i < HUB_LINKS; i++) {
            mask[i] = board_mask(i);
        }
        xSemaphoreGive(m.lock);

        for (int i = 0; i < HUB_LINKS; i++) {
            manage(&m.link[i], &in, mask[i], map);
        }
        vTaskDelay(pdMS_TO_TICKS(MGR_PERIOD_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

esp_err_t hub_link_start(const hub_link_pins_t pins[HUB_LINKS], const show_profile_t *profile)
{
    memset(&m, 0, sizeof m);
    m.lock = xSemaphoreCreateMutexStatic(&m.lock_buf);
    m.profile = *profile;
    m.profile_seq = 1;
    m.want_on_air = true;
    link_chan_map_all(m.chan_map);
    m.chan_map_seq = 1;

    for (int i = 0; i < HUB_LINKS; i++) {
        s31_link_t *l = &m.link[i];
        l->idx = i;
        l->lock = xSemaphoreCreateMutexStatic(&l->lock_buf);
        hub_link_sm_init(&l->sm);
        const link_uart_cfg_t c = {
            .port = pins[i].port,
            .tx_gpio = pins[i].tx_gpio,
            .rx_gpio = pins[i].rx_gpio,
            .baud = LINK_UART_DEFAULT_BAUD,
            .role = LINK_SESSION_MASTER,
            .on_frame = on_frame,
            .on_event = on_event,
            .ctx = l,
            .task_name = i == 0 ? "link_a" : "link_b",
            .core = 0,
            .priority = 12,
        };
        esp_err_t err = link_uart_start(&l->lu, &c);
        if (err) {
            return err;
        }
        err = uart_set_rx_full_threshold(c.port, LINK_UART_RX_FULL_THRESH);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "S31 #%d: UART%d RX FIFO full threshold %d bytes (%d bytes, ~%d us, for the interrupt)",
                     i + 1, (int)c.port, LINK_UART_RX_FULL_THRESH, SOC_UART_FIFO_LEN - LINK_UART_RX_FULL_THRESH,
                     (SOC_UART_FIFO_LEN - LINK_UART_RX_FULL_THRESH) * 10 * 1000000 / LINK_UART_DEFAULT_BAUD);
        } else {
            ESP_LOGW(TAG, "S31 #%d: UART%d RX FIFO threshold not set: %s", i + 1, (int)c.port, esp_err_to_name(err));
        }
    }
    if (xTaskCreatePinnedToCore(mgr_task, "hub_link", 4096, NULL, 8, NULL, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&m.started, true);
    return ESP_OK;
}

uint32_t hub_link_apply_profile(const show_profile_t *profile)
{
    if (!atomic_load(&m.started)) {
        ESP_LOGW(TAG, "profile not sent: hub_link_start() has not run");
        return 0;
    }
    xSemaphoreTake(m.lock, portMAX_DELAY);
    m.profile = *profile;
    m.profile_seq = hub_link_sm_next_seq(m.profile_seq);
    const uint32_t seq = m.profile_seq;
    xSemaphoreGive(m.lock);
    return seq;
}

bool hub_link_set_chan_map(const uint8_t map[LINK_CHAN_MAP_LEN])
{
    if (!atomic_load(&m.started) || !link_chan_map_valid(map)) {
        return false;
    }
    xSemaphoreTake(m.lock, portMAX_DELAY);
    const bool changed = memcmp(m.chan_map, map, sizeof m.chan_map) != 0;
    if (changed) {
        memcpy(m.chan_map, map, sizeof m.chan_map);
        m.chan_map_seq = hub_link_sm_next_seq(m.chan_map_seq);
    }
    xSemaphoreGive(m.lock);
    if (changed) {
        ESP_LOGI(TAG, "channel map %02x %02x %02x %02x %02x (%u channels): to every S31 for its next start", map[0],
                 map[1], map[2], map[3], map[4], link_chan_map_count(map));
    }
    return true;
}

void hub_link_set_on_air(bool on_air)
{
    if (!atomic_load(&m.started)) {
        return; /* hub_link_start() asks for START */
    }
    xSemaphoreTake(m.lock, portMAX_DELAY);
    m.want_on_air = on_air;
    m.on_air_seq++;
    xSemaphoreGive(m.lock);
}

void hub_link_get(int idx, hub_s31_info_t *out)
{
    if (idx < 0 || idx >= HUB_LINKS) {
        return;
    }
    if (!atomic_load(&m.started)) {
        memset(out, 0, sizeof *out); /* offline */
        return;
    }
    s31_link_t *l = &m.link[idx];
    xSemaphoreTake(l->lock, portMAX_DELAY);
    *out = l->info;
    out->status_age_ms = l->info.have_status ? (uint32_t)(now_ms() - l->status_ts_ms) : UINT32_MAX;
    out->last_event_age_ms = l->event_ts_ms ? (uint32_t)(now_ms() - l->event_ts_ms) : UINT32_MAX;
    xSemaphoreGive(l->lock);
    link_uart_get_stats(&l->lu, NULL, &out->link_downs, &out->retransmits);
}

hub_link_push_t hub_link_push_state(const hub_s31_info_t *info, uint32_t seq)
{
    const bool linked = info->state == HUB_S31_CONFIGURING || info->state == HUB_S31_READY;
    return (hub_link_push_t)hub_link_sm_push_state(linked, info->applied_seq, info->applied_rejects, seq);
}

const char *hub_link_push_name(hub_link_push_t s)
{
    return hub_link_sm_push_name((hub_link_sm_push_t)s);
}

const char *hub_link_chan_map_name(hub_link_chan_map_t s)
{
    switch (s) {
        case HUB_LINK_CHAN_MAP_UNKNOWN:
            return "unknown";
        case HUB_LINK_CHAN_MAP_IN_USE:
            return "in_use";
        case HUB_LINK_CHAN_MAP_PENDING:
            return "pending";
        case HUB_LINK_CHAN_MAP_DIFFERENT:
            return "different";
        case HUB_LINK_CHAN_MAP_UNSUPPORTED:
            return "unsupported";
    }
    return "?";
}

const char *hub_link_event_name(uint16_t code)
{
    switch ((link_event_code_t)code) {
        case LINK_EVC_NONE:
            return "none";
        case LINK_EVC_INPUT_LOST:
            return "input_lost";
        case LINK_EVC_INPUT_BACK:
            return "input_back";
        case LINK_EVC_ENCODER_LATE:
            return "encoder_late";
        case LINK_EVC_BIG_RESTART:
            return "big_restart";
        case LINK_EVC_BIG_START_FAILED:
            return "big_start_failed";
        case LINK_EVC_CHAN_MAP_APPLIED:
            return "chan_map_applied";
        case LINK_EVC_CHAN_MAP_FAILED:
            return "chan_map_failed";
        case LINK_EVC_IMAGE_CONFIRMED:
            return "image_confirmed";
        case LINK_EVC_IMAGE_ROLLED_BACK:
            return "image_rolled_back";
        case LINK_EVC_PRIVATE_FIRST:
            break;
    }
    return code >= LINK_EVC_PRIVATE_FIRST ? "private" : "unknown";
}
