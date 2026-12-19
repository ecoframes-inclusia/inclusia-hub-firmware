/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_demo: see panel_demo.h. The film-like levels follow tools/ui_sim/sim_fake.c. */
#include "panel_demo.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "panel_store.h"

static const char *TAG = "panel_demo";

#define FLOOR_DB    (-120.0f)
#define RTP_PER_S   50u  /* Opus 20 ms frames per stream */
#define SDU_PER_S   100u /* LC3 10 ms frames per BIS */
#define TICK_MIN_MS 80u
#define ACTS_MAX    16u /* taps between two ticks */

static panel_demo_answers_t s_answers;
static bool s_faults;         /* the faults answer is on show */
static uint64_t s_changed_ms; /* when the answer on show was taken */
static uint64_t s_last_ms;
static panel_action_t s_acts[ACTS_MAX]; /* carried out on the copy on show, and again on the next one: under the store's lock */
static unsigned s_acts_n;

/* ---- smooth pseudo-random signals, as sim_fake.c ---- */

static float hash01(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return (float)(x & 0xFFFFFFU) / 16777215.0f;
}

static float vnoise(double t, uint32_t seed)
{
    const double i = floor(t);
    const float fr = (float)(t - i);
    const uint32_t k = (uint32_t)(int64_t)i;
    const float a = hash01(k * 2654435761U ^ seed);
    const float b = hash01((k + 1U) * 2654435761U ^ seed);
    const float s = fr * fr * (3.0f - 2.0f * fr);
    return a + (b - a) * s;
}

/* Dialogue at syllable rate over a slow scene envelope, with pauses. */
static void levels(int ch, double t, float *rms, float *peak)
{
    const uint32_t s = 1000U * (uint32_t)(ch + 1);
    float r = -21.0f + 11.0f * (vnoise(t * 3.0, s) - 0.5f) + 8.0f * (vnoise(t * 0.25, s + 1U) - 0.5f);
    float p = r + 8.0f + 4.0f * vnoise(t * 7.0, s + 2U);
    if (vnoise(t * 0.5, s + 3U) < 0.08f) { /* room tone */
        r = -58.0f + 4.0f * vnoise(t * 2.0, s + 4U);
        p = r + 6.0f;
    }
    *rms = r;
    *peak = p < 0.0f ? p : 0.0f;
}

/* ---- the answers ---- */

static bool take(panel_copy_t *c, const char *status, size_t status_len, uint64_t now)
{
    panel_answer_t res = panel_model_status(c, status, status_len, now);
    if (res != PANEL_ANSWER_OK) {
        ESP_LOGE(TAG, "the recorded status does not parse (%d)", (int)res);
        return false;
    }
    return true;
}

bool panel_demo_load(const panel_demo_answers_t *answers)
{
    s_answers = *answers;
    const uint64_t now = panel_store_now_ms();
    panel_copy_t *c = panel_store_back();
    bool ok = take(c, answers->status, answers->status_len, now);
    panel_answer_t res = panel_model_info(c, answers->info, answers->info_len);
    if (res != PANEL_ANSWER_OK) {
        ESP_LOGE(TAG, "the recorded info does not parse (%d)", (int)res);
        ok = false;
    }
    res = panel_model_listeners(c, answers->listeners, answers->listeners_len);
    if (res != PANEL_ANSWER_OK) {
        ESP_LOGE(TAG, "the recorded listeners do not parse (%d)", (int)res);
        ok = false;
    }
    panel_store_publish(NULL);
    s_faults = false;
    s_changed_ms = s_last_ms = now;
    ESP_LOGI(TAG, "demo mode: recorded answers, no link (status %u, info %u, listeners %u bytes; a copy %u bytes)",
             (unsigned)answers->status_len, (unsigned)answers->info_len, (unsigned)answers->listeners_len,
             (unsigned)sizeof(panel_copy_t));
    return ok;
}

/* ---- the moving parts ---- */

static void move_meters(panel_status_t *s, double t)
{
    audio_hub_stats_t *as = &s->audio;
    if (as->state != HUB_IN_RUN) {
        return;
    }
    for (int ch = 0; ch < as->in_channels && ch < ROUTER_MAX_IN_CH_ALL; ch++) {
        if (as->in16_silent[ch] || as->in16_rms_dbfs[ch] <= FLOOR_DB || as->in16_clipping[ch]) {
            continue; /* silent stays silent, a clip stays lit: what the faults answer shows */
        }
        float rms, peak;
        levels(ch, t, &rms, &peak);
        as->in16_rms_dbfs[ch] = rms;
        as->in16_peak_dbfs[ch] = peak;
        as->in16_hold_dbfs[ch] = peak;
        if (ch < ROUTER_MAX_IN_CH) {
            as->rms_dbfs[ch] = rms;
            as->peak_dbfs[ch] = peak;
            as->hold_dbfs[ch] = peak;
        }
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &s->profile.bcast[i];
        const int bus = b->board - 'A', side = b->slot, ch = s->route_ch[i];
        if (b->enabled && bus >= 0 && bus < ROUTER_BUSES && side >= 0 && side < ROUTER_SIDES && ch >= 0 &&
            ch < as->in_channels) {
            as->out_rms_dbfs[bus][side] = as->in16_rms_dbfs[ch];
            as->out_peak_dbfs[bus][side] = as->in16_peak_dbfs[ch];
            as->out_hold_dbfs[bus][side] = as->in16_hold_dbfs[ch];
        }
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const int ch = s->profile.phone[i].usb_channel;
        if (s->profile.phone[i].enabled && ch < as->in_channels) {
            as->phone12_rms_dbfs[i] = as->in16_rms_dbfs[ch];
            as->phone12_peak_dbfs[i] = as->in16_peak_dbfs[ch];
            as->phone12_hold_dbfs[i] = as->in16_hold_dbfs[ch];
            if (i < ROUTER_PHONE_FEEDS) {
                as->phone_rms_dbfs[i] = as->in16_rms_dbfs[ch];
                as->phone_peak_dbfs[i] = as->in16_peak_dbfs[ch];
                as->phone_hold_dbfs[i] = as->in16_hold_dbfs[ch];
            }
        }
    }
    as->fifo_us = (uint32_t)(8000 + (int)(260.0f * (vnoise(t * 2.0, 7U) - 0.5f)));
}

static void move_counters(panel_status_t *s, uint32_t dt_ms, double t)
{
    s->uptime_ms += dt_ms;
    for (int b = 0; b < HUB_LINKS; b++) {
        link_status_t *st = &s->s31[b].status;
        for (unsigned k = 0; k < st->slot_count && k < LINK_MAX_SLOTS; k++) {
            if (st->slot[k].state == LINK_SLOT_ON_AIR) {
                st->slot[k].sdu_sent += SDU_PER_S * dt_ms / 1000u;
            }
        }
        if (s->s31[b].have_status) {
            st->ring_level_us = (uint32_t)(20000 + (int)(300.0f * (vnoise(t, 11U + (uint32_t)b) - 0.5f)));
        }
    }
    net_mcast_stats_t *n = &s->net;
    if (n->running && n->link_up) {
        for (int k = 0; k < s->plan.known && k < NET_MCAST_STREAMS_ALL; k++) {
            if (s->plan.src[k].source != HUB_API_SOURCE_OFF) {
                n->packets_all[k] += RTP_PER_S * dt_ms / 1000u;
            }
        }
        for (int k = 0; k < SHOW_MAX_BROADCASTS; k++) {
            n->packets_sent[k] = n->packets_all[k];
        }
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            s->phones[i].packets = n->packets_all[SHOW_MAX_BROADCASTS + i];
            if (i < SHOW_MAX_PHONE_STREAMS) {
                n->phone_packets_sent[i] = s->phones[i].packets;
            }
        }
    }
}

/* The simulated Show Player keeps reporting; at the end of the film it starts again, so a long look at FILM stays alive. */
static void move_film(panel_status_t *s, uint32_t dt_ms)
{
    if (!s->have_np) {
        return;
    }
    hub_api_np_report_t *r = &s->np.r;
    if (r->running) {
        const uint32_t end = r->out_ms != 0 ? r->out_ms : r->duration_ms;
        r->position_ms += dt_ms;
        if (end != 0 && r->position_ms >= end) {
            r->position_ms = end > 600000u ? end - 600000u : 0u;
        }
        if (s->np.remaining_known) {
            s->np.remaining_ms = end > r->position_ms ? end - r->position_ms : 0u;
        }
    }
    s->np.age_ms = 0;
    s->np.stale = false;
    s->np.reports++;
}

static void carry_out(const panel_action_t *act, panel_status_t *s, bool *result);

/* What the operator did since this tick took its copy. */
static void replay_acts(panel_copy_t *back)
{
    bool ignored;
    for (unsigned k = 0; k < s_acts_n; k++) {
        carry_out(&s_acts[k], &back->s, &ignored);
    }
    s_acts_n = 0;
}

void panel_demo_tick(void)
{
    const uint64_t now = panel_store_now_ms();
    if (now - s_last_ms < TICK_MIN_MS) {
        return;
    }
    const uint32_t dt = (uint32_t)(now - s_last_ms);
    s_last_ms = now;
    panel_copy_t *c = panel_store_back();
    if (s_answers.rotate_s > 0 && s_answers.faults_status != NULL && now - s_changed_ms >= s_answers.rotate_s * 1000u) {
        s_faults = !s_faults;
        s_changed_ms = now;
        ESP_LOGI(TAG, "demo mode: the %s answer", s_faults ? "faults" : "show");
        (void)take(c, s_faults ? s_answers.faults_status : s_answers.status,
                   s_faults ? s_answers.faults_status_len : s_answers.status_len, now);
    }
    panel_status_t *s = &c->s;
    s->taken_ms = now;
    move_meters(s, (double)now / 1000.0);
    move_counters(s, dt, (double)now / 1000.0);
    move_film(s, dt);
    panel_store_publish(replay_acts);
}

/* ---- the operator's actions, on the local copy, with the hub's refusals ---- */

static void carry_out(const panel_action_t *act, panel_status_t *s, bool *result)
{
    const int a = (int)act->a;
    const bool in_show = s->profile.mode == SHOW_MODE_SHOW;
    const bool bc = a >= 0 && a < SHOW_MAX_BROADCASTS;
    switch (act->kind) {
        case PANEL_ACT_ON_AIR:
            s->on_air = a != 0;
            for (int b = 0; b < HUB_LINKS; b++) {
                link_status_t *st = &s->s31[b].status;
                for (unsigned k = 0; k < st->slot_count && k < LINK_MAX_SLOTS; k++) {
                    st->slot[k].state = a ? LINK_SLOT_ON_AIR : LINK_SLOT_IDLE;
                }
            }
            break;
        case PANEL_ACT_SHOW_MODE:
            s->profile.mode = a ? SHOW_MODE_SHOW : SHOW_MODE_NORMAL;
            break;
        case PANEL_ACT_ROUTING_TEST:
            s->routing_test = a != 0;
            break;
        case PANEL_ACT_MONITOR_CH:
            s->monitor.channel = (int8_t)a;
            s->monitor.broadcast = -1;
            break;
        case PANEL_ACT_MONITOR_BC:
            s->monitor.broadcast = (int8_t)(bc ? a : -1);
            s->monitor.channel = -1;
            break;
        case PANEL_ACT_VOLUME:
            s->monitor.volume = (uint8_t)(a < 0 ? 0 : a > 100 ? 100 : a);
            break;
        case PANEL_ACT_RELOAD:
            break; /* the same profile again */
        case PANEL_ACT_ROUTE:
            if (in_show || !bc) {
                *result = false;
            } else {
                s->route_ch[a] = (int8_t)act->b;
                s->route_ch2[a] = (int8_t)(act->b < 0 ? -1 : act->c);
            }
            break;
        case PANEL_ACT_APPLY:
            if (in_show || !bc || !s->finding[a].active || s->finding[a].sug_ch < 0) {
                *result = false;
            } else {
                s->route_ch[a] = s->finding[a].sug_ch;
                s->route_ch2[a] = s->finding[a].sug_ch2;
                s->finding[a].active = false;
            }
            break;
        case PANEL_ACT_DISMISS:
            if (bc) {
                s->finding[a].active = false;
            }
            break;
        case PANEL_ACT_ROUTES_RESET:
            if (in_show) {
                *result = false;
            } else {
                for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
                    const show_broadcast_t *b = &s->profile.bcast[i];
                    s->route_ch[i] = (int8_t)b->usb_channel;
                    s->route_ch2[i] = (int8_t)(b->mix ? b->mix_with : -1);
                }
            }
            break;
        case PANEL_ACT_ANSWER_PENDING:
            if ((uint32_t)act->a != s->pending.id || s->pending.id == 0) {
                *result = false;
            } else {
                s->pending.id = 0;
            }
            break;
    }
}

/* On the LVGL task: at once on the copy on show (the pages read it back), and once more on the copy the tick is making. */
bool panel_demo_send(const panel_action_t *act, bool wait, char *err, size_t err_len)
{
    char line[PANEL_ACTION_LINE_MAX];
    bool result = true;
    if (panel_action_line(act, line, sizeof line) > 0) {
        ESP_LOGI(TAG, "operator: %s", line);
    }
    panel_copy_t *front = (panel_copy_t *)panel_store_lock();
    carry_out(act, &front->s, &result);
    if (s_acts_n < ACTS_MAX) {
        s_acts[s_acts_n++] = *act;
    }
    panel_store_unlock();
    if (!result && err != NULL && err_len > 0) {
        snprintf(err, err_len, "Refused in this state (demo mode).");
    }
    (void)wait;
    return result;
}
