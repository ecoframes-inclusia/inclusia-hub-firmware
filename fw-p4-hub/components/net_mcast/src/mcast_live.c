/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* Live profile changes of net_mcast: what applies on air and what waits for a restart (docs/multicast.md
 * "Live profile changes", "Phone-only streams: the hub's side"). */
#include "mcast_live.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Appends to out at *o, never past cap (*o stays below cap; a cut line ends where it was cut). */
static void __attribute__((format(printf, 4, 5))) put(char *out, size_t cap, size_t *o, const char *fmt, ...)
{
    if (*o + 1 >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *o, cap - *o, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *o += (size_t)n < cap - *o ? (size_t)n : cap - *o - 1;
    }
}

static uint8_t s_bus_slots = MCAST_LIVE_BUS_SLOTS;

void mcast_live_set_bus_slots(uint8_t slots)
{
    s_bus_slots = slots == MCAST_LIVE_TDM_SLOTS ? MCAST_LIVE_TDM_SLOTS : MCAST_LIVE_BUS_SLOTS;
}

uint8_t mcast_live_bus_slots(void)
{
    return s_bus_slots;
}

int mcast_live_feed_ch(char board, uint8_t slot)
{
    /* Feed order = router outputs: board A/B -> bus 0/1, slot 0/1 -> L/R (router_profile.h). 4-slot buses (s31tdm):
     * the feed's channels 2 and 3 also carry bus 0 slots 2 and 3 (audio_hub.h, audio_hub_bus_slots()). */
    if ((board != 'A' && board != 'B') || slot >= s_bus_slots) {
        return -1;
    }
    if (slot < MCAST_LIVE_BUS_SLOTS) {
        return (board - 'A') * 2 + slot;
    }
    return board == 'A' ? slot : -1;
}

const char *mcast_live_no_feed_why(char board, uint8_t slot)
{
    if (board == 'B' && slot >= MCAST_LIVE_BUS_SLOTS && slot < s_bus_slots) {
        return "board B slots 2-3 have no phone feed";
    }
    return "board/slot is not an output";
}

void mcast_live_view(const show_profile_t *p, int i, mcast_live_stream_t *out)
{
    memset(out, 0, sizeof *out);
    if (i < MCAST_LIVE_PHONE0) {
        const show_broadcast_t *b = &p->bcast[i];
        out->enabled = b->enabled;
        out->board = b->board;
        out->slot = b->slot;
        out->feed = (int8_t)mcast_live_feed_ch(b->board, b->slot);
        memcpy(out->name, b->name, sizeof out->name);
        memcpy(out->lang, b->lang, sizeof out->lang);
        memcpy(out->program_info, b->program_info, sizeof out->program_info);
    } else {
        /* The router renders phone stream k as feed 4 + k of the 8-wide stream tap (audio_hub.h), for k < 4; streams
         * 9..16 have no feed on the hub (ADR-0025: only the laptop sends them). */
        const show_phone_stream_t *ph = &p->phone[i - MCAST_LIVE_PHONE0];
        out->enabled = ph->enabled;
        out->phone_only = true;
        out->feed = (int8_t)(i < MCAST_LIVE_FEEDS ? i : -1);
        memcpy(out->name, ph->name, sizeof out->name);
        memcpy(out->lang, ph->lang, sizeof out->lang);
        memcpy(out->program_info, ph->program_info, sizeof out->program_info);
    }
    /* (2026-10-30, ADR-0036 S2) the version's stereo and role, the film's original language */
#ifdef SHOW_HAS_STEREO
    out->stereo = i < MCAST_LIVE_PHONE0 ? p->bcast[i].stereo : p->phone[i - MCAST_LIVE_PHONE0].stereo;
#endif
#ifdef SHOW_HAS_ROLE
    out->role = i < MCAST_LIVE_PHONE0 ? p->bcast[i].role : p->phone[i - MCAST_LIVE_PHONE0].role;
    out->role = out->role <= NP_ROLE_MAX ? out->role : 0u; /* (show_profile_validate refuses others) */
    memcpy(out->orig_lang, p->original_lang, sizeof out->orig_lang);
#endif
    /* terminated whatever the profile held */
    out->name[sizeof out->name - 1] = '\0';
    out->lang[sizeof out->lang - 1] = '\0';
    out->program_info[sizeof out->program_info - 1] = '\0';
    out->orig_lang[sizeof out->orig_lang - 1] = '\0';
}

void mcast_live_sdp(const mcast_live_stream_t *v, np_sdp_params_t *p)
{
    p->name = v->name;
    p->info = v->program_info;
    p->language = v->lang[0] ? v->lang : NULL;
    p->phone_only = v->phone_only;  /* ADR-0019: streams 5..16 */
    p->channels = v->stereo ? 2u : 0u; /* ADR-0036 S2: sprop-stereo=1; mono: as before */
    p->role = v->role;              /* "The version's role": a=x-role; 0: no line */
    p->orig_lang = v->orig_lang[0] ? v->orig_lang : NULL; /* a=x-orig-lang; "": no line */
}

void mcast_live_group(const show_profile_t *p, int i, uint32_t *group, uint16_t *port)
{
    const bool phone = i >= MCAST_LIVE_PHONE0;
    const int k = phone ? i - MCAST_LIVE_PHONE0 : i;
    const show_mcast_group_t *g = phone ? &p->phone[k].group : &p->mcast.group[k];
    const np_mcast_stream_t *dflt = phone ? &np_default_phone_streams_all[k] : &np_default_streams[k];
    if (g->ip[0] == 0 && g->port == 0) {
        *group = dflt->group;
        *port = dflt->port;
    } else {
        *group = NP_IPV4(g->ip[0], g->ip[1], g->ip[2], g->ip[3]);
        *port = g->port;
    }
}

np_mcast_status_t mcast_live_fits(const mcast_live_plan_t *plan, int i, uint32_t group, uint16_t port)
{
    np_mcast_stream_t s[MCAST_LIVE_STREAMS];
    size_t n = 0;
    for (int j = 0; j < MCAST_LIVE_STREAMS; j++) {
        if (j != i && plan->streamed[j]) {
            s[n++] = (np_mcast_stream_t){NULL, plan->group[j], plan->port[j]};
        }
    }
    s[n++] = (np_mcast_stream_t){NULL, group, port};
    return np_mcast_check_plan(s, n);
}

bool mcast_live_restart(const mcast_live_plan_t *plan, bool enabled, const show_profile_t *next,
                        mcast_live_restart_t *r)
{
    memset(r, 0, sizeof *r);
    r->enabled = enabled != plan->enabled;
    if (plan->running && enabled) {
        mcast_live_plan_t after = *plan; /* with the streams that would start on air, in stream order */
        for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
            uint32_t g;
            uint16_t port;
            mcast_live_group(next, i, &g, &port);
            if (plan->streamed[i]) {
                if (g != plan->group[i] || port != plan->port[i]) {
                    r->groups |= (uint16_t)(1u << i);
                }
                continue;
            }
            mcast_live_stream_t v;
            mcast_live_view(next, i, &v);
            if (!v.enabled || (v.feed < 0 && !v.phone_only)) {
                continue;
            }
            if (mcast_live_fits(&after, i, g, port) == NP_MCAST_OK) {
                after.streamed[i] = true;
                after.group[i] = g;
                after.port[i] = port;
            } else {
                r->added |= (uint16_t)(1u << i);
            }
        }
    }
    return r->enabled || r->groups != 0 || r->added != 0;
}

/* The set bits as stream numbers: "1, 3". */
static void put_bits(char *out, size_t cap, size_t *o, uint16_t bits)
{
    const char *sep = "";
    for (int i = 0; i < MCAST_LIVE_STREAMS; i++) {
        if (bits & (1u << i)) {
            put(out, cap, o, "%s%d", sep, i + 1);
            sep = ", ";
        }
    }
}

void mcast_live_restart_line(const mcast_live_restart_t *r, char *out, size_t cap)
{
    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    size_t o = 0;
    if (r->enabled) {
        put(out, cap, &o, "[multicast] enabled");
    }
    if (r->groups) {
        put(out, cap, &o, "%sgroup of stream ", o ? "; " : "");
        put_bits(out, cap, &o, r->groups);
    }
    if (r->added) {
        put(out, cap, &o, "%sstream ", o ? "; " : "");
        put_bits(out, cap, &o, r->added);
        put(out, cap, &o, " (group or port collides with a stream sent now)");
    }
}

void mcast_live_start_line(int i, const mcast_live_stream_t *v, uint32_t group, uint16_t port, char *out, size_t cap)
{
    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    size_t o = 0;
    char ip[16];
    np_ipv4_format(group, ip, sizeof ip);
    put(out, cap, &o, "stream %d \"%s\" ", i + 1, v->name);
    if (v->phone_only) {
        put(out, cap, &o, "phone only");
    } else {
        put(out, cap, &o, "board %c slot %u", v->board, (unsigned)v->slot);
    }
    if (v->feed >= 0) {
        put(out, cap, &o, " (feed ch%d)", v->feed);
    } else {
        put(out, cap, &o, " (laptop only)");
    }
    put(out, cap, &o, " -> %s:%u", ip, (unsigned)port);
    if (v->stereo) {
        put(out, cap, &o, " stereo");
    }
    if (v->role) {
        put(out, cap, &o, " role %s", np_role_name(v->role));
    }
}

unsigned mcast_live_step(const mcast_live_stream_t *cur, bool paused, const mcast_live_stream_t *next)
{
    const bool want = next->enabled && (next->feed >= 0 || next->phone_only); /* streams 9..16: the laptop's */
    if (!want) {
        return paused ? 0u : MCAST_LIVE_PAUSE;
    }
    unsigned what = paused ? MCAST_LIVE_RESUME : 0u;
    if (strcmp(cur->name, next->name) != 0 || strcmp(cur->program_info, next->program_info) != 0 ||
        strcmp(cur->lang, next->lang) != 0 || cur->stereo != next->stereo || cur->role != next->role ||
        strcmp(cur->orig_lang, next->orig_lang) != 0) {
        what |= MCAST_LIVE_SDP;
    }
    if (next->feed != cur->feed) {
        what |= MCAST_LIVE_FEED;
    }
    return what;
}

void mcast_live_line(int i, const mcast_live_stream_t *cur, const mcast_live_stream_t *next, unsigned what, char *out,
                     size_t cap)
{
    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    size_t o = 0;
    put(out, cap, &o, "stream %d:", i + 1);
    if (what & MCAST_LIVE_PAUSE) {
        put(out, cap, &o, " \"%s\" paused (%s; SAP deletion sent)", cur->name,
            next->enabled ? mcast_live_no_feed_why(next->board, next->slot) : "disabled in the profile");
        return;
    }
    const char *sep = "";
    if (what & MCAST_LIVE_RESUME) {
        put(out, cap, &o, " resumed");
        sep = ",";
    }
    if (strcmp(cur->name, next->name) != 0) {
        put(out, cap, &o, "%s name \"%s\" -> \"%s\"", sep, cur->name, next->name);
        sep = ",";
    } else if (what & (MCAST_LIVE_SDP | MCAST_LIVE_RESUME)) {
        put(out, cap, &o, "%s \"%s\"", sep, next->name);
        sep = ",";
    }
    if (strcmp(cur->program_info, next->program_info) != 0) {
        put(out, cap, &o, "%s program info \"%s\" -> \"%s\"", sep, cur->program_info, next->program_info);
        sep = ",";
    }
    if (strcmp(cur->lang, next->lang) != 0) {
        put(out, cap, &o, "%s lang %s -> %s", sep, cur->lang[0] ? cur->lang : "(none)",
            next->lang[0] ? next->lang : "(none)");
        sep = ",";
    }
    if (cur->stereo != next->stereo) {
        put(out, cap, &o, "%s %s -> %s", sep, cur->stereo ? "stereo" : "mono", next->stereo ? "stereo" : "mono");
        sep = ",";
    }
    if (cur->role != next->role) {
        put(out, cap, &o, "%s role %s -> %s", sep, np_role_name(cur->role), np_role_name(next->role));
        sep = ",";
    }
    if (strcmp(cur->orig_lang, next->orig_lang) != 0) {
        put(out, cap, &o, "%s original language %s -> %s", sep, cur->orig_lang[0] ? cur->orig_lang : "(none)",
            next->orig_lang[0] ? next->orig_lang : "(none)");
        sep = ",";
    }
    if (what & MCAST_LIVE_FEED) {
        put(out, cap, &o, "%s board/slot %c%u -> %c%u (feed ch%d)", sep, cur->board, (unsigned)cur->slot, next->board,
            (unsigned)next->slot, next->feed);
    }
}

unsigned mcast_live_take(int i, mcast_live_stream_t *cur, bool *paused, uint32_t *version,
                         const mcast_live_stream_t *next, char *log, size_t cap)
{
    const unsigned what = mcast_live_step(cur, *paused, next);
    if (what == 0) {
        if (!*paused) {
            *cur = *next;
        }
        return 0;
    }
    mcast_live_line(i, cur, next, what, log, cap);
    if (what & MCAST_LIVE_PAUSE) {
        *paused = true; /* *cur stays as announced: the deletion names that SDP, a resume compares with it */
        return what;
    }
    *cur = *next;
    if (what & MCAST_LIVE_RESUME) {
        *paused = false;
    }
    if (what & (MCAST_LIVE_SDP | MCAST_LIVE_RESUME)) {
        (*version)++;
    }
    return what;
}
