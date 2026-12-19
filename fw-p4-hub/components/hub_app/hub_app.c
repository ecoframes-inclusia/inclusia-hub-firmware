/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_app — fw-p4-hub orchestration: the start order and supervision.
 *   stage 1: USB -> router -> 2x I2S + S31 control links            (audio_hub, usb_audio, hub_link)
 *   stage 2: touchscreen UI, microSD profiles/logs, local monitoring (hub_ui, hub_storage, monitor_out)
 *   stage 3: Opus/RTP multicast + SAP                                (net_mcast)
 * The operator actions, the live profile and the live routes live in hub_ctl; the UI reaches them
 * through the hub_ui_ops_t adapters below. Later features (updates, network core, laptop console, web
 * API) plug in through start hooks at fixed places (see hub_app_start_sequence()), so they never need
 * to edit this file.
 * Everything after stage 1 is optional at run time: a failure there never stops the audio path.
 * Without CONFIG_HUB_UI (the headless hub of ADR-0024, variant noui) nothing here touches hub_ui: the
 * touchscreen then runs on the panel P4, which reads the same hub_ctl status as every remote front end.
 */
#include "hub_app.h"
#include "hub_app_taskload.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "audio_hub.h"
#include "board.h"
#include "hub_api.h"
#include "hub_console.h"
#include "hub_ctl.h"
#include "hub_enc.h"
#include "hub_link.h"
#include "hub_net.h"
#include "hub_ota.h"
#include "hub_panel.h"
#include "hub_storage.h"
#include "hub_ui.h"
#include "hub_web.h"
#include "monitor_out.h"
#include "net_mcast.h"
#include "router.h"
#include "show_profile.h"
#include "usb_audio.h"

static const char *TAG = "hub_app";

#define SUMMARY_PERIOD_MS 5000

/* hub_app's large buffers (profiles, stats, the boot router map) are static and EXT_RAM_BSS_ATTR: in PSRAM
 * (CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY, sdkconfig.defaults), since only the CPU touches them, once
 * at boot or once a second at most; internal RAM stays for DMA (the SD driver, Ethernet, I2S) and task
 * stacks, which ran short on the 16-channel build (bench 2026-10-07). */

/* ADR-0014: what "direct copies" is when control.ini [direct] does not set `on` (off in every show
 * build, on in the bench build mcastdirect); the same default net_mcast starts with. */
#if CONFIG_HUB_MCAST_DIRECT
#define DIRECT_BUILD_DEFAULT true
#else
#define DIRECT_BUILD_DEFAULT false
#endif

/* ------------------------------------------------------------------------- */
/* Supervision                                                                */
/* ------------------------------------------------------------------------- */

/* The four outputs, i.e. what each broadcast carries: output k = board A/B (k / 2), slot k % 2, named
 * by the live profile's broadcast there and its live route. SILENT! only for a broadcast that has a
 * channel to play: a route set to silence is the operator's choice. "hold" is the router meter's held
 * peak (1.5 s, then 20 dB/s), so a short beep since the last line shows; rms is the last 5 ms block. */
static void log_outputs(const audio_hub_stats_t *as, const show_profile_t *p)
{
    for (int k = 0; k < ROUTER_OUTPUTS; k++) {
        const int bus = k / ROUTER_SIDES, side = k % ROUTER_SIDES;
        int b = -1;
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            if (hub_api_output_of(p, i) == k) {
                b = i;
                break;
            }
        }
        hub_api_route_t r = HUB_API_ROUTE_SILENCE;
        char route[40] = "";
        if (b >= 0) {
            int ch, ch2;
            hub_ctl_get_route(b, &ch, &ch2);
            r = (hub_api_route_t){(int8_t)ch, (int8_t)ch2};
            hub_api_route_text(r, route, sizeof route);
        }
        ESP_LOGI(TAG, "  out%d %c%d hold %6.1f rms %6.1f dBFS clips %" PRIu32 "  %s%s%s%s", k, 'A' + bus, side,
                 (double)as->out_hold_dbfs[bus][side], (double)as->out_rms_dbfs[bus][side], as->out_clips[bus][side],
                 b >= 0 ? p->bcast[b].name : "(no broadcast)", b >= 0 ? " <- " : "", route,
                 b >= 0 && r.ch >= 0 && as->out_silent[bus][side] && as->state == HUB_IN_RUN ? "  SILENT!" : "");
    }
}

/* The phone feeds that play (ADR-0019; twelve with CONFIG_AUDIO_HUB_WIDE16, ADR-0020), i.e. what each
 * phone-only stream carries before the encoder: phone feed i = [phone.<i+1>] = the hub's stream 5 + i,
 * named by the live profile with its route there. No line for a feed that is off, so a profile without
 * phone-only streams logs exactly as before. Same meters and SILENT! rule as the out lines. */
static void log_phone_feeds(const audio_hub_stats_t *as, const show_profile_t *p)
{
    for (int i = 0; i < as->phone_feeds && i < ROUTER_PHONE_FEEDS_ALL && i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (!as->phone12_on[i]) {
            continue;
        }
        /* on but not enabled: the routing test's override plays there, not the profile's route */
        const show_phone_stream_t *ps = &p->phone[i];
        char route[40] = "";
        if (ps->enabled) {
            hub_api_route_text((hub_api_route_t){(int8_t)ps->usb_channel, ps->mix ? (int8_t)ps->mix_with : (int8_t)-1},
                               route, sizeof route);
        }
        ESP_LOGI(TAG, "  phone%d (stream %d) hold %6.1f rms %6.1f dBFS clips %" PRIu32 "  %s%s%s%s", i + 1, i + 5,
                 (double)as->phone12_hold_dbfs[i], (double)as->phone12_rms_dbfs[i], as->phone12_clips[i],
                 ps->enabled ? ps->name : "(routing test)", ps->enabled ? " <- " : "", route,
                 ps->enabled && as->phone12_silent[i] && as->state == HUB_IN_RUN ? "  SILENT!" : "");
    }
}

/* ADR-0015, only while T is on (no line at all with T off, as before): each path's delay and its own
 * latency ("est" = audio_hub's built-in estimate, not measured); LATE when the path is slower than T
 * (it plays that much after T); "changing" while a crossfade to new delays runs. */
static void log_presentation(void)
{
    audio_hub_presentation_t pr;
    audio_hub_get_presentation(&pr);
    if (pr.presentation_ms == 0) {
        return;
    }
    static const char *path_name[AUDIO_HUB_PATHS] = {"auracast", "local"};
    char line[160];
    int pos = snprintf(line, sizeof line, "  presentation T=%" PRIu32 "ms", pr.presentation_ms);
    for (int i = 0; i < AUDIO_HUB_PATHS && pos > 0 && (size_t)pos < sizeof line; i++) {
        char late[32] = "";
        if (pr.late_us[i] > 0) {
            snprintf(late, sizeof late, " LATE %" PRIu32 ".%" PRIu32 "ms", pr.late_us[i] / 1000,
                     pr.late_us[i] % 1000 / 100);
        }
        pos += snprintf(line + pos, sizeof line - (size_t)pos,
                        " %s delay=%" PRIu32 ".%" PRIu32 "ms (latency %" PRIu32 ".%" PRIu32 "ms%s)%s", path_name[i],
                        pr.delay_us[i] / 1000, pr.delay_us[i] % 1000 / 100, pr.latency_us[i] / 1000,
                        pr.latency_us[i] % 1000 / 100, pr.latency_set[i] ? "" : " est", late);
    }
    ESP_LOGI(TAG, "%s%s", line, pr.changing ? "  (changing)" : "");
}

/* The black-box CSV row of log_summary() (hub_storage writes it as the first line of each boot's
 * file). clk_* after usb_underruns, not at the end: an S31 block is left out while that S31 has no
 * status. clk_ppm empty before audio_hub's first one-minute window, clk_wire_ppm empty when bus 0's
 * WS pin could not be counted; clk_warn 1 beyond +-100 ppm. */
static const char CSV_HEADER[] =
    "uptime_s,usb_state,usb_fifo_us,usb_fb_millihz,usb_underruns,clk_ppm,clk_wire_ppm,clk_warn,"
    "s31,ring_us,drift_mppm,late_slot0,late_slot1,s31,ring_us,drift_mppm,late_slot0,late_slot1";

/* One stall record as "2210us(router)", "(taps:stream)" for a tap callback, "@703s" with at; "-" before
 * the first block on record. */
static void stall_text(const audio_hub_stall_t *s, bool at, char *buf, size_t len)
{
    if (s->cause == AUDIO_HUB_STALL_NONE) {
        snprintf(buf, len, "-");
        return;
    }
    char where[40];
    if (s->cause == AUDIO_HUB_STALL_TAPS) {
        snprintf(where, sizeof where, "taps:%s", audio_hub_tap_kind_name((audio_hub_tap_kind_t)s->tap));
    } else {
        snprintf(where, sizeof where, "%s", audio_hub_stall_cause_name((audio_hub_stall_cause_t)s->cause));
    }
    if (at) {
        snprintf(buf, len, "%" PRIu32 "us(%s@%" PRIu32 "s)", s->block_us, where, s->at_ms / 1000);
    } else {
        snprintf(buf, len, "%" PRIu32 "us(%s)", s->block_us, where);
    }
}

/* The audio task against real time (ADR-0028, docs/runbooks/p4-audio-stall.md): blocks in the last second
 * (200 = real time), its load, seconds behind since start, the slowest block of the last 10 s ("now") and since
 * start ("max", with its time), the longest hold between blocks, blocks over 5 / 10 ms, lean mode. */
static void log_stall(const audio_hub_stats_t *as)
{
    char now[64], max[64];
    stall_text(&as->stall_recent, false, now, sizeof now);
    stall_text(&as->stall, true, max, sizeof max);
    char lean[24] = "off";
    if (as->lean || as->lean_s > 0) {
        snprintf(lean, sizeof lean, "%s (%" PRIu32 "s)", as->lean ? "on" : "off", as->lean_s);
    }
    ESP_LOGI(TAG,
             "  audio rt=%u/s load=%u%% behind=%" PRIu32 "s now=%s max=%s held=%" PRIu32 "us(@%" PRIu32
             "s) slow=%" PRIu32 " late=%" PRIu32 " lean=%s",
             (unsigned)as->blocks_per_s, (unsigned)as->load_pct, as->behind_s, now, max, as->held_us_max,
             as->held_at_ms / 1000, as->slow_blocks, as->late_blocks, lean);
}

static void log_summary(void)
{
    /* One caller (the supervision loop in the main task): the stats (about 1 KB since the 16-channel meters)
     * and the live profile (about 2 KB since the twelve phone streams) stay off the main task's stack. */
    static EXT_RAM_BSS_ATTR audio_hub_stats_t as;
    static EXT_RAM_BSS_ATTR show_profile_t p;
    usb_audio_status_t us;
    usb_audio_get_status(&us);
    audio_hub_get_stats(&as);
    hub_ctl_get_profile(&p);

    static const char *in_state[] = {"idle", "prefill", "run"};
    /* The audio clock against the crystal (audio_hub's one-minute windows; "-" before the first one
     * closes, wire "-" when bus 0's WS pin could not be counted); CLOCK! beyond +-100 ppm. */
    char clk[96] = "clk=-";
    if (as.clk_checks > 0) {
        char wire[16] = "-";
        if (as.clk_wire_millihz != 0) {
            snprintf(wire, sizeof wire, "%+" PRId32 "ppm", as.clk_wire_ppm);
        }
        /* suspects: windows off in one measure only and not confirmed (no warning); shown once there are any. */
        char suspects[32] = "";
        if (as.clk_suspects > 0) {
            snprintf(suspects, sizeof suspects, " (suspects %" PRIu32 ")", as.clk_suspects);
        }
        snprintf(clk, sizeof clk, "clk=%+" PRId32 "ppm wire=%s%s%s", as.clk_ppm, wire, suspects,
                 as.clk_warn ? "  CLOCK!" : "");
    }
    /* dry stops: streams whose FIFO ran dry between the laptop's last packet and its closing the stream;
     * not underruns (audio_hub usb-stop), shown once there are any. */
    char dry[32] = "";
    if (as.underruns_at_stop > 0) {
        snprintf(dry, sizeof dry, " (dry stops %" PRIu32 ")", as.underruns_at_stop);
    }
    /* usbauto (ADR-0011): until a laptop talks, the card is provisional and the hub offers it on both
     * ports in turn; always decided in the other builds. */
    const bool card_decided = usb_audio_card_decided();
    /* fifo=<last block> (<lowest>..<highest> since the stream started): a dip between two lines shows.
     * Keep "fb=...Hz underruns=" together: docs/runbooks/p4-usb-h4.md parses them. */
    ESP_LOGI(TAG, "USB %s/%s fifo=%" PRIu32 "us (%" PRIu32 "..%" PRIu32 ") fb=%" PRId32 ".%03" PRId32
                  "Hz underruns=%" PRIu32 "%s block_max=%" PRIu32 "us heap=%u dma=%u/%u (low %u) %s%s",
             us.mounted ? "mounted" : card_decided ? "detached" : "waiting", in_state[as.state], as.fifo_us,
             as.fifo_min_us, as.fifo_max_us, as.fb_millihz / 1000, as.fb_millihz % 1000, as.underruns, dry,
             as.block_us_max, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DMA), clk,
             card_decided ? "" : "  (provisional card: USB-A port 1 / H2 in turn)");
    log_stall(&as);
    /* hold = held peak, as on the out lines: ident_4ch's 3 s beeps show on every line (bench, 2026-09-27).
     * Every channel the router takes: usb_audio_channels() (4 or 8), or 16 on the wide path (hub16, ADR-0020),
     * where usb_audio_channels() stays 8. */
    const int in_ch = as.in_channels > 0 ? as.in_channels : usb_audio_channels();
    for (int c = 0; c < in_ch && c < ROUTER_MAX_IN_CH_ALL; c++) {
        ESP_LOGI(TAG, "  ch%d (USB %d) hold %6.1f rms %6.1f dBFS clips %" PRIu32 "%s", c, c + 1,
                 (double)as.in16_hold_dbfs[c], (double)as.in16_rms_dbfs[c], as.in16_clips[c],
                 as.in16_silent[c] && as.state == HUB_IN_RUN ? "  SILENT!" : "");
    }
    log_outputs(&as, &p);
    log_phone_feeds(&as, &p);
    log_presentation();
    char csv_clk[16] = "", csv_wire[16] = "";
    if (as.clk_checks > 0) {
        snprintf(csv_clk, sizeof csv_clk, "%" PRId32, as.clk_ppm);
        if (as.clk_wire_millihz != 0) {
            snprintf(csv_wire, sizeof csv_wire, "%" PRId32, as.clk_wire_ppm);
        }
    }
    char csv[256];
    int pos = snprintf(csv, sizeof csv, "%" PRId64 ",%s,%" PRIu32 ",%" PRId32 ",%" PRIu32 ",%s,%s,%d",
                       esp_timer_get_time() / 1000000, in_state[as.state], as.fifo_us, as.fb_millihz, as.underruns,
                       csv_clk, csv_wire, as.clk_warn ? 1 : 0);
    for (int i = 0; i < HUB_LINKS; i++) {
        hub_s31_info_t si;
        hub_link_get(i, &si);
        if (!si.have_status || si.status_age_ms > 3000) {
            ESP_LOGI(TAG, "  S31 #%d %-11s (no status)", i + 1, hub_link_state_name(si.state));
            continue;
        }
        const link_status_t *st = &si.status;
        ESP_LOGI(TAG,
                 "  S31 #%d %-11s in=%u ring=%" PRIu32 "us drift=%" PRId32 "mppm slip/ins=%" PRIu32 "/%" PRIu32
                 " cpu=%u/%u%% slots=%u/%u sent=%" PRIu32 "/%" PRIu32 " late=%" PRIu32 "/%" PRIu32,
                 i + 1, hub_link_state_name(si.state), st->input_state, st->ring_level_us, st->drift_mppm, st->slips,
                 st->inserts, st->cpu_enc_pct, st->cpu_other_pct, st->slot[0].state, st->slot[1].state,
                 st->slot[0].sdu_sent, st->slot[1].sdu_sent, st->slot[0].sdu_late, st->slot[1].sdu_late);
        if (pos > 0 && (size_t)pos < sizeof csv) {
            pos += snprintf(csv + pos, sizeof csv - (size_t)pos, ",%u,%" PRIu32 ",%" PRId32 ",%" PRIu32 ",%" PRIu32, i,
                            st->ring_level_us, st->drift_mppm, st->slot[0].sdu_late, st->slot[1].sdu_late);
        }
    }
    hub_storage_log_line(csv); /* microSD black box (study p.37); no-op without a card */
}

#if CONFIG_HUB_UI
/* ------------------------------------------------------------------------- */
/* Touchscreen -> hub_ctl                                                     */
/* ------------------------------------------------------------------------- */

/* One-line adapters rather than the hub_ctl functions themselves in the table: hub_ui_ops_t (screen)
 * and the hub-control-api (p4-ctl) can then change independently. For example, when p4-ctl's guards
 * make an action return a refusal, this file still compiles unchanged. */
static void hub_app_ui_set_on_air(bool on_air)
{
    hub_ctl_set_on_air(on_air);
}

static void hub_app_ui_set_show_mode(bool show)
{
    hub_ctl_set_show_mode(show);
}

static void hub_app_ui_routing_test(bool on)
{
    hub_ctl_routing_test(on);
}

static void hub_app_ui_monitor_select(int usb_channel)
{
    hub_ctl_monitor_select(usb_channel);
}

static void hub_app_ui_monitor_select_broadcast(int index)
{
    hub_ctl_monitor_select_broadcast(index);
}

static bool hub_app_ui_reload_profile(char *err, size_t len)
{
    return hub_ctl_reload_profile(err, len);
}

static void hub_app_ui_get_profile(show_profile_t *out)
{
    hub_ctl_get_profile(out);
}

/* The screen asks the operator on air before it calls the next three, so each call is confirmed. */
static bool hub_app_ui_set_route(int index, int ch, int ch2)
{
    return hub_ctl_set_route(index, ch, ch2, true) == HUB_API_OK;
}

static bool hub_app_ui_apply_suggestion(int index)
{
    return hub_ctl_apply_suggestion(index, true) == HUB_API_OK;
}

static bool hub_app_ui_reset_routes(void)
{
    return hub_ctl_reset_routes(-1, true) == HUB_API_OK;
}

static void hub_app_ui_get_route(int index, int *ch, int *ch2)
{
    hub_ctl_get_route(index, ch, ch2);
}

static void hub_app_ui_dismiss_finding(int index)
{
    hub_ctl_dismiss_finding(index);
}

/* hub_ctl's finding for broadcast `index` in the screen's words: only a finding the operator has not
 * dismissed is active; its sentence names the live profile's broadcasts. */
static void hub_app_ui_get_finding(int index, hub_ui_finding_t *out)
{
    static EXT_RAM_BSS_ATTR show_profile_t p; /* the screen calls its ops from its one task: about 2 KB off that stack */
    hub_api_finding_t f[SHOW_MAX_BROADCASTS];
    memset(out, 0, sizeof *out);
    out->sug_ch = out->sug_ch2 = -1;
    if (index < 0 || index >= SHOW_MAX_BROADCASTS) {
        return;
    }
    hub_ctl_get_findings(f);
    if (f[index].kind == HUB_API_FINDING_NONE || f[index].dismissed) {
        return;
    }
    out->active = true;
    out->sug_ch = f[index].sug_ch;
    out->sug_ch2 = f[index].sug_ch2;
    snprintf(out->kind, sizeof out->kind, "%s", hub_api_finding_kind_name(f[index].kind));
    hub_ctl_get_profile(&p);
    hub_api_finding_text(&f[index], index, &p, out->text, sizeof out->text);
}

static void hub_app_ui_monitor_set_volume(int volume)
{
    hub_ctl_monitor_set_volume(volume);
}

static void hub_app_ui_get_monitor(hub_ui_monitor_t *out)
{
    hub_ctl_monitor_t m;
    hub_ctl_get_monitor(&m);
    *out = (hub_ui_monitor_t){.ready = m.ready,
                              .channel = (int8_t)m.channel,
                              .broadcast = (int8_t)m.broadcast,
                              .no_source = m.no_source,
                              .volume = (uint8_t)m.volume};
}

/* Hub confirmation (ADR-0006): the request that waits for a tap on the touchscreen, and its answer. */
static void hub_app_ui_get_pending(hub_ui_pending_t *out)
{
    static EXT_RAM_BSS_ATTR hub_ctl_status_t st; /* the screen calls its ops from its one task: off that stack */
    hub_ctl_get_status(&st);
    *out = (hub_ui_pending_t){.id = st.pending.id, .expires_ms = st.pending.expires_ms};
    snprintf(out->what, sizeof out->what, "%s", st.pending.what);
    snprintf(out->who, sizeof out->who, "%s", st.pending.who);
}

static bool hub_app_ui_answer_pending(uint32_t id, bool confirm)
{
    return hub_ctl_answer_pending(id, confirm) == HUB_API_OK;
}

/* The microSD card and the direct-copies setting (ADR-0014), copied field by field. */
static void hub_app_ui_get_card(hub_ui_card_t *out)
{
    hub_ctl_card_t c;
    hub_ctl_get_card(&c);
    *out = (hub_ui_card_t){.mounted = c.mounted, .read_only = c.read_only};
}

static void hub_app_ui_get_direct_setting(hub_ui_direct_setting_t *out)
{
    hub_api_direct_setting_t d;
    hub_ctl_get_direct_setting(&d);
    *out = (hub_ui_direct_setting_t){.on = d.on, .max_copies = d.max_copies, .frames = d.frames};
    for (int k = 0; k < HUB_UI_DIRECT_KEYS && k < HUB_API_DIRECT_KEYS; k++) {
        out->src[k] = d.src[k];
        out->line[k] = d.line[k];
    }
}

/* Now playing (ADR-0017): hub_ctl's view as it is (the same type). The screen calls it 5 times a second
 * and every 40 ms while a film runs: hub_ctl holds its lock only for one struct copy (hub_api_np_view()). */
static bool hub_app_ui_get_now_playing(hub_api_np_view_t *out)
{
    return hub_ctl_get_now_playing(out);
}

/* The phone-only streams (ADR-0019): hub_ctl's answer as it is (the same type); once a second. */
static bool hub_app_ui_get_phone_streams(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS])
{
    return hub_ctl_get_phone_streams(out);
}

/* The film audio plan (ADR-0025) and each stream's source (ADR-0023): hub_ctl's plan and laptop as they
 * are, its streams in stream order; the screen treats src[] past `known` as unknown. Once a second. */
_Static_assert(HUB_API_STREAMS <= HUB_UI_STREAMS, "hub_ui_plan_t holds every stream hub_ctl reports");
static void hub_app_ui_get_plan(hub_ui_plan_t *out)
{
    static EXT_RAM_BSS_ATTR hub_ctl_plan_t p; /* the screen calls its ops from its one task: off that stack */
    hub_ctl_get_plan(&p);
    memset(out, 0, sizeof *out);
    out->plan = p.plan;
    out->laptop = p.laptop;
    out->known = HUB_API_STREAMS;
    memcpy(out->src, p.stream, sizeof p.stream);
    out->card = p.card;
}

/* The redesign's data (contract/ui-ops-redesign): hub_ctl's answers as they are (the same types); once a second,
 * from the screen's one task, never while dark. */
static bool hub_app_ui_get_phone_streams_all(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS_ALL])
{
    return hub_ctl_get_phone_streams_all(out);
}

static void hub_app_ui_get_listeners_summary(hub_api_lsn_summary_t *out)
{
    hub_ctl_get_listeners_summary(out);
}

static void hub_app_ui_get_presentation(hub_api_presentation_t *out)
{
    hub_ctl_get_presentation(out);
}

static void hub_app_ui_get_network(hub_api_net_t *out)
{
    hub_ctl_get_network(out);
}

/* hub_ctl_captions_t is hub_ctl's own type (about 1 KB): a static, and the fields the screen shows by name. */
static void hub_app_ui_get_captions(hub_ui_captions_t *out)
{
    static EXT_RAM_BSS_ATTR hub_ctl_captions_t c; /* the screen calls its ops from its one task: off that stack */
    hub_ctl_get_captions(&c);
    memset(out, 0, sizeof *out);
    out->accepts = c.accepts;
    out->on_air = c.on_air;
    for (int k = 0; k < HUB_API_CC_SESSIONS; k++) {
        hub_ui_caption_session_t *d = &out->session[k];
        d->used = c.session[k].used;
        d->kind = c.session[k].kind;
        memcpy(d->lang, c.session[k].lang, sizeof d->lang);
        memcpy(d->label, c.session[k].label, sizeof d->label);
        d->air = c.session[k].air;
        d->plays = c.session[k].plays;
    }
}

/* The listeners per stream: only hub_ctl's view (its answer is about 12 KB: a static, never the stack). */
static bool hub_app_ui_get_listeners_view(hub_api_lsn_view_t *out)
{
    static EXT_RAM_BSS_ATTR hub_api_lsn_answer_t answer;
    if (hub_ctl_get_listeners(0, 0, &answer) != HUB_API_OK) {
        memset(out, 0, sizeof *out);
        return false;
    }
    *out = answer.view;
    return answer.on;
}

static void hub_app_ui_get_querier_line(char *out, size_t size)
{
    hub_net_querier_status_t st;
    hub_net_querier_get(&st);
    char line[HUB_NET_QUERIER_LINE_CAP];
    hub_net_querier_line(&st, line, sizeof line);
    snprintf(out, size, "%s", line);
}

static void hub_app_ui_get_hub_id(char out[HUB_API_HUB_ID_MAX])
{
    hub_ctl_get_hub_id(out);
}

static void hub_app_ui_get_profile_source(char *out, size_t size)
{
    hub_ctl_get_profile_source(out, size);
}

static const hub_ui_ops_t hub_app_ui_ops = {
    .set_on_air = hub_app_ui_set_on_air,
    .set_show_mode = hub_app_ui_set_show_mode,
    .routing_test = hub_app_ui_routing_test,
    .monitor_select = hub_app_ui_monitor_select,
    .reload_profile = hub_app_ui_reload_profile,
    .get_profile = hub_app_ui_get_profile,
    .set_route = hub_app_ui_set_route,
    .get_route = hub_app_ui_get_route,
    .get_finding = hub_app_ui_get_finding,
    .apply_suggestion = hub_app_ui_apply_suggestion,
    .dismiss_finding = hub_app_ui_dismiss_finding,
    .reset_routes = hub_app_ui_reset_routes,
    .monitor_select_broadcast = hub_app_ui_monitor_select_broadcast,
    .monitor_set_volume = hub_app_ui_monitor_set_volume,
    .get_monitor = hub_app_ui_get_monitor,
    .get_pending = hub_app_ui_get_pending,
    .answer_pending = hub_app_ui_answer_pending,
    .get_card = hub_app_ui_get_card,
    .get_direct_setting = hub_app_ui_get_direct_setting,
    .get_now_playing = hub_app_ui_get_now_playing,
    .get_phone_streams = hub_app_ui_get_phone_streams,
    .get_plan = hub_app_ui_get_plan,
    .get_phone_streams_all = hub_app_ui_get_phone_streams_all,
    .get_listeners_summary = hub_app_ui_get_listeners_summary,
    .get_presentation = hub_app_ui_get_presentation,
    .get_captions = hub_app_ui_get_captions,
    .get_network = hub_app_ui_get_network,
    .get_listeners_view = hub_app_ui_get_listeners_view,
    .get_querier_line = hub_app_ui_get_querier_line,
    .get_hub_id = hub_app_ui_get_hub_id,
    .get_profile_source = hub_app_ui_get_profile_source,
};
#endif

/* ------------------------------------------------------------------------- */
/* Boot log                                                                   */
/* ------------------------------------------------------------------------- */

/*
 * The boot profile's versions and its film audio plan, once, right after the profile line (ADR-0019,
 * ADR-0025, docs/show-profile.md): every enabled broadcast (streams 1..4) and every phone-only stream in
 * use (streams 5..16) with its language and route, then what the profile asks of the phone streams
 * ([multicast] hub_encode_max and quality, as this build applies them) and the touchscreen's language
 * ([show] ui_lang). What is sent then is net_mcast's to log, and on air hub_ctl's status.plan.
 */
static void log_boot_plan(const show_profile_t *p)
{
    hub_api_route_t routes[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(p, p->input_channels, routes);
    char route[40];
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        if (b->enabled) {
            ESP_LOGI(TAG, "broadcast %d \"%s\" %s on %c%u <- %s", i + 1, b->name, b->lang, b->board, (unsigned)b->slot,
                     hub_api_route_text(routes[i], route, sizeof route));
        }
    }
    unsigned phones = 0;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (!show_profile_phone_in_use(p, i)) {
            continue;
        }
        const show_phone_stream_t *ps = &p->phone[i];
        phones += ps->enabled ? 1 : 0;
        hub_api_route_text((hub_api_route_t){(int8_t)ps->usb_channel, ps->mix ? (int8_t)ps->mix_with : (int8_t)-1},
                           route, sizeof route);
        ESP_LOGI(TAG, "phone %d (stream %d) \"%s\" %s <- %s%s", i + 1, i + 5, ps->name, ps->lang, route,
                 ps->enabled ? "" : " (disabled)");
    }
    if (phones == 0) {
        ESP_LOGI(TAG, "phone-only streams: none");
    }
    const char *quality = hub_api_plan_quality_name(p->mcast_quality_kbps);
#if CONFIG_HUB_MULTICAST
#if CONFIG_HUB_MCAST_FORCE_ENABLE
    const bool phones_on = true; /* this build sends them whatever [multicast] enabled says */
#else
    const bool phones_on = p->mcast.enabled;
#endif
    /* Every enabled broadcast and phone-only stream, all twelve [phone.N] (hub_api_plan_planned() counts
     * [phone.1..4] only, SHOW_MAX_PHONE_STREAMS); the same count net_mcast's plan logs. */
    unsigned planned = 0;
    if (phones_on) {
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            planned += p->bcast[i].enabled ? 1 : 0;
        }
        for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            planned += p->phone[i].enabled ? 1 : 0;
        }
    }
    char kdesc[64];
#if CONFIG_HUB_MCAST_LAPTOP
    /* ADR-0023: the hub encodes the first K streams itself, the laptop the rest (128 kbit/s) */
    const unsigned k = p->mcast_hub_encode_max ? p->mcast_hub_encode_max : CONFIG_HUB_MCAST_HUB_ENCODE_MAX;
    snprintf(kdesc, sizeof kdesc, "hub_encode_max %u (%s)", k, p->mcast_hub_encode_max ? "profile" : "build default");
#else
    const unsigned k = planned; /* no laptop input in this build: the hub encodes every stream */
    snprintf(kdesc, sizeof kdesc, "hub_encode_max %u (not used: this build has no laptop input)",
             (unsigned)p->mcast_hub_encode_max);
#endif
    const unsigned by_hub = planned < k ? planned : k;
    if (planned == 0) {
        ESP_LOGI(TAG, "film audio plan: no phone streams%s; %s, quality %s",
                 phones_on ? "" : " ([multicast] enabled = false)", kdesc, quality);
    } else {
        char laptop[40] = "";
        if (planned > by_hub) {
            snprintf(laptop, sizeof laptop, ", %u by the laptop at %u kbit/s", planned - by_hub,
                     (unsigned)show_profile_mcast_kbps(p, by_hub, true));
        }
        ESP_LOGI(TAG, "film audio plan: %u phone streams, %u by the hub at %u kbit/s%s; %s, quality %s (ADR-0025)",
                 planned, by_hub, (unsigned)show_profile_mcast_kbps(p, by_hub, false), laptop, kdesc, quality);
    }
#else
    ESP_LOGI(TAG, "film audio plan: no phone streams in this build (no multicast); hub_encode_max %u, quality %s",
             (unsigned)p->mcast_hub_encode_max, quality);
#endif
    /* [show] ui_lang (ADR-0022 point 4): "" = the build's CONFIG_HUB_UI_LANG */
#if CONFIG_HUB_UI
    const char *screen = "";
#else
    const char *screen = " (for the panel: this hub has no touchscreen, ADR-0024)";
#endif
    ESP_LOGI(TAG, "touchscreen language \"%s\" (%s)%s", p->ui_lang[0] ? p->ui_lang : CONFIG_HUB_UI_LANG,
             p->ui_lang[0] ? "profile" : "build default", screen);
}

/*
 * The start sequence (contract "p4-build-config-and-start-order", owned by p4-core). Each step is
 * one call at a fixed place; a feature changes its own component, never this order.
 *   1. board, microSD + boot profile -> hub_ctl  the live profile exists before anything reads it;
 *                                                a profile for the other USB card is refused
 *                                                (usbauto: the first card query starts USB and
 *                                                waits for one check of both ports, ADR-0011);
 *                                                the venue details from control.ini (ADR-0012);
 *                                                the profile's versions and film audio plan logged
 *                                                (ADR-0019, ADR-0025)
 *   2. hub_ota                                 before the audio path: the USB sound card is not
 *                                                enumerated and no S31 is told to go on air yet, so
 *                                                an update can never interrupt a show
 *   3. usb_audio, audio_hub, hub_link            stage 1, the audio path (essential: ESP_ERROR_CHECK);
 *                                                audio_hub's presentation time (ADR-0015) right after
 *                                                its start (best effort);
 *      then hub_ctl_start()                      hub_ctl's control task reads audio_hub and hub_link
 *                                                (best effort, like every later step)
 *   4. monitor_out                               stage 2; this step and every later one is best effort
 *   5. hub_net                                   before its users: net_mcast (once the Ethernet driver
 *                                                moves to hub_net, eth-switch train) and hub_web.
 *                                                It never waits for a link or an address.
 *   6. net_mcast                                 stage 3 (still installs Ethernet itself today); the
 *                                                venue details, the direct-copies setting
 *                                                (control.ini [direct], ADR-0014), the profile's
 *                                                presentation time (ADR-0015) and K, the streams the
 *                                                hub encodes itself (ADR-0023/0025), first, so the
 *                                                first SAP carries them
 *   7. hub_ui, hub_console, hub_panel, hub_web   the front ends, after everything they control:
 *                                                touchscreen (only with CONFIG_HUB_UI; the headless
 *                                                hub of ADR-0024 has none), then the laptop cable (U4: the first
 *                                                remote path), then the panel's UART (ADR-0041, only with
 *                                                CONFIG_HUB_PANEL_ENABLE or the bench's _WIRETEST), then the
 *                                                LAN last (ADR 0006: the audience network can reach it)
 *   8. confirm the image                         after every hook, so an image that crashes while
 *                                                starting is rolled back
 * Its large buffers (the boot profile, about 2 KB since ADR-0020's twelve phone streams; the router
 * map; the venue details) are static: it runs once, in the main task, and below it hub_storage_start()
 * scans the microSD through FatFs and the SD host's DMA, the path that overran the 3584-byte main stack
 * on the bench (2026-10-05) while the profile lived on the stack. Not inlined, so its locals are
 * off the stack while hub_app_run() supervises.
 */
static NOINLINE_ATTR void hub_app_start_sequence(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    ESP_LOGI(TAG, "fw-p4-hub %s (ESP-IDF %s)", d->version, d->idf_ver);

    board_init();

    /* Profile: microSD if present, valid and written for this USB card, otherwise the built-in
     * default for this card (study p.12). The file's input_channels is never overwritten: a profile
     * for the other card is refused with show_profile's message, the same rule and text as hub_ctl's
     * reload (decision of 2026-09-26; on the 8-channel card a 4-channel profile's USB 1 and 2 are
     * INT's two halves), unless the file also has a [routes.<n>ch] section for this card: then
     * show_profile_for_card() takes those routes (ADR-0011, docs/show-profile.md "One microSD card
     * for both ports"). The card is fixed for the boot, provisional one included: usbauto answers 8
     * before a laptop talks and restarts the hub once if one appears on H2, so the profile is always
     * chosen for this boot's card.
     * One buffer: a failed load may leave `p` half-written, so the default is filled in after it. */
#if CONFIG_HUB_USB_AUTO_CARD
    /* ADR-0011: the first card query starts USB and waits for one check of both ports (about 10.5 s
     * with nothing plugged in). Nothing times out meanwhile: the main task joins the task watchdog
     * only after this sequence, and both waits (here and usb_audio's TinyUSB task) sleep, so the idle
     * tasks run; the S31s answer hub_link whenever it starts; the screen stays dark until hub_ui. */
    ESP_LOGI(TAG, "USB card: offering it on USB-A port 1, then H2 (up to %d ms) before the profile",
             CONFIG_HUB_USB_AUTO_HS_PROBE_MS + 500 + CONFIG_HUB_USB_AUTO_H2_WINDOW_MS);
#endif
#if CONFIG_AUDIO_HUB_WIDE16
    /* The 16-channel card's wide path (ADR-0020): the router takes all 16 USB channels while
     * usb_audio_channels() (the 16-bit read) stays 8; audio_hub_input_channels() says so only after
     * audio_hub_start(), which runs after the profile is chosen. The same count as hub_ctl's card check,
     * so a 16-version profile (input_channels 16) is taken and the default is the mono 16 layout. */
    const uint8_t card_channels = usb_audio_wire_channels();
#else
    const uint8_t card_channels = usb_audio_channels();
#endif
    /* Provisional (usbauto, no laptop yet): the 8-channel card, fixed for this boot; a laptop that
     * appears on H2 later restarts the hub once into the 4-channel card (usb_audio does that). */
    ESP_LOGI(TAG, "USB card \"%s\" on %s: %u channels%s", usb_audio_product(), usb_audio_port(),
             (unsigned)card_channels, usb_audio_card_decided() ? "" : " (provisional: no laptop yet)");
    char err[96] = "";
    static EXT_RAM_BSS_ATTR show_profile_t p; /* one call per boot: off the main task's stack (see above) */
    bool from_card = false;
    hub_storage_set_log_header(CSV_HEADER); /* before hub_storage_start(), which opens the CSV */
    if (hub_storage_start() == ESP_OK) {
        from_card = hub_storage_load_profile(NULL, &p, err, sizeof err);
        const uint8_t file_card = from_card ? p.input_channels : 0; /* the card the file was written for */
        from_card = from_card && show_profile_for_card(&p, card_channels, err, sizeof err) &&
                    show_profile_validate(&p, err, sizeof err);
        if (from_card && file_card != card_channels) {
            ESP_LOGI(TAG, "profile \"%s\" from microSD, its routes for the %u-channel card ([routes.%uch])",
                     p.name, (unsigned)card_channels, (unsigned)card_channels);
        } else if (from_card) {
            ESP_LOGI(TAG, "profile \"%s\" from microSD, its [broadcast.N] routes for the %u-channel card%s", p.name,
                     (unsigned)card_channels, p.other.input_channels ? " (it also has routes for the other card)" : "");
        } else {
            ESP_LOGW(TAG, "microSD profile not used: %s%s", err,
                     usb_audio_card_decided() ? "" : " (provisional card: a laptop on H2 restarts the hub with its card)");
        }
    }
    if (!from_card) {
        show_profile_default_ch(&p, CONFIG_HUB_VENUE_NAME, card_channels); /* always valid */
        ESP_LOGI(TAG, "profile \"%s\": built-in default for this card", p.name);
    }
    /* ADR-0015: one presentation time T for every listener ([show] presentation_ms, 0 = off = as
     * before ADR-0015). Handed to audio_hub (stage 1) and the multicast (stage 3) below; on air hub_ctl
     * hands a changed one. */
    if (p.presentation_ms != 0) {
        ESP_LOGI(TAG, "presentation time %u ms (ADR-0015)", (unsigned)p.presentation_ms);
    } else {
        ESP_LOGI(TAG, "presentation time off");
    }
    log_boot_plan(&p);
    /* The venue details for the audience (ADR-0012): control.ini [venue], read at mount whatever
     * hub_storage_start() returned; each one is its default (Cinema Wi-Fi, EcoFrames,
     * http://ecoframes.gr) where the file sets no valid value, so no check here. They change only
     * after a restart. Not the profile's venue (CONFIG_HUB_VENUE_NAME, the Broadcast Name prefix). */
    static EXT_RAM_BSS_ATTR hub_storage_venue_t venue;
    hub_storage_get_venue(&venue);
    unsigned venue_set = 0;
    for (int i = 0; i < HUB_STORAGE_VENUE_FIELDS; i++) {
        if (venue.src[i] == HUB_STORAGE_VENUE_SET) {
            venue_set++;
        }
    }
    ESP_LOGI(TAG, "venue: Wi-Fi \"%s\", name \"%s\", page \"%s\" (%u of %d from control.ini)", venue.wifi_name,
             venue.name, venue.url, venue_set, HUB_STORAGE_VENUE_FIELDS);
    /* From here on hub_ctl owns the live profile; every read goes through it. */
    ESP_ERROR_CHECK(hub_ctl_init(&p));
    hub_ctl_set_profile_source(from_card ? "profile.ini" : "default"); /* status.profile_source */

    /* ---- updates: before anything can be on air ---- */
    if (hub_ota_start() != ESP_OK) {
        ESP_LOGW(TAG, "update check failed - starting the installed image");
    }

    static EXT_RAM_BSS_ATTR router_map_t map;
    hub_ctl_get_routing_map(&map);

    /* ---- stage 1: the audio path ---- */
    ESP_ERROR_CHECK(usb_audio_start());
    const audio_hub_pins_t pins = {
        .bclk_gpio = {BOARD_BUS0_BCLK, BOARD_BUS1_BCLK},
        .ws_gpio = {BOARD_BUS0_WS, BOARD_BUS1_WS},
        .dout_gpio = {BOARD_BUS0_DOUT, BOARD_BUS1_DOUT},
    };
    ESP_ERROR_CHECK(audio_hub_start(&pins, &map));
    const hub_link_pins_t lp[HUB_LINKS] = {
        {.port = BOARD_LINK0_UART, .tx_gpio = BOARD_LINK0_TX, .rx_gpio = BOARD_LINK0_RX},
        {.port = BOARD_LINK1_UART, .tx_gpio = BOARD_LINK1_TX, .rx_gpio = BOARD_LINK1_RX},
    };
    hub_ctl_get_profile(&p);
    /* ADR-0015: hold the Auracast feed and the local output to T (a delay line of about 770 KB of
     * PSRAM while T is on; 0 = off, the default: no delay line, the paths exactly as before). audio_hub
     * logs T and each path's delay itself. A refusal leaves those two paths undelayed (the phones still
     * get T from the multicast), so it never stops the audio path. */
    const esp_err_t pres = audio_hub_set_presentation_ms(p.presentation_ms);
    if (pres == ESP_ERR_NO_MEM) {
        ESP_LOGW(TAG, "presentation time %u ms: no 770 KB of PSRAM for the delay line - Auracast and the "
                      "local output play undelayed", (unsigned)p.presentation_ms);
    } else if (pres != ESP_OK) {
        ESP_LOGW(TAG, "presentation time %u ms refused by audio_hub (%s) - Auracast and the local output play "
                      "undelayed", (unsigned)p.presentation_ms, esp_err_to_name(pres));
    }
    ESP_ERROR_CHECK(hub_link_start(lp, &p));
    /* hub_ctl's control task: the S31 states for the guards and the routing check. Without it every
     * action still works (the state then follows START/STOP only), so it does not stop the audio path. */
    if (hub_ctl_start() != ESP_OK) {
        ESP_LOGW(TAG, "control task unavailable - on-air state from START/STOP only");
    }

    /* ---- stages 2/3 and the front ends: best effort ---- */
#if CONFIG_HUB_MONITOR_OUT
    if (monitor_out_start() != ESP_OK) {
        ESP_LOGW(TAG, "local monitor output unavailable");
    }
#endif
    if (hub_net_start() != ESP_OK) {
        ESP_LOGW(TAG, "network core unavailable");
    }
    /* ADR-0035: the encoder card (second P4), only in the enc* bench variants (otherwise a no-op). Before
     * net_mcast_start(): net_mcast must see the encoder source registered before it starts. Never fatal. */
    if (hub_enc_start() != ESP_OK) {
        ESP_LOGW(TAG, "encoder card unavailable - the hub encodes as without it");
    }
#if CONFIG_HUB_MULTICAST
    /* Every stream's SDP announces them; hub_storage already applied net_proto's rule, so a refusal
     * (the default announced, logged by net_mcast) would mean the two rules drifted apart. */
    if (net_mcast_set_venue(venue.wifi_name, venue.name, venue.url) != ESP_OK) {
        ESP_LOGW(TAG, "multicast refused a venue detail from hub_storage - its default is announced");
    }
    /* The kit setting "direct copies to each phone" (ADR-0014): control.ini [direct], read at mount
     * like the venue details, so it changes only after a restart. A key the card does not set keeps
     * the build's default: d.on alone is false then, which would turn the mcastdirect bench build
     * off, hence the src check; max_copies and frames are 0 (= the build's default) unless set, and
     * never above the build's cap, so a refusal would mean hub_storage's and net_mcast's limits
     * drifted apart. Before net_mcast_start(), so the first SAP already says it. */
    hub_storage_direct_t direct;
    hub_storage_get_direct(&direct);
    const bool direct_set = direct.src[HUB_STORAGE_DIRECT_KEY_ON] == HUB_STORAGE_VENUE_SET;
    const bool direct_on = direct_set ? direct.on : DIRECT_BUILD_DEFAULT;
    ESP_LOGI(TAG, "direct copies: %s (%s), max_copies %u, frames %u (0 = the build's default)",
             direct_on ? "on" : "off", direct_set ? "control.ini" : "the build's default",
             (unsigned)direct.max_copies, (unsigned)direct.frames);
    if (net_mcast_set_direct(direct_on, direct.max_copies, direct.frames) != ESP_OK) {
        ESP_LOGW(TAG, "multicast refused the direct-copies setting from hub_storage - the build's default stays");
    }
    hub_ctl_get_profile(&p);
    /* ADR-0015: every SDP announces T (a=x-presentation: T minus net_mcast's send offset), so the
     * phones play at T; 0 = not announced, the SDPs exactly as before. show_profile's 100..2000 is
     * inside net_mcast's range, so a refusal would mean the two limits drifted apart. */
    if (net_mcast_set_presentation(p.presentation_ms) != ESP_OK) {
        ESP_LOGW(TAG, "multicast refused presentation time %u ms - not announced, the phones play as before",
                 (unsigned)p.presentation_ms);
    }
#ifdef HUB_STORAGE_VENUE_MCAST_RATE
    /* The access points' multicast rate (control.ini [venue] multicast_rate, 6 when absent): the airtime
     * guard estimates every plan at it. hub_storage only hands valid values, so a refusal would mean its
     * list and net_mcast's drifted apart; the build's CONFIG_HUB_MCAST_AIR_RATE_MBPS stays then. */
    if (net_mcast_set_air_rate(venue.multicast_rate) == ESP_OK) {
        ESP_LOGI(TAG, "multicast air rate: %u Mbit/s (venue, control.ini or the default 6)",
                 (unsigned)venue.multicast_rate);
    } else {
        ESP_LOGW(TAG, "multicast refused air rate %u Mbit/s from hub_storage - the build's default stays",
                 (unsigned)venue.multicast_rate);
    }
#endif
#if defined(HUB_STORAGE_VENUE_HUB_ADDRESS) && defined(NET_MCAST_HUB_ADDRESS)
    /* The hub's fixed address (control.ini [venue] hub_address .. hub_dhcp_wait; docs/storage.md and
     * docs/multicast.md "The hub's address"): only when set; nothing set = the build's way exactly as before.
     * Before net_mcast_start(), which brings Ethernet up. hub_storage hands only valid values (the same rule as
     * net_proto's np_hub_addr_ok), so a refusal would mean the two rules drifted apart: the build's address then. */
    if (venue.hub_addr_src == HUB_STORAGE_VENUE_SET &&
        net_mcast_set_address(venue.hub_ip, venue.hub_netmask, venue.hub_gw, venue.hub_dhcp,
                              venue.hub_dhcp_wait_s) != ESP_OK) {
        ESP_LOGW(TAG, "multicast refused the hub address from hub_storage - the build's address stays");
    }
#endif
    /* ADR-0023/0025: K, the phone streams the hub encodes itself (the first ones; the laptop the rest), from
     * the boot profile's [multicast] hub_encode_max (0 = the build's), so the first SAP and the first frames
     * already follow it; hub_ctl hands every later profile's K the same way. Builds without the laptop input
     * answer ESP_ERR_NOT_SUPPORTED: the hub encodes every stream, as before. */
    const esp_err_t lap = net_mcast_set_laptop(true, hub_api_profile_hub_encode_max(&p));
    if (lap != ESP_OK && lap != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "multicast refused hub_encode_max %u (%s) - the build's K stays",
                 (unsigned)hub_api_profile_hub_encode_max(&p), esp_err_to_name(lap));
    }
    if (net_mcast_start(&p) != ESP_OK) {
        ESP_LOGW(TAG, "multicast unavailable");
    }
#endif
#if CONFIG_HUB_UI
    if (hub_ui_start(&hub_app_ui_ops) != ESP_OK) {
        ESP_LOGW(TAG, "UI unavailable - the system runs headless");
    }
#else
    /* ADR-0024: the headless hub. The touchscreen runs on the panel P4 (later, over the control bus) and,
     * like the admin app and the web API, reads hub_ctl's status, which is the same with or without a
     * screen here. */
    ESP_LOGI(TAG, "no touchscreen in this build (headless hub, ADR-0024)");
#endif
    if (hub_console_start() != ESP_OK) {
        ESP_LOGW(TAG, "laptop console unavailable");
    }
#if CONFIG_HUB_PANEL_ENABLE || CONFIG_HUB_PANEL_WIRETEST
    /* ADR-0041: the touchscreen's own P4 on its own UART (CONFIG_HUB_PANEL_ENABLE), or the bench's T2 wire test on
     * this hub (CONFIG_HUB_PANEL_WIRETEST, variant panelwire); both off by default, and then the call is skipped.
     * After hub_console_start(): it answers through console_api and reads hub_ctl and audio_hub. It never blocks:
     * it allocates in PSRAM and creates its task, which installs the UART driver itself on core 1. Never fatal: the
     * show never depends on the panel (ADR-0024 point 4). Its task's stack is in PSRAM, so no action it runs may
     * write to flash (ESP-IDF asserts there): an action that has to hands the write to another task, as the restart
     * does (esp_timer). */
    if (hub_panel_start() != ESP_OK) {
        ESP_LOGW(TAG, "panel link unavailable");
    }
#endif
    if (hub_web_start() != ESP_OK) {
        ESP_LOGW(TAG, "web API unavailable");
    }

    /* What is left once everything has started. DMA-capable RAM is what the SD driver's temporary buffers
     * (sdmmc allocate_dma_buf, MALLOC_CAP_DMA), the Ethernet and I2S DMA need: on the 16-channel build a
     * profile read failed for lack of it (bench 2026-10-07). "largest" is the biggest single block, "lowest"
     * the least free since boot; the 5 s USB line repeats them as dma=<free>/<largest> (low <lowest>). */
    ESP_LOGI(TAG,
             "memory after start: internal %u B free, DMA-capable %u B free, largest block %u B, lowest %u B; "
             "PSRAM %u B free",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    /* Everything is up: confirm this image so a pending OTA rollback is cancelled (p.39). */
    esp_ota_mark_app_valid_cancel_rollback();
}

void hub_app_run(void)
{
    hub_app_start_sequence();
    hub_app_taskload_start(); /* bench only (CONFIG_HUB_TASK_LOAD); a no-op otherwise */

    /* Not on the task watchdog (ADR-0028, docs/research/p4-audio-stall-2026-10-08.md finding 2): the main
     * task (core 0, priority 1) only logs, and when core 0 is busy it starves; the watchdog then printed the
     * task list and a register dump, about 1.2 KB at 115200 baud with interrupts off on core 0, i.e. about
     * 100 ms with no audio task and no USB interrupt (5 times in 35 s of playback, 2026-10-08). The audio
     * task keeps its own subscription and the idle-task checks stay, so a real hang is still caught. */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SUMMARY_PERIOD_MS));
        log_summary();
    }
}
