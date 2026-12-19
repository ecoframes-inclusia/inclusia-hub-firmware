/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ctl - operator actions and the live screening profile (see hub_ctl.h, docs/control-api.md).
 * The rules themselves (states, guards, route checks, what a profile change interrupts, texts, the
 * journal entry, the PIN lockout) are hub_api's; this file applies them to the live hub under one
 * lock. Every action goes through hub_ctl_do(); the touchscreen's functions call it as "touch".
 */
#include "hub_ctl.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "audio_hub.h"
#include "dsp_tone.h"
#include "hub_link.h"
#include "hub_net.h"
#include "hub_storage.h"
#include "monitor_out.h"
#include "net_mcast.h"
#include "net_proto.h"
#include "usb_audio.h"

#include "hub_ctl_cc.h"
#include "hub_ctl_stereo.h"

static const char *TAG = "hub_ctl";

#define IDENT_LEVEL_DBFS   (-12.0f)
#define SETTLE_WAIT_US     250000   /* routing test: the longest wait for the previous tones to go */
#define TASK_PERIOD_MS     500
#define TASK_STACK         4096     /* the routing check's buffers and a log line */
#define TASK_PRIORITY      2
#define PENDING_MS         60000u   /* a hub confirmation waits this long for a tap */
#define CHECK_STALE_US     2500000  /* routing_check.running: a window within this time */
#define LIVE_FILE          "profile.ini"
#define NAME_MSG           "File name: 1-32 letters, digits, - or _, ending in .ini."
#define SOURCE_LEN         (HUB_STORAGE_PROFILE_NAME_MAX + 1)

/*
 * A buffer the card writes from or reads into (profile_save's text, kit.ini): in PSRAM and on a cache line. The SD
 * driver DMAs such a buffer directly; any other one it copies through a bounce buffer from the DMA-capable heap, 512 B
 * per sector up to 16 sectors (sdmmc_write_sectors()), which set the hub's DMA-capable low (2026-11-05: four
 * profile_saves). 128 = the P4's largest cache line; FatFs hands whole sectors, so the length fits it too.
 */
#define CARD_ALIGN 128
#define CARD_BUF   EXT_RAM_BSS_ATTR __attribute__((aligned(CARD_ALIGN)))

/* ADR-0013: the control open to the LAN without a PIN (control-api.md "Open to the LAN"). */
#ifdef CONFIG_HUB_CTL_LAN_OPEN
#define LAN_OPEN true
#else
#define LAN_OPEN false
#endif

/* ADR-0023 / ADR-0025: hub_api's stream sources and health are net_proto's numbers (the laptop port's STATUS),
 * so net_mcast's stats convert by copying; and hub_api counts the same streams as net_mcast. */
_Static_assert(HUB_API_SOURCE_OFF == (int)NP_LAPTOP_SRC_OFF && HUB_API_SOURCE_HUB == (int)NP_LAPTOP_SRC_HUB &&
                   HUB_API_SOURCE_LAPTOP == (int)NP_LAPTOP_SRC_LAPTOP && HUB_API_SOURCE_NONE == (int)NP_LAPTOP_SRC_NONE,
               "source values");
_Static_assert(HUB_API_SOURCE_ENCODER == (int)NP_LAPTOP_SRC_ENCODER, "encoder source value (ADR-0035)");
_Static_assert(HUB_API_PLAN_BUILD == (int)NP_QUALITY_REASON_BUILD && HUB_API_PLAN_CPU == (int)NP_QUALITY_REASON_CPU &&
                   HUB_API_PLAN_AIRTIME == (int)NP_QUALITY_REASON_AIRTIME &&
                   HUB_API_PLAN_FORCED == (int)NP_QUALITY_REASON_FORCED,
               "plan reason values");
_Static_assert(HUB_API_HEALTH_OK == (int)NP_LAPTOP_HEALTH_OK && HUB_API_HEALTH_WAITING == (int)NP_LAPTOP_HEALTH_WAITING &&
                   HUB_API_HEALTH_LATE == (int)NP_LAPTOP_HEALTH_LATE &&
                   HUB_API_HEALTH_MISSING == (int)NP_LAPTOP_HEALTH_MISSING &&
                   HUB_API_HEALTH_UNMAPPED == (int)NP_LAPTOP_HEALTH_UNMAPPED &&
                   HUB_API_HEALTH_OVERLOAD == (int)NP_LAPTOP_HEALTH_OVERLOAD,
               "health values");
_Static_assert(HUB_API_STREAMS == NET_MCAST_STREAMS, "hub_api and net_mcast count the same streams");

/* The Auracast chain (2026-10-24): hub_api keeps link_proto's values without including it (control-api.md). */
_Static_assert(HUB_API_CHAN_MAP_LEN == LINK_CHAN_MAP_LEN && HUB_API_CHAN_COUNT == LINK_CHAN_COUNT &&
                   HUB_API_CHAN_MIN == LINK_CHAN_MAP_MIN_USED,
               "the channel map is SET_CHAN_MAP's");
_Static_assert(HUB_API_HEALTH_SILENT == LINK_HEALTH_SILENT && HUB_API_HEALTH_DIGITAL_ZERO == LINK_HEALTH_DIGITAL_ZERO &&
                   HUB_API_HEALTH_CLIPPED == LINK_HEALTH_CLIPPED && HUB_API_HEALTH_NOT_FED == LINK_HEALTH_NOT_FED &&
                   HUB_API_INPUT_LOCKED == (unsigned)LINK_IN_LOCKED && HUB_API_DBFS_X10_FLOOR == LINK_DBFS_X10_FLOOR,
               "the STATUS health values");

/* Buses of 4 slots (p4-audio's s31tdm, our Option A): the slots a bus carries in this build. The router's
 * slots 2-3 and audio_hub_bus_slots() exist only with s31tdm (router.h ROUTER_TDM_SLOTS); before, 2. */
#ifdef ROUTER_TDM_SLOTS
#define BUS_SLOTS() audio_hub_bus_slots()
#else
#define BUS_SLOTS() ((uint8_t)ROUTER_SIDES)
#endif

#define LATENCY_MSG "us: 0 (the estimate) or 20000..1000000"

/* ADR-0014: this build's default of the kit setting "direct copies" (net_mcast's Kconfig). */
#ifdef CONFIG_HUB_MCAST_DIRECT
#define DIRECT_BUILD_ON true
#else
#define DIRECT_BUILD_ON false
#endif

/* ADR-0026: this build sends captions (net_mcast's Kconfig HUB_MCAST_CAPTIONS, off by default): the caption actions go
 * to net_mcast (hub_ctl_cc.c); without it they are NOT_SUPPORTED and info.captions.accepts is false (2026-10-29). */
#ifdef CONFIG_HUB_MCAST_CAPTIONS
#define CC_BUILD true
#else
#define CC_BUILD false
#endif

static struct {
    SemaphoreHandle_t lock;
    SemaphoreHandle_t reload_lock;                /* one profile load at a time: it reads the card without `lock` */
    show_profile_t profile;                       /* the live profile, as loaded */
    char source[SOURCE_LEN];                      /* the file it came from, or "default" */
    uint8_t in_channels;                          /* this build's USB channels as the router takes them: 16 on the
                                                     16-channel card's wide path (AUDIO_HUB_WIDE16), where
                                                     usb_audio_channels() stays 8 */
    hub_api_route_t routes[SHOW_MAX_BROADCASTS];  /* what each broadcast plays (ADR-0009 live routes) */
    bool on_air_asked;                            /* the last START/STOP was START (hub_link starts on air) */
    bool started;                                 /* hub_ctl_start(): hub_link runs, S31 states can be read */
    bool routing_test;
    dsp_idtone_t ident[ROUTER_BUSES][ROUTER_SIDES]; /* read by the audio task while a map uses them */
    router_map_t map;                             /* the map last given to audio_hub_set_map() */
    hub_api_finding_t findings[SHOW_MAX_BROADCASTS];
    hub_api_dismissals_t dismissals;
    hub_api_state_t logged_state;                 /* the control task's last journaled state */
    router_check_t check;                         /* the routing check's evidence: the control task's alone */
    bool check_ok;                                /* router_check_init() succeeded */
    uint32_t check_windows;                       /* windows fed since the start */
    int64_t last_window_us;                       /* when the last one came, 0 = never */
    int monitor_bcast;                            /* broadcast (profile index) on the speaker, -1 = none */
    char pin[HUB_API_PIN_MAX + 1];                /* the LAN's PIN, "" = none; never logged */
    hub_api_pin_guard_t pin_guard;
    struct {
        uint32_t id;                              /* hub_link's push number, 0 = none yet */
        char what[48];
        uint32_t started_ms, finished_ms;
    } apply;
    struct {
        uint32_t id;                              /* 0 = none waits */
        hub_api_cmd_t cmd;
        char what[48];
        char who[96];
        int64_t expires_us;
    } pending;
    uint32_t pending_seq;
    uint32_t result_id;                           /* pending_result */
    const char *result;
    hub_api_np_t np;                              /* now playing (ADR-0017): the Show Player's last report, RAM only */
    hub_api_np_journal_t np_jl;                   /* its as-run lines, written under `lock` */
    hub_api_np_title_t np_title;                  /* the film title last handed to net_mcast: the control task's alone */
    hub_api_quiet_t quiet;                        /* when the USB input last carried sound (show-mode names, U16) */
    struct {
        bool due;                                 /* a reload changed T: the control task hands it to audio_hub */
        uint16_t t_ms;
    } audio_t;                                    /* under `lock` */
    struct {
        uint32_t us;                              /* the measured Auracast latency, 0 = audio_hub's estimate */
        bool stored;                              /* kit.ini holds it */
        bool due;                                 /* the control task hands it to audio_hub */
    } lat;                                        /* the Auracast chain (2026-10-24), under `lock` */
    hub_api_chan_map_t chan;                      /* the Bluetooth channel map setting, under `lock`; its map also
                                                     under chan_mux for hub_ctl_get_chan_map() */
    struct {
        hub_api_net_build_t build;                /* the build's way */
        hub_api_net_t st;                         /* status.network: the way of this boot and of the next start,
                                                     the interface's address (the control task's), under `lock` */
    } net;                                        /* the hub's address (2026-10-26) */
    int64_t restart_at_us;                        /* restart: when (esp_timer_get_time()), 0 = none due; under `lock` */
} ctl;

static portMUX_TYPE chan_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t chan_links[HUB_API_CHAN_MAP_LEN]; /* the map for the S31 links, under chan_mux */
static uint32_t chan_seq;                        /* under chan_mux */

static const hub_api_who_t TOUCH = {HUB_API_FROM_TOUCH, NULL, NULL};

/* What hub_ctl changed (hub_ctl_generation()): the answer cache's key besides the age (2026-10-26). */
static atomic_uint s_gen;

static void gen_bump(void)
{
    atomic_fetch_add(&s_gen, 1u);
}

/* status.change_count (hub_ctl_change_count(), 2026-11-03): apart from s_gen, which also moves for what must not cost a
 * panel a status: a refused action, every now_playing report. 1 at the start: 0 in PANEL_LEVELS is a hub without it. */
static atomic_uint s_changes = 1u;
static atomic_uint s_panel_heard_ms; /* status.panel: 0 = never */
static atomic_bool s_stall_alarm;    /* status.audio.stall.alarm: the control task's hub_api_stall_follow() */

/* Something a screen shows changed: the generation first, so a status read because the count moved is built anew. */
static void status_changed(void)
{
    gen_bump();
    atomic_fetch_add(&s_changes, 1u);
}

_Static_assert(sizeof(hub_api_finding_t) == 7, "the control task compares findings with memcmp: no padding");

/* The getters' scratch (2026-10-26): the modules' snapshots that are too large for a caller's stack (net_mcast's
 * stats and audio_hub's, about 1 KB each; the S31s' infos), taken WITHOUT hub_ctl's lock under this one, which only
 * the getters take (never an action, the control task or the audio task). Lock order: view_lock, then ctl.lock. */
static SemaphoreHandle_t view_lock;
static EXT_RAM_BSS_ATTR net_mcast_stats_t view_mst; /* the snapshots in PSRAM (2026-11-05): off the internal RAM */
static EXT_RAM_BSS_ATTR audio_hub_stats_t view_ast;
static EXT_RAM_BSS_ATTR hub_s31_info_t view_links[HUB_LINKS];

/* The answer cache of GET status and info (hub_ctl_answer_cached()) and the profile library's listing, in PSRAM,
 * under ans.lock (a copy at a time; the builds and the card run without it). */
#define ANSWER_STATUS_BYTES 40960 /* status: about 22 KB with 16 streams (bench 2026-10-26) */
#define ANSWER_INFO_BYTES   16384
#define PROFILES_CACHED     64    /* console_api's CONSOLE_PROFILES_MAX */

static struct {
    SemaphoreHandle_t lock;
    hub_api_cache_t c[HUB_API_CACHES];
    struct {
        hub_storage_profile_info_t *list; /* PROFILES_CACHED entries; NULL = no listing kept */
        int max, n, total;                /* the listing's max (its callers' must match), entries, files */
        uint32_t at_ms, gen;
        bool valid;
    } pl;
} ans;

static void ans_init(void);

static void lsn_init(void); /* listeners (ADR-0034): the copy of net_mcast's REPORT table */

/* The hub's address (2026-10-26): the interface for status.network, read by the control task. */
static void net_poll(bool *link_up, esp_netif_ip_info_t *ip, bool *dhcp_running);
static bool net_note_locked(bool link_up, const esp_netif_ip_info_t *ip, bool dhcp_running);

/* Captions on phones (ADR-0026): the stored lists and the one unfinished upload, in PSRAM, under ctl.lock. */
typedef struct {
    hub_ctl_cc_session_t meta; /* air, plays filled by hub_ctl_get_captions() */
    uint8_t *list;             /* NULL for a live session */
} cc_session_t;

static struct {
    cc_session_t s[HUB_API_CC_SESSIONS];
    hub_api_cc_upload_t up;    /* up.buf = the staging list (allocated on the first upload) */
    bool staged;               /* up.buf holds a complete list the rule refused: its last chunk again retries */
    uint32_t live_id;
} cc;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint64_t now_ms64(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    for (; src != NULL && src[n] != '\0' && n + 1 < cap; n++) {
        dst[n] = src[n];
    }
    dst[n] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Journal (docs/control-api.md "Journal", docs/storage.md "Journal")          */
/* ------------------------------------------------------------------------- */

static void journal(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* One entry: in the hub's log always (the console, GET /log), and in this boot's journal file on the
 * card when there is one (hub_storage_journal_line() false: no card, or its queue is full). */
static void journal(const char *fmt, ...)
{
    char line[HUB_STORAGE_JOURNAL_TEXT_MAX + 1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "journal: %s", line);
    (void)hub_storage_journal_line(line);
}

static void journal_request(const hub_api_who_t *who, const hub_api_req_t *rq, const hub_ctl_result_t *res)
{
    char line[256]; /* hub_address with every field refused: 249 bytes (test_net.c); 160 before 2026-10-26 */
    const char *result = res->err == HUB_API_OK && res->pending_id != 0 ? "PENDING" : hub_api_err_name(res->err);
    journal("%s", hub_api_journal_text(who, rq, result, line, sizeof line));
}

/* Now playing's as-run lines of the last step (the caller holds `lock`; control-api.md "Now playing"). */
static void journal_np_locked(void)
{
    for (int i = 0; i < ctl.np_jl.n; i++) {
        journal("%s", ctl.np_jl.line[i]);
    }
}

/* ------------------------------------------------------------------------- */
/* Results                                                                    */
/* ------------------------------------------------------------------------- */

static hub_api_err_t fail(hub_ctl_result_t *res, hub_api_err_t e, const char *field, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

/* Refuse with e; the message is fmt's, or hub_api_err_text(e) with fmt NULL. */
static hub_api_err_t fail(hub_ctl_result_t *res, hub_api_err_t e, const char *field, const char *fmt, ...)
{
    res->err = e;
    res->field = field;
    if (fmt == NULL) {
        copy_str(res->message, sizeof res->message, hub_api_err_text(e));
    } else {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(res->message, sizeof res->message, fmt, ap);
        va_end(ap);
    }
    return e;
}

/* A guard's answer: CONFIRM_REQUIRED carries the question for the operator's dialog. */
static hub_api_err_t guarded(hub_ctl_result_t *res, hub_api_err_t e, const char *confirm_text)
{
    if (e == HUB_API_ERR_CONFIRM_REQUIRED && confirm_text != NULL) {
        copy_str(res->confirm_text, sizeof res->confirm_text, confirm_text);
    }
    return e == HUB_API_OK ? (res->err = HUB_API_OK) : fail(res, e, NULL, NULL);
}

/* hub_storage's result as the control API's (docs/storage.md, "C API": the table). INVALID and
 * TOO_LARGE name the file when `file` is given (profile_apply and reload do; profile_save does not). */
static hub_api_err_t storage_result(hub_ctl_result_t *res, hub_storage_err_t se, const char *name, const char *file,
                                    int line, const char *msg)
{
    switch (se) {
        case HUB_STORAGE_OK:
            return res->err = HUB_API_OK;
        case HUB_STORAGE_ERR_NO_CARD:
            return fail(res, HUB_API_ERR_NO_CARD, NULL, NULL);
        case HUB_STORAGE_ERR_BAD_NAME:
            return fail(res, HUB_API_ERR_BAD_ARG, "name", NAME_MSG);
        case HUB_STORAGE_ERR_NOT_FOUND:
            return fail(res, HUB_API_ERR_NOT_FOUND, NULL, "No profile %s on the card.", name);
        case HUB_STORAGE_ERR_TOO_LARGE:
            res->line = 0;
            return fail(res, HUB_API_ERR_INVALID, NULL, "%s%slarger than %d bytes", file ? file : "", file ? ": " : "",
                        HUB_STORAGE_PROFILE_MAX_BYTES);
        case HUB_STORAGE_ERR_INVALID:
            res->line = line;
            if (file == NULL) {
                return fail(res, HUB_API_ERR_INVALID, NULL, "%s", msg);
            }
            if (line > 0) {
                return fail(res, HUB_API_ERR_INVALID, NULL, "%s line %d: %s", file, line, msg);
            }
            return fail(res, HUB_API_ERR_INVALID, NULL, "%s: %s", file, msg);
        case HUB_STORAGE_ERR_IO: {
            /* A card that failed a write this boot refuses every later write at once: say so. */
            hub_ctl_card_t card;
            hub_ctl_get_card(&card);
            return fail(res, HUB_API_ERR_NO_CARD, NULL, "%s",
                        card.read_only ? HUB_API_CARD_READ_ONLY_TEXT
                                       : "The microSD card failed (full, read-only or removed).");
        }
        case HUB_STORAGE_ERR_BUSY:
            return fail(res, HUB_API_ERR_BUSY, NULL, "The microSD card is busy: try again.");
    }
    return fail(res, HUB_API_ERR_NO_CARD, NULL, NULL);
}

/* ------------------------------------------------------------------------- */
/* State                                                                      */
/* ------------------------------------------------------------------------- */

/* One S31's last report has a broadcast starting or on air. */
static bool board_on_air(const hub_s31_info_t *info)
{
    if (!info->have_status) {
        return false;
    }
    for (unsigned k = 0; k < info->status.slot_count && k < LINK_MAX_SLOTS; k++) {
        uint8_t st = info->status.slot[k].state;
        if (st == LINK_SLOT_STARTING || st == LINK_SLOT_ON_AIR) {
            return true;
        }
    }
    return false;
}

/* An S31 reports a broadcast starting or on air (a board without link counts with its last report). links: the
 * S31s' infos taken before (hub_ctl_get_status(): without hub_ctl's lock), or NULL to ask hub_link here. */
static bool slot_on_air_of(const hub_s31_info_t *links)
{
    if (!ctl.started) {
        return false; /* hub_link_get() needs hub_link_start() */
    }
    for (int i = 0; i < HUB_LINKS; i++) {
        hub_s31_info_t info;
        if (links == NULL) {
            hub_link_get(i, &info);
        }
        if (board_on_air(links != NULL ? &links[i] : &info)) {
            return true;
        }
    }
    return false;
}

static bool slot_on_air(void)
{
    return slot_on_air_of(NULL);
}

static hub_api_state_t state_locked(void)
{
    return hub_api_state(ctl.profile.mode == SHOW_MODE_SHOW, ctl.on_air_asked, slot_on_air());
}

/* ------------------------------------------------------------------------- */
/* Profile pushes (status.apply)                                              */
/* ------------------------------------------------------------------------- */

/* Send the profile to both S31s and follow the push as status.apply. */
static uint32_t push_locked(const show_profile_t *p, const char *what)
{
    const uint32_t id = hub_link_apply_profile(p); /* copies it; hub_link never takes hub_ctl's lock */
    if (id != 0) {
        ctl.apply.id = id;
        copy_str(ctl.apply.what, sizeof ctl.apply.what, what);
        ctl.apply.started_ms = now_ms();
        ctl.apply.finished_ms = 0;
    }
    return id;
}

/* Where the last push stands per board (into out, may be NULL); marks it finished once no board is
 * waiting or sending (returns true then: a change for hub_ctl_generation()). links: the S31s' infos taken before,
 * or NULL to ask hub_link here. */
static bool apply_state_locked_of(const hub_s31_info_t *links, hub_ctl_apply_t *out)
{
    bool running = false, finished = false;
    for (int i = 0; i < HUB_CTL_BOARDS; i++) {
        hub_link_push_t s = HUB_LINK_PUSH_WAITING;
        if (ctl.started && i < HUB_LINKS) {
            hub_s31_info_t info;
            if (links == NULL) {
                hub_link_get(i, &info);
            }
            s = hub_link_push_state(links != NULL ? &links[i] : &info, ctl.apply.id);
        }
        running |= s == HUB_LINK_PUSH_WAITING || s == HUB_LINK_PUSH_SENDING;
        if (out != NULL) {
            out->board[i] = hub_link_push_name(s);
        }
    }
    if (ctl.apply.id != 0 && !running && ctl.apply.finished_ms == 0) {
        ctl.apply.finished_ms = now_ms();
        if (ctl.apply.finished_ms == 0) {
            ctl.apply.finished_ms = 1;
        }
        ESP_LOGI(TAG, "%s: finished on both S31s (push %lu)", ctl.apply.what, (unsigned long)ctl.apply.id);
        finished = true;
    }
    if (out != NULL) {
        out->id = ctl.apply.id;
        copy_str(out->what, sizeof out->what, ctl.apply.what);
        out->started_ms = ctl.apply.started_ms;
        out->finished_ms = ctl.apply.finished_ms;
    }
    return finished;
}

static void profile_push_what(const show_profile_t *p, char *buf, size_t len)
{
    snprintf(buf, len, "Profile \"%.32s\"", p->name);
}

/* ------------------------------------------------------------------------- */
/* Routing                                                                    */
/* ------------------------------------------------------------------------- */

/* Routing test (study p.23): each output plays its identification pattern (1..4 beeps). */
static void ident_gen(void *ctx, int16_t *out, size_t frames)
{
    dsp_idtone_fill_s16((dsp_idtone_t *)ctx, out, frames, 1);
}

/*
 * Build the map that plays and hand it to the audio task (the latest map wins; changed outputs fade
 * over 20 ms). While the routing test is on, every output keeps the same generator context, so the
 * router sees its source unchanged and the tones run on (the routing test inits them).
 */
static void publish_map_locked(void)
{
    router_map_t map;
    hub_api_build_map_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), ctl.routes, &map);
    if (ctl.routing_test) {
        for (int b = 0; b < ROUTER_BUSES; b++) {
            for (int s = 0; s < ROUTER_SIDES; s++) {
                map.ovr[b][s].gen = ident_gen;
                map.ovr[b][s].gen_ctx = &ctl.ident[b][s];
            }
        }
    }
    ctl.map = map;
    if (!audio_hub_set_map(&map)) {
        /* Only an invalid map is refused; hub_api_build_map() with checked routes never makes one. */
        ESP_LOGE(TAG, "router map refused: the outputs keep the previous routing");
    }
}

/* Wait until the audio task no longer reads the sources of earlier maps (at most SETTLE_WAIT_US). */
static bool wait_map_settled(void)
{
    const int64_t until = esp_timer_get_time() + SETTLE_WAIT_US;
    while (!audio_hub_map_settled()) {
        if (esp_timer_get_time() > until) {
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}

static void clear_findings_locked(void)
{
    memset(ctl.findings, 0, sizeof ctl.findings);
    memset(&ctl.dismissals, 0, sizeof ctl.dismissals);
}

/* A requested route, checked against this USB build, with the field that is wrong. */
static hub_api_err_t route_check(int ch, int ch2, hub_api_route_t *r, hub_ctl_result_t *res)
{
    const int n = ctl.in_channels;
    if (ch < -1) {
        return fail(res, HUB_API_ERR_BAD_ARG, "ch", "ch: -1..%d", n - 1);
    }
    if (ch >= n) {
        return fail(res, HUB_API_ERR_BAD_ARG, "ch", "No USB channel %d on this hub (%d channels).", ch + 1, n);
    }
    if (ch2 < -1) {
        return fail(res, HUB_API_ERR_BAD_ARG, "ch2", "ch2: -1..%d", n - 1);
    }
    if (ch2 >= n) {
        return fail(res, HUB_API_ERR_BAD_ARG, "ch2", "No USB channel %d on this hub (%d channels).", ch2 + 1, n);
    }
    if (hub_api_route_check(ch, ch2, ctl.in_channels, r) != HUB_API_OK) {
        return fail(res, HUB_API_ERR_BAD_ARG, "ch2", "A mix needs two different channels.");
    }
    return HUB_API_OK;
}

static hub_api_err_t set_route_locked(const hub_api_who_t *who, int index, int ch, int ch2, bool confirmed,
                                      hub_ctl_result_t *res)
{
    const show_broadcast_t *b = &ctl.profile.bcast[index];
    if (!b->enabled) {
        return fail(res, HUB_API_ERR_BAD_ARG, "broadcast", "broadcast.%d is not enabled: it has no output.", index + 1);
    }
    hub_api_route_t r;
    if (route_check(ch, ch2, &r, res) != HUB_API_OK) {
        return res->err;
    }
    const bool changes = !hub_api_route_same(ctl.routes[index], r);
    char text[sizeof ((hub_ctl_result_t *)0)->confirm_text];
    hub_api_err_t e = hub_api_guard(state_locked(), HUB_API_ACT_ROUTE, changes, confirmed, who->from, NULL);
    if (guarded(res, e, hub_api_route_confirm_text(b->name, r, text, sizeof text)) != HUB_API_OK) {
        return res->err;
    }
    if (changes) {
        ctl.routes[index] = r;
        publish_map_locked();
        ESP_LOGI(TAG, "operator: %s now plays %s", b->name, hub_api_route_text(r, text, sizeof text));
    }
    res->route = ctl.routes[index];
    return HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* Local listening                                                            */
/* ------------------------------------------------------------------------- */

/* After the live profile changed: the broadcast on the speaker plays on from its new board and slot
 * (old_out = its output before), or the speaker goes off when the new profile disables it. */
static void follow_monitor_locked(int old_out)
{
#ifdef CONFIG_HUB_MONITOR_OUT
    if (ctl.monitor_bcast < 0) {
        return;
    }
    const int out = hub_api_output_of(&ctl.profile, ctl.monitor_bcast);
    if (out == old_out) {
        return;
    }
    if (out < 0) {
        ESP_LOGI(TAG, "local listening off: broadcast %d is not in the new profile", ctl.monitor_bcast + 1);
        ctl.monitor_bcast = -1;
    }
    monitor_out_select_broadcast(out);
#else
    (void)old_out;
#endif
}

/* ------------------------------------------------------------------------- */
/* Hub confirmation                                                           */
/* ------------------------------------------------------------------------- */

static void finish_pending_locked(const char *result)
{
    journal("hub confirmation %lu (%s, %s) %s", (unsigned long)ctl.pending.id, ctl.pending.what, ctl.pending.who,
            result);
    ctl.result_id = ctl.pending.id;
    ctl.result = result;
    ctl.pending.id = 0;
}

static hub_api_err_t ask_hub_locked(const hub_api_who_t *who, hub_api_cmd_t cmd, const char *what,
                                    hub_ctl_result_t *res)
{
    if (ctl.pending.id != 0) {
        return fail(res, HUB_API_ERR_BUSY, NULL, "Another request waits for a confirmation on the hub.");
    }
    if (++ctl.pending_seq == 0) {
        ctl.pending_seq = 1;
    }
    ctl.pending.id = ctl.pending_seq;
    ctl.pending.cmd = cmd;
    copy_str(ctl.pending.what, sizeof ctl.pending.what, what);
    hub_api_who_text(who, ctl.pending.who, sizeof ctl.pending.who);
    ctl.pending.expires_us = esp_timer_get_time() + (int64_t)PENDING_MS * 1000;
    ESP_LOGI(TAG, "%s asks \"%s\": waiting for a tap on the hub", ctl.pending.who, what);
    res->pending_id = ctl.pending.id;
    return res->err = HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* The actions                                                                */
/* ------------------------------------------------------------------------- */

static hub_api_err_t do_start_stop(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const bool on = rq->cmd == HUB_API_CMD_START;
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_err_t e = hub_api_guard(state_locked(), on ? HUB_API_ACT_START : HUB_API_ACT_STOP, on != ctl.on_air_asked,
                                    rq->confirmed, who->from, NULL);
    if (guarded(res, e, HUB_API_STOP_CONFIRM_TEXT) == HUB_API_OK) {
        ctl.on_air_asked = on;
    }
    xSemaphoreGive(ctl.lock);
    if (res->err == HUB_API_OK) {
        ESP_LOGI(TAG, "operator: %s", on ? "START" : "STOP");
        hub_link_set_on_air(on); /* sent every time: the last one wins */
    }
    return res->err;
}

/* Store the mode in the live profile and push the whole profile to both S31s. */
static void set_show_mode_locked(bool on)
{
    ctl.profile.mode = on ? SHOW_MODE_SHOW : SHOW_MODE_NORMAL;
    ESP_LOGI(TAG, "operator: %s show mode", on ? "enter" : "leave");
    push_locked(&ctl.profile, on ? "Show mode on" : "Show mode off");
}

static hub_api_err_t do_show_mode(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const bool on = rq->on;
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const bool changes = (ctl.profile.mode == SHOW_MODE_SHOW) != on;
    bool hub_confirm = false;
    hub_api_err_t e = hub_api_guard(state_locked(), on ? HUB_API_ACT_SHOW_ON : HUB_API_ACT_SHOW_OFF, changes,
                                    rq->confirmed, who->from, &hub_confirm);
    if (guarded(res, e, NULL) == HUB_API_OK && changes) {
        if (hub_confirm) {
            ask_hub_locked(who, HUB_API_CMD_SHOW_MODE, "Leave show mode", res);
        } else {
            set_show_mode_locked(on);
        }
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_routing_test(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const bool on = rq->on;
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const bool changes = on != ctl.routing_test;
    hub_api_err_t e = hub_api_guard(state_locked(), on ? HUB_API_ACT_ROUTING_TEST_ON : HUB_API_ACT_ROUTING_TEST_OFF,
                                    changes, rq->confirmed, who->from, NULL);
    if (guarded(res, e, HUB_API_ROUTING_TEST_CONFIRM_TEXT) == HUB_API_OK && changes && on) {
        /* The generators may be (re)initialised only while no map reads them: a map without the test
         * may still be fading out a previous test's tones. */
        if (!wait_map_settled()) {
            fail(res, HUB_API_ERR_BUSY, NULL, "The audio engine did not settle: try again.");
        } else {
            for (int b = 0; b < ROUTER_BUSES; b++) {
                for (int s = 0; s < ROUTER_SIDES; s++) {
                    dsp_idtone_init(&ctl.ident[b][s], (unsigned)(b * ROUTER_SIDES + s), IDENT_LEVEL_DBFS, 48000);
                }
            }
        }
    }
    if (res->err == HUB_API_OK && changes) {
        ctl.routing_test = on;
        publish_map_locked();
        ESP_LOGI(TAG, "operator: routing test %s", on ? "ON" : "off");
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_monitor(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
#ifndef CONFIG_HUB_MONITOR_OUT
    return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "This hub has no local monitor output.");
#else
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    if (rq->by_broadcast) {
        const int index = rq->broadcast;
        const int out = index >= 0 && index < SHOW_MAX_BROADCASTS ? hub_api_output_of(&ctl.profile, index) : -1;
        if (index < -1 || index >= SHOW_MAX_BROADCASTS) {
            fail(res, HUB_API_ERR_BAD_ARG, "broadcast", "broadcast: 1..4");
        } else if (index >= 0 && out < 0) {
            fail(res, HUB_API_ERR_BAD_ARG, "broadcast", "broadcast.%d is not enabled: nothing to listen to.", index + 1);
        } else if (guarded(res,
                           hub_api_guard(state_locked(), index >= 0 ? HUB_API_ACT_MONITOR_ON : HUB_API_ACT_MONITOR_OFF,
                                         true, true, who->from, NULL),
                           NULL) == HUB_API_OK) {
            ctl.monitor_bcast = index;
            monitor_out_select_broadcast(out); /* -1 = off */
        }
    } else {
        const int ch = rq->ch;
        const int raw = usb_audio_channels(); /* the speaker's raw tap: USB 1..8 also on the 16-channel card */
        if (ch < -1 || ch >= raw) {
            fail(res, HUB_API_ERR_BAD_ARG, "channel", "channel: -1..%d", raw - 1);
        } else if (guarded(res,
                           hub_api_guard(state_locked(), ch >= 0 ? HUB_API_ACT_MONITOR_ON : HUB_API_ACT_MONITOR_OFF,
                                         true, true, who->from, NULL),
                           NULL) == HUB_API_OK) {
            ctl.monitor_bcast = -1;
            monitor_out_select(ch); /* one source at a time: -1 also stops a broadcast */
        }
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
#endif
}

static hub_api_err_t do_monitor_volume(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
#ifndef CONFIG_HUB_MONITOR_OUT
    return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "This hub has no local monitor output.");
#else
    if (rq->volume < 0 || rq->volume > 100) {
        return fail(res, HUB_API_ERR_BAD_ARG, "volume", "volume: 0..100");
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_err_t e = hub_api_guard(state_locked(), HUB_API_ACT_MONITOR_VOLUME, true, true, who->from, NULL);
    if (guarded(res, e, NULL) == HUB_API_OK) {
        monitor_out_set_volume(rq->volume);
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
#endif
}

static bool broadcast_ok(int index, hub_ctl_result_t *res)
{
    if (index < 0 || index >= SHOW_MAX_BROADCASTS) {
        fail(res, HUB_API_ERR_BAD_ARG, "broadcast", "broadcast: 1..4");
        return false;
    }
    return true;
}

static hub_api_err_t do_route(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    if (!broadcast_ok(rq->broadcast, res)) {
        return res->err;
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    set_route_locked(who, rq->broadcast, rq->ch, rq->ch2, rq->confirmed, res);
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_route_reset(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const int index = rq->broadcast;
    if (index < -1 || index >= SHOW_MAX_BROADCASTS) {
        return fail(res, HUB_API_ERR_BAD_ARG, "broadcast", "broadcast: 1..4 or all");
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_route_t prof[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), prof);
    unsigned changes = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if ((index < 0 || i == index) && ctl.profile.bcast[i].enabled && !hub_api_route_same(ctl.routes[i], prof[i])) {
            changes |= 1u << i;
        }
    }
    char text[sizeof ((hub_ctl_result_t *)0)->confirm_text];
    hub_api_err_t e = hub_api_guard(state_locked(), HUB_API_ACT_ROUTE, changes != 0, rq->confirmed, who->from, NULL);
    if (guarded(res, e, hub_api_reset_confirm_text(&ctl.profile, changes, text, sizeof text)) == HUB_API_OK &&
        changes != 0) {
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            if (index < 0 || i == index) {
                ctl.routes[i] = prof[i];
            }
        }
        publish_map_locked();
        ESP_LOGI(TAG, "operator: back to the profile's routes");
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_suggestion_apply(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const int index = rq->broadcast;
    if (!broadcast_ok(index, res)) {
        return res->err;
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const hub_api_finding_t f = ctl.findings[index];
    if (f.kind == HUB_API_FINDING_NONE || f.sug_ch < 0) {
        fail(res, HUB_API_ERR_NO_SUGGESTION, NULL, "No suggested route for broadcast %d.", index + 1);
    } else {
        set_route_locked(who, index, f.sug_ch, f.sug_ch2, rq->confirmed, res);
    }
    xSemaphoreGive(ctl.lock);
    if (res->err == HUB_API_OK) {
        journal("suggestion applied: broadcast %d %s", index + 1, hub_api_finding_kind_name(f.kind));
    }
    return res->err;
}

static hub_api_err_t do_suggestion_dismiss(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    const int index = rq->broadcast;
    if (!broadcast_ok(index, res)) {
        return res->err;
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_finding_t *f = &ctl.findings[index];
    if (f->kind == HUB_API_FINDING_NONE) {
        fail(res, HUB_API_ERR_NO_SUGGESTION, NULL, "No finding for broadcast %d.", index + 1);
    } else if (guarded(res, hub_api_guard(state_locked(), HUB_API_ACT_DISMISS, false, true, who->from, NULL), NULL) ==
               HUB_API_OK) {
        hub_api_dismiss(&ctl.dismissals, index, f, ctl.routes[index]);
        f->dismissed = true;
        journal("finding dismissed: broadcast %d %s", index + 1, hub_api_finding_kind_name(f->kind));
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

/*
 * A changed presentation time T (ADR-0015, Applies `sync`; 0 = off; the caller holds `lock`): the phones'
 * announcement follows at once (net_mcast_set_presentation() only stores it: any task, never blocks).
 * audio_hub's delay line (the Auracast feed and the local output) follows within half a second: its
 * setter takes one task, may block up to about 100 ms when T goes off, and hub_app set it at boot before
 * this task ran, so only the control task calls it afterwards (audio_t_apply()).
 */
static void apply_presentation_locked(uint16_t t_ms)
{
    ctl.audio_t.t_ms = t_ms;
    ctl.audio_t.due = true;
    const esp_err_t e = net_mcast_set_presentation(t_ms);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "presentation time %u ms: the phone streams refused it (%s)", (unsigned)t_ms, esp_err_to_name(e));
    } else if (t_ms != 0) {
        ESP_LOGI(TAG, "presentation time %u ms handed to the phone streams (ADR-0015)", (unsigned)t_ms);
    } else {
        ESP_LOGI(TAG, "presentation time off: the phone streams play as before (ADR-0015)");
    }
}

/*
 * The profile's [line_out] to the line out (control-api.md "The hall's own pair", 2026-11-04): at boot and with every
 * profile taken (the caller holds `lock`, or runs before the tasks). Source and level; no mute (the profile has none).
 * audio_hub takes the source at the next block and sets the level on the shared I2C bus (a few ms, under the lock).
 * ESP_ERR_NOT_SUPPORTED: a build without the line out (variant dac5122): nothing to do. Compiled in with p4-audio's
 * audio_hub_set_line_out() (contract/audio-hub-line-source) and profile's [line_out] (contract/profile-line-out).
 */
#if defined(AUDIO_HUB_LINE_KEEP) && defined(SHOW_HAS_LINE_OUT)
_Static_assert(HUB_API_LINE_SET_STREAM == (int)AUDIO_HUB_LINE_SRC_STREAM && HUB_API_LINE_SET_USB == (int)AUDIO_HUB_LINE_SRC_USB &&
                   HUB_API_LINE_SET_OFF == (int)AUDIO_HUB_LINE_SRC_OFF,
               "hub_api's line out sources are audio_hub's");
_Static_assert(HUB_API_LINE_KEEP == AUDIO_HUB_LINE_KEEP && HUB_API_LINE_LEVEL_DEFAULT == AUDIO_HUB_LINE_LEVEL_DEFAULT,
               "hub_api's line out level words are audio_hub's");

static void line_apply(const show_profile_t *p)
{
    hub_api_line_set_t s;
    hub_api_line_set_of(p, &s);
    const audio_hub_line_set_t set = {.source = s.source, .stream = s.stream, .usb_l = s.usb_l, .usb_r = s.usb_r,
                                      .mono = s.mono, .level_db = s.level_db, .muted = s.muted};
    const esp_err_t e = audio_hub_set_line_out(&set);
    if (e == ESP_ERR_NOT_SUPPORTED) {
        return;
    }
    char err[80];
    if (!hub_api_line_out_card_ok(p, ctl.in_channels, err, sizeof err)) {
        ESP_LOGW(TAG, "%s: the line out plays silence there", err); /* do_load refuses such a file first */
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "line out: [line_out] of \"%s\" not taken (%s)", p->name, esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "line out: %s, stream %u, USB %d/%d%s, level %d (%d = the build's)", show_line_src_name(s.source),
                 (unsigned)s.stream, s.usb_l + 1, s.usb_r + 1, s.mono ? ", mono" : "", s.level_db,
                 HUB_API_LINE_LEVEL_DEFAULT);
    }
}
#else
static void line_apply(const show_profile_t *p)
{
    (void)p; /* a build before the line out's source: the line out plays the build's stream */
}
#endif

/*
 * The live profile to the phone streams (multicast.md "Live profile changes", ADR-0025; the caller holds
 * `lock`): every profile hub_ctl takes, so new names, phone-only streams switched on or off and the plan
 * reach the phones between films without a restart. K first (net_mcast_set_laptop(): taken with this apply;
 * ESP_ERR_NOT_SUPPORTED in a build without the laptop input), then the profile. Both only copy under
 * net_mcast's spinlock (any task, never block). What only a restart applies (a streamed stream's group,
 * [multicast] enabled) net_mcast logs; it is journaled here too.
 */
static void mcast_follow_locked(void)
{
    const uint8_t k = hub_api_profile_hub_encode_max(&ctl.profile);
    const esp_err_t ek = net_mcast_set_laptop(true, k);
    if (ek != ESP_OK && ek != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "laptop input: K %u refused by the phone streams (%s)", (unsigned)k, esp_err_to_name(ek));
    }
    const esp_err_t e = net_mcast_apply_profile(&ctl.profile);
    if (e == ESP_ERR_INVALID_STATE) {
        journal("phone streams: part of profile \"%.32s\" applies at the next restart (a group, or multicast on or off)",
                ctl.profile.name);
    } else if (e != ESP_OK) {
        ESP_LOGW(TAG, "phone streams: profile \"%s\" refused (%s)", ctl.profile.name, esp_err_to_name(e));
    }
}

/*
 * Make p live (the caller holds `lock`): the live routes go back to the profile's, the router map is
 * republished, the S31s get the profile only when a key they use changed, and the phone streams get it
 * always (mcast_follow_locked()).
 */
static void take_profile_locked(const show_profile_t *p, unsigned impact, hub_ctl_result_t *res)
{
    const bool push = (impact & (HUB_API_IMPACT_BCAST | HUB_API_IMPACT_ALL)) != 0 || p->mode != ctl.profile.mode;
    const int old_out = ctl.monitor_bcast >= 0 ? hub_api_output_of(&ctl.profile, ctl.monitor_bcast) : -1;
    ctl.profile = *p;
    follow_monitor_locked(old_out);
    hub_api_profile_routes_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), ctl.routes);
    clear_findings_locked();
    publish_map_locked();
    if (push) {
        char what[48];
        profile_push_what(&ctl.profile, what, sizeof what);
        res->apply_id = push_locked(&ctl.profile, what);
    }
    char names[48];
    ESP_LOGI(TAG, "profile \"%s\" loaded (changes: %s%s)", p->name,
             impact ? hub_api_impact_names(impact, names, sizeof names) : "none", push ? "; sent to the S31s" : "");
    if (impact & HUB_API_IMPACT_SYNC) {
        apply_presentation_locked(p->presentation_ms);
    }
    line_apply(&ctl.profile); /* every profile taken: also after the bench console's `hub dac src` (2026-11-04) */
    mcast_follow_locked();
}

/* The guard of a profile change against the live profile, with impact, restarts and the question. */
static hub_api_err_t profile_guard_locked(const hub_api_who_t *who, show_profile_t *p, bool confirmed,
                                          hub_ctl_result_t *res)
{
    if (state_locked() == HUB_API_SHOW) {
        p->mode = ctl.profile.mode; /* U16: in show mode the file's mode is not taken (only leaving it does that) */
    }
    res->impact = hub_api_profile_impact(&ctl.profile, p, ctl.in_channels, &res->restarts);
    res->phone_changes = hub_api_profile_phone_changes(&ctl.profile, p);
    hub_api_state_t st = state_locked();
    if (st == HUB_API_SHOW) {
        /* U16 (control-api.md "Guards"): in show mode only names, languages and program info change, and
         * only between films; anything else is refused as before, naming the rule. */
        const uint64_t now = now_ms64();
        const hub_api_show_names_t r =
            hub_api_show_names_check(&ctl.profile, p, ctl.in_channels, &ctl.np, now, hub_api_quiet_ms(&ctl.quiet, now));
        if (r != HUB_API_SHOW_NAMES_OK) {
            res->show_rule = hub_api_show_names_rule(r);
            return fail(res, HUB_API_ERR_SHOW_MODE, NULL, "%s", hub_api_show_names_text(r));
        }
        st = HUB_API_ON_AIR; /* allowed: confirmed as on air */
        res->show_rule = hub_api_show_taken_rule(&ctl.profile, p, ctl.in_channels); /* "names" or "plan" (ADR-0025) */
    }
    char text[sizeof ((hub_ctl_result_t *)0)->confirm_text];
    hub_api_err_t e = hub_api_guard(st, HUB_API_ACT_PROFILE_LOAD, (res->impact & HUB_API_IMPACT_HEARD) != 0,
                                    confirmed, who->from, NULL);
    const char *q = hub_api_impact_confirm_text(p, res->impact, res->restarts, text, sizeof text);
    if (res->phone_changes != 0 && strcmp(q, HUB_API_PHONE_CONFIRM_TEXT) == 0) {
        q = hub_api_phone_confirm_text(p, res->phone_changes, text, sizeof text); /* names the streams */
    } else if (hub_api_profile_line_out_only(&ctl.profile, p, ctl.in_channels)) {
        q = HUB_API_LINE_CONFIRM_TEXT; /* only the hall's speakers hear it (2026-11-04) */
    }
    return guarded(res, e, q);
}

/* reload_profile (profile.ini) and profile_apply (a library file, copied to profile.ini first). */
static hub_api_err_t do_load(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    static EXT_RAM_BSS_ATTR show_profile_t p; /* 2.1 KB in PSRAM; used under reload_lock only */
    static char msg[96];
    const bool library = rq->cmd == HUB_API_CMD_PROFILE_APPLY;
    const char *file = library ? rq->name : LIVE_FILE;
    if (library && (file == NULL || !hub_storage_profile_name_ok(file))) {
        return fail(res, HUB_API_ERR_BAD_ARG, "name", NAME_MSG);
    }
    xSemaphoreTake(ctl.reload_lock, portMAX_DELAY);

    /* Before the card is read: the guard of the state (show mode is judged on the file itself since
     * 2026-10-05, U16: names only between films, in profile_guard_locked()). */
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const hub_api_state_t st0 = state_locked();
    guarded(res, hub_api_guard(st0 == HUB_API_SHOW ? HUB_API_ON_AIR : st0, HUB_API_ACT_PROFILE_LOAD, false, true,
                               who->from, NULL),
            NULL);
    xSemaphoreGive(ctl.lock);

    int line = 0;
    msg[0] = '\0';
    if (res->err == HUB_API_OK) {
        if (!hub_storage_ready()) {
            fail(res, HUB_API_ERR_NO_CARD, NULL, NULL);
        } else if (storage_result(res, hub_storage_profile_load(file, &p, &line, msg, sizeof msg), file, file, line,
                                  msg) == HUB_API_OK &&
                   !show_profile_for_card(&p, ctl.in_channels, msg, sizeof msg)) {
            /* A file for the other card without a [routes.<n>ch] section for this one is refused (its
             * input_channels stays); with one, show_profile_for_card() took those routes. */
            res->line = 0;
            fail(res, HUB_API_ERR_INVALID, NULL, "%s: %s", file, msg);
        } else if (res->err == HUB_API_OK && !show_profile_check_slots(&p, BUS_SLOTS(), msg, sizeof msg)) {
            /* A broadcast on a slot this build does not send (slots 2-3 need the TDM buses, s31tdm). */
            res->line = 0;
            fail(res, HUB_API_ERR_INVALID, NULL, "%s: %s", file, msg);
        } else if (res->err == HUB_API_OK && !hub_api_line_out_card_ok(&p, ctl.in_channels, msg, sizeof msg)) {
            /* The line out on a USB channel this card does not have (2026-11-04): it would play silence. */
            res->line = 0;
            fail(res, HUB_API_ERR_INVALID, NULL, "%s: %s", file, msg);
        }
    }
    if (res->err == HUB_API_OK && library) {
        /* A library file: the guard first, then the copy to profile.ini without the lock (card I/O),
         * then the guard again below (the state may have changed meanwhile: START, show mode). */
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        profile_guard_locked(who, &p, rq->confirmed, res);
        xSemaphoreGive(ctl.lock);
        if (res->err == HUB_API_OK &&
            storage_result(res, hub_storage_profile_select(file), file, file, 0, "") != HUB_API_OK) {
            ESP_LOGW(TAG, "%s: not copied to profile.ini (%s); the live profile stays", file, hub_api_err_name(res->err));
        }
    }
    if (res->err == HUB_API_OK) {
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        if (profile_guard_locked(who, &p, rq->confirmed, res) == HUB_API_OK) {
            take_profile_locked(&p, res->impact, res);
            if (library) {
                copy_str(ctl.source, sizeof ctl.source, file);
            } else if (strcmp(ctl.source, "default") == 0) {
                copy_str(ctl.source, sizeof ctl.source, LIVE_FILE);
            }
        } else if (library) {
            /* Rare: the state changed while the file was copied. The copy stays on the card. */
            snprintf(res->message, sizeof res->message,
                     "The hub's state changed: not applied. profile.ini is %.36s now: it loads at the next restart.",
                     file);
        }
        xSemaphoreGive(ctl.lock);
    }
    xSemaphoreGive(ctl.reload_lock);
    return res->err;
}

static hub_api_err_t do_profile_file(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    guarded(res, hub_api_guard(state_locked(), HUB_API_ACT_PROFILE_FILE, true, true, who->from, NULL), NULL);
    if (res->err == HUB_API_ERR_SHOW_MODE && rq->cmd == HUB_API_CMD_PROFILE_SAVE) {
        /* U16: a library file changes nothing that plays, so show mode takes a save between films (the
         * Show Player saves a film's names, then applies them); a delete stays refused. */
        const uint64_t now = now_ms64();
        const hub_api_show_names_t r = hub_api_show_names_check(&ctl.profile, &ctl.profile, ctl.in_channels, &ctl.np,
                                                                now, hub_api_quiet_ms(&ctl.quiet, now));
        if (r == HUB_API_SHOW_NAMES_OK) {
            res->err = HUB_API_OK;
        } else {
            res->show_rule = hub_api_show_names_rule(r);
            fail(res, HUB_API_ERR_SHOW_MODE, NULL, "%s", hub_api_show_names_text(r));
        }
    }
    xSemaphoreGive(ctl.lock);
    if (res->err != HUB_API_OK) {
        return res->err;
    }
    const char *name = rq->name != NULL ? rq->name : "";
    if (!hub_storage_profile_name_ok(name)) {
        return fail(res, HUB_API_ERR_BAD_ARG, "name", NAME_MSG);
    }
    if (rq->cmd == HUB_API_CMD_PROFILE_DELETE) {
        if (storage_result(res, hub_storage_profile_delete(name), name, NULL, 0, "") == HUB_API_OK) {
            ESP_LOGI(TAG, "profiles/%s deleted", name);
        }
        return res->err;
    }
    static char msg[96]; /* under reload_lock */
    static CARD_BUF char copy[HUB_STORAGE_PROFILE_MAX_BYTES]; /* under reload_lock: where the SD DMA takes the text */
    int line = 0;
    msg[0] = '\0';
    const char *text = rq->text != NULL ? rq->text : "";
    xSemaphoreTake(ctl.reload_lock, portMAX_DELAY); /* the card's work, one at a time (do_load's order: before `lock`) */
    if (rq->text != NULL && rq->text_len <= sizeof copy) { /* a longer one is refused unwritten (TOO_LARGE) */
        memcpy(copy, rq->text, rq->text_len);
        text = copy;
    }
    if (storage_result(res, hub_storage_profile_save(name, text, rq->text_len, &line, msg, sizeof msg), name, NULL, line,
                       msg) == HUB_API_OK) {
        res->bytes = (uint32_t)rq->text_len;
        ESP_LOGI(TAG, "profiles/%s saved (%lu bytes)", name, (unsigned long)rq->text_len);
    }
    xSemaphoreGive(ctl.reload_lock);
    return res->err;
}

/* ------------------------------------------------------------------------- */
/* Control task                                                               */
/* ------------------------------------------------------------------------- */

/* Log a broadcast's finding when it appears or changes (the operator sees it on the screen too). */
static void log_new_findings_locked(const hub_api_finding_t before[SHOW_MAX_BROADCASTS])
{
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const hub_api_finding_t *a = &before[i], *b = &ctl.findings[i];
        if (b->kind == HUB_API_FINDING_NONE ||
            (a->kind == b->kind && a->ch == b->ch && a->ch2 == b->ch2 && a->other == b->other &&
             a->sug_ch == b->sug_ch && a->sug_ch2 == b->sug_ch2)) {
            continue;
        }
        char text[200];
        ESP_LOGW(TAG, "routing check, %s: %s", hub_api_finding_kind_name(b->kind),
                 hub_api_finding_text(b, i, &ctl.profile, text, sizeof text));
    }
}

/* ADR-0015: T to audio_hub's delay line (the Auracast feed, the local output), from this task only. A
 * refusal leaves those two paths undelayed (the phones keep the T they were told): logged, as hub_app does
 * at boot; status.presentation.presentation_ms then shows what audio_hub holds. */
static void audio_t_apply(uint16_t t_ms)
{
    const esp_err_t e = audio_hub_set_presentation_ms(t_ms);
    if (e == ESP_ERR_NO_MEM) {
        ESP_LOGW(TAG, "presentation time %u ms: no 770 KB of PSRAM for the delay line - Auracast and the local "
                      "output play undelayed", (unsigned)t_ms);
        journal("presentation time %u ms: not applied to Auracast and the local output (no memory)", (unsigned)t_ms);
    } else if (e != ESP_OK) {
        ESP_LOGW(TAG, "presentation time %u ms refused by audio_hub (%s) - Auracast and the local output play "
                      "undelayed", (unsigned)t_ms, esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "presentation time %u ms handed to audio_hub (Auracast, local output)", (unsigned)t_ms);
    }
}

/* The Auracast chain: the measured Auracast latency to audio_hub (0 = back to its estimate), from this task only. */
static void lat_apply(uint32_t us)
{
    const esp_err_t e = audio_hub_set_path_latency_us(AUDIO_HUB_PATH_AURACAST, us);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Auracast path latency %lu us refused by audio_hub (%s)", (unsigned long)us, esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "Auracast path latency %lu.%lu ms (%s) handed to audio_hub",
                 (unsigned long)((us ? us : AUDIO_HUB_AURACAST_LATENCY_US_EST) / 1000u),
                 (unsigned long)((us ? us : AUDIO_HUB_AURACAST_LATENCY_US_EST) % 1000u / 100u),
                 us ? "measured" : "estimate");
    }
}

/* What the modules report that a screen shows (status.change_count): true when it differs from the last tick. A getter
 * that holds the scratch costs this tick only; the control task never waits for one. a: this task's audio_hub stats. */
static bool change_poll(const audio_hub_stats_t *a)
{
    static hub_api_change_t seen; /* this task's alone */
    hub_api_change_in_t in;
    memset(&in, 0, sizeof in);
    if (xSemaphoreTake(view_lock, 0) != pdTRUE) {
        return false;
    }
    net_mcast_get_stats(&view_mst);
    hub_ctl_change_in_of(&view_mst, &in);
    for (int i = 0; i < HUB_LINKS && i < HUB_API_CHANGE_LINKS && ctl.started; i++) {
        hub_link_get(i, &view_links[i]);
        in.link[i].state = (uint8_t)view_links[i].state;
        in.link[i].link_up = view_links[i].link_up;
        in.link[i].version_mismatch = view_links[i].version_mismatch;
        for (unsigned k = 0; view_links[i].have_status && k < view_links[i].status.slot_count && k < LINK_MAX_SLOTS &&
                               k < HUB_API_CHANGE_SLOTS;
             k++) {
            in.link[i].slot_state[k] = view_links[i].status.slot[k].state;
        }
    }
    xSemaphoreGive(view_lock);
    usb_audio_status_t us;
    usb_audio_get_status(&us);
    in.usb_mounted = us.mounted;
    in.usb_card_decided = usb_audio_card_decided();
    in.usb_state = (uint8_t)a->state;
    hub_ctl_card_t card;
    hub_ctl_get_card(&card);
    in.card_mounted = card.mounted;
    in.card_read_only = card.read_only;
    audio_hub_line_out_t line;
    audio_hub_get_line_out(&line);
    in.line_state = line.state;
    in.line_stream = line.stream;
    in.line_level_db = line.level_db;
    in.line_muted = line.muted;
    hub_net_querier_status_t q;
    hub_net_querier_get(&q);
    in.querier_state = (uint8_t)q.state;
    hub_api_panel_t panel;
    hub_ctl_get_panel(&panel);
    in.panel_present = panel.present;
    return hub_api_change_feed(&seen, hub_api_change_sig(&in));
}

/*
 * Twice a second: the S31 states for the journal, the push progress, a hub confirmation that expires,
 * the now-playing report's staleness, the film title for the phones' announcements (net_mcast), a changed
 * presentation time for audio_hub, and the routing check (router_check.h). The audio task completes a
 * check window every second; this task is its only reader and keeps the evidence. The findings compare
 * the evidence with the map that plays (profile routing plus live routes; outputs playing routing-test tones or silence have none).
 * Nothing here changes a route.
 */
static void control_task(void *arg)
{
    router_check_window_t w;
    router_check_finding_t rf[ROUTER_CHECK_MAX_FINDINGS];
    hub_api_finding_t before[SHOW_MAX_BROADCASTS];
    char title[sizeof ctl.np_title.title];
    bool audio_t_due, lat_due;
    uint16_t audio_t_ms = 0;
    hub_api_stall_follow_t stall_follow = {0}; /* when the stall line is an alarm (2026-11-05) */
    uint32_t lat_us = 0;
    static EXT_RAM_BSS_ATTR audio_hub_stats_t ast; /* ~1 KB in PSRAM, this task's alone */
    for (;;) {
        uint32_t fed = 0;
        /* The USB input's sound for the show-mode names rule (U16): held peaks, twice a second. */
        audio_hub_get_stats(&ast);
        /* The stall line's alarm (control-api.md "When the line is an alarm"): really behind, not a dip the DMA's
         * cushion covered. The underruns: the USB input's and every bus's. */
        uint32_t underruns = ast.underruns;
        for (int b = 0; b < ROUTER_BUSES; b++) {
            underruns += ast.tdm_underruns[b];
        }
        const bool stall_alarm = hub_api_stall_follow(&stall_follow, now_ms64(), ast.blocks_per_s, ast.behind_s,
                                                      ast.late_blocks, underruns);
        if (stall_alarm != atomic_exchange(&s_stall_alarm, stall_alarm)) {
            if (stall_alarm) {
                ESP_LOGW(TAG, "audio: behind real time (%u blocks a second, %lu s behind since start)",
                         (unsigned)ast.blocks_per_s, (unsigned long)ast.behind_s);
            } else {
                ESP_LOGI(TAG, "audio: no longer behind real time (%u blocks a second)", (unsigned)ast.blocks_per_s);
            }
            status_changed(); /* the line and status.audio.stall.alarm */
        }
        /* the 16-wide meters on the 16-channel card's wide path (hold_dbfs has ROUTER_MAX_IN_CH entries) */
        const bool wide = ctl.in_channels > ROUTER_MAX_IN_CH && ast.in_channels > ROUTER_MAX_IN_CH;
        const bool sound = hub_api_usb_sound(ast.state == HUB_IN_RUN, wide ? ast.in16_hold_dbfs : ast.hold_dbfs,
                                             wide ? ast.in_channels : (ctl.in_channels < ROUTER_MAX_IN_CH
                                                                           ? ctl.in_channels
                                                                           : ROUTER_MAX_IN_CH));
        if (ctl.check_ok) {
            while (audio_hub_take_check_window(&w)) {
                router_check_feed(&ctl.check, &w);
                fed++;
            }
        }
        bool link_up, dhcp_running; /* status.network (2026-10-26): the interface, outside the lock */
        esp_netif_ip_info_t ip;
        net_poll(&link_up, &ip, &dhcp_running);
        const bool modules_changed = change_poll(&ast); /* outside the lock: the getters' order is view_lock first */
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        if (fed != 0) {
            ctl.check_windows += fed;
            ctl.last_window_us = esp_timer_get_time();
        }
        hub_api_quiet_feed(&ctl.quiet, now_ms64(), sound);
        bool changed = false; /* what status shows changed here: hub_ctl_generation() */
        hub_api_state_t st = state_locked();
        if (st != ctl.logged_state) {
            journal("state %s -> %s", hub_api_state_name(ctl.logged_state), hub_api_state_name(st));
            ctl.logged_state = st;
            changed = true;
        }
        changed |= apply_state_locked_of(NULL, NULL);
        changed |= net_note_locked(link_up, &ip, dhcp_running);
        if (ctl.pending.id != 0 && esp_timer_get_time() >= ctl.pending.expires_us) {
            finish_pending_locked("expired");
            changed = true;
        }
        if (hub_api_np_tick(&ctl.np, now_ms64(), &ctl.np_jl)) { /* the player stopped reporting */
            journal_np_locked();
            changed = true;
        }
        /* The film title on phones (control-api.md): only from this task, only when it changed. */
        const bool new_title = hub_api_np_title_follow(&ctl.np_title, &ctl.np, now_ms64());
        if (new_title) {
            memcpy(title, ctl.np_title.title, sizeof title);
        }
        audio_t_due = ctl.audio_t.due;
        if (audio_t_due) {
            audio_t_ms = ctl.audio_t.t_ms;
            ctl.audio_t.due = false;
        }
        lat_due = ctl.lat.due;
        if (lat_due) {
            lat_us = ctl.lat.us;
            ctl.lat.due = false;
        }
        if (ctl.check_ok) {
            memcpy(before, ctl.findings, sizeof before);
            size_t n = router_check_run(&ctl.check, &ctl.map, rf, ROUTER_CHECK_MAX_FINDINGS);
            hub_api_findings_from_check(&ctl.profile, rf, n, ctl.findings);
            hub_api_apply_dismissals(&ctl.dismissals, ctl.findings, ctl.routes);
            log_new_findings_locked(before);
            changed |= memcmp(before, ctl.findings, sizeof before) != 0; /* 7 bytes each, no padding */
        }
        xSemaphoreGive(ctl.lock);
        if (changed || new_title || modules_changed) {
            status_changed();
        }
        if (new_title) {
            net_mcast_set_title(title); /* a copy under net_mcast's spinlock, RAM only; "" = none */
        }
        if (audio_t_due) {
            audio_t_apply(audio_t_ms); /* outside the lock: it may block up to about 100 ms */
        }
        if (lat_due) {
            lat_apply(lat_us); /* the same task rules as T */
        }
        vTaskDelay(pdMS_TO_TICKS(TASK_PERIOD_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Start                                                                      */
/* ------------------------------------------------------------------------- */

/* The LAN's PIN: the build's (CONFIG_HUB_CTL_PIN) wins, else control.ini's. Never logged. None while
 * the control is open to the LAN (ADR-0013). */
static void pin_init(void)
{
    const char *build = CONFIG_HUB_CTL_PIN;
    if (LAN_OPEN) {
        char unused[HUB_STORAGE_PIN_MAX + 1];
        const bool card_pin = hub_storage_get_pin(unused, sizeof unused) == HUB_STORAGE_PIN_SET;
        memset(unused, 0, sizeof unused);
        ESP_LOGW(TAG, "control open to the LAN without a PIN (ADR-0013): anyone on its network can control the "
                      "hub; every change is journaled with its address%s",
                 build[0] != '\0' || card_pin ? " (the PIN set at build or in control.ini is not used)" : "");
        journal("control open to the LAN without a PIN (ADR-0013)");
        return;
    }
    if (build[0] != '\0') {
        if (hub_api_pin_valid(build)) {
            copy_str(ctl.pin, sizeof ctl.pin, build);
            ESP_LOGI(TAG, "PIN for changes over the LAN: set at build");
            return;
        }
        ESP_LOGE(TAG, "CONFIG_HUB_CTL_PIN must be 6 to 12 digits: ignored");
    }
    char pin[HUB_STORAGE_PIN_MAX + 1];
    const hub_storage_pin_t st = hub_storage_get_pin(pin, sizeof pin);
    if (st == HUB_STORAGE_PIN_SET && hub_api_pin_valid(pin)) {
        copy_str(ctl.pin, sizeof ctl.pin, pin);
        ESP_LOGI(TAG, "PIN for changes over the LAN: from control.ini");
    } else {
        ESP_LOGI(TAG, "no PIN%s: the LAN can read, not change", st == HUB_STORAGE_PIN_INVALID ? " (control.ini's is not valid)" : "");
    }
    memset(pin, 0, sizeof pin);
}

/* ------------------------------------------------------------------------- */
/* The Auracast chain: kit.ini, the latency, the channel map (2026-10-24)      */
/* ------------------------------------------------------------------------- */

/* The map for the S31 links: copied under chan_mux (any task reads it), and handed to hub_link once it has the call. */
static void chan_publish(const uint8_t map[HUB_API_CHAN_MAP_LEN])
{
    portENTER_CRITICAL(&chan_mux);
    memcpy(chan_links, map, HUB_API_CHAN_MAP_LEN);
    chan_seq++;
    portEXIT_CRITICAL(&chan_mux);
#ifdef HUB_LINK_CHAN_MAP
    hub_link_set_chan_map(map); /* p4-link: SET_CHAN_MAP in the start-up sequence, NEXT_START while on air */
#endif
}

/* kit.ini at start (control-api.md "The settings the hub writes: kit.ini"): its values, or the defaults. */
static void kit_init(void)
{
    hub_api_kit_t k;
    memset(&k, 0, sizeof k);
#ifdef HUB_STORAGE_KIT_INI
    static CARD_BUF char text[HUB_API_KIT_MAX_BYTES + 1]; /* once, at start */
    size_t len = 0;
    const hub_storage_err_t e =
        hub_storage_ready() ? hub_storage_kit_read(text, sizeof text, &len) : HUB_STORAGE_ERR_NO_CARD;
    if (e == HUB_STORAGE_OK) {
        int line = 0;
        char msg[120];
        if (!hub_api_kit_parse(text, len, &k, &line, msg, sizeof msg)) {
            ESP_LOGW(TAG, "kit.ini line %d: %s (the default is used)", line, msg);
            journal("kit.ini line %d: %s (the default is used)", line, msg);
        }
    } else if (e != HUB_STORAGE_ERR_NOT_FOUND && e != HUB_STORAGE_ERR_NO_CARD) {
        ESP_LOGW(TAG, "kit.ini not read (%s): the defaults are used", hub_storage_err_name(e));
    }
#endif
    ctl.lat.us = k.has_latency ? k.latency_us : 0;
    ctl.lat.stored = k.has_latency;
    ctl.lat.due = k.has_latency; /* the estimate is audio_hub's own: nothing to hand over */
    if (hub_api_chan_map_set_mask(k.has_avoid ? k.avoid_wifi : 0, &ctl.chan, NULL, 0) != HUB_API_OK) {
        hub_api_chan_map_set_mask(0, &ctl.chan, NULL, 0); /* kit.ini's value passed the same check: not reached */
    }
    ctl.chan.stored = k.has_avoid;
    chan_publish(ctl.chan.map);
    char text2[200];
    ESP_LOGI(TAG, "Auracast path latency: %s; %s", k.has_latency ? "measured (kit.ini)" : "the estimate",
             hub_api_chan_map_text(&ctl.chan, text2, sizeof text2));
}

/* Write kit.ini with both settings as they are now (the caller holds reload_lock, not `lock`). true = written. */
static bool kit_save(void)
{
#ifdef HUB_STORAGE_KIT_INI
    static CARD_BUF char text[HUB_API_KIT_MAX_BYTES]; /* under reload_lock */
    hub_api_kit_t k;
    memset(&k, 0, sizeof k);
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    k.has_latency = ctl.lat.us != 0;
    k.latency_us = ctl.lat.us;
    k.has_avoid = true;
    k.avoid_wifi = ctl.chan.avoid_wifi;
    xSemaphoreGive(ctl.lock);
    const size_t n = hub_api_kit_format(&k, text, sizeof text);
    const hub_storage_err_t e = !hub_storage_ready() ? HUB_STORAGE_ERR_NO_CARD
                                : n == 0             ? HUB_STORAGE_ERR_TOO_LARGE
                                                     : hub_storage_kit_write(text, n);
    if (e != HUB_STORAGE_OK) {
        ESP_LOGW(TAG, "kit.ini not written (%s): the setting holds until the next start", hub_storage_err_name(e));
    }
    return e == HUB_STORAGE_OK;
#else
    ESP_LOGW(TAG, "kit.ini: this firmware cannot write it yet (sdstore): the setting holds until the next start");
    return false;
#endif
}

/* After a kit.ini write: which settings it holds now. */
static void kit_stored(bool written, bool lat_changed, bool chan_changed)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    if (written) {
        ctl.lat.stored = ctl.lat.us != 0;
        ctl.chan.stored = true;
    } else {
        ctl.lat.stored = lat_changed ? false : ctl.lat.stored;
        ctl.chan.stored = chan_changed ? false : ctl.chan.stored;
    }
    xSemaphoreGive(ctl.lock);
}

static hub_api_err_t do_auracast_latency(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    if (!hub_api_latency_ok(rq->us)) {
        return fail(res, HUB_API_ERR_BAD_ARG, "us", LATENCY_MSG);
    }
    xSemaphoreTake(ctl.reload_lock, portMAX_DELAY); /* kit.ini writes in order */
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const uint32_t old = ctl.lat.us != 0 ? ctl.lat.us : AUDIO_HUB_AURACAST_LATENCY_US_EST;
    const uint32_t neu = rq->us != 0 ? rq->us : AUDIO_HUB_AURACAST_LATENCY_US_EST;
    audio_hub_presentation_t a;
    audio_hub_get_presentation(&a); /* T held now: with T off a new latency moves nothing that is heard */
    char q[96];
    guarded(res,
            hub_api_guard(state_locked(), HUB_API_ACT_AURACAST_LATENCY, a.presentation_ms != 0 && old != neu,
                          rq->confirmed, who->from, NULL),
            hub_api_latency_confirm_text(old, neu, q, sizeof q));
    const bool changed = res->err == HUB_API_OK && ctl.lat.us != rq->us;
    if (changed) {
        ctl.lat.us = rq->us;
        ctl.lat.due = true;
    }
    xSemaphoreGive(ctl.lock);
    if (res->err == HUB_API_OK) {
        if (changed) {
            kit_stored(kit_save(), true, false);
            ESP_LOGI(TAG, "operator: Auracast path latency %lu us (%s)", (unsigned long)neu,
                     rq->us ? "measured" : "the estimate");
        }
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        res->stored = ctl.lat.stored;
        xSemaphoreGive(ctl.lock);
        res->latency_us = neu;
        res->latency_source = rq->us ? HUB_API_PATH_MEASURED : HUB_API_PATH_ESTIMATE;
    }
    xSemaphoreGive(ctl.reload_lock);
    return res->err;
}

static hub_api_err_t do_chan_map(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    hub_api_chan_map_t m;
    char msg[sizeof res->message];
    if (hub_api_chan_map_set(rq->list, &m, msg, sizeof msg) != HUB_API_OK) {
        return fail(res, HUB_API_ERR_BAD_ARG, "avoid_wifi", "%s", msg);
    }
    xSemaphoreTake(ctl.reload_lock, portMAX_DELAY);
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    guarded(res, hub_api_guard(state_locked(), HUB_API_ACT_CHAN_MAP, true, true, who->from, NULL), NULL);
    const bool changed = res->err == HUB_API_OK && ctl.chan.avoid_wifi != m.avoid_wifi;
    if (changed) {
        ctl.chan.avoid_wifi = m.avoid_wifi;
        memcpy(ctl.chan.map, m.map, sizeof m.map);
        ctl.chan.channels = m.channels;
        ctl.chan.crowded = m.crowded;
    }
    xSemaphoreGive(ctl.lock);
    if (res->err == HUB_API_OK) {
        if (changed) {
            chan_publish(m.map); /* the S31s take it at their next start (link-protocol.md SET_CHAN_MAP) */
            kit_stored(kit_save(), false, true);
            char text[200];
            ESP_LOGI(TAG, "operator: %s", hub_api_chan_map_text(&m, text, sizeof text));
        }
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        res->stored = ctl.chan.stored;
        xSemaphoreGive(ctl.lock);
        res->channels = m.channels;
        res->crowded = m.crowded;
    }
    xSemaphoreGive(ctl.reload_lock);
    return res->err;
}

uint32_t hub_ctl_get_chan_map(uint8_t map[HUB_API_CHAN_MAP_LEN])
{
    portENTER_CRITICAL(&chan_mux);
    memcpy(map, chan_links, HUB_API_CHAN_MAP_LEN);
    const uint32_t seq = chan_seq;
    portEXIT_CRITICAL(&chan_mux);
    return seq;
}

void hub_ctl_get_chan_map_setting(hub_api_chan_map_t *out)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    *out = ctl.chan;
    const bool started = ctl.started;
    xSemaphoreGive(ctl.lock);
    hub_api_tx_map_t tx[HUB_LINKS];
    memset(tx, 0, sizeof tx);
    for (int i = 0; started && i < HUB_LINKS; i++) {
        hub_s31_info_t info;
        hub_link_get(i, &info);
        tx[i].have_status = info.have_status;
        memcpy(tx[i].map, info.status.chan_map, sizeof tx[i].map);
        tx[i].pending = (info.status.chan_map_flags & LINK_CHAN_MAP_PENDING) != 0;
    }
    out->applied = hub_api_chan_map_applied(out->map, tx, HUB_LINKS);
}

/* ------------------------------------------------------------------------- */
/* The hub's address and restart (2026-10-26)                                 */
/* ------------------------------------------------------------------------- */

/* hub_api names the address keys and dhcp values by sdstore's numbers (hub_api.h "The hub's address and restart"). */
_Static_assert(HUB_API_HUB_KEYS == (int)HUB_STORAGE_HUB_KEYS, "one key per control.ini hub_* key");
_Static_assert(HUB_STORAGE_HUB_KEY_ADDRESS == 0 && HUB_STORAGE_HUB_KEY_NETMASK == 1 && HUB_STORAGE_HUB_KEY_GATEWAY == 2 &&
                   HUB_STORAGE_HUB_KEY_DHCP == 3 && HUB_STORAGE_HUB_KEY_DHCP_WAIT == 4,
               "hub_api_hub_addr_key() order");
_Static_assert(HUB_API_HUB_DHCP_OFF == HUB_STORAGE_HUB_DHCP_OFF && HUB_API_HUB_DHCP_FIRST == HUB_STORAGE_HUB_DHCP_FIRST,
               "hub_dhcp values");

#if defined(CONFIG_HUB_MULTICAST) && defined(HUB_STORAGE_VENUE_HUB_ADDRESS)
#define NET_ADDR_BUILD 1 /* the network and sdstore's write of the address */
#else
#define NET_ADDR_BUILD 0
#endif

#define NETIF_KEY "ETH_DEF" /* ESP_NETIF_DEFAULT_ETH()'s key: net_mcast's Ethernet */

bool hub_ctl_network_supported(void)
{
    return NET_ADDR_BUILD;
}

/* The build's way (net_mcast's Kconfig) and this boot's (control.ini [venue] hub_* at mount, else the build's). */
static void net_init(void)
{
    hub_api_net_build_t *b = &ctl.net.build;
    memset(b, 0, sizeof *b);
#ifdef CONFIG_HUB_MULTICAST
    b->network = true;
#ifdef CONFIG_HUB_MCAST_USE_DHCP
    b->dhcp = true;
#else
    if (!hub_api_ipv4_parse(CONFIG_HUB_MCAST_STATIC_IP, &b->ip) || !hub_api_ipv4_parse(CONFIG_HUB_MCAST_NETMASK, &b->netmask) ||
        !hub_api_ipv4_parse(CONFIG_HUB_MCAST_GATEWAY, &b->gw)) {
        b->ip = b->netmask = b->gw = 0; /* net_mcast refuses it too ("invalid static IP configuration") */
    }
#endif
#endif
    hub_api_hub_addr_t setting;
    memset(&setting, 0, sizeof setting);
#ifdef HUB_STORAGE_VENUE_HUB_ADDRESS
    hub_storage_venue_t v;
    hub_storage_get_venue(&v);
    if (v.hub_addr_src == HUB_STORAGE_VENUE_SET) {
        setting = (hub_api_hub_addr_t){.ip = v.hub_ip, .netmask = v.hub_netmask, .gw = v.hub_gw, .dhcp = v.hub_dhcp,
                                       .dhcp_wait_s = v.hub_dhcp_wait_s};
    }
#endif
    memset(&ctl.net.st, 0, sizeof ctl.net.st);
    hub_api_net_plan(&setting, b, &ctl.net.st.now);
}

/* The interface now, from esp_netif (the control task, twice a second; outside hub_ctl's lock). Only once net_mcast
 * has created its interface (esp_netif_get_nr_of_ifs() > 0: esp_netif_init() ran). */
static void net_poll(bool *link_up, esp_netif_ip_info_t *ip, bool *dhcp_running)
{
    *link_up = false;
    *dhcp_running = false;
    memset(ip, 0, sizeof *ip);
#ifdef CONFIG_HUB_MULTICAST
    static esp_netif_t *netif; /* the control task's alone */
    if (netif == NULL && esp_netif_get_nr_of_ifs() > 0) {
        netif = esp_netif_get_handle_from_ifkey(NETIF_KEY);
    }
    if (netif == NULL) {
        return;
    }
    *link_up = esp_netif_is_netif_up(netif);
    if (*link_up && esp_netif_get_ip_info(netif, ip) != ESP_OK) {
        memset(ip, 0, sizeof *ip);
    }
    if (ip->ip.addr == 0) {
        memset(ip, 0, sizeof *ip);
    }
    esp_netif_dhcp_status_t d;
    *dhcp_running = esp_netif_dhcpc_get_status(netif, &d) == ESP_OK && d == ESP_NETIF_DHCP_STARTED;
#endif
}

/* The control task's note of the interface (the caller holds `lock`). true: status.network changed. */
static bool net_note_locked(bool link_up, const esp_netif_ip_info_t *ip, bool dhcp_running)
{
    hub_api_net_t *n = &ctl.net.st;
    const uint8_t from = (uint8_t)hub_api_net_from(&n->now, ip->ip.addr, dhcp_running);
    const bool changed = n->link_up != link_up || n->ip != ip->ip.addr || n->netmask != ip->netmask.addr ||
                         n->gw != ip->gw.addr || n->from != from;
    if (n->ip != ip->ip.addr) {
        n->since_ms = ip->ip.addr != 0 ? now_ms() : 0;
        if (ip->ip.addr != 0 && n->since_ms == 0) {
            n->since_ms = 1;
        }
    }
    n->link_up = link_up;
    n->ip = ip->ip.addr;
    n->netmask = ip->netmask.addr;
    n->gw = ip->gw.addr;
    n->from = from;
    return changed;
}

void hub_ctl_get_network(hub_api_net_t *out)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    *out = ctl.net.st;
    xSemaphoreGive(ctl.lock);
}

/* hub_address and restart only between films: the Show Player's report and the USB input's quiet
 * time, as the names in show mode (the caller holds `lock`). */
static hub_api_err_t film_guard_locked(hub_api_cmd_t cmd, hub_ctl_result_t *res)
{
    const uint64_t now = now_ms64();
    const hub_api_show_names_t r = hub_api_film_check(&ctl.np, now, hub_api_quiet_ms(&ctl.quiet, now));
    if (r == HUB_API_SHOW_NAMES_OK) {
        return res->err = HUB_API_OK;
    }
    res->show_rule = hub_api_show_names_rule(r);
    return fail(res, HUB_API_ERR_FILM_PLAYING, NULL, "%s", hub_api_film_text(cmd, r));
}

static hub_api_err_t do_hub_address(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
#if !NET_ADDR_BUILD
    return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "This hub has no network.");
#else
    hub_api_hub_addr_t a;
    int bad = HUB_API_HUB_KEYS;
    if (hub_api_hub_addr_parse(rq, &a, &bad) != HUB_API_OK) {
        return fail(res, HUB_API_ERR_BAD_ARG, hub_api_hub_addr_field(bad), "%s", hub_api_hub_addr_rule_text(bad));
    }
    const hub_storage_hub_addr_t sa = {.ip = a.ip, .netmask = a.netmask, .gw = a.gw, .dhcp = a.dhcp,
                                       .dhcp_wait_s = a.dhcp_wait_s};
    const hub_storage_hub_key_t k = hub_storage_hub_addr_check(&sa); /* the range rule: sdstore's, the reader's */
    if (k != HUB_STORAGE_HUB_KEYS) {
        return fail(res, HUB_API_ERR_BAD_ARG, hub_api_hub_addr_field((int)k), "%s", hub_api_hub_addr_rule_text((int)k));
    }
    xSemaphoreTake(ctl.reload_lock, portMAX_DELAY); /* card writes in order (kit.ini, loads) */
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    if (guarded(res, hub_api_guard(state_locked(), HUB_API_ACT_HUB_ADDRESS, true, true, who->from, NULL), NULL) ==
        HUB_API_OK) {
        film_guard_locked(rq->cmd, res);
    }
    xSemaphoreGive(ctl.lock);
    if (res->err == HUB_API_OK) {
        /* No film plays: checked just above (a film that starts within these tens of ms finds the card write done:
         * the five lines, atomically, nothing that is heard). */
        hub_storage_hub_key_t bad_key = HUB_STORAGE_HUB_KEYS;
        switch (hub_storage_set_hub_address(&sa, true, &bad_key)) {
            case HUB_STORAGE_HUB_ADDR_OK: {
                hub_api_net_plan_t next;
                xSemaphoreTake(ctl.lock, portMAX_DELAY);
                hub_api_net_plan(&a, &ctl.net.build, &next);
                ctl.net.st.has_next = true;
                ctl.net.st.next = next;
                xSemaphoreGive(ctl.lock);
                res->hub_addr = next;
                char ip[16];
                ESP_LOGI(TAG, "operator: hub address from the next start: %s %s",
                         hub_api_net_mode_name((hub_api_net_mode_t)next.mode),
                         next.ip != 0 ? hub_api_ipv4_text(next.ip, ip, sizeof ip) : "(DHCP)");
                break;
            }
            case HUB_STORAGE_HUB_ADDR_ON_AIR: /* not reached: no_film_playing is true */
                res->show_rule = "film";
                fail(res, HUB_API_ERR_FILM_PLAYING, NULL, "%s",
                     hub_api_film_text(rq->cmd, HUB_API_SHOW_NAMES_FILM));
                break;
            case HUB_STORAGE_HUB_ADDR_INVALID: /* not reached: hub_storage_hub_addr_check() passed above */
                fail(res, HUB_API_ERR_BAD_ARG, hub_api_hub_addr_field((int)bad_key), "%s",
                     hub_api_hub_addr_rule_text((int)bad_key));
                break;
            case HUB_STORAGE_HUB_ADDR_NO_CARD:
                fail(res, HUB_API_ERR_NO_CARD, NULL, "There is no microSD card in the hub: the address cannot be saved.");
                break;
            case HUB_STORAGE_HUB_ADDR_READ_ONLY:
                fail(res, HUB_API_ERR_NO_CARD, NULL, "%s", HUB_API_CARD_READ_ONLY_TEXT);
                break;
            case HUB_STORAGE_HUB_ADDR_TOO_LARGE:
                res->line = 0;
                fail(res, HUB_API_ERR_INVALID, NULL, "control.ini is larger than 4096 bytes: shorten it on a PC.");
                break;
            case HUB_STORAGE_HUB_ADDR_BUSY:
                fail(res, HUB_API_ERR_BUSY, NULL, "The microSD card is busy: try again.");
                break;
            default: /* IO */
                fail(res, HUB_API_ERR_NO_CARD, NULL, "The microSD card could not be written: the address was not saved.");
                break;
        }
    }
    xSemaphoreGive(ctl.reload_lock);
    return res->err;
#endif
}

/* The restart: hub_ctl's card work under reload_lock ends first (a profile load or apply, kit.ini, the address; at
 * most 2 s), then esp_restart(). On the esp_timer task, HUB_API_RESTART_DELAY_MS after the answer. */
static void restart_cb(void *arg)
{
    const bool idle = xSemaphoreTake(ctl.reload_lock, pdMS_TO_TICKS(2000)) == pdTRUE;
    ESP_LOGW(TAG, "restarting now (asked through the control API)%s", idle ? "" : "; a card operation still runs");
    esp_restart();
}

static hub_api_err_t do_restart(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    static esp_timer_handle_t timer; /* under `lock` */
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const hub_api_state_t st = state_locked();
    /* In this order: show mode, a film, the confirmation on air. */
    if (st == HUB_API_SHOW) {
        guarded(res, hub_api_guard(st, HUB_API_ACT_RESTART, true, rq->confirmed, who->from, NULL), NULL);
    } else if (film_guard_locked(rq->cmd, res) == HUB_API_OK) {
        guarded(res, hub_api_guard(st, HUB_API_ACT_RESTART, true, rq->confirmed, who->from, NULL),
                HUB_API_RESTART_CONFIRM_TEXT);
    }
    if (res->err == HUB_API_OK && ctl.restart_at_us == 0) {
        const esp_timer_create_args_t args = {.callback = restart_cb, .name = "hub_restart"};
        if ((timer == NULL && esp_timer_create(&args, &timer) != ESP_OK) ||
            esp_timer_start_once(timer, (uint64_t)HUB_API_RESTART_DELAY_MS * 1000u) != ESP_OK) {
            fail(res, HUB_API_ERR_BUSY, NULL, "The hub cannot restart itself now: try again.");
        } else {
            ctl.restart_at_us = esp_timer_get_time() + (int64_t)HUB_API_RESTART_DELAY_MS * 1000;
            char by[96];
            ESP_LOGW(TAG, "restart in %u ms (asked by %s)", (unsigned)HUB_API_RESTART_DELAY_MS,
                     hub_api_who_text(who, by, sizeof by));
        }
    }
    if (res->err == HUB_API_OK) { /* also a second restart while one is due: the time left */
        const int64_t left = ctl.restart_at_us - esp_timer_get_time();
        res->restart_in_ms = left > 0 ? (uint32_t)(left / 1000) : 0;
        res->hub_addr = ctl.net.st.has_next ? ctl.net.st.next : ctl.net.st.now;
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

esp_err_t hub_ctl_init(const show_profile_t *initial)
{
    ctl.lock = xSemaphoreCreateMutex();
    ctl.reload_lock = xSemaphoreCreateMutex();
    view_lock = xSemaphoreCreateMutex();
    if (ctl.lock == NULL || ctl.reload_lock == NULL || view_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ans_init();
    ctl.profile = *initial;
    copy_str(ctl.source, sizeof ctl.source, hub_storage_ready() ? LIVE_FILE : "default");
#if CONFIG_AUDIO_HUB_WIDE16
    /* The 16-channel card's wide path (hub16, ADR-0020): the router, the routing check and the card check of every
     * profile see all 16 USB channels, while usb_audio_channels() stays 8 (audio_hub_input_channels() says the
     * same, but only after audio_hub_start(), which runs after this). */
    ctl.in_channels = usb_audio_wire_channels();
#else
    ctl.in_channels = usb_audio_channels();
#endif
    ctl.on_air_asked = true; /* hub_link_start() asks both S31s for START */
    ctl.monitor_bcast = -1;
    hub_api_profile_routes_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), ctl.routes);
    hub_api_build_map_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), ctl.routes, &ctl.map);
    line_apply(&ctl.profile); /* the boot profile's [line_out]; none = stream 1 at the build's level (2026-11-04) */
    ctl.logged_state = state_locked();
    hub_api_np_init(&ctl.np);
    pin_init();
    lsn_init();
    kit_init();
    net_init();
    return ESP_OK;
}

esp_err_t hub_ctl_start(void)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    ctl.started = true;
    if (ctl.apply.id == 0) { /* hub_link_start() sent the boot profile as push 1 */
        ctl.apply.id = 1;
        profile_push_what(&ctl.profile, ctl.apply.what, sizeof ctl.apply.what);
        ctl.apply.started_ms = now_ms();
    }
    xSemaphoreGive(ctl.lock);
    ctl.check_ok = router_check_init(&ctl.check, NULL, ctl.in_channels); /* before the task: then only it */
    if (!ctl.check_ok) {
        ESP_LOGW(TAG, "routing check unavailable (%u USB channels)", (unsigned)ctl.in_channels);
    }
    if (xTaskCreate(control_task, "hub_ctl", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Now playing (control-api.md "Now playing", ADR-0017)                       */
/* ------------------------------------------------------------------------- */

/* The Show Player's report: allowed in every state, RAM only (no flash writes on air). The journal gets
 * the as-run lines of hub_api_np_report() (starts, ends, state changes), never the report itself. */
static hub_api_err_t do_now_playing(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    if (rq->np == NULL) {
        return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "now_playing: this transport does not pass the report yet.");
    }
    char origin[HUB_API_NP_ORIGIN_MAX + 1];
    hub_api_who_text(who, origin, sizeof origin);
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_err_t e =
        guarded(res, hub_api_guard(state_locked(), HUB_API_ACT_NOW_PLAYING, false, true, who->from, NULL), NULL);
    if (e == HUB_API_OK) {
        e = hub_api_np_report(&ctl.np, origin, rq->np, now_ms64(), &res->now_playing_changed, &res->retry_after_ms,
                              &ctl.np_jl);
        if (e != HUB_API_OK) {
            fail(res, e, NULL, "%s", HUB_API_NP_BUSY_TEXT);
        } else if (CC_BUILD) { /* the film position for the caption timeline (ADR-0026); off: stopped, film 0 */
            const esp_err_t ce = hub_ctl_cc_position(true, rq->np);
            if (ce != ESP_OK) {
                ESP_LOGW(TAG, "captions: net_mcast refused the position report: %s", esp_err_to_name(ce));
            }
        }
        journal_np_locked();
    }
    xSemaphoreGive(ctl.lock);
    return e;
}

/* ------------------------------------------------------------------------- */
/* Captions on phones (ADR-0026; control-api.md "Captions on phones")          */
/* ------------------------------------------------------------------------- */

static void *psram_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p != NULL ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

static void cc_free_locked(cc_session_t *s)
{
    heap_caps_free(s->list);
    memset(s, 0, sizeof *s);
}

static void cc_journal(const hub_api_who_t *who, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void cc_journal(const hub_api_who_t *who, const char *fmt, ...)
{
    char w[96], text[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    journal("%s %s", hub_api_who_text(who, w, sizeof w), text);
}

/* The rule (captions never change during a film): the session's list now and the new one's film. */
static hub_api_err_t cc_rule_locked(hub_ctl_result_t *res, const cc_session_t *s, uint32_t new_film)
{
    const uint32_t old_film = s->meta.used && s->meta.kind != HUB_API_CC_LIVE ? s->meta.film : 0;
    if (hub_api_cc_change_check(&ctl.np, now_ms64(), old_film, new_film) != HUB_API_OK) {
        res->show_rule = "film";
        return fail(res, HUB_API_ERR_FILM_PLAYING, NULL, "%s", HUB_API_CC_FILM_TEXT);
    }
    return HUB_API_OK;
}

/* The staged list is complete: check it, its hash and the rule, then make it the session's list. */
static hub_api_err_t cc_take_locked(const hub_api_who_t *who, hub_ctl_result_t *res)
{
    static const uint8_t ZERO_KEY[16] = {0};
    hub_api_cc_upload_t *u = &cc.up;
    hub_api_cc_info_t info;
    size_t off = 0;
    const char *err = hub_api_cc_list_info(u->buf, u->size, &info, &off);
    uint64_t h = np_siphash24(ZERO_KEY, u->buf, u->size);
    h = h != 0 ? h : 1;
    cc.staged = false;
    if (err != NULL || h != u->hash) {
        res->line = 0;
        if (err != NULL) {
            fail(res, HUB_API_ERR_INVALID, NULL, "caption list: %s at byte %u", err, (unsigned)off);
        } else {
            fail(res, HUB_API_ERR_INVALID, NULL, "caption list: hash");
        }
        cc_journal(who, "caption_upload session=%u -> INVALID (%s)", (unsigned)u->session, err != NULL ? err : "hash");
        return res->err;
    }
    cc_session_t *s = &cc.s[u->session - 1];
    if (cc_rule_locked(res, s, info.film) != HUB_API_OK) {
        cc.staged = true; /* the player retries its last chunk between films */
        cc_journal(who, "caption_upload session=%u -> FILM_PLAYING", (unsigned)u->session);
        return res->err;
    }
    uint8_t *copy = NULL;
    const bool same = s->meta.used && s->meta.hash == u->hash && s->list != NULL; /* the same list again: keep it */
    if (!same) {
        copy = psram_alloc(u->size);
        if (copy == NULL) {
            return fail(res, HUB_API_ERR_BUSY, NULL, "No memory for this caption list.");
        }
        memcpy(copy, u->buf, u->size);
    }
    /* On air first (net_mcast checks the list with np_caption_list_check() and copies it; the same list again changes
     * nothing on the wire): a list it refuses changes nothing here either. */
    char msg[sizeof res->message];
    const hub_api_err_t ae = hub_ctl_cc_list(CC_BUILD, u->session, u->label, u->buf, u->size, msg, sizeof msg);
    if (ae != HUB_API_OK) {
        heap_caps_free(copy);
        res->line = 0;
        fail(res, ae, ae == HUB_API_ERR_BAD_ARG ? "session" : NULL, "%s", msg);
        cc_journal(who, "caption_upload session=%u -> %s (net_mcast: %s)", (unsigned)u->session, hub_api_err_name(ae),
                   msg);
        return res->err;
    }
    if (!same) {
        cc_free_locked(s);
        s->list = copy;
    }
    s->meta = (hub_ctl_cc_session_t){.used = true, .kind = info.kind, .film = info.film, .hash = u->hash,
                                     .bytes = u->size, .cues = info.cues,
                                     .pieces = (u->size + HUB_API_CC_PIECE_DATA - 1u) / HUB_API_CC_PIECE_DATA};
    memcpy(s->meta.lang, info.lang, sizeof s->meta.lang);
    copy_str(s->meta.label, sizeof s->meta.label, u->label);
    res->cc_complete = true;
    res->cc_received = u->size;
    res->cc_session = u->session;
    res->cc_film = info.film;
    memcpy(res->cc_lang, info.lang, sizeof res->cc_lang);
    res->cc_kind = info.kind;
    res->cc_cues = info.cues;
    res->cc_pieces = s->meta.pieces;
    cc_journal(who, "caption_upload session=%u -> OK (%s %s, film %lu, %lu cues)", (unsigned)u->session, info.lang,
               hub_api_cc_kind_name(info.kind), (unsigned long)info.film, (unsigned long)info.cues);
    return HUB_API_OK;
}

static hub_api_err_t do_caption_upload(const hub_api_who_t *who, const hub_api_cc_req_t *rq, hub_ctl_result_t *res)
{
    if (cc.up.buf == NULL) { /* the staging list, once (200 KB of PSRAM) */
        uint8_t *b = psram_alloc(HUB_API_CC_LIST_MAX);
        if (b == NULL) {
            return fail(res, HUB_API_ERR_BUSY, NULL, "No memory for caption lists.");
        }
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        if (cc.up.buf == NULL) {
            cc.up.buf = b;
            cc.up.cap = HUB_API_CC_LIST_MAX;
            b = NULL;
        }
        xSemaphoreGive(ctl.lock);
        heap_caps_free(b);
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_cc_upload_t *u = &cc.up;
    const bool same_list = rq->session == u->session && rq->hash == u->hash && rq->size == u->size;
    if (!u->active && rq->offset != 0 && same_list && rq->offset == u->last_offset) {
        /* the last chunk again: a retry after a lost answer, or after the rule refused it during a film */
        if (cc.staged) {
            cc_take_locked(who, res);
        } else {
            const cc_session_t *s = &cc.s[rq->session - 1];
            if (s->meta.used && s->meta.hash == rq->hash) {
                res->cc_complete = true;
                res->cc_received = rq->size;
                res->cc_session = rq->session;
                res->cc_film = s->meta.film;
                memcpy(res->cc_lang, s->meta.lang, sizeof res->cc_lang);
                res->cc_kind = s->meta.kind;
                res->cc_cues = s->meta.cues;
                res->cc_pieces = s->meta.pieces;
            } else {
                fail(res, HUB_API_ERR_BAD_ARG, "offset", "offset: 0");
            }
        }
        xSemaphoreGive(ctl.lock);
        return res->err;
    }
    hub_api_cc_chunk_t r;
    const char *field = NULL;
    char msg[96];
    if (hub_api_cc_upload_chunk(u, rq, &r, &field, msg, sizeof msg) != HUB_API_OK) {
        fail(res, HUB_API_ERR_BAD_ARG, field, "%s", msg);
    } else {
        if (rq->offset == 0) {
            cc.staged = false;
            cc_journal(who, "caption_upload session=%u size=%lu -> STARTED", (unsigned)rq->session,
                       (unsigned long)rq->size);
        }
        res->cc_received = u->received;
        if (r == HUB_API_CC_CHUNK_COMPLETE) {
            cc_take_locked(who, res);
        }
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_caption_delete(const hub_api_who_t *who, const hub_api_cc_req_t *rq, hub_ctl_result_t *res)
{
    (void)who;
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const int lo = rq->session == 0 ? 0 : rq->session - 1, hi = rq->session == 0 ? HUB_API_CC_SESSIONS : rq->session;
    for (int i = lo; i < hi && res->err == HUB_API_OK; i++) { /* all or nothing: the rule first */
        cc_rule_locked(res, &cc.s[i], 0);
    }
    if (res->err == HUB_API_OK) {
        for (int i = lo; i < hi; i++) {
            if (cc.s[i].meta.used) { /* its caption session ends on the phones: three SAP deletions */
                const hub_api_err_t ae = hub_ctl_cc_end(CC_BUILD, (uint8_t)(i + 1));
                if (ae != HUB_API_OK) {
                    ESP_LOGW(TAG, "captions: net_mcast did not end session %d: %s", i + 1, hub_api_err_name(ae));
                }
            }
            cc_free_locked(&cc.s[i]);
            if (cc.up.session == i + 1) {
                cc.up.active = false;
                cc.staged = false;
            }
        }
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t do_caption_live(const hub_api_who_t *who, const hub_api_cc_req_t *rq, hub_ctl_result_t *res)
{
    (void)who;
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    cc_session_t *s = &cc.s[rq->session - 1];
    const bool fresh = !s->meta.used;
    if (fresh && (rq->lang[0] == '\0' || rq->label[0] == '\0')) {
        fail(res, HUB_API_ERR_BAD_ARG, "lang", "lang, label: needed for a session without a list");
    }
    if (res->err == HUB_API_OK) {
        /* to the phones: net_mcast sends it three times to the caption session of its language (a list's, or a live
         * session it opens in its first free session) */
        const char *lang = fresh ? rq->lang : s->meta.lang, *label = fresh ? rq->label : s->meta.label;
        const char *field = NULL;
        char msg[sizeof res->message];
        const hub_api_err_t ae = hub_ctl_cc_live(CC_BUILD, lang, label, rq, &field, msg, sizeof msg);
        if (ae != HUB_API_OK) {
            fail(res, ae, field, "%s", msg);
        }
    }
    if (res->err == HUB_API_OK) {
        if (fresh) {
            s->meta = (hub_ctl_cc_session_t){.used = true, .kind = HUB_API_CC_LIVE};
            memcpy(s->meta.lang, rq->lang, sizeof s->meta.lang);
            copy_str(s->meta.label, sizeof s->meta.label, rq->label);
        }
        res->cc_live_id = ++cc.live_id;
        res->cc_session = rq->session;
    }
    xSemaphoreGive(ctl.lock);
    return res->err;
}

static hub_api_err_t answer_pending_as(const hub_api_who_t *who, uint32_t id, bool confirm);

/* The touchscreen's answer as an action (control-api.md "The panel", ADR-0041): the touchscreen only. A remote client
 * that could answer would answer itself, so it is refused before it can learn what waits. */
static hub_api_err_t do_pending_answer(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const uint32_t waiting = ctl.pending.id;
    xSemaphoreGive(ctl.lock);
    hub_api_err_t e = hub_api_pending_answer_check(who->from, rq->pending_id, waiting);
    if (e == HUB_API_OK) {
        e = answer_pending_as(who, rq->pending_id, rq->confirmed); /* it checks again, under the lock */
    }
    switch (e) {
        case HUB_API_OK:
            return HUB_API_OK;
        case HUB_API_ERR_NOT_SUPPORTED:
            return fail(res, e, NULL, "%s", HUB_API_PENDING_TOUCH_ONLY_TEXT);
        case HUB_API_ERR_BAD_ARG:
            return fail(res, e, "id", "id: 1..4294967295");
        default:
            return fail(res, e, NULL, "%s", HUB_API_PENDING_GONE_TEXT);
    }
}

static hub_api_err_t do_caption(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    if (!CC_BUILD) { /* info.captions.accepts false: nothing is stored that no phone could get */
        return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "%s", HUB_CTL_CC_OFF_TEXT);
    }
    if (rq->cc == NULL) {
        return fail(res, HUB_API_ERR_NOT_SUPPORTED, NULL, "Captions: this transport does not pass them yet.");
    }
    switch (rq->cmd) {
        case HUB_API_CMD_CAPTION_UPLOAD:
            return do_caption_upload(who, rq->cc, res);
        case HUB_API_CMD_CAPTION_DELETE:
            return do_caption_delete(who, rq->cc, res);
        default:
            return do_caption_live(who, rq->cc, res);
    }
}

void hub_ctl_get_captions(hub_ctl_captions_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    xSemaphoreTake(view_lock, portMAX_DELAY);
    net_mcast_get_stats(&view_mst); /* the caption sessions on air and the counters (cc_*: 0 without captions) */
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    out->have_timeline = hub_api_cc_timeline(&ctl.np, now_ms64(), &out->timeline);
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        out->session[i] = cc.s[i].meta;
        out->session[i].plays = out->have_timeline && cc.s[i].meta.used && cc.s[i].meta.film != 0 &&
                                cc.s[i].meta.film == out->timeline.film;
        out->stored_bytes += cc.s[i].meta.bytes;
    }
    out->upload = cc.up.active;
    out->upload_session = cc.up.active ? cc.up.session : 0;
    out->upload_received = cc.up.active ? cc.up.received : 0;
    out->upload_size = cc.up.active ? cc.up.size : 0;
    xSemaphoreGive(ctl.lock);
    hub_ctl_cc_air(CC_BUILD, &view_mst, out); /* accepts, on_air, each session's air, the counters */
    xSemaphoreGive(view_lock);
}

/* ------------------------------------------------------------------------- */
/* hub_ctl_do and the touchscreen's actions                                   */
/* ------------------------------------------------------------------------- */

hub_api_err_t hub_ctl_do(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res)
{
    memset(res, 0, sizeof *res);
    if (who == NULL) {
        who = &TOUCH;
    }
    switch (rq->cmd) {
        case HUB_API_CMD_START:
        case HUB_API_CMD_STOP:
            do_start_stop(who, rq, res);
            break;
        case HUB_API_CMD_SHOW_MODE:
            do_show_mode(who, rq, res);
            break;
        case HUB_API_CMD_ROUTING_TEST:
            do_routing_test(who, rq, res);
            break;
        case HUB_API_CMD_MONITOR:
            do_monitor(who, rq, res);
            break;
        case HUB_API_CMD_MONITOR_VOLUME:
            do_monitor_volume(who, rq, res);
            break;
        case HUB_API_CMD_ROUTE:
            do_route(who, rq, res);
            break;
        case HUB_API_CMD_ROUTE_RESET:
            do_route_reset(who, rq, res);
            break;
        case HUB_API_CMD_SUGGESTION_APPLY:
            do_suggestion_apply(who, rq, res);
            break;
        case HUB_API_CMD_SUGGESTION_DISMISS:
            do_suggestion_dismiss(who, rq, res);
            break;
        case HUB_API_CMD_RELOAD_PROFILE:
        case HUB_API_CMD_PROFILE_APPLY:
            do_load(who, rq, res);
            break;
        case HUB_API_CMD_PROFILE_SAVE:
        case HUB_API_CMD_PROFILE_DELETE:
            do_profile_file(who, rq, res);
            break;
        case HUB_API_CMD_NOW_PLAYING:
            do_now_playing(who, rq, res);
            break;
        case HUB_API_CMD_CAPTION_UPLOAD:
        case HUB_API_CMD_CAPTION_DELETE:
        case HUB_API_CMD_CAPTION_LIVE:
            do_caption(who, rq, res);
            break;
        case HUB_API_CMD_AURACAST_LATENCY:
            do_auracast_latency(who, rq, res);
            break;
        case HUB_API_CMD_CHAN_MAP:
            do_chan_map(who, rq, res);
            break;
        case HUB_API_CMD_HUB_ADDRESS:
            do_hub_address(who, rq, res);
            break;
        case HUB_API_CMD_RESTART:
            do_restart(who, rq, res);
            break;
        case HUB_API_CMD_PENDING_ANSWER:
            do_pending_answer(who, rq, res);
            break;
        default:
            fail(res, HUB_API_ERR_NOT_FOUND, NULL, "Unknown action.");
            break;
    }
    if (res->err != HUB_API_OK && res->message[0] == '\0') {
        copy_str(res->message, sizeof res->message, hub_api_err_text(res->err));
    }
    if (rq->cmd != HUB_API_CMD_NOW_PLAYING && rq->cmd != HUB_API_CMD_CAPTION_UPLOAD) {
        /* now_playing: its as-run lines instead, never once a second; caption_upload: its start and end */
        journal_request(who, rq, res);
    }
    gen_bump(); /* after the change: the next status or info answer is built anew (taken or refused alike) */
    if (hub_api_change_by_action(rq->cmd, res->err, res->now_playing_changed, res->cc_complete)) {
        atomic_fetch_add(&s_changes, 1u); /* after the generation (status_changed()) */
    }
    return res->err;
}

static hub_api_err_t touch_do(const hub_api_req_t *rq)
{
    hub_ctl_result_t res;
    return hub_ctl_do(&TOUCH, rq, &res);
}

hub_api_err_t hub_ctl_set_on_air(bool on_air)
{
    return touch_do(&(hub_api_req_t){.cmd = on_air ? HUB_API_CMD_START : HUB_API_CMD_STOP, .confirmed = true});
}

hub_api_err_t hub_ctl_set_show_mode(bool show)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_SHOW_MODE, .on = show, .confirmed = true});
}

hub_api_err_t hub_ctl_routing_test(bool on)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_ROUTING_TEST, .on = on, .confirmed = true});
}

hub_api_err_t hub_ctl_monitor_select(int usb_channel)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_MONITOR, .ch = usb_channel});
}

hub_api_err_t hub_ctl_monitor_select_broadcast(int index)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_MONITOR, .by_broadcast = true, .broadcast = index});
}

hub_api_err_t hub_ctl_monitor_set_volume(int volume)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_MONITOR_VOLUME, .volume = volume});
}

hub_api_err_t hub_ctl_reload(bool confirmed, char *err, size_t len)
{
    hub_ctl_result_t res;
    hub_ctl_do(&TOUCH, &(hub_api_req_t){.cmd = HUB_API_CMD_RELOAD_PROFILE, .confirmed = confirmed}, &res);
    if (len > 0) {
        copy_str(err, len, res.err == HUB_API_ERR_CONFIRM_REQUIRED ? res.confirm_text : res.message);
    }
    return res.err;
}

bool hub_ctl_reload_profile(char *err, size_t len)
{
    return hub_ctl_reload(true, err, len) == HUB_API_OK;
}

hub_api_err_t hub_ctl_set_route(int index, int ch, int ch2, bool confirmed)
{
    return touch_do(
        &(hub_api_req_t){.cmd = HUB_API_CMD_ROUTE, .broadcast = index, .ch = ch, .ch2 = ch2, .confirmed = confirmed});
}

hub_api_err_t hub_ctl_reset_routes(int index, bool confirmed)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_ROUTE_RESET, .broadcast = index, .confirmed = confirmed});
}

hub_api_err_t hub_ctl_apply_suggestion(int index, bool confirmed)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_SUGGESTION_APPLY, .broadcast = index, .confirmed = confirmed});
}

hub_api_err_t hub_ctl_dismiss_finding(int index)
{
    return touch_do(&(hub_api_req_t){.cmd = HUB_API_CMD_SUGGESTION_DISMISS, .broadcast = index});
}

hub_api_err_t hub_ctl_answer_pending(uint32_t id, bool confirm)
{
    return answer_pending_as(&TOUCH, id, confirm);
}

static hub_api_err_t answer_pending_as(const hub_api_who_t *who, uint32_t id, bool confirm)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    if (id == 0 || ctl.pending.id != id) {
        xSemaphoreGive(ctl.lock);
        return HUB_API_ERR_NOT_FOUND;
    }
    /* A confirmed request is carried out as if the touchscreen had asked, before pending_result
     * shows it: a client that sees "confirmed" sees its effect too. */
    const hub_api_req_t rq = {.cmd = ctl.pending.cmd, .on = false, .confirmed = true};
    hub_ctl_result_t res = {.err = HUB_API_OK};
    if (confirm && rq.cmd == HUB_API_CMD_SHOW_MODE && ctl.profile.mode == SHOW_MODE_SHOW) {
        set_show_mode_locked(false);
    }
    finish_pending_locked(confirm ? "confirmed" : "declined");
    xSemaphoreGive(ctl.lock);
    status_changed();
    if (confirm) {
        journal_request(who, &rq, &res);
    }
    return HUB_API_OK;
}

/* ------------------------------------------------------------------------- */
/* Getters                                                                    */
/* ------------------------------------------------------------------------- */

void hub_ctl_get_profile(show_profile_t *out)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    *out = ctl.profile;
    xSemaphoreGive(ctl.lock);
}

void hub_ctl_get_routing_map(router_map_t *out)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_build_map_slots(&ctl.profile, ctl.in_channels, BUS_SLOTS(), ctl.routes, out);
    xSemaphoreGive(ctl.lock);
}

hub_api_state_t hub_ctl_get_state(void)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_state_t st = state_locked();
    xSemaphoreGive(ctl.lock);
    return st;
}

void hub_ctl_get_route(int index, int *ch, int *ch2)
{
    *ch = -1;
    *ch2 = -1;
    if (index < 0 || index >= SHOW_MAX_BROADCASTS) {
        return;
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    if (ctl.profile.bcast[index].enabled) {
        *ch = ctl.routes[index].ch;
        *ch2 = ctl.routes[index].ch < 0 ? -1 : ctl.routes[index].ch2;
    }
    xSemaphoreGive(ctl.lock);
}

void hub_ctl_get_findings(hub_api_finding_t out[SHOW_MAX_BROADCASTS])
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    memcpy(out, ctl.findings, sizeof ctl.findings);
    xSemaphoreGive(ctl.lock);
}

void hub_ctl_get_monitor(hub_ctl_monitor_t *out)
{
    memset(out, 0, sizeof *out);
    out->channel = -1;
    out->broadcast = -1;
#ifdef CONFIG_HUB_MONITOR_OUT
    monitor_out_stats_t st;
    monitor_out_get_stats(&st);
    out->ready = st.ready;
    out->channel = st.channel;
    out->no_source = st.no_source;
    out->volume = st.volume;
    out->dropped = st.dropped;
    out->underruns = st.underruns;
    if (st.broadcast >= 0) {
        xSemaphoreTake(ctl.lock, portMAX_DELAY);
        out->broadcast = hub_api_broadcast_of_output(&ctl.profile, st.broadcast);
        xSemaphoreGive(ctl.lock);
        out->no_source = out->no_source || out->broadcast < 0; /* a feed channel without a broadcast */
    }
#endif
}

void hub_ctl_get_status(hub_ctl_status_t *out)
{
    memset(out, 0, sizeof *out);
    xSemaphoreTake(view_lock, portMAX_DELAY);
    for (int i = 0; i < HUB_LINKS; i++) {
        hub_link_get(i, &view_links[i]); /* hub_link's own lock, without hub_ctl's (2026-10-26) */
    }
    const int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    out->state = hub_api_state(ctl.profile.mode == SHOW_MODE_SHOW, ctl.on_air_asked, slot_on_air_of(view_links));
    out->on_air = ctl.on_air_asked;
    out->routing_test = ctl.routing_test;
    out->check_windows = (uint8_t)(ctl.check_windows < ROUTER_CHECK_HISTORY ? ctl.check_windows : ROUTER_CHECK_HISTORY);
    out->check_running = ctl.check_ok && ctl.last_window_us != 0 && now_us - ctl.last_window_us < CHECK_STALE_US;
    copy_str(out->profile_source, sizeof out->profile_source, ctl.source);
    const bool finished = apply_state_locked_of(view_links, &out->apply);
    if (ctl.pending.id != 0) {
        out->pending.id = ctl.pending.id;
        out->pending.cmd = ctl.pending.cmd;
        copy_str(out->pending.what, sizeof out->pending.what, ctl.pending.what);
        copy_str(out->pending.who, sizeof out->pending.who, ctl.pending.who);
        const int64_t left = (ctl.pending.expires_us - now_us) / 1000;
        out->pending.expires_ms = left > 0 ? (uint32_t)left : 0;
    }
    out->result_id = ctl.result_id;
    out->result = ctl.result_id != 0 ? ctl.result : NULL;
    xSemaphoreGive(ctl.lock);
    xSemaphoreGive(view_lock);
    if (finished) {
        status_changed(); /* this read marked the push finished: the answer being built shows it, the next one too */
    }
}

/* ------------------------------------------------------------------------- */
/* Profile library, source, PIN                                               */
/* ------------------------------------------------------------------------- */

hub_api_err_t hub_ctl_profile_list(hub_storage_profile_info_t *out, int max, int *total)
{
    hub_ctl_result_t res = {0};
    *total = 0;
    /* The listing reads the card (a directory walk): GET /profiles copies the last one for up to
     * HUB_API_CACHE_PROFILES_MS, or until a change through hub_ctl (every save, delete and apply goes through
     * hub_ctl_do()). A hub without its card answers NO_CARD at once, as before (2026-10-26). */
    const uint32_t gen = hub_ctl_generation(), t = now_ms();
    const bool cacheable = ans.pl.list != NULL && max > 0 && max <= PROFILES_CACHED && hub_storage_ready();
    if (cacheable) {
        xSemaphoreTake(ans.lock, portMAX_DELAY);
        if (ans.pl.valid && ans.pl.max == max &&
            hub_api_cache_fresh(ans.pl.at_ms, ans.pl.gen, t, gen, HUB_API_CACHE_PROFILES_MS)) {
            memcpy(out, ans.pl.list, (size_t)ans.pl.n * sizeof *out);
            *total = ans.pl.total;
            xSemaphoreGive(ans.lock);
            return HUB_API_OK;
        }
        xSemaphoreGive(ans.lock);
    }
    const hub_storage_err_t se = hub_storage_profile_list(out, max, total);
    if (cacheable && se == HUB_STORAGE_OK) {
        const int n = *total < max ? *total : max;
        xSemaphoreTake(ans.lock, portMAX_DELAY);
        if (!ans.pl.valid || (int32_t)(ans.pl.at_ms - t) <= 0) { /* nothing newer kept meanwhile */
            memcpy(ans.pl.list, out, (size_t)n * sizeof *out);
            ans.pl.max = max;
            ans.pl.n = n;
            ans.pl.total = *total;
            ans.pl.at_ms = t;
            ans.pl.gen = gen;
            ans.pl.valid = true;
        }
        xSemaphoreGive(ans.lock);
    }
    return storage_result(&res, se, "", NULL, 0, "");
}

hub_api_err_t hub_ctl_profile_read(const char *name, char *buf, size_t cap, size_t *len)
{
    hub_ctl_result_t res = {0};
    *len = 0;
    if (name == NULL || (strcmp(name, LIVE_FILE) != 0 && !hub_storage_profile_name_ok(name))) {
        return HUB_API_ERR_BAD_ARG;
    }
    return storage_result(&res, hub_storage_profile_read(name, buf, cap, len), name, name, 0, "");
}

void hub_ctl_get_profile_source(char *out, size_t cap)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    copy_str(out, cap, ctl.source);
    xSemaphoreGive(ctl.lock);
}

void hub_ctl_set_profile_source(const char *source)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    copy_str(ctl.source, sizeof ctl.source, source);
    xSemaphoreGive(ctl.lock);
    status_changed();
}

bool hub_ctl_pin_set(void)
{
    return ctl.pin[0] != '\0'; /* written once, in hub_ctl_init(); none while open to the LAN */
}

bool hub_ctl_lan_open(void)
{
    return LAN_OPEN;
}

/* hub_api names info.venue's keys and sources by sdstore's numbers (hub_api.h "The venue details"). */
_Static_assert(HUB_API_VENUE_FIELDS == HUB_STORAGE_VENUE_FIELDS, "info.venue: one key per venue field");
_Static_assert(HUB_STORAGE_VENUE_WIFI_NAME == 0 && HUB_STORAGE_VENUE_NAME == 1 && HUB_STORAGE_VENUE_URL == 2,
               "hub_api_venue_key() order");
_Static_assert(HUB_STORAGE_VENUE_DEFAULT == 0 && HUB_STORAGE_VENUE_SET == 1 && HUB_STORAGE_VENUE_INVALID == 2,
               "hub_api_venue_source_name() order");

void hub_ctl_get_venue(hub_storage_venue_t *out)
{
    if (out != NULL) {
        hub_storage_get_venue(out); /* read once at mount; the defaults without a card */
    }
}

/* hub_api names info.direct's keys by sdstore's numbers (hub_api.h "Phones listening"). */
_Static_assert(HUB_API_DIRECT_KEYS == HUB_STORAGE_DIRECT_KEYS, "info.direct: one key per [direct] key");
_Static_assert(HUB_STORAGE_DIRECT_KEY_ON == 0 && HUB_STORAGE_DIRECT_KEY_MAX_COPIES == 1 &&
                   HUB_STORAGE_DIRECT_KEY_FRAMES == 2,
               "hub_api_direct_key() order");

void hub_ctl_get_direct_setting(hub_api_direct_setting_t *out)
{
    if (out == NULL) {
        return;
    }
    hub_storage_direct_t d;
    int src[HUB_API_DIRECT_KEYS], line[HUB_API_DIRECT_KEYS];
    hub_storage_get_direct(&d); /* read once at mount; nothing set without a card */
    for (int k = 0; k < HUB_API_DIRECT_KEYS; k++) {
        src[k] = (int)d.src[k];
        line[k] = d.line[k];
    }
    hub_api_direct_resolve(d.on, d.max_copies, d.frames, src, line, DIRECT_BUILD_ON, CONFIG_HUB_MCAST_DIRECT_MAX_COPIES,
                           CONFIG_HUB_MCAST_DIRECT_FRAMES, out);
}

void hub_ctl_get_direct(hub_api_direct_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch: no 1 KB copy on the caller's stack */
    const net_mcast_stats_t *st = &view_mst;
    net_mcast_get_stats(&view_mst); /* all direct_* 0 until direct copies were on once */
    *out = (hub_api_direct_t){
        .on = st->direct_on,
        .port = st->direct_port,
        .copies = st->direct_copies,
        .peak = st->direct_peak,
        .cap = st->direct_max,
        .accepted = st->direct_accepted,
        .refused = st->direct_refused,
        .refused_full = st->direct_refused_full,
        .expired = st->direct_expired,
        .send_errors = st->direct_send_errors,
    };
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        out->per_broadcast[i] = st->direct_per_stream[i]; /* net_mcast's stream i is broadcast i of the profile */
    }
    xSemaphoreGive(view_lock);
    out->full = hub_api_direct_full(out->on, out->copies, out->cap);
}

void hub_ctl_get_card(hub_ctl_card_t *out)
{
    if (out == NULL) {
        return;
    }
    hub_storage_stats_t st;
    hub_storage_get_stats(&st);
    out->mounted = hub_storage_ready();
    out->read_only = out->mounted && st.card_read_only;
}

void hub_ctl_get_presentation(hub_api_presentation_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch: no 1 KB copy on the caller's stack */
    net_mcast_get_stats(&view_mst); /* P as the sender task took it: 0 until the phone streams run */
    const uint16_t announced_ms = view_mst.presentation_ms;
    xSemaphoreGive(view_lock);
    audio_hub_presentation_t a;
    audio_hub_get_presentation(&a); /* the T the delay line holds: 0 when off or refused (no memory) */
    *out = (hub_api_presentation_t){.presentation_ms = (uint16_t)a.presentation_ms, .announced_ms = announced_ms};
    /* The Auracast chain (2026-10-24): each path's figures. Only hub_ctl sets the Auracast latency (measured); the
     * local output's comes from monitor_out (reported). `stored` is a bool read without the lock: never blocks. */
    const bool lat_stored = ctl.lat.stored;
    out->paths = true;
    out->auracast = (hub_api_path_t){
        .latency_us = a.latency_us[AUDIO_HUB_PATH_AURACAST],
        .source = a.latency_set[AUDIO_HUB_PATH_AURACAST] ? HUB_API_PATH_MEASURED : HUB_API_PATH_ESTIMATE,
        .stored = a.latency_set[AUDIO_HUB_PATH_AURACAST] && lat_stored,
        .delay_us = a.delay_us[AUDIO_HUB_PATH_AURACAST],
        .late_us = a.late_us[AUDIO_HUB_PATH_AURACAST],
    };
    out->local = (hub_api_path_t){
        .latency_us = a.latency_us[AUDIO_HUB_PATH_LOCAL],
        .source = a.latency_set[AUDIO_HUB_PATH_LOCAL] ? HUB_API_PATH_REPORTED : HUB_API_PATH_ESTIMATE,
        .delay_us = a.delay_us[AUDIO_HUB_PATH_LOCAL],
        .late_us = a.late_us[AUDIO_HUB_PATH_LOCAL],
    };
    out->changing = a.changing;
}

bool hub_ctl_get_now_playing(hub_api_np_view_t *out)
{
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const bool have = hub_api_np_view(&ctl.np, now_ms64(), out);
    xSemaphoreGive(ctl.lock);
    return have;
}

bool hub_ctl_get_phone_streams(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS])
{
    xSemaphoreTake(view_lock, portMAX_DELAY);
    const net_mcast_stats_t *st = &view_mst;
    net_mcast_get_stats(&view_mst); /* the phone-only streams 5.. (ADR-0019): phone_on, start_failed, counters */
    xSemaphoreTake(ctl.lock, portMAX_DELAY); /* the profile only, after the module's copy */
    const bool have = hub_api_phone_streams_in_use(&ctl.profile);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        const bool sent = ((st->phone_on >> i) & 1u) != 0;
        const bool failed = ((st->start_failed >> (SHOW_MAX_BROADCASTS + i)) & 1u) != 0; /* bit of stream 5 + i */
        out[i] = (hub_api_phone_live_t){
            .air = hub_api_phone_air(ctl.profile.phone[i].enabled, st->running, st->link_up, sent, failed),
            .copies = st->phone_direct_per_stream[i],
            .packets = st->phone_packets_sent[i],
            .errors = st->phone_send_errors[i],
        };
    }
    xSemaphoreGive(ctl.lock);
    xSemaphoreGive(view_lock);
    return have;
}

/* ------------------------------------------------------------------------- */
/* The film audio plan and laptop-encoded streams (ADR-0023, ADR-0025)        */
/* ------------------------------------------------------------------------- */

void hub_ctl_get_laptop_input(hub_api_laptop_input_t *out)
{
    if (out == NULL) {
        return;
    }
    net_mcast_laptop_input_t in;
    const bool on = net_mcast_get_laptop_input(&in) == ESP_OK && in.on;
    *out = (hub_api_laptop_input_t){.accepts = on, .port = on ? in.port : 0, .hub_encode_max = on ? in.hub_encode_max : 0};
    memset(&in, 0, sizeof in); /* the key never stays on a stack */
}

hub_api_err_t hub_ctl_get_laptop_key(const hub_api_who_t *who, hub_api_laptop_key_t *out)
{
    if (out == NULL) {
        return HUB_API_ERR_BAD_ARG;
    }
    memset(out, 0, sizeof *out);
    net_mcast_laptop_input_t in;
    const bool on = net_mcast_get_laptop_input(&in) == ESP_OK && in.on;
    if (on) {
        out->port = in.port;
        out->hub_encode_max = in.hub_encode_max;
        hub_api_laptop_key_hex(in.key, out->key);
    }
    memset(&in, 0, sizeof in);
    const hub_api_err_t e = on ? HUB_API_OK : HUB_API_ERR_NOT_SUPPORTED;
    char w[96];
    journal("%s laptop_key -> %s", hub_api_who_text(who != NULL ? who : &TOUCH, w, sizeof w), hub_api_err_name(e));
    return e;
}

void hub_ctl_get_plan(hub_ctl_plan_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch; hub_ctl's lock only for the profile */
    const net_mcast_stats_t *st = &view_mst;
    net_mcast_get_stats(&view_mst);
    memset(out, 0, sizeof *out);
    hub_ctl_sources_of(st, out->stream_all); /* all sixteen (2026-10-07): 5..16 = [phone.1..12]; true to what is sent */
    memcpy(out->stream, out->stream_all, sizeof out->stream);
    out->laptop = (hub_api_laptop_t){
        .on = st->laptop_on,
        .present = st->laptop_present,
        .placed = st->laptop_placed,
        .hub_overload = st->hub_overload,
        .hub_encode_max = st->laptop_on ? st->hub_encode_max : 0,
        .capacity = st->capacity,
        .handoffs = st->laptop_handoffs,
        .quiet_streams = st->quiet_all, /* bit i = stream i+1, all sixteen */
    };
    hub_api_plan_count_card(out->stream_all, HUB_API_STREAMS_ALL, &out->plan, &out->card);
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    out->plan.planned = hub_api_plan_planned(&ctl.profile, ctl.profile.mcast.enabled || st->running);
#ifdef SHOW_HUB_ENCODE_MAX
    const uint16_t profile_quality_kbps = ctl.profile.mcast_quality_kbps;
#endif
    xSemaphoreGive(ctl.lock);
    if (st->enc_kbps != 0) { /* net_mcast's quality steps (ADR-0025) report their rate, complexity and why */
        out->plan.bitrate_kbps = st->enc_kbps;
        out->plan.complexity = st->enc_complexity;
        out->plan.quality_kbps = st->quality_kbps; /* [multicast] quality in force, 0 = auto */
        out->plan.reason = st->quality_reason;     /* np_quality_reason_t = hub_api_plan_reason_t */
    } else { /* a hub without the steps: the build's fixed rate */
        out->plan.bitrate_kbps = (uint16_t)(CONFIG_HUB_MCAST_BITRATE / 1000);
        out->plan.complexity = (uint8_t)CONFIG_HUB_MCAST_COMPLEXITY;
#ifdef SHOW_HUB_ENCODE_MAX
        out->plan.quality_kbps = profile_quality_kbps; /* [multicast] quality, 0 = auto */
#else
        out->plan.quality_kbps = 0; /* auto until show_profile has [multicast] quality (contract/show-profile-plan) */
#endif
        out->plan.reason = HUB_API_PLAN_BUILD;
    }
    out->plan.laptop = (uint8_t)hub_api_laptop_state(st->laptop_on, st->laptop_present, st->laptop_placed);
    /* The encoder card (ADR-0035): its streams, its rate, the multicast rate, and what it is doing. */
    out->card.card_kbps = out->card.card_encoded != 0 ? st->encoder_kbps : 0;
    out->card.air_rate_mbps = st->air_rate_mbps;
    /* the guard's state (control-api.md "The airtime guard in the plan") */
    out->card.air_permille = st->airtime_permille;
    out->card.air_over = st->airtime_over;
    out->card.air_since_ms = 0; /* net_mcast has no airtime_over_ms yet: 0 = not reported */
    const hub_api_encoder_state_t es =
        hub_api_encoder_state(st->encoder_registered, st->encoder_up, st->encoder_adopted, st->encoder_losses);
    const bool es_up = es == HUB_API_ENCODER_UP;
    out->encoder = (hub_api_encoder_t){
        .state = (uint8_t)es,
        .channels = es == HUB_API_ENCODER_ABSENT ? 0 : st->encoder_channels,
        .streams = out->card.card_encoded,
        .kbps = es_up ? st->encoder_kbps : 0,
        .load_permille = es_up ? st->encoder_load_permille : 0,
        .losses = st->encoder_losses,
    };
    out->encoder_ended = st->encoder_ended;
    _Static_assert(sizeof out->encoder_late == sizeof st->encoder_late, "the card's late frames, per stream");
    memcpy(out->encoder_late, st->encoder_late, sizeof out->encoder_late);
    xSemaphoreGive(view_lock);
}

bool hub_ctl_encoder_card_supported(void)
{
#if defined(NET_MCAST_ENCODER) && defined(CONFIG_HUB_ENC_MODE_CARD)
    return true; /* hub_enc registers with net_mcast as the card's source (bench variant enccard) */
#else
    return false;
#endif
}

bool hub_ctl_get_phone_streams_all(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS_ALL])
{
    xSemaphoreTake(view_lock, portMAX_DELAY);
    const net_mcast_stats_t *st = &view_mst;
    net_mcast_get_stats(&view_mst); /* the 16-wide counters: stream 5 + i = [phone.i+1] */
    xSemaphoreTake(ctl.lock, portMAX_DELAY); /* the profile only, after the module's copy */
    const bool have = hub_api_phone_streams_in_use(&ctl.profile);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const int s = SHOW_MAX_BROADCASTS + i;
        const bool sent = ((st->sent_all >> s) & 1u) != 0;
        const bool failed = ((st->start_failed_all >> s) & 1u) != 0;
        out[i] = (hub_api_phone_live_t){
            .air = hub_api_phone_air(ctl.profile.phone[i].enabled, st->running, st->link_up, sent, failed),
            .copies = st->direct_all[s],
            .packets = st->packets_all[s],
            .errors = st->send_errors_all[s],
        };
    }
    xSemaphoreGive(ctl.lock);
    xSemaphoreGive(view_lock);
    return have;
}

/* The audio task's health (ADR-0028 point 2): one record of audio_hub's stall watchdog with its names. */
static hub_api_block_t block_of(const audio_hub_stall_t *b)
{
    return (hub_api_block_t){
        .block_us = b->block_us,
        .in_us = b->in_us,
        .trim_us = b->trim_us,
        .route_us = b->route_us,
        .taps_us = b->taps_us,
        .delay_us = b->delay_us,
        .tap_us = b->tap_max_us,
        .cause = audio_hub_stall_cause_name((audio_hub_stall_cause_t)b->cause),
        .tap = audio_hub_tap_kind_name((audio_hub_tap_kind_t)b->tap),
        .at_ms = b->at_ms,
    };
}

void hub_ctl_get_stall(hub_api_stall_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch (~1 KB); no hub_ctl lock (2026-10-26) */
    const audio_hub_stats_t *st = &view_ast;
    audio_hub_get_stats(&view_ast);
    *out = (hub_api_stall_t){
        .worst = block_of(&st->stall),
        .now = block_of(&st->stall_recent),
        .blocks_per_s = st->blocks_per_s,
        .load_pct = st->load_pct,
        .behind_s = st->behind_s,
        .slow_blocks = st->slow_blocks,
        .late_blocks = st->late_blocks,
        .held_max_us = st->held_us_max,
        .lean = st->lean,
        .lean_s = st->lean_s,
        .followed = true, /* 2026-11-05: the alarm is the control task's, the note otherwise */
        .alarm = atomic_load(&s_stall_alarm),
    };
    xSemaphoreGive(view_lock);
}

void hub_ctl_get_load(hub_ctl_load_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch; no hub_ctl lock (2026-10-26) */
    const net_mcast_stats_t *st = &view_mst;
    net_mcast_get_stats(&view_mst);
    memset(out, 0, sizeof *out);
    out->load = (hub_api_load_t){
        .cycle_pct = st->load_cycle_pct,
        .margin_pct = st->load_margin_pct,
        .streams_with_sound = st->streams_with_sound,
        .shared = st->streams_shared,
        .asleep = st->streams_asleep,
        .not_sent = st->streams_not_sent,
        .lost = st->frames_lost,
        .short_ = st->governor_short,
        .saving = st->share_sleep,
    };
    for (int i = 0; i < HUB_API_STREAMS_ALL && i < NET_MCAST_STREAMS_ALL; i++) {
        out->sound[i] = st->sound_all[i];
        out->shared_with[i] = st->sound_all[i] == NET_MCAST_SOUND_SHARED ? st->share_leader_all[i] : 0;
    }
    out->tap_overruns = st->tap_overruns;
    out->late_blocks = st->late_blocks;
    out->log_lines_lost = st->log_lines_lost;
    xSemaphoreGive(view_lock);
}

/* ------------------------------------------------------------------------- */
/* Listeners: the phones' reports (ADR-0034; control-api.md "Listeners")       */
/* ------------------------------------------------------------------------- */

/* A build reports listeners when it has the phone streams and net_mcast keeps the REPORT table (p4-mcast's
 * NET_MCAST_REPORTS, switched on by its Kconfig HUB_MCAST_REPORTS, off by default). */
#if defined(CONFIG_HUB_MULTICAST) && defined(NET_MCAST_REPORTS) && defined(CONFIG_HUB_MCAST_REPORTS)
#define LSN_BUILD 1
#else
#define LSN_BUILD 0
#endif

static struct {
    SemaphoreHandle_t lock;    /* the copy: one reader at a time, never under ctl.lock */
    hub_api_lsn_phone_t *copy; /* HUB_API_LSN_PHONES_MAX phones (PSRAM, ~28 KB); NULL = no listeners */
    size_t k;                  /* the copy's phones, src its counters and moment, at_ms when it was taken: reused for */
    hub_api_lsn_source_t src;  /* HUB_API_CACHE_LSN_MS (every status answer read the whole table before, */
    uint32_t at_ms;            /* 2026-10-26) */
    bool valid;
} lsn;

static void lsn_init(void)
{
#if LSN_BUILD
    lsn.lock = xSemaphoreCreateMutex();
    lsn.copy = psram_alloc(HUB_API_LSN_PHONES_MAX * sizeof *lsn.copy);
    if (lsn.lock == NULL || lsn.copy == NULL) {
        ESP_LOGE(TAG, "listeners: no memory for the copy of the phones' reports: GET /listeners answers NOT_SUPPORTED");
        heap_caps_free(lsn.copy);
        lsn.copy = NULL;
    }
#endif
}

bool hub_ctl_listeners_supported(void)
{
    return LSN_BUILD && lsn.copy != NULL;
}

/* net_mcast's table into lsn.copy (lsn.lock held): the phones copied, *src their counters, moment and streams. A copy
 * younger than HUB_API_CACHE_LSN_MS serves again (the phones report every second or two; the answers count ages from
 * src->now_ms, the copy's own moment, so they stay consistent). */
static size_t lsn_fetch_locked(hub_api_lsn_source_t *src)
{
    const uint32_t t = now_ms();
    if (lsn.valid && hub_api_cache_fresh(lsn.at_ms, 0, t, 0, HUB_API_CACHE_LSN_MS)) {
        *src = lsn.src;
        return lsn.k;
    }
    memset(src, 0, sizeof *src);
#if LSN_BUILD
    net_mcast_reports_t c;
    const size_t n = net_mcast_get_reports(lsn.copy, HUB_API_LSN_PHONES_MAX, &c);
    _Static_assert(sizeof src->sent == sizeof c.sent, "net_mcast and hub_api count the same stream numbers");
    src->on = c.on;
    src->reports = c.reports;
    src->rejected = c.rejected;
    src->dropped = c.dropped;
    src->now_ms = c.now_ms;
    memcpy(src->sent, c.sent, sizeof src->sent);
    lsn.k = n;
    lsn.src = *src;
    lsn.at_ms = t;
    lsn.valid = true;
    return n;
#else
    return 0;
#endif
}

hub_api_err_t hub_ctl_get_listeners(int stream, unsigned n, hub_api_lsn_answer_t *out)
{
    if (out == NULL) {
        return HUB_API_ERR_BAD_ARG;
    }
    if (!hub_ctl_listeners_supported()) {
        hub_api_lsn_answer(NULL, 0, NULL, NULL, 0, 0, out); /* off, empty */
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    if (stream < 0 || stream >= (int)HUB_API_LSN_STREAMS || n > HUB_API_LSN_LIST_MAX) {
        return HUB_API_ERR_BAD_ARG;
    }
    xSemaphoreTake(lsn.lock, portMAX_DELAY);
    hub_api_lsn_source_t src;
    const size_t k = lsn_fetch_locked(&src);
    hub_api_lsn_answer(lsn.copy, k, &src, NULL, stream, n, out);
    xSemaphoreGive(lsn.lock);
    xSemaphoreTake(ctl.lock, portMAX_DELAY); /* the names of the live profile, after the work */
    for (unsigned s = 1; s < HUB_API_LSN_STREAMS; s++) {
        if (out->view.stream[s].shown) {
            copy_str(out->name[s], sizeof out->name[s], hub_api_lsn_stream_name(&ctl.profile, s));
        }
    }
    xSemaphoreGive(ctl.lock);
    return HUB_API_OK;
}

void hub_ctl_get_listeners_summary(hub_api_lsn_summary_t *out)
{
    if (out == NULL) {
        return;
    }
    if (!hub_ctl_listeners_supported()) {
        hub_api_lsn_summary(NULL, 0, NULL, out); /* off, zeros */
        return;
    }
    xSemaphoreTake(lsn.lock, portMAX_DELAY);
    hub_api_lsn_source_t src;
    const size_t k = lsn_fetch_locked(&src);
    hub_api_lsn_summary(lsn.copy, k, &src, out);
    xSemaphoreGive(lsn.lock);
}

hub_api_err_t hub_ctl_check_pin(const hub_api_who_t *who, const char *given, hub_api_pin_result_t *r)
{
    hub_api_pin_result_t scratch;
    if (r == NULL) {
        r = &scratch;
    }
    memset(r, 0, sizeof *r);
    if (who == NULL || who->from != HUB_API_FROM_LAN) {
        return HUB_API_OK; /* the touchscreen and the cable need no PIN */
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    const hub_api_err_t e = hub_api_lan_pin_check(LAN_OPEN, &ctl.pin_guard, ctl.pin, given,
                                                  (uint64_t)(esp_timer_get_time() / 1000), r);
    const uint32_t fails = ctl.pin_guard.fails, lock_ms = ctl.pin_guard.lock_ms;
    xSemaphoreGive(ctl.lock);
    if (r->counted) {
        char w[96];
        journal("%s wrong PIN (%lu in a row)", hub_api_who_text(who, w, sizeof w), (unsigned long)fails);
    }
    if (r->locked_now) {
        journal("PIN checks locked for %lu s", (unsigned long)(lock_ms / 1000));
    }
    return e;
}

/* ------------------------------------------------------------------------- */
/* The answer cache of the polled reads (control-api.md "How fresh the answers are", 2026-10-26)                */
/* ------------------------------------------------------------------------- */

static void ans_take(void *arg)
{
    xSemaphoreTake((SemaphoreHandle_t)arg, portMAX_DELAY);
}

static void ans_give(void *arg)
{
    xSemaphoreGive((SemaphoreHandle_t)arg);
}

/* PSRAM only: a build without it keeps nothing (every answer built, as before), never internal RAM. */
static void ans_init(void)
{
    static const size_t CAP[HUB_API_CACHES] = {ANSWER_STATUS_BYTES, ANSWER_INFO_BYTES};
    ans.lock = xSemaphoreCreateMutex();
    const hub_api_cache_lock_t lk = {ans_take, ans_give, ans.lock};
    bool all = ans.lock != NULL;
    for (int i = 0; i < HUB_API_CACHES; i++) {
        char *buf = ans.lock != NULL ? heap_caps_malloc(CAP[i], MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        hub_api_cache_init(&ans.c[i], buf, buf != NULL ? CAP[i] : 0, ans.lock != NULL ? &lk : NULL);
        all = all && buf != NULL;
    }
    ans.pl.list = ans.lock != NULL ? heap_caps_malloc(PROFILES_CACHED * sizeof *ans.pl.list,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                   : NULL;
    if (!all || ans.pl.list == NULL) {
        ESP_LOGW(TAG, "answer cache: no PSRAM for it: every status, info and profile listing is built anew");
    }
}

uint32_t hub_ctl_generation(void)
{
    return atomic_load(&s_gen);
}

size_t hub_ctl_answer_cached(hub_api_cache_id_t id, hub_api_cache_build_fn build, void *ctx, char *out, size_t cap,
                             int *status)
{
    if ((unsigned)id >= HUB_API_CACHES) {
        return build(ctx, out, cap, status);
    }
    const uint32_t gen = hub_ctl_generation(); /* both before the build: a change during it shows next time */
    const uint32_t t = now_ms();
    return hub_api_cache_answer(&ans.c[id], t, gen, hub_api_cache_max_age_ms(id), build, ctx, out, cap, status, NULL);
}

void hub_ctl_answer_cache_stats(hub_api_cache_id_t id, uint32_t *hits, uint32_t *builds, uint32_t *not_kept)
{
    *hits = *builds = *not_kept = 0;
    if ((unsigned)id >= HUB_API_CACHES || ans.lock == NULL) {
        return;
    }
    xSemaphoreTake(ans.lock, portMAX_DELAY);
    *hits = ans.c[id].hits;
    *builds = ans.c[id].builds;
    *not_kept = ans.c[id].not_kept;
    xSemaphoreGive(ans.lock);
}

/* ==== Stereo, the hub's id and the line out (control-api.md "Stereo, the hub's id and the line out", ADR-0036;
 * added 2026-10-28). The phone streams' stereo from net_mcast's stats since 2026-11-02 (S2); the line out from audio_hub
 * since 2026-11-03. ==== */

_Static_assert((int)AUDIO_HUB_LINE_ABSENT == (int)HUB_API_LINE_ABSENT, "line out states");
_Static_assert((int)AUDIO_HUB_LINE_OFF == (int)HUB_API_LINE_OFF, "line out states");
_Static_assert((int)AUDIO_HUB_LINE_ON == (int)HUB_API_LINE_ON, "line out states");
_Static_assert((int)AUDIO_HUB_LINE_ERROR == (int)HUB_API_LINE_ERROR, "line out states");

void hub_ctl_get_hub_id(char out[HUB_API_HUB_ID_MAX])
{
    uint8_t mac[6] = {0}; /* from the eFuse: the same bytes on every call */
    if (esp_read_mac(mac, ESP_MAC_ETH) != ESP_OK) {
        memset(mac, 0, sizeof mac);
    }
    hub_api_hub_id_text(mac, out, HUB_API_HUB_ID_MAX);
}

void hub_ctl_get_stereo(hub_api_stereo_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(view_lock, portMAX_DELAY); /* the getters' scratch */
    net_mcast_get_stats(&view_mst);
    hub_ctl_stereo_of(&view_mst, out); /* Auracast mono until ADR-0036 S3 (p4-link, s31-bcast) */
    xSemaphoreGive(view_lock);
}

void hub_ctl_get_line_out(hub_api_line_out_info_t *info, hub_api_line_out_t *now)
{
    audio_hub_line_out_t l; /* a copy of what the audio and monitor tasks published */
    audio_hub_get_line_out(&l);
    hub_api_line_in_t in = {.present = l.built && l.present, .chip = l.chip, .outputs = l.outputs, .state = l.state,
                            .stream = l.stream, .stereo = l.stereo, .level_db = l.level_db, .muted = l.muted};
#if defined(AUDIO_HUB_LINE_KEEP) /* the hall's own pair (2026-11-04): what it plays, USB channels as they come */
    in.source = l.source;
    in.usb_l = l.usb_l;
    in.usb_r = l.usb_r;
    in.mono = l.mono;
#endif
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_api_line_out_of(&in, &ctl.profile, ctl.routes, info, now);
    xSemaphoreGive(ctl.lock);
}

/* ==== The panel (control-api.md "The panel: its answer, the change counter and its reads", ADR-0041; added
 * 2026-11-03). ==== */

uint32_t hub_ctl_change_count(void)
{
    return atomic_load(&s_changes);
}

void hub_ctl_panel_heard(void)
{
    const uint32_t t = now_ms();
    atomic_store(&s_panel_heard_ms, t != 0 ? t : 1u); /* 0 = never */
}

void hub_ctl_get_panel(hub_api_panel_t *out)
{
    const uint32_t heard = atomic_load(&s_panel_heard_ms); /* before the clock: hub_api_panel_of() */
    hub_api_panel_of(heard, now_ms(), out);
}

_Static_assert(HUB_API_QUERIER_TEXT_MAX == HUB_NET_QUERIER_LINE_CAP, "status.network.querier's line");
_Static_assert((int)HUB_NET_QUERIER_OFF == 0 && (int)HUB_NET_QUERIER_STANDBY == 1 && (int)HUB_NET_QUERIER_ACTIVE == 2,
               "hub_api_querier_state_name()");

void hub_ctl_get_querier(hub_api_querier_t *out)
{
    hub_net_querier_status_t q;
    hub_net_querier_get(&q);
    out->state = (uint8_t)q.state;
    hub_net_querier_line(&q, out->text, sizeof out->text);
}

/* ==== Each version's role and the film's original language (control-api.md, added 2026-10-29). ==== */

void hub_ctl_get_roles(hub_api_roles_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(ctl.lock, portMAX_DELAY);
    hub_ctl_roles_of(&ctl.profile, out);
    xSemaphoreGive(ctl.lock);
}