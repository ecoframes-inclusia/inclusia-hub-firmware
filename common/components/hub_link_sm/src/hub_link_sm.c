/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_link_sm.h"

#include <string.h>

static const hub_link_sm_action_t NOTHING = {HUB_LINK_SM_SEND_NONE, -1, 0};

void hub_link_sm_init(hub_link_sm_t *sm)
{
    memset(sm, 0, sizeof *sm);
    sm->inflight = NOTHING;
}

static void begin_handshake(hub_link_sm_t *sm)
{
    sm->version_mismatch = false;
    sm->state = HUB_LINK_SM_HANDSHAKE;
    sm->push_active = false;
    sm->restart = false;
    sm->next_try_ms = 0; /* HELLO right away */
    sm->uptime_known = false; /* the next STATUS sets the base */
    sm->push_applied_since_up = false;
}

/* A TDM clock pause once the push of this (re)start is applied, or now when it already is. */
static void want_tdm_pause(hub_link_sm_t *sm)
{
    if (sm->push_applied_since_up) {
        sm->tdm_pause_due = true;
    } else {
        sm->tdm_pause_armed = true;
    }
}

void hub_link_sm_link_up(hub_link_sm_t *sm)
{
    sm->link_up = true;
    begin_handshake(sm);
    /* The S31 sends its boot event when it sees the link come up (after its boot, or after its own
     * link timeout): that one is no restart. */
    sm->boot_expected = true;
    sm->boot_expected_ms = -1;
    /* The S31 may have (re)started into the running TDM clock while the link was down (bench 2026-10-28:
     * a flash took it down for 52 s, and its boot event counts as the expected one), or it kept running
     * through a link blip (bench 2026-10-28 evening: a pause there cut its broadcasts for ~100 ms mid-film).
     * Its first STATUS on this link tells which. */
    sm->up_check = true;
}

void hub_link_sm_link_down(hub_link_sm_t *sm)
{
    sm->link_up = false;
    sm->state = HUB_LINK_SM_OFFLINE;
    sm->push_active = false;
    sm->restart = false;
    sm->uptime_known = false;
    sm->boot_expected = false;
    /* A request in flight stays in flight: the session still reports its ACK or its failure. */
}

/* The S31 restarted while the link stayed up: the same handshake and full push as after a link up.
 * The request in flight stays in flight (answered() ignores its answer for the new push). */
static void s31_restarted(hub_link_sm_t *sm, int64_t now_ms)
{
    sm->s31_restarts++;
    begin_handshake(sm);
    sm->boot_expected = false;
    sm->tdm_pause_armed = true; /* its TDM receiver started into the running clock */
    /* This restart has its pause: an open link-up check ends, and the next one takes this restart (about
     * now) as the S31's boot, so only a later boot counts there. */
    sm->up_check = false;
    sm->base_known = true;
    sm->uptime_ms = 0;
    sm->uptime_at_ms = now_ms;
}

/* STATUS uptime `now` is below `was`, other than the 32-bit millisecond counter wrapping (49.7 days). */
static bool uptime_went_back(uint32_t was, uint32_t now)
{
    const bool wrapped = was >= 0xFFFF0000u && now < 0x00010000u;
    return now < was && !wrapped;
}

/* The first STATUS after a link up: did the S31 boot again while the link was down? On the hub's clock
 * its boot lies at now_ms - uptime_ms. A running S31 keeps the boot moment of its last STATUS (or of the
 * restart found last: about the moment it was found); a restarted one booted after that STATUS, i.e. at
 * least its uptime then later. The margin covers when the STATUS were read (one poll each) and the two
 * clocks' drift; it misses only an S31 that had been up less than the margin at its last STATUS. With no
 * STATUS yet since the hub's start (now_ms counts from it): an S31 that started after the hub, or with it
 * within the margin, may have started into the running clock. */
static bool booted_while_down(const hub_link_sm_t *sm, uint32_t uptime_ms, int64_t now_ms)
{
    const int64_t boot_ms = now_ms - (int64_t)uptime_ms;
    if (!sm->base_known) {
        return boot_ms > -HUB_LINK_SM_DOWN_RESTART_MARGIN_MS;
    }
    if ((int64_t)sm->uptime_ms + (now_ms - sm->uptime_at_ms) > (int64_t)UINT32_MAX) {
        return false; /* its uptime may have wrapped (49.7 days): no restart seen */
    }
    const int64_t was_boot_ms = sm->uptime_at_ms - (int64_t)sm->uptime_ms;
    return boot_ms > was_boot_ms + HUB_LINK_SM_DOWN_RESTART_MARGIN_MS;
}

hub_link_sm_restart_t hub_link_sm_status(hub_link_sm_t *sm, uint32_t status_seq, uint32_t uptime_ms, int64_t now_ms)
{
    if (!sm->link_up || status_seq == sm->uptime_status_seq) {
        return HUB_LINK_SM_RESTART_NONE;
    }
    sm->uptime_status_seq = status_seq;
    hub_link_sm_restart_t r = HUB_LINK_SM_RESTART_NONE;
    if (sm->up_check) {
        sm->up_check = false;
        if (booted_while_down(sm, uptime_ms, now_ms)) {
            sm->restarts_while_down++;
            want_tdm_pause(sm); /* the link up's push is the full push it needs */
            r = HUB_LINK_SM_RESTART_WHILE_DOWN;
        }
    }
    if (sm->uptime_known && uptime_went_back(sm->uptime_ms, uptime_ms)) {
        s31_restarted(sm, now_ms);
        /* Its boot event comes once it sees our next frame, if it has not come yet: only noted. */
        sm->boot_expected = true;
        sm->boot_expected_ms = now_ms;
        r = HUB_LINK_SM_RESTART_UPTIME;
    }
    sm->uptime_ms = uptime_ms;
    sm->uptime_at_ms = now_ms;
    sm->uptime_known = true;
    sm->base_known = true;
    return r;
}

hub_link_sm_restart_t hub_link_sm_event(hub_link_sm_t *sm, uint16_t code, int64_t now_ms)
{
    if (code == HUB_LINK_SM_EVT_S31_BT_ASSERT) {
        sm->bt_asserts++;
        return HUB_LINK_SM_RESTART_NONE;
    }
    if (code != HUB_LINK_SM_EVT_S31_BOOT || !sm->link_up) {
        return HUB_LINK_SM_RESTART_NONE;
    }
    if (sm->boot_expected) {
        sm->boot_expected = false;
        if (sm->boot_expected_ms < 0 || now_ms - sm->boot_expected_ms <= HUB_LINK_SM_BOOT_EVENT_GRACE_MS) {
            return HUB_LINK_SM_RESTART_NONE;
        }
    }
    s31_restarted(sm, now_ms);
    return HUB_LINK_SM_RESTART_BOOT_EVENT;
}

void hub_link_sm_hello_ack(hub_link_sm_t *sm, bool version_ok)
{
    if (sm->state != HUB_LINK_SM_HANDSHAKE) {
        return;
    }
    if (!version_ok) {
        sm->version_mismatch = true; /* stays in HANDSHAKE: HELLO goes on until the S31 is updated */
        return;
    }
    sm->version_mismatch = false;
    sm->state = HUB_LINK_SM_CONFIGURING;
    sm->restart = true; /* a full push after every handshake (study p.19) */
    /* Maybe another S31 firmware: it gets the map again and may answer it now. */
    sm->chan_map_unsupported = false;
    sm->chan_map_resends = 0;
    sm->chan_map_next_ms = 0;
}

void hub_link_sm_version_mismatch(hub_link_sm_t *sm)
{
    sm->version_mismatch = true;
}

static void answered(hub_link_sm_t *sm, bool ok, bool unsupported)
{
    if (!sm->awaiting) {
        return;
    }
    sm->awaiting = false;
    const hub_link_sm_send_t what = sm->inflight.what;
    if (what == HUB_LINK_SM_SEND_START || what == HUB_LINK_SM_SEND_STOP) {
        sm->on_air_done_seq = sm->inflight_on_air_seq;
    }
    if (what == HUB_LINK_SM_SEND_CHAN_MAP) {
        if (sm->inflight_chan_map_seq != sm->chan_map_done_seq) {
            sm->chan_map_resends = 0; /* a new map: it may be re-sent again */
        }
        sm->chan_map_done_seq = sm->inflight_chan_map_seq;
        sm->chan_map_answered = true;
        if (unsupported) {
            sm->chan_map_unsupported = true;
            ok = true; /* an older S31: not a reject */
        }
    }
    if (!ok) {
        sm->config_rejects++;
        if (sm->inflight_in_push) {
            sm->push_rejects++;
        }
    }
    /* The link dropped (or re-handshook) while this was in flight: the push starts over. */
    if (sm->state != HUB_LINK_SM_CONFIGURING || sm->restart) {
        return;
    }
    if (sm->inflight_in_push && (!sm->push_active || sm->inflight.seq != sm->push_seq)) {
        return;
    }
    switch (what) {
        case HUB_LINK_SM_SEND_CHAN_MAP:
            if (sm->inflight_in_push) {
                sm->step = HUB_LINK_SM_STEP_BROADCASTS;
            } else {
                sm->state = HUB_LINK_SM_READY; /* a map alone: the profile stays applied */
            }
            break;
        case HUB_LINK_SM_SEND_BROADCAST:
            sm->bcast_left &= ~(1u << sm->inflight.bcast);
            if (sm->bcast_left == 0) {
                sm->step = HUB_LINK_SM_STEP_INPUT;
            }
            break;
        case HUB_LINK_SM_SEND_INPUT:
            sm->step = HUB_LINK_SM_STEP_MODE;
            break;
        case HUB_LINK_SM_SEND_MODE:
            sm->step = HUB_LINK_SM_STEP_START;
            break;
        case HUB_LINK_SM_SEND_START:
        case HUB_LINK_SM_SEND_STOP:
            if (sm->inflight_in_push) {
                sm->applied_seq = sm->push_seq;
                sm->applied_rejects = sm->push_rejects;
                sm->push_active = false;
                sm->push_applied_since_up = true;
                if (sm->tdm_pause_armed) {
                    sm->tdm_pause_armed = false;
                    sm->tdm_pause_due = true;
                }
            }
            sm->state = HUB_LINK_SM_READY;
            break;
        case HUB_LINK_SM_SEND_NONE:
        case HUB_LINK_SM_SEND_HELLO:
            break;
    }
}

void hub_link_sm_ack(hub_link_sm_t *sm, bool ok)
{
    answered(sm, ok, false);
}

void hub_link_sm_ack_unsupported(hub_link_sm_t *sm)
{
    answered(sm, false, true);
}

static void retry_later(hub_link_sm_t *sm, int64_t now_ms)
{
    if (!sm->awaiting) {
        return;
    }
    sm->awaiting = false; /* the step did not advance: the same request goes again */
    if (sm->state == HUB_LINK_SM_CONFIGURING) {
        sm->next_try_ms = now_ms + HUB_LINK_SM_RETRY_MS;
    }
}

void hub_link_sm_ack_failed(hub_link_sm_t *sm, int64_t now_ms)
{
    retry_later(sm, now_ms);
}

void hub_link_sm_send_failed(hub_link_sm_t *sm, int64_t now_ms)
{
    retry_later(sm, now_ms);
}

bool hub_link_sm_take_tdm_pause(hub_link_sm_t *sm)
{
    if (!sm->tdm_pause_due) {
        return false;
    }
    sm->tdm_pause_due = false;
    sm->tdm_pauses++;
    return true;
}

static void start_push(hub_link_sm_t *sm, const hub_link_sm_input_t *in)
{
    sm->state = HUB_LINK_SM_CONFIGURING;
    sm->push_seq = in->profile_seq;
    sm->push_active = true;
    sm->restart = false;
    sm->step = in->chan_map_seq != 0 && !sm->chan_map_unsupported ? HUB_LINK_SM_STEP_CHAN_MAP
                                                                   : HUB_LINK_SM_STEP_BROADCASTS;
    sm->bcast_left = in->bcast_mask;
    sm->push_rejects = 0;
    sm->next_try_ms = 0;
}

static int lowest_bit(uint32_t mask)
{
    for (int i = 0; i < 32; i++) {
        if (mask & (1u << i)) {
            return i;
        }
    }
    return -1;
}

/* READY: should the map go (alone) now? A new map, or a STATUS newer than the map's ACK that shows
 * another map in use with none pending (e.g. the S31 restarted its controller). */
static bool chan_map_due(hub_link_sm_t *sm, const hub_link_sm_input_t *in)
{
    if (in->chan_map_seq == 0 || sm->chan_map_unsupported) {
        return false;
    }
    if (in->chan_map_seq != sm->chan_map_done_seq) {
        return true;
    }
    if (!in->status_map_differs || in->status_seq == sm->chan_map_status_seq ||
        sm->chan_map_resends >= HUB_LINK_SM_CHAN_MAP_RESENDS || in->now_ms < sm->chan_map_next_ms) {
        return false;
    }
    sm->chan_map_resends++;
    sm->chan_map_next_ms = in->now_ms + HUB_LINK_SM_CHAN_MAP_RECHECK_MS;
    return true;
}

hub_link_sm_action_t hub_link_sm_poll(hub_link_sm_t *sm, const hub_link_sm_input_t *in)
{
    if (sm->chan_map_answered) {
        /* Events are fed before the poll, and STATUS counted before them: a STATUS sent after the ACK
         * may count as older (one check later), never the other way round. */
        sm->chan_map_answered = false;
        sm->chan_map_status_seq = in->status_seq;
    }
    if (sm->boot_expected && sm->boot_expected_ms < 0) {
        sm->boot_expected_ms = in->now_ms; /* the grace of the link-up boot event starts now */
    }
    switch (sm->state) {
        case HUB_LINK_SM_OFFLINE:
            return NOTHING;
        case HUB_LINK_SM_HANDSHAKE:
            if (in->now_ms < sm->next_try_ms) {
                return NOTHING;
            }
            sm->next_try_ms = in->now_ms + HUB_LINK_SM_HELLO_PERIOD_MS;
            return (hub_link_sm_action_t){HUB_LINK_SM_SEND_HELLO, -1, 0};
        case HUB_LINK_SM_READY:
            if (sm->awaiting) {
                return NOTHING;
            }
            if (in->profile_seq != sm->push_seq) {
                start_push(sm, in);
            } else if (chan_map_due(sm, in)) {
                sm->state = HUB_LINK_SM_CONFIGURING; /* the map only, before a START/STOP still due */
                sm->step = HUB_LINK_SM_STEP_CHAN_MAP;
                sm->next_try_ms = 0;
            } else if (in->on_air_seq != sm->on_air_done_seq) {
                sm->state = HUB_LINK_SM_CONFIGURING; /* START/STOP only; the profile stays applied */
                sm->step = HUB_LINK_SM_STEP_START;
                sm->next_try_ms = 0;
            } else {
                return NOTHING;
            }
            break;
        case HUB_LINK_SM_CONFIGURING:
            break;
    }

    if (sm->awaiting) {
        return NOTHING;
    }
    if (sm->restart || in->profile_seq != sm->push_seq) {
        start_push(sm, in);
    }
    if (in->now_ms < sm->next_try_ms || in->busy) {
        return NOTHING;
    }

    hub_link_sm_action_t a = {HUB_LINK_SM_SEND_NONE, -1, sm->push_seq};
    if (sm->step == HUB_LINK_SM_STEP_BROADCASTS) {
        a.bcast = lowest_bit(sm->bcast_left);
        if (a.bcast >= 0) {
            a.what = HUB_LINK_SM_SEND_BROADCAST;
        } else {
            sm->step = HUB_LINK_SM_STEP_INPUT; /* a board without broadcasts still gets input, mode, start */
        }
    }
    switch (sm->step) {
        case HUB_LINK_SM_STEP_BROADCASTS:
            break;
        case HUB_LINK_SM_STEP_CHAN_MAP:
            a.what = HUB_LINK_SM_SEND_CHAN_MAP;
            sm->inflight_chan_map_seq = in->chan_map_seq;
            break;
        case HUB_LINK_SM_STEP_INPUT:
            a.what = HUB_LINK_SM_SEND_INPUT;
            break;
        case HUB_LINK_SM_STEP_MODE:
            a.what = HUB_LINK_SM_SEND_MODE;
            break;
        case HUB_LINK_SM_STEP_START:
            a.what = in->want_on_air ? HUB_LINK_SM_SEND_START : HUB_LINK_SM_SEND_STOP;
            sm->inflight_on_air_seq = in->on_air_seq;
            break;
    }
    sm->awaiting = true;
    sm->inflight = a;
    sm->inflight_in_push = sm->push_active;
    return a;
}

size_t hub_link_sm_utf8_copy(char *dst, size_t cap, const char *src, size_t max_bytes)
{
    if (cap == 0) {
        return strlen(src);
    }
    if (max_bytes > cap - 1) {
        max_bytes = cap - 1;
    }
    const size_t len = strlen(src);
    size_t n = len;
    if (n > max_bytes) {
        n = max_bytes;
        /* src[n] is the first byte left out: when it is a continuation byte (10xxxxxx) the character it
         * belongs to starts before n and does not fit, so back up to its lead byte and drop it too. */
        while (n > 0 && ((uint8_t)src[n] & 0xC0u) == 0x80u) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
    return len - n;
}

uint32_t hub_link_sm_next_seq(uint32_t seq)
{
    return seq + 1u == 0u ? 1u : seq + 1u;
}

hub_link_sm_push_t hub_link_sm_push_state(bool linked, uint32_t applied_seq, uint32_t applied_rejects, uint32_t seq)
{
    if (seq == 0) {
        return HUB_LINK_SM_PUSH_WAITING;
    }
    if (applied_seq != 0 && applied_seq - seq < 0x80000000u) { /* applied_seq is seq or newer */
        return applied_rejects ? HUB_LINK_SM_PUSH_REJECTED : HUB_LINK_SM_PUSH_DONE;
    }
    return linked ? HUB_LINK_SM_PUSH_SENDING : HUB_LINK_SM_PUSH_WAITING;
}

const char *hub_link_sm_push_name(hub_link_sm_push_t s)
{
    switch (s) {
        case HUB_LINK_SM_PUSH_WAITING:
            return "waiting";
        case HUB_LINK_SM_PUSH_SENDING:
            return "sending";
        case HUB_LINK_SM_PUSH_DONE:
            return "done";
        case HUB_LINK_SM_PUSH_REJECTED:
            return "rejected";
    }
    return "?";
}

const char *hub_link_sm_send_name(hub_link_sm_send_t s)
{
    switch (s) {
        case HUB_LINK_SM_SEND_NONE:
            return "nothing";
        case HUB_LINK_SM_SEND_HELLO:
            return "HELLO";
        case HUB_LINK_SM_SEND_BROADCAST:
            return "SET_BROADCAST";
        case HUB_LINK_SM_SEND_INPUT:
            return "SET_INPUT";
        case HUB_LINK_SM_SEND_MODE:
            return "SET_MODE";
        case HUB_LINK_SM_SEND_START:
            return "START";
        case HUB_LINK_SM_SEND_STOP:
            return "STOP";
        case HUB_LINK_SM_SEND_CHAN_MAP:
            return "SET_CHAN_MAP";
    }
    return "?";
}
