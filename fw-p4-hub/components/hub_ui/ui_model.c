/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_model - the hub's status as LVGL subjects (ui_model.h). Runs in the LVGL task only.
 * The texts and rules below are the operator-facing meaning of the data (study pp.22-24, p.37);
 * how they look is up to the theme.
 */
#include "ui_model.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "audio_hub.h"
#include "hub_api.h"
#include "net_mcast.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_perf_calc.h"
#include "ui_plan.h"
#include "usb_audio.h"

#if !LV_USE_OBSERVER
#error "hub_ui needs LVGL's observer (CONFIG_LV_USE_OBSERVER=y, the LVGL default)"
#endif

_Static_assert((int)UI_NP_NEUTRAL == (int)UI_LEVEL_NEUTRAL && (int)UI_NP_OK == (int)UI_LEVEL_OK &&
                   (int)UI_NP_WARN == (int)UI_LEVEL_WARN && (int)UI_NP_ERROR == (int)UI_LEVEL_ERROR,
               "ui_np.h levels are ui_level_t's");
_Static_assert((int)UI_PLAN_NEUTRAL == (int)UI_LEVEL_NEUTRAL && (int)UI_PLAN_OK == (int)UI_LEVEL_OK &&
                   (int)UI_PLAN_WARN == (int)UI_LEVEL_WARN && (int)UI_PLAN_ERROR == (int)UI_LEVEL_ERROR,
               "ui_plan.h levels are ui_level_t's");
_Static_assert(SHOW_MAX_BROADCASTS + UI_PS_MAX <= HUB_UI_STREAMS, "hub_ui_plan_t.src holds every stream");

static const char *TAG = "ui_model";

#define HOLD_MS         1500
#define HOLD_DECAY_DB   4.0f /* per poll after the hold time = 20 dB/s */
#define RATE_SAMPLES    7    /* 60 s window of 10 s samples */
#define STATUS_FRESH_MS 3000 /* older S31 STATUS counts as missing */
#define REFUSED_WARN_MS 30000 /* the phones line stays a warning this long after a phone was refused (hub full) */
#define SEP             " \xC2\xB7 " /* " · " between the parts of a status line */

/* The usbauto build (ADR-0011) offers 8 channels on USB-A port 1 and 4 on H2 until a laptop talks to
 * one of them; that card then stays until RESET. The preview's sdkconfig.h makes this a run-time
 * choice (ui_sim --usb-card). */
#ifndef CONFIG_HUB_USB_AUTO_CARD
#define CONFIG_HUB_USB_AUTO_CARD 0
#endif

/* ------------------------------------------------------------------------- */
/* Storage, generated from UI_MODEL_FIELDS                                    */
/* ------------------------------------------------------------------------- */

#define BUF_I(id, count, init, name)
#define BUF_S(id, size, count, init, name) char id[count][size];
static struct {
    UI_MODEL_FIELDS(BUF_I, BUF_S)
} s_text;
#undef BUF_I
#undef BUF_S

#define CNT_I(id, count, init, name)       +(count)
#define CNT_S(id, size, count, init, name) +(count)
#define UI_SUBJECTS                        (0 UI_MODEL_FIELDS(CNT_I, CNT_S))

typedef struct {
    const char *name;
    uint16_t count;
    uint16_t size; /* text bytes per entry, 0 = int */
    int32_t init_int;
    const char *init_str;
    char *buf; /* count * size bytes */
} field_t;

#define DESC_I(id, count, init, name)       [UI_##id] = {name, count, 0, init, NULL, NULL},
#define DESC_S(id, size, count, init, name) [UI_##id] = {name, count, size, 0, init, &s_text.id[0][0]},
static const field_t s_field[UI_FIELDS] = {UI_MODEL_FIELDS(DESC_I, DESC_S)};
#undef DESC_I
#undef DESC_S

/* Created once by ui_model_init() on the LVGL heap and never freed; the texts stay in s_text. */
static lv_subject_t *s_subj[UI_SUBJECTS];
static uint16_t s_first[UI_FIELDS];
static lv_subject_t *s_spare; /* returned for invalid (field, index) pairs */
static char s_spare_buf[4];
static bool s_cut[UI_FIELDS]; /* a text was longer than its field (ui_field_was_cut()) */

/* ------------------------------------------------------------------------- */
/* Hub snapshots and derived state                                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    int64_t t_ms;
    uint32_t slips, inserts;
} rate_sample_t;

/* A meter's held peak: 1.5 s hold, then 20 dB/s fall. */
typedef struct {
    float hold_db;
    int64_t hold_ms;
} meter_hold_t;

static struct {
    const hub_ui_ops_t *ops;
    bool have_profile;
    uint32_t poll;
    uint32_t answered_id; /* the hub confirmation the operator answered (hidden while still reported) */
    show_profile_t prof;
    audio_hub_stats_t as;
    usb_audio_status_t us;
    hub_s31_info_t si[HUB_LINKS];
    net_mcast_stats_t ns;
    uint32_t mcast_prev[SHOW_MAX_BROADCASTS];
    uint32_t refused_full_prev; /* net_mcast_stats_t.direct_refused_full at the last poll */
    int64_t refused_full_ms;    /* when it last rose; 0 = not since the UI started */
    rate_sample_t rate[HUB_LINKS][RATE_SAMPLES];
    int rate_n[HUB_LINKS];
    meter_hold_t meter[SHOW_MAX_BROADCASTS];
    /* phone-only streams (ADR-0019): what the hub reports of [phone.1..4] (1 Hz), the meters' peak hold per
     * stream, the listed ones in stream order, the page the entries show and the stream in each entry (-1 =
     * none) */
    bool ps_reported;                               /* get_phone_streams answered at least once */
    hub_api_phone_live_t ps_live[SHOW_MAX_PHONE_STREAMS];
    meter_hold_t ps_meter[UI_PS_MAX];
    int8_t ps_list[UI_PS_MAX];
    int ps_count;
    int ps_window; /* the PHONE ONLY page the entries show */
    int8_t ps_slot[UI_NPS];
    /* the film audio plan (ADR-0025; hub_ui_ops_t.get_plan, 1 Hz) */
    bool plan_reported;
    hub_ui_plan_t plan;
    bool np_fast; /* a film runs and its report is fresh: the 40 ms timer reads it again */
} m;

/* status.now_playing and the strip's texts: about 1.6 KB, off the LVGL task's stack. */
static hub_api_np_view_t s_np_view;
static ui_np_text_t s_np_text;

/* ------------------------------------------------------------------------- */
/* Subject access                                                             */
/* ------------------------------------------------------------------------- */

static bool valid(ui_field_t f, int index)
{
    return (unsigned)f < UI_FIELDS && index >= 0 && index < s_field[f].count;
}

/* NULL only if the LVGL heap was exhausted at init. */
static lv_subject_t *subject(ui_field_t f, int index)
{
    return valid(f, index) ? s_subj[s_first[f] + index] : NULL;
}

lv_subject_t *ui_subject(ui_field_t f, int index)
{
    lv_subject_t *s = subject(f, index);
    if (s == NULL) {
        static bool warned;
        if (!warned) {
            warned = true;
            ESP_LOGW(TAG, "no subject for field %d[%d]: using a spare one", (int)f, index);
        }
        return s_spare;
    }
    return s;
}

int32_t ui_get_int(ui_field_t f, int index)
{
    lv_subject_t *s = subject(f, index);
    return s && s_field[f].size == 0 ? lv_subject_get_int(s) : 0;
}

const char *ui_get_str(ui_field_t f, int index)
{
    lv_subject_t *s = subject(f, index);
    return s && s_field[f].size > 0 ? lv_subject_get_string(s) : "";
}

void ui_set_int(ui_field_t f, int index, int32_t v)
{
    lv_subject_t *s = subject(f, index);
    if (s && s_field[f].size == 0) {
        lv_subject_set_int(s, v); /* notifies only on a change */
    }
}

void ui_set_str(ui_field_t f, int index, const char *s)
{
    lv_subject_t *subj = subject(f, index);
    if (subj == NULL || s_field[f].size == 0) {
        return;
    }
    char cut[640];
    size_t n = strlen(s), size = s_field[f].size;
    if (n >= size) { /* too long (a long translation, a long name): cut at a whole UTF-8 character */
        n = size - 1U < sizeof cut - 1U ? size - 1U : sizeof cut - 1U;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) { /* s[n] continues a character begun before the cut */
            n--;
        }
        memcpy(cut, s, n);
        cut[n] = '\0';
        s = cut;
        if (!s_cut[f]) {
            s_cut[f] = true;
            ESP_LOGW(TAG, "%s: text cut to %u bytes", s_field[f].name, (unsigned)n);
        }
    }
    if (strncmp(lv_subject_get_string(subj), s, size - 1U) != 0) {
        lv_subject_set_string(subj, s); /* no previous-value buffer: it always notifies, so compare first */
    }
}

void ui_set_strf(ui_field_t f, int index, const char *fmt, ...)
{
    char buf[640];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ui_set_str(f, index, buf);
}

bool ui_field_was_cut(ui_field_t f)
{
    return (unsigned)f < UI_FIELDS && s_cut[f];
}

const char *ui_field_name(ui_field_t f)
{
    return (unsigned)f < UI_FIELDS ? s_field[f].name : "?";
}

int ui_field_count(ui_field_t f)
{
    return (unsigned)f < UI_FIELDS ? s_field[f].count : 0;
}

bool ui_field_is_text(ui_field_t f)
{
    return (unsigned)f < UI_FIELDS && s_field[f].size > 0;
}

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Shown instead of Program_Info when it is empty or uses a script the fonts lack (e.g. CJK): the
 * language's name in the screen's language (the packs' "languages", ui_lang.h), else its code. */
static const char *lang_name(const char *iso)
{
    const char *name = ui_lang_language_name(iso);
    return name ? name : iso;
}

/* The phones listening, "14 phones" (one plural form beyond the singular; ui_lang.h). */
static void count_phones(unsigned long n, char *out, size_t size)
{
    snprintf(out, size, n == 1 ? TR(COMMON_COUNT_PHONE_ONE) : TR(COMMON_COUNT_PHONE_OTHER), n);
}

/* usb_audio_port()'s "USB-A port 1" in the screen's language (`brief`: "port 1"); "H2" as it is. */
static void port_text(const char *port, bool brief, char *out, size_t size)
{
    if (strncmp(port, "USB-A port ", 11) == 0) {
        snprintf(out, size, brief ? TR(USB_PORT_A_SHORT) : TR(USB_PORT_A_LONG), port + 11);
    } else {
        snprintf(out, size, "%s", port);
    }
}

/* The last word of `name` ("Cinema KIDS" -> "KIDS"), cut to `size` at a whole UTF-8 character. */
static void last_word(const char *name, char *out, size_t size)
{
    const char *w = strrchr(name, ' ');
    w = w ? w + 1 : name;
    size_t n = strnlen(w, size - 1);
    while (n > 0 && ((uint8_t)w[n] & 0xC0) == 0x80) { /* w[n] continues a character begun before the cut */
        n--;
    }
    memcpy(out, w, n);
    out[n] = '\0';
}

static int32_t meter_value(float db)
{
    if (db < UI_METER_FLOOR_DB) {
        db = UI_METER_FLOOR_DB;
    } else if (db > 0.0f) {
        db = 0.0f;
    }
    return (int32_t)lroundf((db - UI_METER_FLOOR_DB) * 10.0f);
}

/* ------------------------------------------------------------------------- */
/* Refresh                                                                    */
/* ------------------------------------------------------------------------- */

/* The laptop's sound card, in words (a setup page). In the usbauto build: none until a laptop talks,
 * then fixed until RESET; a 4-channel card on H2 says how to get 8. usb_audio_card_decided() does not
 * block; the other usb_audio calls answer at once after the first (hub_app's, before the UI). */
static void update_usb_card(void)
{
    bool decided = usb_audio_card_decided();
    ui_set_int(UI_USB_DECIDED, 0, decided);
    if (!decided) {
        ui_set_str(UI_USB_CARD, 0, TR(USB_WAITING_CARD));
        ui_set_str(UI_USB_HINT, 0, TR(USB_WAITING_HINT));
    } else {
        char port[48];
        port_text(usb_audio_port(), false, port, sizeof port);
        ui_set_strf(UI_USB_CARD, 0, TR(USB_CARD), (unsigned)usb_audio_channels(), port, usb_audio_product());
        bool h2 = ui_get_int(UI_USB_AUTO, 0) && usb_audio_channels() < 8;
        ui_set_str(UI_USB_HINT, 0, h2 ? TR(USB_HINT_H2) : "");
    }
    ui_set_int(UI_USB_HINT_SHOWN, 0, ui_get_str(UI_USB_HINT, 0)[0] != 0);
}

static void update_header(void)
{
    ui_usb_t usb = !m.us.mounted                 ? UI_USB_UNPLUGGED
                   : m.as.state == HUB_IN_IDLE   ? UI_USB_NO_STREAM
                   : m.as.state == HUB_IN_PREFILL ? UI_USB_BUFFERING
                                                  : UI_USB_STREAMING;
    ui_set_int(UI_USB_STATE, 0, usb);
    ui_set_int(UI_USB_UNDERRUNS, 0, (int32_t)m.as.underruns);
    ui_set_int(UI_USB_FIFO_US, 0, (int32_t)m.as.fifo_us);
    ui_set_int(UI_USB_FEEDBACK_MHZ, 0, m.as.fb_millihz);
    static const ui_text_t usb_short[] = {UI_T_USB_NO_LAPTOP, UI_T_USB_NO_STREAM, UI_T_USB_BUFFERING,
                                          UI_T_USB_STREAMING};
    static const ui_level_t usb_level[] = {UI_LEVEL_ERROR, UI_LEVEL_WARN, UI_LEVEL_WARN, UI_LEVEL_OK};
    ui_set_str(UI_USB_SHORT, 0, ui_text(usb_short[usb]));
    ui_set_int(UI_USB_LEVEL, 0, usb_level[usb]);
    update_usb_card();
    /* the card's channel count first: the 4- and 8-channel builds look the same otherwise (ADR-0009);
     * the usbauto build adds its port, or says where a laptop gets which card (ADR-0011) */
    char card[64];
    unsigned ch = usb_audio_channels();
    if (!ui_get_int(UI_USB_AUTO, 0)) {
        snprintf(card, sizeof card, TR(USB_CHANNELS), ch);
    } else {
        char port[40];
        port_text(usb_audio_port(), true, port, sizeof port);
        snprintf(card, sizeof card, TR(USB_CHANNELS_ON), ch, port);
    }
    if (!ui_get_int(UI_USB_DECIDED, 0)) {
        ui_set_str(UI_USB_DETAIL, 0, TR(USB_DETAIL_WAITING));
    } else if (usb == UI_USB_UNPLUGGED || usb == UI_USB_NO_STREAM) {
        ui_set_strf(UI_USB_DETAIL, 0, TR(USB_DETAIL_SILENCE), card);
    } else {
        ui_set_strf(UI_USB_DETAIL, 0, TR(USB_DETAIL_FIFO), card, (double)m.as.fifo_us / 1000.0,
                    (unsigned long)m.as.underruns);
    }

    int64_t s = esp_timer_get_time() / 1000000;
    ui_set_int(UI_UPTIME_S, 0, (int32_t)s);
    ui_set_strf(UI_UPTIME_TEXT, 0, TR(COMMON_UPTIME), (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
}

static void update_profile(void)
{
    ui_set_int(UI_SHOW_MODE, 0, m.prof.mode == SHOW_MODE_SHOW);
    ui_set_str(UI_PROFILE_NAME, 0, m.prof.name);
    ui_set_int(UI_PROFILE_DELAY_MS, 0, m.prof.extra_delay_ms);
#ifdef SHOW_UI_LANG_MAX
    /* The screen's language from profile.ini (ADR-0022: the festival's choice, [show] ui_lang): its pack,
     * else the language at start (CONFIG_HUB_UI_LANG). ui_screens.c switches when it changes. */
    int lang = m.prof.ui_lang[0] ? ui_lang_find(m.prof.ui_lang) : -1;
    ui_set_int(UI_LANG, 0, lang >= 0 ? lang : ui_lang_start_index());
#endif
}

static void set_air(int i, ui_air_t air, const char *badge, ui_level_t level)
{
    ui_set_int(UI_BC_AIR, i, air);
    ui_set_str(UI_BC_BADGE, i, badge);
    ui_set_int(UI_BC_BADGE_LEVEL, i, level);
}

void ui_route_text(int ch, int ch2, bool detail, char *out, size_t size)
{
    if (ch < 0) {
        snprintf(out, size, "%s", detail ? TR(ROUTE_OFF_DETAIL) : TR(ROUTE_OFF));
    } else if (ch2 >= 0) {
        snprintf(out, size, detail ? TR(ROUTE_PAIR_DETAIL) : TR(ROUTE_PAIR), ch + 1, ch2 + 1);
    } else {
        snprintf(out, size, TR(ROUTE_SINGLE), ch + 1);
    }
}

/* The note under a broadcast's source: its routing-check finding, else a route that is not the
 * profile's, else nothing. */
static void update_route_note(int i)
{
    if (ui_get_int(UI_BC_FINDING, i)) {
        ui_set_str(UI_BC_ROUTE_NOTE, i, ui_get_str(UI_BC_FINDING_TEXT, i));
    } else if (ui_get_int(UI_BC_ROUTE_CHANGED, i)) {
        ui_set_strf(UI_BC_ROUTE_NOTE, i, TR(ROUTE_CHANGED), ui_get_str(UI_BC_ROUTE_PROFILE, i));
    } else {
        ui_set_str(UI_BC_ROUTE_NOTE, i, "");
    }
    ui_set_int(UI_BC_ROUTE_NOTE_SHOWN, i, ui_get_str(UI_BC_ROUTE_NOTE, i)[0] != 0);
}

/* The route broadcast i plays now: from the hub, or the profile's while hub_app does not report
 * routes (hub_ui_ops_t.get_route NULL). The profile's route is its channel, or the mono mix of its
 * pair (show_broadcast_t.mix / mix_with); a disabled broadcast plays silence, as hub_ctl reports it. */
static void update_route(int i)
{
    const show_broadcast_t *b = &m.prof.bcast[i];
    int n = usb_audio_channels();
    int pch = b->enabled && b->usb_channel < n ? b->usb_channel : -1;
    int pch2 = pch >= 0 && b->mix && b->mix_with < n && b->mix_with != b->usb_channel ? b->mix_with : -1;
    int ch = pch, ch2 = pch2;
    if (m.ops->get_route) {
        m.ops->get_route(i, &ch, &ch2);
    }
    if (ch < 0 || ch >= n) {
        ch = ch2 = -1;
    }
    if (ch2 >= n || ch2 == ch) {
        ch2 = -1;
    }
    ui_set_int(UI_BC_ROUTE_CH, i, ch);
    ui_set_int(UI_BC_ROUTE_CH2, i, ch2);
    char t[40];
    ui_route_text(ch, ch2, false, t, sizeof t);
    ui_set_str(UI_BC_ROUTE, i, t);
    ui_route_text(ch, ch2, true, t, sizeof t);
    ui_set_str(UI_BC_ROUTE_TEXT, i, t);
    ui_route_text(pch, pch2, false, t, sizeof t);
    ui_set_str(UI_BC_ROUTE_PROFILE, i, t);
    ui_set_int(UI_BC_ROUTE_CHANGED, i, ch != pch || ch2 != pch2);
    update_route_note(i);
}

/* The routing check's finding for broadcast i (hub_ui_ops_t.get_finding; none without it). */
static void update_finding(int i)
{
    hub_ui_finding_t fd = {.active = false, .sug_ch = -1, .sug_ch2 = -1};
    if (m.ops->get_finding) {
        m.ops->get_finding(i, &fd);
    }
    fd.text[sizeof fd.text - 1] = 0;
    ui_set_int(UI_BC_FINDING, i, fd.active);
    ui_set_int(UI_BC_FINDING_SUG_CH, i, fd.active ? fd.sug_ch : -1);
    ui_set_int(UI_BC_FINDING_SUG_CH2, i, fd.active && fd.sug_ch >= 0 ? fd.sug_ch2 : -1);
    ui_set_str(UI_BC_FINDING_TEXT, i, fd.active ? fd.text : "");
    update_route_note(i);
}

static void update_route_totals(void)
{
    int changed = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        changed += ui_get_int(UI_BC_ROUTE_CHANGED, i) != 0;
    }
    ui_set_int(UI_ROUTES_CHANGED, 0, changed);
    ui_set_int(UI_ROUTE_RESET_SHOWN, 0, changed > 0 && m.ops->reset_routes != NULL);
}

void ui_model_update_route(int index)
{
    if (index >= 0 && index < SHOW_MAX_BROADCASTS) {
        update_route(index);
        update_finding(index);
        update_route_totals();
    }
}

void ui_model_set_monitor(int32_t value)
{
    ui_set_int(UI_MONITOR, 0, value);
    for (int i = 0; i < UI_NB; i++) {
        ui_set_int(UI_BC_LISTEN, i, value == UI_MONITOR_BROADCAST + i);
    }
}

/* Local listening as the hub reports it (hub_ui_ops_t.get_monitor): what plays, whichever front end
 * chose it (the screen, op-app, the console), and the speaker volume. Without get_monitor the model
 * keeps what the operator chose on the screen. */
static void update_monitor(void)
{
    if (m.ops->get_monitor == NULL) {
        return;
    }
    hub_ui_monitor_t hm = {.ready = false, .channel = -1, .broadcast = -1};
    m.ops->get_monitor(&hm);
    if (hm.broadcast >= 0 && hm.broadcast < UI_NB) {
        ui_model_set_monitor(UI_MONITOR_BROADCAST + hm.broadcast);
    } else {
        ui_model_set_monitor(hm.channel >= 0 && hm.channel < usb_audio_channels() ? hm.channel + 1 : 0);
    }
    ui_set_int(UI_MONITOR_VOLUME, 0, hm.volume < 100 ? hm.volume : 100);
    if (!hm.ready) {
        ui_set_str(UI_MONITOR_NOTE, 0, TR(MONITOR_NO_SPEAKER));
    } else if (hm.no_source) {
        ui_set_str(UI_MONITOR_NOTE, 0, TR(MONITOR_NO_SOURCE));
    } else {
        ui_set_str(UI_MONITOR_NOTE, 0, "");
    }
    ui_set_int(UI_MONITOR_NOTE_SHOWN, 0, ui_get_str(UI_MONITOR_NOTE, 0)[0] != 0);
}

/* A request from another front end that waits for a tap on the hub (hub_ui_ops_t.get_pending; the
 * dialog of ui_confirm.c shows it). None without both ops: nobody could answer it. */
static void update_pending(void)
{
    hub_ui_pending_t pd = {.id = 0};
    if (m.ops->get_pending && m.ops->answer_pending) {
        m.ops->get_pending(&pd);
    }
    if (pd.id == m.answered_id) {
        pd.id = 0; /* answered: the hub drops it on its next status */
    }
    if (pd.id != 0) { /* the texts first: the dialog opens when the id changes */
        pd.who[sizeof pd.who - 1] = pd.what[sizeof pd.what - 1] = 0;
        ui_set_str(UI_PENDING_WHO, 0, pd.who[0] ? pd.who : TR(PENDING_WHO_UNKNOWN));
        /* hub_ctl's one request today, in the screen's language; anything else as the hub wrote it */
        ui_set_str(UI_PENDING_WHAT, 0, !pd.what[0]                                 ? TR(PENDING_WHAT_UNKNOWN)
                                       : strcmp(pd.what, "Leave show mode") == 0 ? TR(PENDING_LEAVE_SHOW)
                                                                                 : pd.what);
        ui_set_strf(UI_PENDING_LEFT, 0, TR(PENDING_LEFT), (unsigned)((pd.expires_ms + 999U) / 1000U));
    }
    ui_set_int(UI_PENDING_ID, 0, (int32_t)pd.id);
}

void ui_model_pending_answered(void)
{
    m.answered_id = (uint32_t)ui_get_int(UI_PENDING_ID, 0);
    m.have_profile = false; /* a confirmed "leave show mode" shows at the next poll, not within 1 s */
    ui_set_int(UI_PENDING_ID, 0, 0);
}

const ui_stream_fields_t ui_bc_fields = {
    UI_BC_NAME,      UI_BC_PROGRAM,     UI_BC_BADGE,  UI_BC_BADGE_LEVEL, UI_BC_METER_RMS, UI_BC_METER_PEAK,
    UI_BC_METER_LEVEL, UI_BC_LEVEL_TEXT, UI_BC_RMS_DB, UI_BC_METER_NOTE, UI_BC_CLIP,      UI_BC_SILENT,
    UI_BC_FINDING,   UI_FIELDS,         UI_BC_ENABLED,
};
const ui_stream_fields_t ui_ps_fields = {
    UI_PS_NAME,      UI_PS_PROGRAM,     UI_PS_BADGE,  UI_PS_BADGE_LEVEL, UI_PS_METER_RMS, UI_PS_METER_PEAK,
    UI_PS_METER_LEVEL, UI_PS_LEVEL_TEXT, UI_PS_RMS_DB, UI_PS_METER_NOTE, UI_PS_CLIP,      UI_PS_SILENT,
    UI_FIELDS,       UI_PS_ROUTE,       UI_PS_LISTED,
};

/* The held peak after a new reading `peak` (dBFS): it rises at once, holds HOLD_MS, then falls. */
static float hold_peak(meter_hold_t *h, float peak, int64_t now)
{
    if (peak >= h->hold_db) {
        h->hold_db = peak;
        h->hold_ms = now;
    } else if (now - h->hold_ms > HOLD_MS) {
        h->hold_db = fmaxf(h->hold_db - HOLD_DECAY_DB, UI_METER_FLOOR_DB);
    }
    return h->hold_db;
}

/* With direct copies on (ADR-0014), a meter's text line also counts the stream's phones (n): the tiles
 * have no free row, and the operator sees per language who listens on a phone. */
static void phones_text(int32_t n, char *out, size_t size)
{
    out[0] = '\0';
    if (ui_get_int(UI_DIRECT_ON, 0) && size > sizeof SEP) {
        memcpy(out, SEP, sizeof SEP);
        count_phones((unsigned long)(n < 0 ? 0 : n), out + sizeof SEP - 1, size - (sizeof SEP - 1));
    }
}

/* A stream's meter (rms and the held peak, dBFS) and its texts: the level, or "below -60 dBFS", or "no USB
 * audio" while the laptop sends nothing; `phones` (phones_text()) at the end. */
static void set_meter(const ui_stream_fields_t *fs, int i, float rms, float hold_db, const char *phones)
{
    ui_set_int(fs->meter_rms, i, meter_value(rms));
    ui_set_int(fs->meter_peak, i, meter_value(hold_db));
    ui_set_int(fs->meter_level, i,
               hold_db > -1.0f   ? UI_LEVEL_ERROR
               : hold_db > -6.0f ? UI_LEVEL_WARN
                                 : UI_LEVEL_OK);
    if (m.as.state == HUB_IN_RUN && rms <= UI_METER_FLOOR_DB && hold_db <= UI_METER_FLOOR_DB) {
        ui_set_strf(fs->level_text, i, TR(METER_BELOW), (double)UI_METER_FLOOR_DB, phones);
        ui_set_str(fs->rms_db, i, "--");
        ui_set_strf(fs->meter_note, i, TR(METER_BELOW), (double)UI_METER_FLOOR_DB, phones);
    } else if (m.as.state == HUB_IN_RUN) {
        ui_set_strf(fs->level_text, i, TR(METER_LEVELS), (double)rms, (double)hold_db, phones);
        ui_set_strf(fs->rms_db, i, "%.1f", (double)rms);
        ui_set_strf(fs->meter_note, i, TR(METER_PEAK), (double)hold_db, phones);
    } else {
        ui_set_strf(fs->level_text, i, TR(METER_NO_USB), phones);
        ui_set_str(fs->rms_db, i, "--");
        ui_set_strf(fs->meter_note, i, TR(METER_NO_USB), phones);
    }
}

/* hub_link_state_name()'s state in the screen's language: "handshake", or as a badge "HANDSHAKE". */
static const char *link_state(hub_s31_state_t st, bool badge)
{
    switch (st) {
        case HUB_S31_OFFLINE:
            return badge ? TR(LINK_BADGE_OFFLINE) : TR(LINK_OFFLINE);
        case HUB_S31_HANDSHAKE:
            return badge ? TR(LINK_BADGE_HANDSHAKE) : TR(LINK_HANDSHAKE);
        case HUB_S31_CONFIGURING:
            return badge ? TR(LINK_BADGE_CONFIGURING) : TR(LINK_CONFIGURING);
        case HUB_S31_READY:
            return badge ? TR(LINK_BADGE_READY) : TR(LINK_READY);
    }
    return "?";
}

static void update_broadcast(int i)
{
    const show_broadcast_t *b = &m.prof.bcast[i];

    ui_set_str(UI_BC_NAME, i, b->name);
    char short_name[12];
    last_word(b->name, short_name, sizeof short_name);
    ui_set_str(UI_BC_SHORT, i, short_name);
    ui_set_int(UI_BC_ENABLED, i, b->enabled);
    ui_set_str(UI_BC_LANG, i, b->lang);
    ui_set_int(UI_BC_BOARD, i, b->board);
    ui_set_strf(UI_BC_BOARD_TEXT, i, "%c" SEP "%s", b->board ? b->board : '?',
                b->slot ? TR(COMMON_SIDE_R) : TR(COMMON_SIDE_L));
    ui_set_int(UI_BC_SIDE, i, b->slot);
    ui_set_int(UI_BC_USB_CH, i, b->usb_channel + 1);
    ui_set_str(UI_BC_PROGRAM, i,
               b->program_info[0] && ui_font_renders(&ui_font_m, b->program_info) ? b->program_info
                                                                                  : lang_name(b->lang));

    /* On-air state: from the owning S31's STATUS. Losing the link does not stop its broadcast. */
    int link = b->board - 'A';
    if (!b->enabled) {
        set_air(i, UI_AIR_DISABLED, TR(AIR_DISABLED), UI_LEVEL_NEUTRAL);
    } else if (link < 0 || link >= HUB_LINKS) {
        set_air(i, UI_AIR_NO_BOARD, TR(AIR_NO_MODULE), UI_LEVEL_ERROR); /* no transmitter module of that letter */
    } else {
        const hub_s31_info_t *s = &m.si[link];
        if (!s->link_up) {
            set_air(i, UI_AIR_NO_LINK, TR(AIR_NO_LINK), UI_LEVEL_WARN);
        } else if (!s->have_status || s->status_age_ms > STATUS_FRESH_MS || b->slot >= s->status.slot_count) {
            set_air(i, UI_AIR_WAITING, link_state(s->state, false), UI_LEVEL_WARN);
        } else {
            switch (s->status.slot[b->slot].state) {
                case LINK_SLOT_ON_AIR:
                    set_air(i, UI_AIR_ON_AIR, TR(AIR_ON_AIR), UI_LEVEL_OK);
                    break;
                case LINK_SLOT_STARTING:
                    set_air(i, UI_AIR_STARTING, TR(AIR_STARTING), UI_LEVEL_WARN);
                    break;
                case LINK_SLOT_ERROR:
                    set_air(i, UI_AIR_ERROR, TR(AIR_ERROR), UI_LEVEL_ERROR);
                    break;
                default:
                    set_air(i, UI_AIR_OFF, TR(AIR_OFF), UI_LEVEL_NEUTRAL);
                    break;
            }
        }
    }

    update_route(i);

    /* Meter: what the broadcast carries, from audio_hub's output meters: after its route, a mono mix
     * or the routing test's beeps (ADR-0009). An output that does not exist keeps its last reading. */
    int bus = b->board - 'A', side = b->slot;
    int64_t now = now_ms();
    if (bus < 0 || bus >= ROUTER_BUSES || side < 0 || side >= ROUTER_SIDES) {
        return;
    }
    float rms = m.as.out_rms_dbfs[bus][side];
    float peak = m.as.out_hold_dbfs[bus][side]; /* router-held peak: nothing is missed between 5 Hz polls */
    char phones[48];
    phones_text(ui_get_int(UI_BC_PHONES, i), phones, sizeof phones);
    set_meter(&ui_bc_fields, i, rms, hold_peak(&m.meter[i], peak, now), phones);

    /* CLIP: audio_hub's clip light for what the broadcast carries, held 2 s: the output itself or a
     * USB channel it plays clipped (both halves of a mix), since the laptop's level is what the
     * operator can lower. */
    ui_set_int(UI_BC_CLIP, i, m.as.out_clipping[bus][side]);
    ui_set_int(UI_BC_SILENT, i, b->enabled && m.as.state == HUB_IN_RUN && m.as.out_silent[bus][side]);
}

/* Stream k's source and health (0..3 the broadcasts', 4.. [phone.1..12]) as the hub's plan last reported it;
 * false while the hub reports no plan or not that stream (hub_ui_ops_t.get_plan, hub_ui_plan_t.known). */
static bool plan_src(int k, hub_api_stream_src_t *out)
{
    if (!m.plan_reported || k < 0 || k >= m.plan.known || k >= HUB_UI_STREAMS) {
        return false;
    }
    *out = m.plan.src[k];
    return true;
}

/* Phone-only stream i is in this film's plan (ADR-0025 point 6): enabled in the live profile. The plan switches
 * the others off between films (paused, control-api.md "The plan rule in show mode"); one that is enabled but
 * not sent (source off) stays listed as WAITING, a warning, rather than vanishing. */
static bool phone_listed(int i)
{
    return m.prof.phone[i].enabled;
}

/* What the phones get of phone-only stream i, as a badge: QUIET (should come from the laptop, nothing
 * usable does) or OVERLOAD (the hub's encoder misses its deadline) from the plan; else ON PHONES / WAITING
 * from what the hub reports of [phone.1..4] (get_phone_streams), or from the plan's source (sent or not);
 * ENABLED on a hub that says neither. */
typedef enum { PS_ENABLED = 0, PS_ON_PHONES, PS_WAITING, PS_QUIET, PS_OVERLOAD } ps_state_t;

static ps_state_t phone_state(int i, ui_level_t *level)
{
    hub_api_stream_src_t src;
    bool known = plan_src(i, &src); /* i: the hub's stream, 0-based */
    const int ps = i - SHOW_MAX_BROADCASTS;
    ps_state_t st = PS_ENABLED;
    *level = UI_LEVEL_NEUTRAL;
    if (known && src.health == HUB_API_HEALTH_OVERLOAD) {
        st = PS_OVERLOAD;
    } else if (known && src.source == HUB_API_SOURCE_NONE) {
        st = PS_QUIET;
    } else if (ps >= 0 && ps < SHOW_MAX_PHONE_STREAMS && m.ps_reported) {
        st = m.ps_live[ps].air == HUB_API_PHONE_ON_AIR ? PS_ON_PHONES : PS_WAITING;
    } else if (known) {
        st = src.source != HUB_API_SOURCE_OFF ? PS_ON_PHONES : PS_WAITING;
    }
    switch (st) {
        case PS_ON_PHONES: /* amber when the laptop's frames come late */
            *level = known && src.health != HUB_API_HEALTH_OK ? UI_LEVEL_WARN : UI_LEVEL_OK;
            break;
        case PS_WAITING:
        case PS_QUIET:
            *level = UI_LEVEL_WARN;
            break;
        case PS_OVERLOAD:
            *level = UI_LEVEL_ERROR;
            break;
        default:
            break;
    }
    return st;
}

/* Phone-only stream i's meter without a phone feed of its own (streams 9..16: audio_hub meters [phone.1..4]
 * only): its USB channel's input meter, or the louder of a mix's two; false when the hub meters neither. */
static bool input_meter(const show_phone_stream_t *ps, float *rms, float *hold, bool *clip, bool *silent)
{
    int n = usb_audio_channels() < ROUTER_MAX_IN_CH ? usb_audio_channels() : ROUTER_MAX_IN_CH;
    int ch = ps->usb_channel, ch2 = ps->mix ? ps->mix_with : -1;
    if (ch >= n || ch2 >= n) {
        return false;
    }
    *rms = m.as.rms_dbfs[ch];
    *hold = m.as.hold_dbfs[ch];
    *clip = m.as.clipping[ch];
    *silent = m.as.silent[ch];
    if (ch2 >= 0) {
        *rms = fmaxf(*rms, m.as.rms_dbfs[ch2]);
        *hold = fmaxf(*hold, m.as.hold_dbfs[ch2]);
        *clip = *clip || m.as.clipping[ch2];
        *silent = *silent && m.as.silent[ch2];
    }
    return true;
}

const char *ui_model_stream_state(int k, ui_level_t *level)
{
    static const ui_text_t badge[] = {UI_T_PHONE_ENABLED, UI_T_PHONE_ON_PHONES, UI_T_PHONE_WAITING, UI_T_PHONE_QUIET,
                                      UI_T_PHONE_OVERLOAD};
    return ui_text(badge[phone_state(k, level)]);
}

/* Entry j shows phone-only stream i (ADR-0019; [phone.<i+1>], the hub's stream 5 + i), 5 times a second: the
 * live profile's keys, its state on the phones and its source (1 Hz: get_phone_streams for [phone.1..4], the
 * plan for all), and its meter: its phone feed (audio_hub_stats_t.phone_*, the same ballistics as a
 * broadcast's) for [phone.1..4], its USB input for the others. i < 0: an empty entry. */
static void update_phone_slot(int j, int i)
{
    if (i < 0) {
        static const ui_field_t texts[] = {UI_PS_NAME, UI_PS_PROGRAM, UI_PS_ROUTE, UI_PS_LEVEL_TEXT, UI_PS_METER_NOTE};
        for (size_t k = 0; k < sizeof texts / sizeof texts[0]; k++) {
            ui_set_str(texts[k], j, "");
        }
        ui_set_str(UI_PS_BADGE, j, "-");
        ui_set_str(UI_PS_RMS_DB, j, "--");
        ui_set_int(UI_PS_SOURCE_LEVEL, j, UI_LEVEL_NEUTRAL);
        ui_set_int(UI_PS_BADGE_LEVEL, j, UI_LEVEL_NEUTRAL);
        ui_set_int(UI_PS_METER_RMS, j, 0);
        ui_set_int(UI_PS_METER_PEAK, j, 0);
        ui_set_int(UI_PS_CLIP, j, 0);
        ui_set_int(UI_PS_SILENT, j, 0);
        return;
    }
    const show_phone_stream_t *ps = &m.prof.phone[i];
    ui_set_str(UI_PS_NAME, j, ps->name);
    ui_set_str(UI_PS_PROGRAM, j,
               ps->program_info[0] && ui_font_renders(&ui_font_m, ps->program_info) ? ps->program_info
                                                                                    : lang_name(ps->lang));
    char route[16], src_text[UI_PLAN_SRC_LEN] = "";
    ui_route_text(ps->usb_channel, ps->mix ? ps->mix_with : -1, false, route, sizeof route);
    hub_api_stream_src_t src = {0};
    if (plan_src(SHOW_MAX_BROADCASTS + i, &src)) { /* quiet: its badge says so, the line says why */
        if (src.source == HUB_API_SOURCE_NONE) {
            snprintf(src_text, sizeof src_text, "%s", ui_plan_health_text(src.health));
        } else {
            ui_plan_source_text(&src, src_text, sizeof src_text);
        }
    }
    ui_set_strf(UI_PS_ROUTE, j, "%s%s%s", route, src_text[0] ? SEP : "", src_text);
    ui_set_int(UI_PS_SOURCE_LEVEL, j, src_text[0] ? (int32_t)ui_plan_source_level(&src) : UI_LEVEL_NEUTRAL);

    ui_level_t level;
    ui_set_str(UI_PS_BADGE, j, ui_model_stream_state(SHOW_MAX_BROADCASTS + i, &level));
    ui_set_int(UI_PS_BADGE_LEVEL, j, level);

    /* Meter: its phone feed after routing and mixing (or the routing test's beeps), as a broadcast's. */
    float rms = UI_METER_FLOOR_DB, hold = UI_METER_FLOOR_DB;
    bool clip = false, silent = false, metered;
    if (i < SHOW_MAX_PHONE_STREAMS) {
        metered = m.as.phone_on[i];
        rms = m.as.phone_rms_dbfs[i];
        hold = m.as.phone_hold_dbfs[i];
        clip = m.as.phone_clipping[i];
        silent = m.as.phone_silent[i];
    } else {
        metered = input_meter(ps, &rms, &hold, &clip, &silent);
    }
    if (!metered) { /* no feed (or no meter for it): nothing to show */
        m.ps_meter[i].hold_db = UI_METER_FLOOR_DB;
        ui_set_int(UI_PS_METER_RMS, j, 0);
        ui_set_int(UI_PS_METER_PEAK, j, 0);
        ui_set_int(UI_PS_METER_LEVEL, j, UI_LEVEL_OK);
        const char *none = i < SHOW_MAX_PHONE_STREAMS ? TR(PHONE_NO_FEED) : TR(PHONE_NO_METER);
        ui_set_str(UI_PS_LEVEL_TEXT, j, none);
        ui_set_str(UI_PS_RMS_DB, j, "--");
        ui_set_str(UI_PS_METER_NOTE, j, none);
        ui_set_int(UI_PS_CLIP, j, 0);
        ui_set_int(UI_PS_SILENT, j, 0);
        return;
    }
    char phones[48];
    phones_text(i < SHOW_MAX_PHONE_STREAMS && m.ps_reported ? (int32_t)m.ps_live[i].copies : 0, phones, sizeof phones);
    set_meter(&ui_ps_fields, j, rms, hold_peak(&m.ps_meter[i], hold, now_ms()), phones);
    ui_set_int(UI_PS_CLIP, j, clip);
    ui_set_int(UI_PS_SILENT, j, m.as.state == HUB_IN_RUN && silent);
}

/* The listed phone-only streams in stream order, each set of entries filled with its page's (an entry that now
 * shows another stream starts its meter afresh), then the pages: the count last, as a theme shows or hides
 * pages on it. */
static void update_phone_view(void)
{
    for (int c = 0; c < UI_PS_PER_PAGE; c++) {
        int e = c, j = m.ps_window * UI_PS_PER_PAGE + c;
        int i = j < m.ps_count ? m.ps_list[j] : -1;
        if (i >= 0 && m.ps_slot[e] != i) {
            m.ps_meter[i].hold_db = UI_METER_FLOOR_DB;
        }
        m.ps_slot[e] = (int8_t)i;
        update_phone_slot(e, i);
        ui_set_int(UI_PS_LISTED, e, i >= 0);
    }
}

static void update_phone_streams(void)
{
    m.ps_count = 0;
    for (int i = 0; i < UI_PS_MAX; i++) {
        if (phone_listed(i)) {
            m.ps_list[m.ps_count++] = (int8_t)i;
        }
    }
    update_phone_view();
    ui_set_int(UI_PS_PAGES, 0, (m.ps_count + UI_PS_PER_PAGE - 1) / UI_PS_PER_PAGE);
    ui_set_int(UI_PS_SHOWN, 0, m.ps_count > 0);
}

int ui_model_phone_page(int page)
{
    if (page >= 0 && page < UI_PS_PAGES_MAX && m.ps_window != page) {
        m.ps_window = page;
        update_phone_view();
    }
    return 0;
}

int ui_model_phone_stream(int j)
{
    return j >= 0 && j < m.ps_count ? SHOW_MAX_BROADCASTS + 1 + m.ps_list[j] : 0;
}

/* All listed phone-only streams in one line (the Wi-Fi page), once a second: how many the phones get, how
 * many wait or are quiet, the send errors and, with direct copies on, their phones ([phone.1..4]: what
 * get_phone_streams reports). Nothing while none is listed. */
static void update_phone_summary(void)
{
    int listed = 0, sent = 0, waiting = 0, quiet = 0;
    uint32_t errors = 0, phones = 0;
    for (int j = 0; j < m.ps_count; j++) {
        int i = m.ps_list[j];
        ui_level_t level;
        ps_state_t st = phone_state(SHOW_MAX_BROADCASTS + i, &level);
        listed++;
        sent += st == PS_ON_PHONES || st == PS_OVERLOAD;
        waiting += st == PS_WAITING;
        quiet += st == PS_QUIET;
        if (i < SHOW_MAX_PHONE_STREAMS && m.ps_reported) {
            errors += m.ps_live[i].errors;
            phones += m.ps_live[i].copies;
        }
    }
    ui_level_t level = UI_LEVEL_NEUTRAL;
    if (listed == 0) {
        ui_set_str(UI_PS_SUMMARY, 0, "");
    } else if (!m.ps_reported && !m.plan_reported) {
        ui_set_strf(UI_PS_SUMMARY, 0, TR(PHONE_N_ENABLED), listed);
    } else {
        char what[96] = "";
        if (sent && waiting) {
            snprintf(what, sizeof what, TR(PHONE_SENT_WAITING), sent, waiting);
        } else if (waiting) {
            snprintf(what, sizeof what, TR(PHONE_N_WAITING), waiting);
        } else if (sent || !quiet) {
            snprintf(what, sizeof what, TR(PHONE_N_SENT), sent);
        }
        if (quiet) {
            size_t w = strlen(what);
            snprintf(what + w, sizeof what - w, "%s", w ? ", " : "");
            w = strlen(what);
            snprintf(what + w, sizeof what - w, TR(PHONE_N_QUIET), quiet);
        }
        char tail[48] = "";
        phones_text((int32_t)phones, tail, sizeof tail);
        ui_set_strf(UI_PS_SUMMARY, 0, TR(PHONE_SUMMARY), what, (unsigned long)errors, tail);
        level = waiting || quiet ? UI_LEVEL_WARN : UI_LEVEL_OK;
    }
    ui_set_int(UI_PS_SUMMARY_LEVEL, 0, level);
}

/* The film audio plan (hub_ui_ops_t.get_plan; ADR-0025) as the operator reads it, in the screen's language:
 * the plan line (in English hub_api_plan_text()'s words), its warning naming the quiet streams, and the
 * profile's plan keys. */
static void update_plan_texts(void)
{
    if (!m.plan_reported) {
        return;
    }
    char line[UI_PLAN_TEXT_LEN], names[160] = "", note[256];
    int quiet = 0;
    ui_set_str(UI_PLAN_TEXT, 0, ui_plan_text(&m.plan.plan, line, sizeof line));
    ui_set_int(UI_PLAN_LEVEL, 0, ui_plan_level(&m.plan.plan, &m.plan.laptop));
    for (int k = 0; k < m.plan.known && k < HUB_UI_STREAMS; k++) {
        if (m.plan.src[k].source != HUB_API_SOURCE_NONE || ++quiet > 3) {
            continue; /* more than three: the warning counts them */
        }
        const char *name = k < SHOW_MAX_BROADCASTS ? m.prof.bcast[k].name : m.prof.phone[k - SHOW_MAX_BROADCASTS].name;
        size_t w = strlen(names);
        snprintf(names + w, sizeof names - w, "%s%s", w ? ", " : "", name);
    }
    ui_set_str(UI_PLAN_NOTE, 0, ui_plan_note(&m.plan.plan, &m.plan.laptop, quiet > 3 ? "" : names, note, sizeof note));
    ui_set_int(UI_PLAN_NOTE_SHOWN, 0, ui_get_str(UI_PLAN_NOTE, 0)[0] != 0);
    ui_set_str(UI_PLAN_SETTING, 0,
               ui_plan_setting(m.prof.mcast_hub_encode_max, m.prof.mcast_quality_kbps, line, sizeof line));
}

static void rate_push(int i, const link_status_t *st)
{
    rate_sample_t *r = m.rate[i];
    if (m.rate_n[i] == RATE_SAMPLES) {
        memmove(&r[0], &r[1], sizeof r[0] * (RATE_SAMPLES - 1));
        m.rate_n[i]--;
    }
    r[m.rate_n[i]++] = (rate_sample_t){.t_ms = now_ms(), .slips = st->slips, .inserts = st->inserts};
}

static void rate_get(int i, double *slips_min, double *inserts_min)
{
    *slips_min = *inserts_min = 0.0;
    int n = m.rate_n[i];
    if (n < 2) {
        return;
    }
    const rate_sample_t *a = &m.rate[i][0], *z = &m.rate[i][n - 1];
    double dt_min = (double)(z->t_ms - a->t_ms) / 60000.0;
    if (dt_min > 0.0) {
        *slips_min = (double)(z->slips - a->slips) / dt_min;
        *inserts_min = (double)(z->inserts - a->inserts) / dt_min;
    }
}

static const char *slot_state(uint8_t s)
{
    switch (s) {
        case LINK_SLOT_ON_AIR:
            return TR(TX_SLOT_ON_AIR);
        case LINK_SLOT_STARTING:
            return TR(TX_SLOT_STARTING);
        case LINK_SLOT_ERROR:
            return TR(TX_SLOT_ERROR);
        default:
            return TR(TX_SLOT_OFF);
    }
}

static void update_tx(int i)
{
    const hub_s31_info_t *s = &m.si[i];
    ui_set_int(UI_TX_LINK_UP, i, s->link_up);
    ui_set_str(UI_TX_STATE, i, link_state(s->state, false));
    if (s->version_mismatch) {
        ui_set_str(UI_TX_BADGE, i, TR(LINK_BADGE_MISMATCH));
        ui_set_int(UI_TX_LEVEL, i, UI_LEVEL_ERROR);
    } else if (!s->link_up) {
        ui_set_str(UI_TX_BADGE, i, TR(LINK_BADGE_NO_LINK));
        ui_set_int(UI_TX_LEVEL, i, UI_LEVEL_WARN);
    } else {
        ui_set_str(UI_TX_BADGE, i, link_state(s->state, true));
        ui_set_int(UI_TX_LEVEL, i, s->state == HUB_S31_READY ? UI_LEVEL_OK : UI_LEVEL_WARN);
    }
    ui_set_strf(UI_TX_LINK, i, TR(TX_LINK), s->link_up ? TR(TX_UP) : TR(TX_DOWN), (unsigned long)s->link_downs,
                (unsigned long)s->retransmits, (unsigned long)s->config_rejects);
    if (s->have_info) {
        const link_hello_ack_t *h = &s->info;
        ui_set_strf(UI_TX_FIRMWARE, i, TR(TX_FIRMWARE), h->fw_version, h->board_role == LINK_ROLE_B ? 'B' : 'A',
                    h->chip_rev_major, h->chip_rev_minor);
        ui_set_strf(UI_TX_BT, i, "%02X:%02X:%02X:%02X:%02X:%02X", h->bd_addr[0], h->bd_addr[1], h->bd_addr[2],
                    h->bd_addr[3], h->bd_addr[4], h->bd_addr[5]);
    } else {
        ui_set_str(UI_TX_FIRMWARE, i, TR(TX_NO_ANSWER));
        ui_set_str(UI_TX_BT, i, "-");
    }
    if (s->have_status && s->status_age_ms < STATUS_FRESH_MS) {
        const link_status_t *st = &s->status;
        const char *in[] = {TR(TX_IN_NO_CLOCK), TR(TX_IN_LOCKING), TR(TX_IN_LOCKED)};
        double sm, im;
        rate_get(i, &sm, &im);
        ui_set_strf(UI_TX_INPUT, i, TR(TX_INPUT), in[st->input_state <= 2 ? st->input_state : 0],
                    (double)st->ring_level_us / 1000.0, (double)st->drift_mppm / 1000.0);
        ui_set_strf(UI_TX_RATES, i, TR(TX_RATES), sm, im, st->resets);
        ui_set_strf(UI_TX_CPU, i, TR(TX_CPU), st->cpu_enc_pct, st->cpu_other_pct,
                    (unsigned long)st->heap_internal_free);
        char slots[320] = "";
        int n = 0;
        for (unsigned k = 0; k < st->slot_count && k < LINK_MAX_SLOTS && n >= 0 && (size_t)n < sizeof slots; k++) {
            if (k) {
                n += snprintf(slots + n, sizeof slots - (size_t)n, "\n");
            }
            if (n >= 0 && (size_t)n < sizeof slots) {
                n += snprintf(slots + n, sizeof slots - (size_t)n, TR(TX_SLOT), k, slot_state(st->slot[k].state),
                              (unsigned long)st->slot[k].sdu_sent, (unsigned long)st->slot[k].sdu_late);
            }
        }
        ui_set_str(UI_TX_SLOTS, i, slots[0] ? slots : TR(TX_NO_SLOTS));
    } else {
        ui_set_str(UI_TX_INPUT, i, TR(TX_NO_STATUS));
        ui_set_str(UI_TX_RATES, i, "-");
        ui_set_str(UI_TX_CPU, i, "-");
        ui_set_str(UI_TX_SLOTS, i, "-");
    }
    ui_set_str(UI_TX_EVENT, i, s->last_event[0] ? s->last_event : "-");
}

/* All phones with a direct copy, in the hub's words (hub_api_direct_text(), as hubctl and op-app), and
 * how many the hub refused because it was full. A warning while it is full and for REFUSED_WARN_MS
 * after a refusal: those phones play the shared stream, which stops on many when the screen locks; the
 * cure is a higher max_copies in control.ini. Nothing while direct copies are off. */
static void update_direct(void)
{
    uint32_t refused = m.ns.direct_refused_full;
    if (refused != m.refused_full_prev) {
        m.refused_full_prev = refused;
        m.refused_full_ms = now_ms();
    }
    ui_set_int(UI_DIRECT_ON, 0, m.ns.direct_on);
    if (!m.ns.direct_on) {
        ui_set_str(UI_DIRECT_TEXT, 0, "");
        ui_set_int(UI_DIRECT_LEVEL, 0, UI_LEVEL_NEUTRAL);
        return;
    }
    hub_api_direct_t d = {.on = true, .copies = m.ns.direct_copies, .peak = m.ns.direct_peak, .cap = m.ns.direct_max};
    char line[160]; /* hub_api_direct_text()'s sentence, in the screen's language */
    if (hub_api_direct_full(true, d.copies, d.cap)) {
        snprintf(line, sizeof line, TR(DIRECT_FULL), (unsigned)d.copies, (unsigned)d.cap);
    } else {
        snprintf(line, sizeof line, TR(DIRECT_COUNT), (unsigned)d.copies, (unsigned)d.peak, (unsigned)d.cap);
    }
    if (refused) {
        ui_set_strf(UI_DIRECT_TEXT, 0, TR(DIRECT_REFUSED), line, (unsigned long)refused);
    } else {
        ui_set_str(UI_DIRECT_TEXT, 0, line);
    }
    bool just_refused = m.refused_full_ms != 0 && now_ms() - m.refused_full_ms < REFUSED_WARN_MS;
    ui_set_int(UI_DIRECT_LEVEL, 0,
               hub_api_direct_full(true, d.copies, d.cap) || just_refused ? UI_LEVEL_WARN : UI_LEVEL_NEUTRAL);
}

/* The direct-copies setting (hub_ui_ops_t.get_direct_setting, info.direct): on or off, where that came
 * from, and the cap while on, with its own source when it differs ("On · control.ini · up to 250 phones
 * (build default)"); refused control.ini values as a warning, as control-api.md suggests ("control.ini
 * line 4: frames refused; the build default is used."). Nothing without the op. */
static void update_direct_setting(void)
{
    if (m.ops->get_direct_setting == NULL) {
        return;
    }
    hub_ui_direct_setting_t d = {.max_copies = 0};
    m.ops->get_direct_setting(&d);
    const char *on_src = d.src[0] == 1 ? "control.ini" : TR(DSET_BUILD_DEFAULT); /* invalid: the build's is used */
    if (!d.on) {
        ui_set_strf(UI_DIRECT_SETTING, 0, TR(DSET_OFF), on_src);
    } else {
        const char *cap_src = d.src[1] == 1 ? "control.ini" : TR(DSET_BUILD_DEFAULT);
        char cap_note[64] = "";
        if (strcmp(cap_src, on_src) != 0) {
            snprintf(cap_note, sizeof cap_note, TR(DSET_CAP_SOURCE), cap_src);
        }
        ui_set_strf(UI_DIRECT_SETTING, 0, TR(DSET_ON), on_src, (unsigned)d.max_copies, cap_note);
    }
    char keys[40] = "", lines[40] = "";
    int nk = 0, nl = 0;
    for (int k = 0; k < HUB_UI_DIRECT_KEYS; k++) {
        if (d.src[k] < 2) {
            continue;
        }
        size_t kl = strlen(keys), ll = strlen(lines);
        snprintf(keys + kl, sizeof keys - kl, "%s%s", nk++ ? ", " : "", hub_api_direct_key(k));
        if (d.line[k] > 0) {
            snprintf(lines + ll, sizeof lines - ll, "%s%d", nl++ ? ", " : "", d.line[k]);
        }
    }
    if (nk == 0) {
        ui_set_str(UI_DIRECT_SETTING_NOTE, 0, "");
    } else if (nl == 0) { /* the whole file was refused */
        ui_set_strf(UI_DIRECT_SETTING_NOTE, 0, nk > 1 ? TR(DSET_REFUSED_FILE_MANY) : TR(DSET_REFUSED_FILE_ONE), keys);
    } else if (nl == 1) {
        ui_set_strf(UI_DIRECT_SETTING_NOTE, 0, nk > 1 ? TR(DSET_REFUSED_LINE_MANY) : TR(DSET_REFUSED_LINE_ONE), lines,
                    keys);
    } else {
        ui_set_strf(UI_DIRECT_SETTING_NOTE, 0, TR(DSET_REFUSED_LINES), lines, keys);
    }
    ui_set_int(UI_DIRECT_SETTING_NOTE_SHOWN, 0, nk > 0);
    ui_set_int(UI_DIRECT_SETTING_SHOWN, 0, 1);
}

/* The microSD card (hub_ui_ops_t.get_card, status.microsd): a note only when something is wrong; a
 * card that failed a write in the hub's own words (HUB_API_CARD_READ_ONLY_TEXT, as op-app). */
static void update_card(void)
{
    if (m.ops->get_card == NULL) {
        return;
    }
    hub_ui_card_t c = {.mounted = true};
    m.ops->get_card(&c);
    ui_set_str(UI_CARD_NOTE, 0,
               !c.mounted    ? TR(CARD_NONE)
               : c.read_only ? TR(CARD_READ_ONLY) /* HUB_API_CARD_READ_ONLY_TEXT, in the screen's language */
                             : "");
    ui_set_int(UI_CARD_NOTE_SHOWN, 0, ui_get_str(UI_CARD_NOTE, 0)[0] != 0);
}

static void update_mcast(void)
{
    ui_set_int(UI_DIRECT_ON, 0, m.ns.direct_on); /* before the lines, which count phones with it on */
    ui_set_int(UI_MCAST_ETH_UP, 0, m.ns.link_up);
    ui_set_int(UI_MCAST_RUNNING, 0, m.ns.running);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        uint32_t d = m.ns.packets_sent[i] - m.mcast_prev[i]; /* called once per second */
        m.mcast_prev[i] = m.ns.packets_sent[i];
        /* with direct copies on (ADR-0014): the phones that get their own copy of this stream, i.e. per
         * language. Phones on the shared stream cannot be counted (control-api.md "Phones listening"). */
        unsigned phones = m.ns.direct_on ? m.ns.direct_per_stream[i] : 0;
        ui_set_int(UI_BC_PHONES, i, (int32_t)phones);
        char tail[48];
        phones_text((int32_t)phones, tail, sizeof tail); /* "" with direct copies off */
        char line[80];
        snprintf(line, sizeof line, TR(MCAST_LINE), (unsigned long)d, (unsigned long)m.ns.send_errors[i]);
        /* where its sound comes from (the film audio plan, ADR-0023): "hub", "laptop", "quiet: missing" */
        char src_text[UI_PLAN_SRC_LEN] = "";
        hub_api_stream_src_t src = {0};
        if (plan_src(i, &src)) {
            ui_plan_source_text(&src, src_text, sizeof src_text);
        }
        ui_set_int(UI_BC_MCAST_LEVEL, i, src_text[0] ? (int32_t)ui_plan_source_level(&src) : UI_LEVEL_NEUTRAL);
        ui_set_strf(UI_BC_MCAST, i, "%s%s%s%s", src_text, src_text[0] ? SEP : "", line, tail);
    }
    update_direct();
    ui_set_int(UI_MCAST_DROPPED, 0, (int32_t)m.ns.dropped_blocks);
    if (!m.prof.mcast.enabled && !m.ns.running) { /* a bench build may run them whatever the profile says */
        ui_set_str(UI_MCAST_STATE, 0, TR(MCAST_OFF_PROFILE));
        ui_set_int(UI_MCAST_LEVEL, 0, UI_LEVEL_NEUTRAL);
    } else {
        ui_set_strf(UI_MCAST_STATE, 0, TR(MCAST_STATE), m.ns.link_up ? TR(MCAST_ETH_UP) : TR(MCAST_ETH_DOWN),
                    m.ns.running ? TR(MCAST_SENDING) : TR(MCAST_NOT_SENDING));
        ui_set_int(UI_MCAST_LEVEL, 0, m.ns.link_up && m.ns.running ? UI_LEVEL_OK : UI_LEVEL_WARN);
    }
}

/* The film the Show Player reports (hub_ui_ops_t.get_now_playing, ADR-0017; the texts from ui_np.c):
 * nothing at all while no player reports; the hub moves the position on between its reports, so the
 * strip counts on smoothly. A name the fonts cannot draw shows as the film's id (ui_font_renders()). */
static bool np_renders(const char *utf8)
{
    return ui_font_renders(&ui_font_m, utf8);
}

static void update_now_playing(void)
{
    bool have = m.ops->get_now_playing != NULL && m.ops->get_now_playing(&s_np_view);
    ui_np_text_t *t = &s_np_text;
    ui_np_texts(&s_np_view, have, np_renders, t);
    m.np_fast = t->fast;
    /* the texts first: a theme shows the strip when np.shown turns 1 */
    ui_set_str(UI_NP_STATE, 0, t->state);
    ui_set_int(UI_NP_STATE_LEVEL, 0, t->state_level);
    ui_set_str(UI_NP_TITLE, 0, t->title);
    ui_set_int(UI_NP_TEXT_LEVEL, 0, t->text_level);
    ui_set_str(UI_NP_INFO, 0, t->info);
    ui_set_int(UI_NP_INFO_LEVEL, 0, t->info_level);
    ui_set_str(UI_NP_BIG, 0, t->big);
    ui_set_str(UI_NP_BIG_LABEL, 0, t->big_label);
    ui_set_int(UI_NP_BIG_LEVEL, 0, t->big_level);
    ui_set_str(UI_NP_TIME, 0, t->time);
    ui_set_int(UI_NP_PROGRESS, 0, t->progress);
    ui_set_int(UI_NP_PROGRESS_SHOWN, 0, t->progress_shown);
    ui_set_int(UI_NP_STALE, 0, t->stale);
    ui_set_int(UI_NP_SHOWN, 0, t->shown);
}

void ui_model_relabel(void)
{
    ui_model_refresh();
    for (int i = 0; i < HUB_LINKS; i++) { /* the 1 Hz texts that need no new reading */
        update_tx(i);
    }
    update_direct();
    update_phone_summary();
    update_plan_texts();
    update_direct_setting();
    update_card();
}

const show_profile_t *ui_model_profile(void)
{
    return &m.prof;
}

void ui_model_refresh_now_playing(void)
{
    if (m.np_fast) {
        update_now_playing();
    }
}

/* All broadcasts together: the on-air summary of a status strip. */
static void update_air(void)
{
    int enabled = 0, on_air = 0;
    for (int i = 0; i < UI_NB; i++) {
        if (ui_get_int(UI_BC_ENABLED, i)) {
            enabled++;
            on_air += ui_get_int(UI_BC_AIR, i) == UI_AIR_ON_AIR;
        }
    }
    if (enabled == 0) {
        ui_set_str(UI_AIR_TEXT, 0, TR(AIR_NO_BROADCASTS));
        ui_set_int(UI_AIR_LEVEL, 0, UI_LEVEL_NEUTRAL);
    } else if (on_air == enabled) {
        ui_set_str(UI_AIR_TEXT, 0, TR(AIR_ALL));
        ui_set_int(UI_AIR_LEVEL, 0, UI_LEVEL_OK);
    } else if (on_air == 0) {
        ui_set_str(UI_AIR_TEXT, 0, TR(AIR_NONE_ON));
        ui_set_int(UI_AIR_LEVEL, 0, UI_LEVEL_NEUTRAL);
    } else {
        ui_set_strf(UI_AIR_TEXT, 0, TR(AIR_SOME), on_air, enabled);
        ui_set_int(UI_AIR_LEVEL, 0, UI_LEVEL_WARN);
    }
}

#if CONFIG_HUB_UI_PERF_DRIVER
/* The bench driver's meters (ui_perf.c, variants panel7hperf*): what a film would put in the snapshot, without audio. The
 * USB state stays the real one, so the screen-off never takes this for audio. */
static bool s_perf_meters;

#define PERF_PEAK_ABOVE_RMS_DB 6.0f

static void perf_fill_meters(audio_hub_stats_t *as)
{
    const uint32_t step = (uint32_t)(esp_timer_get_time() / 100000); /* 10 Hz */
    int meter = 0;
    as->state = HUB_IN_RUN;
    for (int ch = 0; ch < ROUTER_MAX_IN_CH; ch++, meter++) {
        const float rms = ui_perf_synth_db(meter, step);
        as->rms_dbfs[ch] = rms;
        as->peak_dbfs[ch] = as->hold_dbfs[ch] = rms + PERF_PEAK_ABOVE_RMS_DB;
        as->silent[ch] = false;
    }
    for (int bus = 0; bus < ROUTER_BUSES; bus++) {
        for (int side = 0; side < ROUTER_SIDES; side++, meter++) {
            const float rms = ui_perf_synth_db(meter, step);
            as->out_rms_dbfs[bus][side] = rms;
            as->out_peak_dbfs[bus][side] = as->out_hold_dbfs[bus][side] = rms + PERF_PEAK_ABOVE_RMS_DB;
            as->out_silent[bus][side] = false;
        }
    }
    for (int ch = 0; ch < ROUTER_MAX_IN_CH_ALL; ch++) {
        const float rms = ui_perf_synth_db(ch, step); /* the same as rms_dbfs[] above where both exist */
        as->in16_rms_dbfs[ch] = rms;
        as->in16_peak_dbfs[ch] = as->in16_hold_dbfs[ch] = rms + PERF_PEAK_ABOVE_RMS_DB;
        as->in16_silent[ch] = false;
    }
    for (int i = 0; i < ROUTER_PHONE_FEEDS; i++, meter++) {
        const float rms = ui_perf_synth_db(meter, step);
        as->phone_rms_dbfs[i] = rms;
        as->phone_peak_dbfs[i] = as->phone_hold_dbfs[i] = rms + PERF_PEAK_ABOVE_RMS_DB;
        as->phone_silent[i] = false;
    }
}

void ui_model_perf_meters(bool on)
{
    s_perf_meters = on;
}

void ui_model_perf_tick(void)
{
    if (!s_perf_meters) {
        return;
    }
    perf_fill_meters(&m.as);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        update_broadcast(i);
    }
    update_phone_streams();
}
#endif

void ui_model_read_audio(audio_hub_stats_t *out)
{
    audio_hub_get_stats(out);
#if CONFIG_HUB_UI_PERF_DRIVER
    if (s_perf_meters) {
        perf_fill_meters(out);
    }
#endif
}

void ui_model_refresh(void)
{
    m.poll++;
    audio_hub_get_stats(&m.as);
#if CONFIG_HUB_UI_PERF_DRIVER
    if (s_perf_meters) {
        perf_fill_meters(&m.as);
    }
#endif
    usb_audio_get_status(&m.us);
    for (int i = 0; i < HUB_LINKS; i++) {
        hub_link_get(i, &m.si[i]);
    }
    if (m.ops->get_profile && (m.poll % 5 == 1 || !m.have_profile)) { /* 1 Hz */
        m.ops->get_profile(&m.prof);
        m.have_profile = true;
        update_profile();
    }

    update_header();
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        update_broadcast(i);
    }
    update_phone_streams(); /* the plan's phone-only streams as slots; their pages last */
    update_route_totals();
    update_air();
    update_monitor();
    update_pending();
    update_now_playing();
    if (m.poll % 5 == 0) { /* 1 Hz: transmitter and Wi-Fi lines, routing-check findings */
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            update_finding(i);
        }
        for (int i = 0; i < HUB_LINKS; i++) {
            if (m.si[i].have_status && (m.poll % 50 == 0 || m.rate_n[i] == 0)) { /* every 10 s */
                rate_push(i, &m.si[i].status);
            }
            update_tx(i);
        }
        net_mcast_get_stats(&m.ns);
        if (m.ops->get_plan) { /* the film audio plan: every phone stream's source (ADR-0025, ADR-0023) */
            m.ops->get_plan(&m.plan);
            m.plan_reported = true;
        }
        update_mcast();
        if (m.ops->get_phone_streams) { /* the phone-only streams on the phones, and their phones */
            m.ops->get_phone_streams(m.ps_live);
            m.ps_reported = true;
        }
        update_phone_summary();
        update_plan_texts();
        update_direct_setting();
        update_card();
    }
}

/* ------------------------------------------------------------------------- */

void ui_model_init(const hub_ui_ops_t *ops)
{
    memset(&m, 0, sizeof m);
    m.ops = ops;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        m.meter[i].hold_db = UI_METER_FLOOR_DB;
    }
    for (int i = 0; i < UI_PS_MAX; i++) {
        m.ps_meter[i].hold_db = UI_METER_FLOOR_DB;
    }
    for (int e = 0; e < UI_NPS; e++) {
        m.ps_slot[e] = -1;
    }

    uint16_t next = 0;
    for (int f = 0; f < UI_FIELDS; f++) {
        const field_t *d = &s_field[f];
        s_first[f] = next;
        for (int i = 0; i < d->count; i++) {
            lv_subject_t *subj = lv_subject_create(d->size ? LV_SUBJECT_TYPE_STRING : LV_SUBJECT_TYPE_INT);
            s_subj[next++] = subj;
            if (subj == NULL) {
                ESP_LOGE(TAG, "LVGL heap full: field %s has no subject", d->name);
            } else if (d->size) {
                /* No previous-value buffer: ui_set_str() compares before it sets. */
                lv_subject_set_string_buffer_static(subj, d->buf + (size_t)i * d->size, NULL, d->size);
                lv_subject_set_string(subj, d->init_str);
            } else {
                lv_subject_set_int(subj, d->init_int);
            }
        }
    }
    s_spare = lv_subject_create(LV_SUBJECT_TYPE_STRING);
    if (s_spare) {
        lv_subject_set_string_buffer_static(s_spare, s_spare_buf, NULL, sizeof s_spare_buf);
    }
    /* Fixed for this boot: the themes build their channel lists and pages from them. The usbauto build
     * reports 8 or 4 channels and never changes it within a boot (a laptop that talks late on H2
     * restarts the hub once into the 4-channel card, ADR-0011). */
    ui_set_int(UI_USB_CHANNELS, 0, usb_audio_channels());
    ui_set_int(UI_USB_AUTO, 0, CONFIG_HUB_USB_AUTO_CARD ? 1 : 0);
    ui_set_int(UI_LANG, 0, ui_lang_active());
    update_usb_card();
    ui_set_int(UI_ROUTE_CHANGE, 0, ops && ops->set_route != NULL);
    ui_set_int(UI_PLAN_SHOWN, 0, ops && ops->get_plan != NULL); /* the themes lay out their pages with it */
    if (ops) { /* the setup rows are there from the first picture on */
        update_direct_setting();
        update_card();
    }
}
