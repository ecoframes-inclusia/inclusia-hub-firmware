/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api - stereo, the hub's id and the line out (hub_api.h, docs/control-api.md "Stereo, the hub's id and the line
 * out", ADR-0036; added 2026-10-28). The texts here are the ones tools/api_sim writes (sim_stereo.py): keep both in
 * step.
 */
#include "hub_api.h"

#include <stdio.h>
#include <string.h>

#include "hub_api_ram.h"

static const char *plural(unsigned n)
{
    return n == 1 ? "" : "s";
}

const char *hub_api_stereo_text(const hub_api_stereo_cap_t *c, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    unsigned p = c ? c->phone_streams : 0, b = c ? c->broadcasts : 0;
    const char *copy = b == 1 ? "with its mono copy" : "each with its mono copy";
    if (p == 0 && b == 0) {
        snprintf(buf, len, "This firmware sends every version in mono.");
    } else if (b == 0) {
        snprintf(buf, len, "Stereo: up to %u phone stream%s; Auracast in mono.", p, plural(p));
    } else if (p == 0) {
        snprintf(buf, len, "Stereo: up to %u Auracast broadcast%s (%s); phone streams in mono.", b, plural(b), copy);
    } else {
        snprintf(buf, len, "Stereo: up to %u phone stream%s and %u Auracast broadcast%s (%s).", p, plural(p), b,
                 plural(b), copy);
    }
    return buf;
}

void hub_api_stereo_mono(hub_api_stereo_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    memset(out->channels, 1, sizeof out->channels);
}

int hub_api_version_right(bool stereo, int usb_channel, bool mix, int mix_with)
{
    if (!stereo || !mix || usb_channel < 0 || usb_channel % 2 != 0 || mix_with != usb_channel + 1 ||
        mix_with >= SHOW_MAX_STREAMS) {
        return -1;
    }
    return mix_with;
}

const char *hub_api_hub_id_text(const uint8_t mac[6], char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    static const uint8_t zero[6];
    const uint8_t *m = mac ? mac : zero;
    snprintf(buf, len, "inclusia-%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    return buf;
}

static const char *const KIND_NAMES[HUB_API_LINE_KINDS] = {"none", "line_stereo"};
static const char *const STATE_NAMES[HUB_API_LINE_STATES] = {"absent", "off", "on", "error"};
static const char *const SOURCE_NAMES[HUB_API_LINE_SOURCES] = {"none", "stream", "usb"};

const char *hub_api_line_kind_name(hub_api_line_kind_t k)
{
    return (unsigned)k < HUB_API_LINE_KINDS ? KIND_NAMES[k] : "?";
}

const char *hub_api_line_state_name(hub_api_line_state_t s)
{
    return (unsigned)s < HUB_API_LINE_STATES ? STATE_NAMES[s] : "?";
}

const char *hub_api_line_source_name(hub_api_line_source_t s)
{
    return (unsigned)s < HUB_API_LINE_SOURCES ? SOURCE_NAMES[s] : "?";
}

void hub_api_line_out_none(hub_api_line_out_info_t *info, hub_api_line_out_t *now)
{
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    if (now != NULL) {
        memset(now, 0, sizeof *now);
        now->usb_channel = -1;
        now->usb_channel_r = -1;
    }
}

void hub_api_line_out_of(const hub_api_line_in_t *in, const show_profile_t *p, const hub_api_route_t *routes,
                         hub_api_line_out_info_t *info, hub_api_line_out_t *now)
{
    hub_api_line_out_none(info, now);
    if (in == NULL || !in->present) {
        return;
    }
    if (info != NULL) {
        info->present = true;
        info->kind = HUB_API_LINE_KIND_STEREO;
        info->outputs = in->outputs;
        snprintf(info->chip, sizeof info->chip, "%s", in->chip != NULL ? in->chip : "");
        info->level = true;
    }
    if (now == NULL) {
        return;
    }
    now->state = in->state;
    if (in->state != HUB_API_LINE_ON) {
        return;
    }
    now->level_db = in->level_db;
    now->muted = in->muted;
    if (in->source == HUB_API_LINE_SET_USB) { /* the hall's own pair (2026-11-04): USB channels as they come */
        now->source = HUB_API_LINE_SRC_USB;
        now->usb_channel = in->usb_l;
        now->usb_channel_r = in->usb_l < 0 ? -1 : in->usb_r;
        now->mono = in->mono || now->usb_channel_r < 0;
        return;
    }
    now->source = HUB_API_LINE_SRC_STREAM;
    now->stream = in->stream;
    now->mono = !in->stereo;
    int ch = -1, right = -1;
    const char *name = "";
    const int s = (int)in->stream - 1;
    if (p != NULL && s >= 0 && s < SHOW_MAX_BROADCASTS) {
        const show_broadcast_t *b = &p->bcast[s];
        name = b->name;
        if (routes != NULL) {
            ch = routes[s].ch;
            right = routes[s].ch < 0 ? -1 : routes[s].ch2;
        } else {
            ch = b->usb_channel;
            right = b->mix ? b->mix_with : -1;
        }
    } else if (p != NULL && s >= SHOW_MAX_BROADCASTS && s < HUB_API_STREAMS_ALL) {
        const show_phone_stream_t *ph = &p->phone[s - SHOW_MAX_BROADCASTS];
        name = ph->name;
        ch = ph->usb_channel;
        right = ph->mix ? ph->mix_with : -1;
    }
    snprintf(now->name, sizeof now->name, "%s", name);
    now->usb_channel = (int8_t)ch;
    now->usb_channel_r = (int8_t)right;
}

/* ---- The hall's own pair: the profile's [line_out] (added 2026-11-04) ---- */

#ifdef SHOW_HAS_LINE_OUT
_Static_assert(SHOW_LINE_SRC_STREAM == HUB_API_LINE_SET_STREAM && SHOW_LINE_SRC_USB == HUB_API_LINE_SET_USB &&
                   SHOW_LINE_SRC_OFF == HUB_API_LINE_SET_OFF,
               "show_profile's line out sources are audio_hub's numbers");
#endif

void hub_api_line_set_of(const show_profile_t *p, hub_api_line_set_t *out)
{
    memset(out, 0, sizeof *out);
    out->source = HUB_API_LINE_SET_STREAM;
    out->stream = 1;
    out->usb_l = -1;
    out->usb_r = -1;
    out->level_db = HUB_API_LINE_LEVEL_DEFAULT;
    out->muted = HUB_API_LINE_KEEP;
#ifdef SHOW_HAS_LINE_OUT
    const show_line_out_t *lo = &p->line_out;
    if (lo->level_set) {
        out->level_db = lo->level_db;
    }
    if (lo->source == SHOW_LINE_SRC_USB) {
        out->source = HUB_API_LINE_SET_USB;
        out->stream = 0;
        out->usb_l = lo->usb_channel;
        out->usb_r = lo->usb_channel_r < 0 ? -1 : lo->usb_channel_r;
        out->mono = out->usb_r >= 0 && lo->mono; /* without a right channel there is nothing to mix */
    } else if (lo->source == SHOW_LINE_SRC_OFF) {
        out->source = HUB_API_LINE_SET_OFF;
        out->stream = 0;
    } else if (lo->stream != 0) {
        out->stream = lo->stream;
    }
#else
    (void)p;
#endif
}

bool hub_api_line_out_same(const show_profile_t *a, const show_profile_t *b)
{
    hub_api_line_set_t x, y;
    hub_api_line_set_of(a, &x);
    hub_api_line_set_of(b, &y);
    return x.source == y.source && x.stream == y.stream && x.usb_l == y.usb_l && x.usb_r == y.usb_r &&
           x.mono == y.mono && x.level_db == y.level_db;
}

bool hub_api_line_out_card_ok(const show_profile_t *p, uint8_t in_channels, char *err, size_t len)
{
    hub_api_line_set_t s;
    hub_api_line_set_of(p, &s);
    if (s.source != HUB_API_LINE_SET_USB) {
        return true;
    }
    const int bad = s.usb_l < 0 || s.usb_l >= in_channels ? s.usb_l : s.usb_r >= in_channels ? s.usb_r : -2;
    if (bad == -2) {
        return true;
    }
    if (err != NULL && len > 0) {
        snprintf(err, len, "line_out: USB %d is not on this Inclusia's %u-channel card", bad + 1, (unsigned)in_channels);
    }
    return false;
}

bool hub_api_profile_line_out_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels)
{
    if (hub_api_line_out_same(old, neu)) {
        return false;
    }
#ifdef SHOW_HAS_LINE_OUT
    static HUB_API_EXT_BSS show_profile_t t; /* in PSRAM (hub_api_ram.h); callers hold hub_ctl's lock, or are tests */
    t = *neu;
    t.line_out = old->line_out;
    return (hub_api_profile_impact(old, &t, in_channels, NULL) & ~(unsigned)HUB_API_IMPACT_LIVE) == 0;
#else
    (void)in_channels;
    return false;
#endif
}

const char *hub_api_mono_reason_name(int reason)
{
    static const char *const names[HUB_API_MONO_REASONS] = {
        "", "hub_encoder", "laptop_mono", "card_no_stereo", "card_full", "no_link_channel", "no_pair",
    };
    return reason >= 0 && reason < HUB_API_MONO_REASONS ? names[reason] : "";
}

const char *hub_api_line_out_info_text(const hub_api_line_out_info_t *info, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    if (info == NULL || !info->present) {
        snprintf(buf, len, "No line out.");
    } else if (info->kind != HUB_API_LINE_KIND_STEREO) {
        snprintf(buf, len, "Line out.");
    } else if (info->chip[0] != '\0') {
        snprintf(buf, len, "Line out, stereo (%.*s).", (int)sizeof info->chip, info->chip);
    } else {
        snprintf(buf, len, "Line out, stereo.");
    }
    return buf;
}

const char *hub_api_line_out_text(const hub_api_line_out_info_t *info, const hub_api_line_out_t *now, char *buf,
                                  size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    if (info == NULL || now == NULL || !info->present || now->state == HUB_API_LINE_ABSENT) {
        snprintf(buf, len, "No line out.");
        return buf;
    }
    if (now->state == HUB_API_LINE_OFF) {
        snprintf(buf, len, "Line out: off.");
        return buf;
    }
    if (now->state != HUB_API_LINE_ON) {
        snprintf(buf, len, "Line out: the board does not answer.");
        return buf;
    }
    char what[48];
    if (now->source == HUB_API_LINE_SRC_STREAM && now->name[0] != '\0') {
        snprintf(what, sizeof what, "%.*s", (int)sizeof now->name, now->name);
    } else if (now->source == HUB_API_LINE_SRC_STREAM) {
        snprintf(what, sizeof what, "stream %u", (unsigned)now->stream);
    } else if (now->usb_channel >= 0 && now->usb_channel_r >= 0) {
        snprintf(what, sizeof what, "USB %d+%d", now->usb_channel + 1, now->usb_channel_r + 1);
    } else if (now->usb_channel >= 0) {
        snprintf(what, sizeof what, "USB %d", now->usb_channel + 1);
    } else {
        snprintf(what, sizeof what, "nothing");
    }
    const char *mode = now->usb_channel_r >= 0 && !now->mono ? " in stereo" : " (mono)";
    char tail[16] = "";
    if (now->muted) {
        snprintf(tail, sizeof tail, ", muted");
    } else if (info->level && now->level_db < 0) {
        snprintf(tail, sizeof tail, ", %d dB", now->level_db);
    }
    snprintf(buf, len, "Line out: %s%s%s.", what, mode, tail);
    return buf;
}
