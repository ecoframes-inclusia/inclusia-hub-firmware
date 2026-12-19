/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_api - see console_api.h. Field names, messages and confirmation texts follow
 * docs/control-api.md and its PC mock tools/api_sim/api_sim.py, so a front end sees the same answers
 * from the simulation, the cable and the LAN. The actions' checks, guards and texts are hub_ctl's
 * (hub_ctl_do()); here the fields are only parsed: numbers, 0/1 flags, broadcasts 1..4 as 0..3.
 */
#include "console_api.h"

#include <stdio.h>
#include <string.h>

#include "console_req.h"
#include "json_w.h"

#define ANSWER_PREFIX     "{\"status\":000,\"body\":"
#define ANSWER_PREFIX_LEN (sizeof ANSWER_PREFIX - 1)
_Static_assert(ANSWER_PREFIX_LEN + 1 == CONSOLE_ANSWER_OVERHEAD, "answer overhead");

#define API_PREFIX      "/api/v1/"
#define ACTION_PREFIX   "/api/v1/action/"
#define PROFILES_PREFIX "/api/v1/profiles/"

#define NAME_MSG   "File name: 1-32 letters, digits, - or _, ending in .ini."
#define NO_LIBRARY "This hub has no profile library."

const hub_api_who_t CONSOLE_WHO_CABLE = {.from = HUB_API_FROM_CABLE, .client = "hubctl", .addr = NULL};

typedef struct {
    const console_hub_t *hub;
    const hub_api_who_t *who;
    console_snapshot_t *snap;
    bool have_snap;
    const console_req_t *req;
    json_w_t *w;
    const char *code; /* the answer's error code, "OK" on success (for the journal) */
    char *out;        /* the whole answer's buffer (w writes its body) */
    size_t cap;
    const console_sink_t *sink; /* console_api_answer_to(): where a log answer goes in pieces */
    const console_body_sink_t *body; /* console_api_answer_body_to(): the body alone, text as text */
    bool sent;                  /* the answer went to the sink already */
} ctx_t;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

static const console_snapshot_t *snap(ctx_t *c)
{
    if (!c->have_snap) {
        c->hub->snapshot(c->snap);
        c->have_snap = true;
    }
    return c->snap;
}

static const char *form(const ctx_t *c, const char *key)
{
    return console_req_field(c->req->form, c->req->n_form, key);
}

static bool confirmed(const ctx_t *c)
{
    const char *v = form(c, "confirm");
    return v != NULL && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0 ||
                         strcmp(v, "on") == 0);
}

/* A bounded copy of a fixed-size field that may lack its NUL. */
static const char *bounded(const char *src, size_t n, char *buf, size_t len)
{
    size_t k = 0;
    while (k < n && k + 1 < len && src[k] != '\0') {
        buf[k] = src[k];
        k++;
    }
    buf[k] = '\0';
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Answers                                                                    */
/* ------------------------------------------------------------------------- */

static void err_open(ctx_t *c, hub_api_err_t e, const char *msg)
{
    c->code = hub_api_err_name(e);
    json_w_obj_begin(c->w);
    json_w_kbool(c->w, "ok", false);
    json_w_kstr(c->w, "error", c->code);
    json_w_kstr(c->w, "message", msg);
}

static int err_close(ctx_t *c, hub_api_err_t e)
{
    json_w_obj_end(c->w);
    return hub_api_err_http(e);
}

static int answer_err(ctx_t *c, hub_api_err_t e, const char *msg)
{
    err_open(c, e, msg);
    return err_close(c, e);
}

static int answer_bad_arg(ctx_t *c, const char *field, const char *msg)
{
    err_open(c, HUB_API_ERR_BAD_ARG, msg);
    json_w_kstr(c->w, "field", field);
    return err_close(c, HUB_API_ERR_BAD_ARG);
}

static int unknown(ctx_t *c, const char *what)
{
    char msg[96];
    snprintf(msg, sizeof msg, "Unknown request %s.", what);
    return answer_err(c, HUB_API_ERR_NOT_FOUND, msg);
}

/* ["audio", "bcast"]: the names of the impact bits, in bit order. */
static void write_impact(json_w_t *w, const char *key, unsigned impact)
{
    static const unsigned BITS[] = {HUB_API_IMPACT_LIVE, HUB_API_IMPACT_AUDIO, HUB_API_IMPACT_BCAST,
                                    HUB_API_IMPACT_ALL, HUB_API_IMPACT_MCAST, HUB_API_IMPACT_SYNC,
                                    HUB_API_IMPACT_PHONE, HUB_API_IMPACT_ENCODE};
    json_w_key(w, key);
    json_w_arr_begin(w);
    for (size_t k = 0; k < sizeof BITS / sizeof BITS[0]; k++) {
        if (impact & BITS[k]) {
            char name[16];
            json_w_str(w, hub_api_impact_names(BITS[k], name, sizeof name));
        }
    }
    json_w_arr_end(w);
}

static void write_route(json_w_t *w, const char *key, hub_api_route_t r)
{
    json_w_key(w, key);
    json_w_obj_begin(w);
    json_w_kint(w, "ch", r.ch);
    json_w_kint(w, "ch2", r.ch2);
    json_w_obj_end(w);
}

/* "phone_changes": [1, 3]: the phone-only streams a profile load changes (ADR-0019), only when some do. */
static void write_phone_changes(json_w_t *w, unsigned phones)
{
    if (phones == 0) {
        return;
    }
    json_w_key(w, "phone_changes");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) { /* 1..12 since 2026-10-07 */
        if ((phones >> i) & 1u) {
            json_w_int(w, i + 1);
        }
    }
    json_w_arr_end(w);
}

static bool profile_load(hub_api_cmd_t cmd)
{
    return cmd == HUB_API_CMD_RELOAD_PROFILE || cmd == HUB_API_CMD_PROFILE_APPLY;
}

/* "rule": a reload or apply taken in show mode, "names" or "plan" (ADR-0025; control-api.md "The plan rule in
 * show mode"), after phone_changes; nothing outside show mode. */
static void write_taken_rule(json_w_t *w, const char *rule)
{
    if (rule != NULL && rule[0] != '\0') {
        json_w_kstr(w, "rule", rule);
    }
}

/* "" when the way takes no address of its own (a DHCP server decides, or there is no network). */
static const char *plan_addr(uint32_t addr, const hub_api_net_plan_t *p, char *buf, size_t len)
{
    if (p->mode == HUB_API_NET_OFF || p->mode == HUB_API_NET_DHCP) {
        buf[0] = '\0';
        return buf;
    }
    return hub_api_ipv4_text(addr, buf, len);
}

/* The five keys of hub_address's answer, restart's next_start and status.network.next_start (control-api.md "The
 * change: hub_address"): mode, address, netmask, gateway, dhcp_wait. */
static void write_net_plan(json_w_t *w, const hub_api_net_plan_t *p)
{
    char buf[16];
    json_w_kstr(w, "mode", hub_api_net_mode_name((hub_api_net_mode_t)p->mode));
    json_w_kstr(w, "address", plan_addr(p->ip, p, buf, sizeof buf));
    json_w_kstr(w, "netmask", plan_addr(p->netmask, p, buf, sizeof buf));
    json_w_kstr(w, "gateway", plan_addr(p->gw, p, buf, sizeof buf));
    json_w_kint(w, "dhcp_wait", p->dhcp_wait_s);
}

/* The answer to an action from what hub_ctl did (docs/control-api.md "Actions", "Errors"). */
static int answer_result(ctx_t *c, const hub_api_req_t *rq, const console_result_t *r)
{
    if (r->err != HUB_API_OK) {
        err_open(c, r->err, r->message[0] != '\0' ? r->message : hub_api_err_text(r->err));
        if (r->err == HUB_API_ERR_BAD_ARG && r->field != NULL) {
            json_w_kstr(c->w, "field", r->field);
        } else if (r->err == HUB_API_ERR_CONFIRM_REQUIRED) {
            json_w_kstr(c->w, "confirm_text", r->confirm_text);
            if (profile_load(rq->cmd)) {
                write_impact(c->w, "impact", r->impact);
                json_w_key(c->w, "restarts");
                json_w_arr_begin(c->w);
                for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
                    if ((r->restarts >> i) & 1u) {
                        json_w_int(c->w, i + 1);
                    }
                }
                json_w_arr_end(c->w);
                write_phone_changes(c->w, r->phone_changes);
                write_taken_rule(c->w, r->show_rule);
            }
        } else if (r->err == HUB_API_ERR_SHOW_MODE && r->show_rule != NULL && r->show_rule[0] != '\0') {
            json_w_kstr(c->w, "rule", r->show_rule); /* U16: which names-between-films rule refused */
        } else if (r->err == HUB_API_ERR_FILM_PLAYING && r->show_rule != NULL && r->show_rule[0] != '\0') {
            json_w_kstr(c->w, "rule", r->show_rule); /* hub_address, restart: "film" or "sound" (2026-10-26) */
        } else if (r->err == HUB_API_ERR_INVALID) {
            json_w_kint(c->w, "line", r->line);
        } else if (r->err == HUB_API_ERR_BUSY && rq->cmd == HUB_API_CMD_NOW_PLAYING) {
            json_w_kint(c->w, "retry_after_ms", r->retry_after_ms); /* not repeated: the next report replaces it */
        }
        return err_close(c, r->err);
    }

    json_w_obj_begin(c->w);
    json_w_kbool(c->w, "ok", true);
    if (r->pending_id != 0) {
        /* Accepted, not done: it waits for a tap on the hub (control-api.md "Hub confirmation"). */
        c->have_snap = false;
        const console_pending_t *p = &snap(c)->pending;
        const bool known = p->id == r->pending_id;
        json_w_key(c->w, "pending");
        json_w_obj_begin(c->w);
        json_w_kint(c->w, "id", r->pending_id);
        json_w_kstr(c->w, "action", hub_api_cmd_name(known ? p->cmd : rq->cmd));
        json_w_kstr(c->w, "what", known ? p->what : "");
        json_w_kint(c->w, "expires_ms", known ? p->expires_ms : 0);
        json_w_obj_end(c->w);
        json_w_obj_end(c->w);
        c->code = "PENDING";
        return 202;
    }
    switch (rq->cmd) {
        case HUB_API_CMD_ROUTE:
        case HUB_API_CMD_SUGGESTION_APPLY:
            write_route(c->w, "route", r->route);
            break;
        case HUB_API_CMD_RELOAD_PROFILE:
        case HUB_API_CMD_PROFILE_APPLY:
            write_impact(c->w, "impact", r->impact);
            if (r->apply_id != 0) {
                json_w_kint(c->w, "apply", r->apply_id);
            } else {
                json_w_knull(c->w, "apply");
            }
            write_phone_changes(c->w, r->phone_changes);
            write_taken_rule(c->w, r->show_rule);
            break;
        case HUB_API_CMD_PROFILE_SAVE:
            json_w_kint(c->w, "bytes", r->bytes);
            break;
        case HUB_API_CMD_AURACAST_LATENCY: /* the Auracast chain (2026-10-24) */
            json_w_kint(c->w, "latency_us", r->latency_us);
            json_w_kstr(c->w, "source", hub_api_path_source_name(r->latency_source));
            json_w_kbool(c->w, "stored", r->stored);
            break;
        case HUB_API_CMD_CHAN_MAP:
            json_w_kint(c->w, "channels", r->channels);
            json_w_kbool(c->w, "crowded", r->crowded);
            json_w_kbool(c->w, "stored", r->stored);
            break;
        case HUB_API_CMD_HUB_ADDRESS: { /* the hub's address and restart (2026-10-26) */
            char text[224];
            write_net_plan(c->w, &r->hub_addr);
            json_w_kstr(c->w, "applies", "next_start");
            json_w_kstr(c->w, "text", hub_api_hub_addr_saved_text(&r->hub_addr, text, sizeof text));
            break;
        }
        case HUB_API_CMD_RESTART: {
            char text[48];
            json_w_kint(c->w, "restart_in_ms", r->restart_in_ms);
            json_w_key(c->w, "next_start");
            json_w_obj_begin(c->w);
            write_net_plan(c->w, &r->hub_addr);
            json_w_obj_end(c->w);
            json_w_kstr(c->w, "text", hub_api_restart_text(r->restart_in_ms, text, sizeof text));
            break;
        }
        case HUB_API_CMD_CAPTION_UPLOAD: /* captions on phones (2026-10-29): a chunk, or the completed list */
            json_w_kbool(c->w, "complete", r->cc_complete);
            if (r->cc_complete) {
                char lang[sizeof r->cc_lang + 1];
                json_w_kint(c->w, "session", r->cc_session);
                json_w_kint(c->w, "film", r->cc_film);
                json_w_kstr(c->w, "lang", bounded(r->cc_lang, sizeof r->cc_lang, lang, sizeof lang));
                json_w_kstr(c->w, "kind", hub_api_cc_kind_name(r->cc_kind));
                json_w_kint(c->w, "cues", r->cc_cues);
                json_w_kint(c->w, "pieces", r->cc_pieces);
            } else {
                json_w_kint(c->w, "received", r->cc_received);
            }
            break;
        case HUB_API_CMD_CAPTION_LIVE:
            json_w_kint(c->w, "id", r->cc_live_id);
            break;
        default:
            break;
    }
    json_w_obj_end(c->w);
    c->code = "OK";
    return 200;
}

/* ------------------------------------------------------------------------- */
/* Fields: parsed here, checked by hub_ctl                                     */
/* ------------------------------------------------------------------------- */

/* 0 with *out set, or the status of the BAD_ARG answer already written. Missing: *dflt if given. */
static int int_field(ctx_t *c, const char *key, const int *dflt, int *out)
{
    const char *v = form(c, key);
    char msg[64];
    if (v == NULL || v[0] == '\0') {
        if (dflt != NULL) {
            *out = *dflt;
            return 0;
        }
        snprintf(msg, sizeof msg, "%s missing", key);
        return answer_bad_arg(c, key, msg);
    }
    if (!console_req_int(v, out)) {
        snprintf(msg, sizeof msg, "%s: an integer", key);
        return answer_bad_arg(c, key, msg);
    }
    return 0;
}

static int flag_field(ctx_t *c, const char *key, bool *out)
{
    const char *v = form(c, key);
    if (v == NULL || (strcmp(v, "0") != 0 && strcmp(v, "1") != 0)) {
        char msg[48];
        snprintf(msg, sizeof msg, "%s: 0 or 1", key);
        return answer_bad_arg(c, key, msg);
    }
    *out = v[0] == '1';
    return 0;
}

/* Field `broadcast` 1..4 as a profile index 0..3. */
static int bcast_field(ctx_t *c, int *index)
{
    int n;
    const char *v = form(c, "broadcast");
    if (!console_req_int(v, &n) || n < 1 || n > SHOW_MAX_BROADCASTS) {
        return answer_bad_arg(c, "broadcast", "broadcast: 1..4");
    }
    *index = n - 1;
    return 0;
}

/* auracast_latency's `us`: a whole number 0..4294967295 (hub_ctl checks the range, hub_api_latency_ok()); anything
 * else, a missing field included, is refused with the range's sentence (control-api.md "The Auracast chain"). */
static int us_field(ctx_t *c, uint32_t *out)
{
    static const char RULE[] = "us: 0 (the estimate) or 20000..1000000";
    const char *v = form(c, "us");
    const size_t len = v != NULL ? strlen(v) : 0;
    uint64_t n = 0;
    if (len == 0 || len > 10) {
        return answer_bad_arg(c, "us", RULE);
    }
    for (size_t i = 0; i < len; i++) {
        if (v[i] < '0' || v[i] > '9') {
            return answer_bad_arg(c, "us", RULE);
        }
        n = n * 10u + (uint64_t)(v[i] - '0');
    }
    if (n > UINT32_MAX) {
        return answer_bad_arg(c, "us", RULE);
    }
    *out = (uint32_t)n;
    return 0;
}

/* pending_answer's `id`: a whole number 1..4294967295; anything else, a missing field included, is refused with the
 * range's sentence (control-api.md "The panel"). */
static int pending_id_field(ctx_t *c, uint32_t *out)
{
    static const char RULE[] = "id: 1..4294967295";
    const char *v = form(c, "id");
    const size_t len = v != NULL ? strlen(v) : 0;
    uint64_t n = 0;
    if (len == 0 || len > 10) {
        return answer_bad_arg(c, "id", RULE);
    }
    for (size_t i = 0; i < len; i++) {
        if (v[i] < '0' || v[i] > '9') {
            return answer_bad_arg(c, "id", RULE);
        }
        n = n * 10u + (uint64_t)(v[i] - '0');
    }
    if (n == 0 || n > UINT32_MAX) {
        return answer_bad_arg(c, "id", RULE);
    }
    *out = (uint32_t)n;
    return 0;
}

/* hub_api_np_parse()'s field lookup: the decoded form field, NULL when not sent. */
static const char *np_field(void *ctx, const char *key)
{
    return form((const ctx_t *)ctx, key);
}

/* now_playing's fields, checked by hub_api (the rules, the cut of the texts, the defaults) into the
 * scratch's report; fields it does not ask for are ignored (a newer player may send more). */
static int np_fields(ctx_t *c, hub_api_req_t *rq)
{
    const char *field = NULL;
    char msg[96];
    msg[0] = '\0';
    hub_api_np_report_t *rep = &c->snap->np_report;
    if (hub_api_np_parse(rep, np_field, c, &field, msg, sizeof msg) != HUB_API_OK) {
        return answer_bad_arg(c, field != NULL ? field : "state", msg[0] != '\0' ? msg : "now_playing: a bad field");
    }
    rq->np = rep;
    return 0;
}

/* A caption action's fields (control-api.md "Captions on phones"), checked by hub_api_cc_parse() into the scratch:
 * caption_upload's data (base64url) decoded into the scratch's cc_data, which rq->cc->data points at. */
static int cc_fields(ctx_t *c, hub_api_req_t *rq)
{
    const char *field = NULL;
    char msg[96];
    msg[0] = '\0';
    hub_api_cc_req_t *cc = &c->snap->cc_req;
    if (hub_api_cc_parse(rq->cmd, cc, c->snap->cc_data, sizeof c->snap->cc_data, np_field, c, &field, msg,
                         sizeof msg) != HUB_API_OK) {
        return answer_bad_arg(c, field != NULL ? field : "session", msg[0] != '\0' ? msg : "a bad field");
    }
    rq->cc = cc;
    return 0;
}

/* The action's fields into rq (hub_api_req_t's table): 0, or the status of the BAD_ARG answer. */
static int parse_fields(ctx_t *c, hub_api_req_t *rq)
{
    const int none = -1;
    int st = 0;
    rq->confirmed = confirmed(c);
    switch (rq->cmd) {
        case HUB_API_CMD_SHOW_MODE:
        case HUB_API_CMD_ROUTING_TEST:
            st = flag_field(c, "on", &rq->on);
            break;
        case HUB_API_CMD_MONITOR: {
            const char *b = form(c, "broadcast");
            rq->by_broadcast = b != NULL;
            if (b == NULL) {
                st = int_field(c, "channel", NULL, &rq->ch);
            } else if (b[0] == '\0' || strcmp(b, "-1") == 0) {
                rq->broadcast = -1;
            } else {
                st = bcast_field(c, &rq->broadcast);
            }
            break;
        }
        case HUB_API_CMD_MONITOR_VOLUME:
            st = int_field(c, "volume", NULL, &rq->volume);
            break;
        case HUB_API_CMD_ROUTE:
            st = bcast_field(c, &rq->broadcast);
            if (st == 0) {
                st = int_field(c, "ch", NULL, &rq->ch);
            }
            if (st == 0) {
                st = int_field(c, "ch2", &none, &rq->ch2);
            }
            if (rq->ch < 0) {
                rq->ch2 = -1; /* silence: ch2 is ignored */
            }
            break;
        case HUB_API_CMD_ROUTE_RESET: {
            const char *which = form(c, "broadcast");
            if (which != NULL && strcmp(which, "all") == 0) {
                rq->broadcast = -1;
            } else {
                st = bcast_field(c, &rq->broadcast);
            }
            break;
        }
        case HUB_API_CMD_SUGGESTION_APPLY:
        case HUB_API_CMD_SUGGESTION_DISMISS:
            st = bcast_field(c, &rq->broadcast);
            break;
        case HUB_API_CMD_PROFILE_SAVE:
            rq->name = form(c, "name");
            rq->text = form(c, "text");
            rq->text_len = rq->text != NULL ? strlen(rq->text) : 0;
            break;
        case HUB_API_CMD_PROFILE_APPLY:
        case HUB_API_CMD_PROFILE_DELETE:
            rq->name = form(c, "name");
            break;
        case HUB_API_CMD_NOW_PLAYING:
            st = np_fields(c, rq);
            break;
        case HUB_API_CMD_CAPTION_UPLOAD: /* captions on phones (ADR-0026, 2026-10-29) */
        case HUB_API_CMD_CAPTION_DELETE:
        case HUB_API_CMD_CAPTION_LIVE:
            st = cc_fields(c, rq);
            break;
        case HUB_API_CMD_AURACAST_LATENCY: /* the Auracast chain (2026-10-24) */
            st = us_field(c, &rq->us);
            break;
        case HUB_API_CMD_CHAN_MAP: /* avoid_wifi as sent, checked by hub_ctl (hub_api_chan_map_set()) */
            rq->list = form(c, "avoid_wifi");
            if (rq->list == NULL) {
                rq->list = ""; /* missing = none avoided */
            }
            break;
        case HUB_API_CMD_HUB_ADDRESS: /* as sent, NULL when absent: hub_ctl checks them (hub_api_hub_addr_parse()) */
            rq->address = form(c, "address");
            rq->netmask = form(c, "netmask");
            rq->gateway = form(c, "gateway");
            rq->dhcp = form(c, "dhcp");
            rq->dhcp_wait = form(c, "dhcp_wait");
            rq->clear = form(c, "clear");
            break;
        case HUB_API_CMD_PENDING_ANSWER: /* ADR-0041: confirm is required here: a missing one must not decline */
            st = pending_id_field(c, &rq->pending_id);
            if (st == 0) {
                st = flag_field(c, "confirm", &rq->confirmed);
            }
            break;
        default: /* start, stop, reload_profile: confirm only */
            break;
    }
    return st;
}

/* ------------------------------------------------------------------------- */
/* Actions without hub->act: the per-action members (fakes of 2026-09-27)      */
/* ------------------------------------------------------------------------- */

static void act_without_hub_ctl(ctx_t *c, const hub_api_req_t *rq, console_result_t *res)
{
    const console_hub_t *h = c->hub;
    hub_api_err_t e = HUB_API_ERR_NOT_SUPPORTED;
    switch (rq->cmd) {
        case HUB_API_CMD_START:
        case HUB_API_CMD_STOP:
            if (h->set_on_air != NULL) {
                e = h->set_on_air(rq->cmd == HUB_API_CMD_START);
            }
            break;
        case HUB_API_CMD_SHOW_MODE:
            if (h->set_show_mode != NULL) {
                e = h->set_show_mode(rq->on);
            }
            break;
        case HUB_API_CMD_ROUTING_TEST:
            if (h->routing_test != NULL) {
                e = h->routing_test(rq->on);
            }
            break;
        case HUB_API_CMD_MONITOR:
            if (rq->by_broadcast && h->monitor_select_broadcast != NULL) {
                e = h->monitor_select_broadcast(rq->broadcast);
            } else if (!rq->by_broadcast && h->monitor_select != NULL) {
                e = h->monitor_select(rq->ch);
            }
            break;
        case HUB_API_CMD_MONITOR_VOLUME:
            if (h->monitor_set_volume != NULL) {
                e = h->monitor_set_volume(rq->volume);
            }
            break;
        case HUB_API_CMD_ROUTE:
            if (h->set_route != NULL) {
                e = h->set_route(rq->broadcast, rq->ch, rq->ch2, rq->confirmed);
                res->route = (hub_api_route_t){.ch = (int8_t)rq->ch, .ch2 = (int8_t)rq->ch2};
            }
            break;
        case HUB_API_CMD_ROUTE_RESET:
            if (h->reset_routes != NULL) {
                e = h->reset_routes(rq->broadcast, rq->confirmed);
            }
            break;
        case HUB_API_CMD_SUGGESTION_APPLY:
            if (h->apply_suggestion != NULL) {
                const hub_api_finding_t f = snap(c)->finding[rq->broadcast];
                e = h->apply_suggestion(rq->broadcast, rq->confirmed);
                res->route = (hub_api_route_t){.ch = f.sug_ch, .ch2 = f.sug_ch < 0 ? -1 : f.sug_ch2};
            }
            break;
        case HUB_API_CMD_SUGGESTION_DISMISS:
            if (h->dismiss_finding != NULL) {
                e = h->dismiss_finding(rq->broadcast);
            }
            break;
        case HUB_API_CMD_RELOAD_PROFILE:
            if (h->reload != NULL) {
                e = h->reload(rq->confirmed, res->message, sizeof res->message);
                if (e == HUB_API_ERR_CONFIRM_REQUIRED) {
                    snprintf(res->confirm_text, sizeof res->confirm_text, "%s", res->message);
                    res->message[0] = '\0';
                }
            }
            break;
        default: /* the profile library, now_playing: hub_ctl's */
            break;
    }
    res->err = e;
    if (e == HUB_API_ERR_NOT_SUPPORTED && res->message[0] == '\0' && rq->cmd >= HUB_API_CMD_PROFILE_APPLY &&
        rq->cmd <= HUB_API_CMD_PROFILE_DELETE) {
        snprintf(res->message, sizeof res->message, "%s", NO_LIBRARY);
    }
}

/* ------------------------------------------------------------------------- */
/* The log: hub_logtap's reading side through the hub                          */
/* ------------------------------------------------------------------------- */

/* One line at its longest with every byte escaped (6 bytes each): the room a piece keeps free. */
#define LOG_PIECE_MAX (HUB_LOGTAP_TEXT_MAX * 6 + 64)
_Static_assert(LOG_PIECE_MAX + 128 <= CONSOLE_STREAM_MIN, "a log line fits console_api_answer_to()'s buffer");
#define LEFT_OUT_MAX 96 /* log.txt's "# N earlier line(s) left out ..." line, escaped */

static bool has_log(const console_hub_t *h)
{
    return h->log_started != NULL && h->log_end_seq != NULL && h->log_tail_seq != NULL && h->log_read != NULL &&
           h->log_started();
}

/* The next line before `end` (docs/storage.md "Log tap": lines taken while answering stay out). */
static bool next_line(const console_hub_t *h, uint32_t *cur, uint32_t end, hub_logtap_line_t *l)
{
    return *cur < end && h->log_read(cur, l) && l->seq < end;
}

/* GET /log's {"lines": [ and /log.txt's opening quote; log_close() closes them. */
static void log_open(json_w_t *w, bool text)
{
    if (text) {
        json_w_str_begin(w);
    } else {
        json_w_obj_begin(w);
        json_w_key(w, "lines");
        json_w_arr_begin(w);
    }
}

static void log_close(json_w_t *w, bool text)
{
    if (text) {
        json_w_str_end(w);
    } else {
        json_w_arr_end(w);
        json_w_obj_end(w);
    }
}

/* One line: an element of GET /log's lines, or its text (hub_logtap_line_text()) in log.txt's string. */
static void write_log_line(json_w_t *w, const hub_logtap_line_t *l, bool text)
{
    if (text) {
        char buf[HUB_LOGTAP_TEXT_MAX];
        const size_t n = hub_logtap_line_text(l, buf, sizeof buf);
        json_w_str_part(w, buf, n);
        return;
    }
    const char level[2] = {l->level, '\0'};
    json_w_obj_begin(w);
    json_w_kint(w, "ms", l->ms);
    json_w_kstr(w, "level", level);
    json_w_kstr(w, "tag", l->tag);
    json_w_kstr(w, "msg", l->msg);
    json_w_obj_end(w);
}

/* Bytes the line adds to w (its comma included), measured in w's free space; room + 1 if it does not fit. */
static size_t log_line_size(const json_w_t *w, const hub_logtap_line_t *l, bool text)
{
    const size_t room = json_w_room(w);
    json_w_t t;
    json_w_init(&t, w->buf + w->len, w->cap - w->len);
    write_log_line(&t, l, text);
    return t.overflow ? room + 1 : t.len + (text ? 0 : 1);
}

/* console_api_answer_to(): the whole answer to the sink, one piece whenever the buffer is nearly full. */
static bool send_piece(ctx_t *c, json_w_t *w)
{
    const bool ok = c->sink->write(c->sink->arg, w->buf, w->len);
    json_w_restart(w);
    return ok;
}

static int stream_log(ctx_t *c, uint32_t start, bool text)
{
    const console_hub_t *h = c->hub;
    const bool line = c->body == NULL; /* the cable's line, {"status":200,"body":...}, as answer() writes it */
    json_w_t w;
    json_w_init(&w, c->out, c->cap);
    if (line) {
        json_w_obj_begin(&w);
        json_w_kint(&w, "status", 200);
        json_w_key(&w, "body");
    }
    log_open(&w, text);
    const uint32_t end = h->log_end_seq();
    uint32_t cur = start;
    hub_logtap_line_t l;
    bool reader = true;
    while (next_line(h, &cur, end, &l)) {
        if (json_w_room(&w) < LOG_PIECE_MAX && !(reader = send_piece(c, &w))) {
            break; /* nobody reads: stop reading the log */
        }
        write_log_line(&w, &l, text);
    }
    if (reader) {
        log_close(&w, text);
        if (line) {
            json_w_obj_end(&w);
        }
        send_piece(c, &w);
    }
    return 200;
}

/* console_api_answer_body_to(), /log.txt: the lines as hub_logtap's text, not a JSON string. */
static int stream_log_text(ctx_t *c)
{
    const console_hub_t *h = c->hub;
    const uint32_t end = h->log_end_seq();
    uint32_t cur = 0;
    hub_logtap_line_t l;
    size_t len = 0;
    bool reader = true;
    while (reader && next_line(h, &cur, end, &l)) {
        if (c->cap - len < HUB_LOGTAP_TEXT_MAX) {
            reader = c->sink->write(c->sink->arg, c->out, len);
            len = 0;
        }
        if (reader) {
            len += hub_logtap_line_text(&l, c->out + len, c->cap - len);
        }
    }
    if (reader && len > 0) {
        (void)c->sink->write(c->sink->arg, c->out, len);
    }
    return 200;
}

/* console_api_answer_as(): the newest lines from `start` that fit the buffer, oldest first. The first
 * pass adds up the sizes, the second skips the oldest lines until the rest fits. */
static int fit_log(ctx_t *c, uint32_t start, bool text)
{
    const console_hub_t *h = c->hub;
    json_w_t *w = c->w;
    log_open(w, text);
    const size_t room = json_w_room(w);
    const size_t budget = room > LEFT_OUT_MAX + 2 ? room - LEFT_OUT_MAX - 2 : 0; /* 2: "]}" */
    const uint32_t end = h->log_end_seq();
    hub_logtap_line_t l;
    size_t total = 0;
    uint32_t cur = start;
    while (next_line(h, &cur, end, &l)) {
        total += log_line_size(w, &l, text);
    }
    uint32_t left_out = 0;
    cur = start;
    while (next_line(h, &cur, end, &l)) {
        const size_t n = log_line_size(w, &l, text);
        if (total > budget) { /* lines dropped by the tap meanwhile only make the rest smaller */
            total = total > n ? total - n : 0;
            left_out++;
            continue;
        }
        if (left_out > 0 && text) {
            char note[LEFT_OUT_MAX];
            const int k = snprintf(note, sizeof note, "# %lu earlier line(s) left out: the answer is full\n",
                                   (unsigned long)left_out);
            json_w_str_part(w, note, k > 0 ? (size_t)k : 0);
            left_out = 0;
        }
        write_log_line(w, &l, text);
    }
    log_close(w, text);
    return 200;
}

/* GET /log?n= (the last n lines as JSON) and GET /log.txt (the whole boot as text). */
static int get_log(ctx_t *c, bool text)
{
    if (!has_log(c->hub)) {
        return answer_err(c, HUB_API_ERR_NOT_SUPPORTED,
                          "This hub keeps no copy of its log: read it on the serial console (Type-C UART).");
    }
    uint32_t start = 0;
    if (!text) {
        int n = HUB_LOGTAP_N_DEFAULT;
        const char *v = console_req_field(c->req->query, c->req->n_query, "n");
        if (v != NULL && (!console_req_int(v, &n) || n < 1 || n > HUB_LOGTAP_N_MAX)) {
            char msg[32];
            snprintf(msg, sizeof msg, "n: 1..%d", HUB_LOGTAP_N_MAX);
            return answer_bad_arg(c, "n", msg);
        }
        start = c->hub->log_tail_seq((uint32_t)n);
    }
    if (c->sink == NULL) {
        return fit_log(c, start, text);
    }
    c->sent = true;
    if (c->body != NULL && !c->body->begin(c->body->arg, 200, text)) {
        return 200; /* nobody reads */
    }
    return c->body != NULL && text ? stream_log_text(c) : stream_log(c, start, text);
}

/* ------------------------------------------------------------------------- */
/* Listeners: the phones' reports (ADR-0034), GET /listeners                   */
/* ------------------------------------------------------------------------- */

/* The most one stream's object and one phone's object take escaped (every field at its largest, the app's 15
 * characters as 2 bytes each), and what closes the answer: room kept free before each piece is written. */
#define LSN_STREAM_MAX 640
#define LSN_PHONE_MAX  640
#define LSN_TAIL_MAX   256
_Static_assert(LSN_PHONE_MAX + LSN_TAIL_MAX + 128 <= CONSOLE_STREAM_MIN, "a phone fits console_api_answer_to()'s buffer");

/* loss_pct and behind_ms of one phone or stream: one decimal (hub_api_lsn_pct()'s text), as a JSON number. */
static void write_pml(json_w_t *w, const char *key, uint16_t pml)
{
    json_w_kfixed(w, key, pml / 10.0, 1);
}

static void write_lsn_stream(json_w_t *w, const hub_api_lsn_answer_t *a, unsigned s)
{
    const hub_api_lsn_stream_t *st = &a->view.stream[s];
    char name[SHOW_BCAST_NAME_MAX];
    char id[9];
    json_w_obj_begin(w);
    json_w_kint(w, "stream", s);
    json_w_kstr(w, "name", s != 0 ? bounded(a->name[s], sizeof a->name[s], name, sizeof name) : "");
    json_w_kint(w, "phones", st->phones);
    json_w_kint(w, "direct", st->direct);
    json_w_kint(w, "multicast", st->multicast);
    json_w_kint(w, "left", st->left);
    json_w_kint(w, "silent", st->silent);
    if (st->phones == 0) { /* no playing phone: no figures */
        json_w_knull(w, "loss_pct");
        json_w_knull(w, "behind_ms");
    } else {
        json_w_key(w, "loss_pct");
        json_w_obj_begin(w);
        write_pml(w, "median", st->loss_median_pml);
        write_pml(w, "p95", st->loss_p95_pml);
        json_w_obj_end(w);
        json_w_key(w, "behind_ms");
        json_w_obj_begin(w);
        json_w_kint(w, "median", st->behind_median_ms);
        json_w_kint(w, "p95", st->behind_p95_ms);
        json_w_obj_end(w);
    }
    json_w_key(w, "worst");
    json_w_arr_begin(w);
    for (unsigned k = 0; k < st->worst_n && k < HUB_API_LSN_WORST; k++) {
        const hub_api_lsn_worst_t *x = &a->worst[s][k];
        json_w_obj_begin(w);
        json_w_kstr(w, "id", hub_api_lsn_id_hex(x->id, id));
        write_pml(w, "loss_pct", x->loss_pml);
        json_w_kint(w, "behind_ms", x->behind_ms);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    json_w_obj_end(w);
}

static void write_lsn_phone(json_w_t *w, const hub_api_lsn_phone_t *p, uint32_t now)
{
    char id[9], app[HUB_API_LSN_APP_MAX + 1], ppm[8];
    json_w_obj_begin(w);
    json_w_kstr(w, "id", hub_api_lsn_id_hex(p->id, id));
    json_w_kint(w, "stream", p->stream);
    json_w_kstr(w, "state", hub_api_lsn_state_name(hub_api_lsn_state(p, now)));
    json_w_kstr(w, "path", hub_api_lsn_path_name(p->path));
    json_w_kstr(w, "reason", hub_api_lsn_reason_name(p->reason));
    json_w_kint(w, "age_ms", p->last_ms <= now ? now - p->last_ms : 0u);
    json_w_kstr(w, "app", bounded(p->app, sizeof p->app, app, sizeof app));
    json_w_kint(w, "window_ms", p->window_ms);
    json_w_kint(w, "received", p->received);
    json_w_kint(w, "lost", p->lost);
    json_w_kint(w, "concealed", p->concealed);
    json_w_kint(w, "late", p->late);
    write_pml(w, "loss_pct", hub_api_lsn_loss_pml(p));
    json_w_kint(w, "behind_ms", p->behind_ms);
    json_w_kint(w, "output_ms", p->output_ms);
    json_w_kint(w, "delay_ms", p->delay_ms);
    json_w_kstr(w, "timing", hub_api_lsn_timing_name(p->timing));
    json_w_kstr(w, "clock", hub_api_lsn_clock_name(p->clock));
    if (hub_api_lsn_ppm(p->clock_ppm10, ppm)) { /* false: not measured yet */
        json_w_kfixed(w, "clock_ppm", p->clock_ppm10 / 10.0, 1);
    } else {
        json_w_knull(w, "clock_ppm");
    }
    json_w_kint(w, "frames", p->frames);
    json_w_kbool(w, "captions", p->captions);
    json_w_kbool(w, "voice", p->voice);
    json_w_kbool(w, "screen_off", p->screen_off);
    json_w_kint(w, "reports_lost", p->reports_lost);
    json_w_obj_end(w);
}

/* A piece goes to the sink when less than `need` bytes are free. False: nobody reads any more. Without a sink
 * (the answer goes into one buffer) there is nothing to do. */
static bool lsn_flush(ctx_t *c, json_w_t *w, size_t need)
{
    return c->sink == NULL || json_w_room(w) >= need || send_piece(c, w);
}

/* The object of control-api.md "Listeners". To a sink every phone of `a` is written, in pieces; into one buffer
 * the phones that fit with the closing, and `more` counts the rest. False: nobody reads any more. */
static bool write_listeners(ctx_t *c, json_w_t *w, const hub_api_lsn_answer_t *a)
{
    const hub_api_lsn_totals_t *t = &a->view.totals;
    json_w_obj_begin(w);
    json_w_kbool(w, "on", a->on);
    json_w_kint(w, "uptime_ms", a->uptime_ms);
    json_w_kint(w, "window_ms", HUB_API_LSN_WINDOW_MS);
    json_w_kint(w, "silent_ms", HUB_API_LSN_SILENT_MS);
    json_w_kint(w, "keep_ms", HUB_API_LSN_KEEP_MS);
    json_w_kint(w, "phones_max", HUB_API_LSN_PHONES_MAX);
    json_w_key(w, "totals");
    json_w_obj_begin(w);
    json_w_kint(w, "phones", t->phones);
    json_w_kint(w, "direct", t->direct);
    json_w_kint(w, "multicast", t->multicast);
    json_w_kint(w, "left", t->left);
    json_w_kint(w, "silent", t->silent);
    json_w_kint(w, "known", t->known);
    json_w_kint(w, "reports", t->reports);
    json_w_kint(w, "rejected", t->rejected);
    json_w_kint(w, "dropped", t->dropped);
    json_w_obj_end(w);
    json_w_key(w, "streams");
    json_w_arr_begin(w);
    if (a->on) { /* the shown streams 1..16, then 0 (a stream the hub does not send) */
        for (unsigned i = 1; i <= HUB_API_LSN_STREAMS; i++) {
            const unsigned s = i % HUB_API_LSN_STREAMS;
            if (!a->view.stream[s].shown) {
                continue;
            }
            if (!lsn_flush(c, w, LSN_STREAM_MAX)) {
                return false;
            }
            write_lsn_stream(w, a, s);
        }
    }
    json_w_arr_end(w);
    json_w_key(w, "phones");
    json_w_arr_begin(w);
    unsigned listed = 0;
    for (; listed < a->listed && listed < HUB_API_LSN_LIST_MAX; listed++) {
        if (c->sink != NULL) {
            if (!lsn_flush(c, w, LSN_PHONE_MAX)) {
                return false;
            }
        } else if (json_w_room(w) < LSN_PHONE_MAX + LSN_TAIL_MAX) {
            break; /* into one buffer: the rest is left out */
        }
        write_lsn_phone(w, &a->phone[listed], a->uptime_ms);
    }
    if (!lsn_flush(c, w, LSN_TAIL_MAX)) {
        return false;
    }
    json_w_arr_end(w);
    json_w_kint(w, "listed", listed);
    json_w_kint(w, "more", a->more + (a->listed - listed));
    json_w_kstr(w, "text", a->text);
    json_w_obj_end(w);
    return true;
}

/* GET /listeners[?stream=S][&n=N]: the query as hub_api_lsn_query() reads it, then hub->listeners; 404 as a hub of
 * before when the hub has no such member. */
static int get_listeners(ctx_t *c)
{
    if (c->hub->listeners == NULL) {
        return unknown(c, c->req->path);
    }
    int stream = 0;
    unsigned n = 0;
    const char *field = NULL, *msg = NULL;
    if (hub_api_lsn_query(console_req_field(c->req->query, c->req->n_query, "stream"),
                          console_req_field(c->req->query, c->req->n_query, "n"), &stream, &n, &field,
                          &msg) != HUB_API_OK) {
        return answer_bad_arg(c, field != NULL ? field : "stream", msg != NULL ? msg : HUB_API_LSN_STREAM_ARG_TEXT);
    }
    const hub_api_lsn_answer_t *a = &c->snap->lsn; /* the snapshot's scratch: a snapshot would overwrite it */
    const hub_api_err_t e = c->hub->listeners(stream, n, &c->snap->lsn);
    if (e != HUB_API_OK) {
        return answer_err(c, e, e == HUB_API_ERR_NOT_SUPPORTED ? HUB_API_LSN_OFF_BUILD_TEXT : hub_api_err_text(e));
    }
    if (c->sink == NULL) {
        write_listeners(c, c->w, a);
        return 200;
    }
    c->sent = true; /* to the sink, in pieces, as the log */
    if (c->body != NULL && !c->body->begin(c->body->arg, 200, false)) {
        return 200; /* nobody reads */
    }
    const bool line = c->body == NULL; /* the cable's line, {"status":200,"body":...} */
    json_w_t w;
    json_w_init(&w, c->out, c->cap);
    if (line) {
        json_w_obj_begin(&w);
        json_w_kint(&w, "status", 200);
        json_w_key(&w, "body");
    }
    if (write_listeners(c, &w, a)) {
        if (line) {
            json_w_obj_end(&w);
        }
        send_piece(c, &w);
    }
    return 200;
}

/* ------------------------------------------------------------------------- */
/* Reads: info and the status snapshot                                        */
/* ------------------------------------------------------------------------- */

/* The card's connector; a hub that does not say (a fake of before 2026-09-29) has the single-card
 * builds' port. */
static const char *usb_port(const console_snapshot_t *s)
{
    return s->usb_port != NULL ? s->usb_port : "USB-A port 1";
}

/* The line of the refused or the read hub_* key (control-api.md "The setting: info.venue"): SET -> hub_address's line,
 * INVALID with a line -> that line under the refused key's name, else 0. */
static int hub_addr_line_of(const hub_storage_venue_t *v, int key)
{
    if (v->hub_addr_src == HUB_STORAGE_VENUE_SET) {
        return key == HUB_STORAGE_HUB_KEY_ADDRESS ? v->hub_addr_line : 0;
    }
    if (v->hub_addr_src == HUB_STORAGE_VENUE_INVALID && v->hub_addr_line > 0) {
        return key == v->hub_addr_key ? v->hub_addr_line : 0;
    }
    return 0;
}

/* The five hub_* values at the end of info.venue: "" (0 for the wait) unless the setting is SET and taken. */
static void write_hub_addr_values(json_w_t *w, const hub_storage_venue_t *v)
{
    char buf[16];
    const bool set = v->hub_addr_src == HUB_STORAGE_VENUE_SET;
    json_w_kstr(w, hub_api_hub_addr_key(HUB_STORAGE_HUB_KEY_ADDRESS),
                set ? hub_api_ipv4_text(v->hub_ip, buf, sizeof buf) : "");
    json_w_kstr(w, hub_api_hub_addr_key(HUB_STORAGE_HUB_KEY_NETMASK),
                set ? hub_api_ipv4_text(v->hub_netmask, buf, sizeof buf) : "");
    json_w_kstr(w, hub_api_hub_addr_key(HUB_STORAGE_HUB_KEY_GATEWAY),
                set ? hub_api_ipv4_text(v->hub_gw, buf, sizeof buf) : "");
    json_w_kstr(w, hub_api_hub_addr_key(HUB_STORAGE_HUB_KEY_DHCP), set ? hub_api_hub_dhcp_name(v->hub_dhcp) : "");
    json_w_kint(w, hub_api_hub_addr_key(HUB_STORAGE_HUB_KEY_DHCP_WAIT), set ? v->hub_dhcp_wait_s : 0);
}

/* info.venue (control-api.md "Venue details"): the values as UTF-8, where each came from, its line. With `net` (the
 * hub's address, 2026-10-26) the five hub_* keys follow url in the values, source and line. */
static void write_venue(json_w_t *w, const hub_storage_venue_t *v, bool net)
{
    static const char *const DEFAULT[HUB_STORAGE_VENUE_FIELDS] = {
        [HUB_STORAGE_VENUE_WIFI_NAME] = HUB_STORAGE_VENUE_WIFI_DEFAULT,
        [HUB_STORAGE_VENUE_NAME] = HUB_STORAGE_VENUE_NAME_DEFAULT,
        [HUB_STORAGE_VENUE_URL] = HUB_STORAGE_VENUE_URL_DEFAULT,
    };
    const char *const value[HUB_STORAGE_VENUE_FIELDS] = {
        [HUB_STORAGE_VENUE_WIFI_NAME] = v->wifi_name,
        [HUB_STORAGE_VENUE_NAME] = v->name,
        [HUB_STORAGE_VENUE_URL] = v->url,
    };
    json_w_key(w, "venue");
    json_w_obj_begin(w);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        json_w_kstr(w, hub_api_venue_key(f), value[f][0] != '\0' ? value[f] : DEFAULT[f]);
    }
    if (net) {
        write_hub_addr_values(w, v);
    }
    json_w_key(w, "source");
    json_w_obj_begin(w);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        json_w_kstr(w, hub_api_venue_key(f), hub_api_venue_source_name(v->src[f]));
    }
    for (int k = 0; net && k < HUB_STORAGE_HUB_KEYS; k++) {
        json_w_kstr(w, hub_api_hub_addr_key(k), hub_api_venue_source_name(v->hub_addr_src));
    }
    json_w_obj_end(w);
    json_w_key(w, "line");
    json_w_obj_begin(w);
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        json_w_kint(w, hub_api_venue_key(f), v->line[f]);
    }
    for (int k = 0; net && k < HUB_STORAGE_HUB_KEYS; k++) {
        json_w_kint(w, hub_api_hub_addr_key(k), hub_addr_line_of(v, k));
    }
    json_w_obj_end(w);
    json_w_obj_end(w);
}

/* info.direct (control-api.md "Phones listening"): the direct-copies setting the hub works with, where
 * each value came from, its line. A snapshot that sets no cap or frames (a fake of before these
 * fields) reads as the build's defaults (CONFIG_HUB_MCAST_DIRECT_MAX_COPIES 250, _FRAMES 1). */
static void write_direct_setting(json_w_t *w, const hub_api_direct_setting_t *d)
{
    json_w_key(w, "direct");
    json_w_obj_begin(w);
    json_w_kbool(w, "on", d->on);
    json_w_kint(w, "max_copies", d->max_copies != 0 ? d->max_copies : 250);
    json_w_kint(w, "frames", d->frames != 0 ? d->frames : 1);
    json_w_key(w, "source");
    json_w_obj_begin(w);
    for (int k = 0; k < HUB_API_DIRECT_KEYS; k++) {
        json_w_kstr(w, hub_api_direct_key(k), hub_api_venue_source_name(d->src[k]));
    }
    json_w_obj_end(w);
    json_w_key(w, "line");
    json_w_obj_begin(w);
    for (int k = 0; k < HUB_API_DIRECT_KEYS; k++) {
        json_w_kint(w, hub_api_direct_key(k), d->line[k]);
    }
    json_w_obj_end(w);
    json_w_obj_end(w);
}

/* info.stereo, info.hub_id, info.line_out (control-api.md "Stereo, the hub's id and the line out"). */
static void write_stereo_info(json_w_t *w, const console_snapshot_t *s)
{
    char text[96];
    json_w_key(w, "stereo");
    json_w_obj_begin(w);
    json_w_kint(w, "phone_streams", s->stereo.cap.phone_streams);
    json_w_kint(w, "broadcasts", s->stereo.cap.broadcasts);
    json_w_kstr(w, "text", hub_api_stereo_text(&s->stereo.cap, text, sizeof text));
    json_w_obj_end(w);
    json_w_kstr(w, "hub_id", s->hub_id);
    json_w_key(w, "line_out");
    json_w_obj_begin(w);
    json_w_kbool(w, "present", s->line_info.present);
    json_w_kstr(w, "kind", hub_api_line_kind_name((hub_api_line_kind_t)s->line_info.kind));
    json_w_kint(w, "outputs", s->line_info.outputs);
    json_w_kstr(w, "chip", s->line_info.chip);
    json_w_kbool(w, "level", s->line_info.level);
    json_w_kstr(w, "text", hub_api_line_out_info_text(&s->line_info, text, sizeof text));
    json_w_obj_end(w);
}

static void write_info(json_w_t *w, const console_hub_t *hub, const console_snapshot_t *s)
{
    json_w_obj_begin(w);
    json_w_kint(w, "api", 1);
    json_w_kstr(w, "firmware", s->firmware);
    json_w_kbool(w, "simulated", false);
    json_w_kbool(w, "needs_pin", false); /* the cable: whoever holds it has the hub in hand */
    json_w_kbool(w, "pin_set", s->pin_set);
    json_w_kint(w, "usb_channels", s->usb_channels);
    json_w_kstr(w, "usb_card", s->usb_card);
    json_w_key(w, "features");
    json_w_obj_begin(w);
    json_w_kbool(w, "monitor_out", s->has_monitor_out);
    json_w_kbool(w, "monitor_broadcast", s->has_monitor_out);
    json_w_kbool(w, "multicast", s->has_multicast);
    json_w_kbool(w, "routing_check", true);
    json_w_kbool(w, "events", false); /* no stream on the cable: hubctl serve makes one */
    json_w_kbool(w, "profiles", hub->profile_list != NULL && hub->profile_read != NULL);
    json_w_kbool(w, "log", has_log(hub));
    if (s->plan_fields) {
        json_w_kbool(w, "show_plan", true); /* hub_ctl takes the film audio plan in show mode (ADR-0025) */
    }
    if (s->listeners_fields) {
        json_w_kbool(w, "listeners", s->listeners_supported); /* GET /api/v1/listeners answers (ADR-0034) */
    }
    if (s->chain_fields) { /* the Auracast chain's two actions (2026-10-24) */
        json_w_kbool(w, "auracast_latency", true);
        json_w_kbool(w, "chan_map", true);
    }
    if (s->encoder_fields && s->encoder_card) { /* ADR-0035: only when true (absent = false, contract_test's rule);
                                                   the card's code is in this firmware, not that a card is there */
        json_w_kbool(w, "encoder_card", true);
    }
    if (s->net_fields) { /* the hub's address and restart (2026-10-26): after chan_map and encoder_card */
        json_w_kbool(w, "hub_address", s->net_supported);
        json_w_kbool(w, "restart", true);
    }
    json_w_obj_end(w);
    json_w_kstr(w, "usb_port", usb_port(s));
    json_w_kbool(w, "usb_card_decided", !s->usb_card_provisional);
    write_venue(w, &s->venue, s->net_fields);
    json_w_kbool(w, "lan_open", s->lan_open); /* the hub's setting: the same on the cable and the LAN */
    write_direct_setting(w, &s->direct_setting);
    if (s->plan_fields) { /* ADR-0023: not secret; the key is GET /api/v1/laptop-input */
        const hub_api_laptop_input_t *li = &s->laptop_input;
        json_w_key(w, "laptop_input");
        json_w_obj_begin(w);
        json_w_kbool(w, "accepts", li->accepts);
        json_w_kint(w, "port", li->accepts ? li->port : 0);
        json_w_kint(w, "hub_encode_max", li->accepts ? li->hub_encode_max : 0);
        json_w_obj_end(w);
    }
    if (s->captions_fields) { /* ADR-0026 (2026-10-29): after laptop_input */
        json_w_key(w, "captions");
        json_w_obj_begin(w);
        json_w_kbool(w, "accepts", s->captions.accepts);
        json_w_kint(w, "sessions", HUB_API_CC_SESSIONS);
        json_w_kint(w, "list_max", HUB_API_CC_LIST_MAX);
        json_w_kint(w, "chunk_max", HUB_API_CC_CHUNK_MAX);
        json_w_kbool(w, "on_air", s->captions.on_air);
        if (s->ad_fields) { /* audio description lists (2026-10-29): the kinds a caption_upload takes */
            json_w_key(w, "kinds");
            json_w_arr_begin(w);
            json_w_str(w, hub_api_cc_kind_name(HUB_API_CC_SUBTITLES));
            json_w_str(w, hub_api_cc_kind_name(HUB_API_CC_SDH));
            if (s->captions.kind_ad) {
                json_w_str(w, hub_api_cc_kind_name(HUB_API_CC_AD));
            }
            json_w_arr_end(w);
        }
        json_w_obj_end(w);
    }
    if (s->stereo_fields) { /* ADR-0036 (2026-11-02): the very end, in this order */
        write_stereo_info(w, s);
    }
    json_w_obj_end(w);
}

static double dbfs(float v)
{
    if (!(v >= -120.0f)) { /* NaN, -inf, below the floor */
        return -120.0;
    }
    return v > 0.0f ? 0.0 : (double)v;
}

static void write_meter(json_w_t *w, const console_meter_t *m, bool silent)
{
    json_w_kfixed(w, "rms_dbfs", dbfs(m->rms_dbfs), 1);
    json_w_kfixed(w, "peak_dbfs", dbfs(m->peak_dbfs), 1);
    json_w_kfixed(w, "hold_dbfs", dbfs(m->hold_dbfs), 1);
    json_w_kint(w, "clips", m->clips);
    json_w_kbool(w, "clipping", m->clipping);
    json_w_kbool(w, "silent", silent);
}

static const char *slot_state_name(uint8_t st)
{
    switch (st) {
        case LINK_SLOT_STARTING:
            return "starting";
        case LINK_SLOT_ON_AIR:
            return "on_air";
        case LINK_SLOT_ERROR:
            return "error";
        default:
            return "off";
    }
}

static const char *air_of(const console_snapshot_t *s, int i)
{
    const show_broadcast_t *b = &s->profile.bcast[i];
    const int board = b->board - 'A';
    if (!b->enabled || board < 0 || board >= CONSOLE_LINKS) {
        return "off";
    }
    const console_tx_t *t = &s->tx[board];
    if (!t->link_up) {
        return "no_link"; /* it keeps broadcasting with its last settings (study p.36) */
    }
    if (!t->have_status || b->slot >= t->status.slot_count) {
        return "off";
    }
    return slot_state_name(t->status.slot[b->slot].state);
}

/* A version's role at the end of its object (2026-10-29, contract/p4-ctl-captions-ad): hub stream 1..16; roles NULL
 * (a fake of before) = none. */
static void write_role(json_w_t *w, const hub_api_roles_t *roles, int stream)
{
    if (roles != NULL) {
        json_w_kstr(w, "role", hub_api_role_name(roles->role[stream - 1]));
    }
}

/* A version's stereo and usb_channel_r (ADR-0036, 2026-11-02), before its role: true only for a pair the rule takes,
 * as hub_api_version_right() says; fields false (a fake of before) = neither. */
static void write_version_stereo(json_w_t *w, bool fields, bool stereo, int usb_channel, bool mix, int mix_with)
{
    if (fields) {
        const int right = hub_api_version_right(stereo, usb_channel, mix, mix_with);
        json_w_kbool(w, "stereo", right >= 0);
        json_w_kint(w, "usb_channel_r", right);
    }
}

/* The fields of [broadcast.N] as the profile has them (op-app's names are the INI keys). */
static void write_bcast_fields(json_w_t *w, const show_broadcast_t *b)
{
    const char board[2] = {b->board, '\0'};
    json_w_kbool(w, "enabled", b->enabled);
    json_w_kstr(w, "name", b->name);
    json_w_kstr(w, "lang", b->lang);
    json_w_kstr(w, "program_info", b->program_info);
    json_w_kstr(w, "preset", b->preset);
    json_w_kint(w, "rtn", b->rtn);
    json_w_kstr(w, "board", board);
    json_w_kint(w, "slot", b->slot);
    json_w_kint(w, "usb_channel", b->usb_channel);
    json_w_kbool(w, "mix", b->mix);
    json_w_kint(w, "mix_with", b->mix_with);
    json_w_kbool(w, "encrypted", b->encrypted);
}

static void write_broadcast(json_w_t *w, const console_snapshot_t *s, int i, const hub_api_route_t *prof)
{
    const show_broadcast_t *b = &s->profile.bcast[i];
    json_w_obj_begin(w);
    json_w_kint(w, "index", i + 1);
    write_bcast_fields(w, b);
    json_w_kint(w, "broadcast_id", b->broadcast_id);
    write_route(w, "route", s->route[i]);
    json_w_kbool(w, "route_live", b->enabled && !hub_api_route_same(s->route[i], prof[i]));
    json_w_kstr(w, "air", air_of(s, i));

    const int out = b->enabled ? hub_api_output_of(&s->profile, i) : -1;
    const console_meter_t none = {-120.0f, -120.0f, -120.0f, 0, false, false};
    const console_meter_t *m = out >= 0 && out < ROUTER_OUTPUTS ? &s->out[out] : &none;
    write_meter(w, m, b->enabled && s->usb_state == CONSOLE_USB_STREAMING && m->silent);

    const hub_api_finding_t *f = &s->finding[i];
    if (!b->enabled || f->kind == HUB_API_FINDING_NONE) {
        json_w_knull(w, "finding");
    } else {
        char text[224];
        json_w_key(w, "finding");
        json_w_obj_begin(w);
        json_w_kstr(w, "kind", hub_api_finding_kind_name(f->kind));
        json_w_kint(w, "ch", f->ch);
        json_w_kint(w, "ch2", f->ch2);
        if (f->other >= 0) {
            json_w_kint(w, "other", f->other + 1);
        } else {
            json_w_knull(w, "other");
        }
        if (f->sug_ch >= 0) {
            write_route(w, "suggest", (hub_api_route_t){.ch = f->sug_ch, .ch2 = f->sug_ch2});
        } else {
            json_w_knull(w, "suggest");
        }
        json_w_kbool(w, "dismissed", f->dismissed);
        json_w_kstr(w, "text", hub_api_finding_text(f, i, &s->profile, text, sizeof text));
        json_w_obj_end(w);
    }
    write_version_stereo(w, s->stereo_fields, b->stereo, b->usb_channel, b->mix, b->mix_with);
    if (s->stereo_fields) { /* false while it is not on air, whatever the getter holds (control-api.md) */
        json_w_kbool(w, "air_stereo", s->stereo.air_stereo[i] && strcmp(air_of(s, i), "on_air") == 0);
    }
    write_role(w, s->ad_fields ? &s->roles : NULL, i + 1);
    json_w_obj_end(w);
}

/* A transmitter's map as its STATUS reports it (transmitters[].status.chan_map; null while all zero: not reported). */
static void write_tx_chan_map(json_w_t *w, const link_status_t *st, const console_snapshot_t *s)
{
    _Static_assert(HUB_API_CHAN_MAP_LEN == LINK_CHAN_MAP_LEN, "one map size");
    static const uint8_t ZERO[LINK_CHAN_MAP_LEN];
    if (memcmp(st->chan_map, ZERO, sizeof ZERO) == 0) {
        json_w_knull(w, "chan_map");
        return;
    }
    char hex[HUB_API_CHAN_MAP_HEX];
    json_w_key(w, "chan_map");
    json_w_obj_begin(w);
    json_w_kstr(w, "map", hub_api_chan_map_hex(st->chan_map, hex));
    json_w_kint(w, "channels", hub_api_chan_map_count(st->chan_map));
    json_w_kbool(w, "pending", (st->chan_map_flags & LINK_CHAN_MAP_PENDING) != 0);
    json_w_kint(w, "hci", st->chan_map_hci);
    json_w_kbool(w, "venue", memcmp(st->chan_map, s->chan_map.map, LINK_CHAN_MAP_LEN) == 0);
    json_w_obj_end(w);
}

/* transmitters[].status.health[]: what the S31 receives on each broadcast slot (link_slot_health_t). */
static void write_tx_health(json_w_t *w, const link_status_t *st, int board, const console_snapshot_t *s)
{
    _Static_assert(HUB_API_HEALTH_SILENT == LINK_HEALTH_SILENT &&
                       HUB_API_HEALTH_DIGITAL_ZERO == LINK_HEALTH_DIGITAL_ZERO &&
                       HUB_API_HEALTH_CLIPPED == LINK_HEALTH_CLIPPED && HUB_API_HEALTH_NOT_FED == LINK_HEALTH_NOT_FED,
                   "hub_api's health flags are link_proto's");
    json_w_key(w, "health");
    json_w_arr_begin(w);
    for (unsigned k = 0; k < st->health_count && k < LINK_MAX_HEALTH; k++) {
        const link_slot_health_t *h = &st->health[k];
        const int b = hub_api_broadcast_at(&s->profile, (char)('A' + board), k);
        json_w_obj_begin(w);
        json_w_kint(w, "slot", k);
        if (b >= 0) {
            json_w_kint(w, "broadcast", b + 1);
        } else {
            json_w_knull(w, "broadcast");
        }
        if (h->source != LINK_HEALTH_SOURCE_NONE) {
            json_w_kint(w, "source", h->source);
        } else {
            json_w_knull(w, "source");
        }
        json_w_kstr(w, "input", hub_api_tx_input_name(h->input_state));
        json_w_kstr(w, "state", hub_api_tx_health_state_name(hub_api_tx_health_state(h->flags, h->input_state)));
        json_w_kfixed(w, "rms_dbfs", hub_api_dbfs_x10(h->rms_dbfs_x10), 1);
        json_w_kfixed(w, "peak_dbfs", hub_api_dbfs_x10(h->peak_dbfs_x10), 1);
        json_w_kbool(w, "silent", (h->flags & LINK_HEALTH_SILENT) != 0);
        json_w_kbool(w, "digital_zero", (h->flags & LINK_HEALTH_DIGITAL_ZERO) != 0);
        json_w_kbool(w, "clipping", (h->flags & LINK_HEALTH_CLIPPED) != 0);
        json_w_kbool(w, "not_fed", (h->flags & LINK_HEALTH_NOT_FED) != 0);
        json_w_kint(w, "clips", h->clips);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
}

static void write_transmitter(json_w_t *w, const console_tx_t *t, int i, const console_snapshot_t *s)
{
    static const char *const INPUT[] = {"no_clock", "locking", "locked"};
    char buf[LINK_EVENT_TEXT_LEN + 1];
    const char board[2] = {(char)('A' + i), '\0'};
    json_w_obj_begin(w);
    json_w_kstr(w, "board", board);
    json_w_kstr(w, "state", t->state != NULL ? t->state : "offline");
    json_w_kbool(w, "link_up", t->link_up);
    json_w_kbool(w, "version_mismatch", t->version_mismatch);
    json_w_kint(w, "link_downs", t->link_downs);
    json_w_kint(w, "retransmits", t->retransmits);
    json_w_kint(w, "rejected", t->rejected);
    if (t->have_info) {
        const link_hello_ack_t *h = &t->info;
        static const char *const ROLE[] = {"A", "B", "M"};
        json_w_key(w, "info");
        json_w_obj_begin(w);
        json_w_kstr(w, "fw", bounded(h->fw_version, sizeof h->fw_version, buf, sizeof buf));
        json_w_kstr(w, "role", h->board_role < 3 ? ROLE[h->board_role] : "?");
        snprintf(buf, sizeof buf, "v%u.%u", (unsigned)h->chip_rev_major, (unsigned)h->chip_rev_minor);
        json_w_kstr(w, "chip", buf);
        snprintf(buf, sizeof buf, "%02X:%02X:%02X:%02X:%02X:%02X", h->bd_addr[0], h->bd_addr[1], h->bd_addr[2],
                 h->bd_addr[3], h->bd_addr[4], h->bd_addr[5]);
        json_w_kstr(w, "bt_addr", buf);
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "info");
    }
    if (t->have_status) {
        const link_status_t *st = &t->status;
        json_w_key(w, "status");
        json_w_obj_begin(w);
        json_w_kint(w, "age_ms", t->status_age_ms);
        json_w_kstr(w, "input", st->input_state < 3 ? INPUT[st->input_state] : "?");
        json_w_kfixed(w, "ring_ms", st->ring_level_us / 1000.0, 3);
        json_w_kfixed(w, "drift_ppm", st->drift_mppm / 1000.0, 3);
        json_w_kint(w, "slips", st->slips);
        json_w_kint(w, "inserts", st->inserts);
        json_w_kint(w, "resets", st->resets);
        json_w_kint(w, "i2s_overruns", st->i2s_overruns);
        json_w_kint(w, "cpu_enc_pct", st->cpu_enc_pct);
        json_w_kint(w, "cpu_other_pct", st->cpu_other_pct);
        json_w_kint(w, "heap_free", st->heap_internal_free);
        json_w_kint(w, "tx_power_dbm", st->tx_power_dbm);
        json_w_key(w, "slots");
        json_w_arr_begin(w);
        for (unsigned k = 0; k < st->slot_count && k < LINK_MAX_SLOTS; k++) {
            json_w_obj_begin(w);
            json_w_kstr(w, "state", slot_state_name(st->slot[k].state));
            json_w_kint(w, "sent", st->slot[k].sdu_sent);
            json_w_kint(w, "late", st->slot[k].sdu_late);
            json_w_obj_end(w);
        }
        json_w_arr_end(w);
        if (s->chain_fields) { /* the S31's appended STATUS fields (2026-10-24): an older S31 reads 0, null, [] */
            write_tx_chan_map(w, st, s);
            json_w_kint(w, "level_window_ms", st->level_window_ms);
            write_tx_health(w, st, i, s);
        }
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "status");
    }
    json_w_kstr(w, "last_event", bounded(t->last_event, sizeof t->last_event, buf, sizeof buf));
    json_w_obj_end(w);
}

static void write_group(json_w_t *w, const show_mcast_group_t *g)
{
    char buf[24];
    snprintf(buf, sizeof buf, "%u.%u.%u.%u:%u", g->ip[0], g->ip[1], g->ip[2], g->ip[3], (unsigned)g->port);
    json_w_str(w, buf);
}

/* The keys of [phone.N] as the profile has them (status.phone_streams[] and status.profile.phone_streams[]). */
static void write_phone_fields(json_w_t *w, const show_phone_stream_t *ph)
{
    json_w_kbool(w, "enabled", ph->enabled);
    json_w_kstr(w, "name", ph->name);
    json_w_kstr(w, "lang", ph->lang);
    json_w_kstr(w, "program_info", ph->program_info);
    json_w_kint(w, "usb_channel", ph->usb_channel);
    json_w_kbool(w, "mix", ph->mix);
    json_w_kint(w, "mix_with", ph->mix_with);
}

/* The entries of the phone-stream arrays (control-api.md "The profile's plan keys" > "On the hub", 2026-10-07):
 * all twelve ([phone.1..12], hub streams 5..16) with the plan's fields on the 16-channel card or while a phone
 * stream 5..12 is in use, else the four every client written before expects (api_sim's status_phones). */
static int phone_entries(const console_snapshot_t *s)
{
    if (s->plan_fields) {
        if (s->usb_channels == ROUTER_MAX_IN_CH_ALL) {
            return SHOW_MAX_PHONE_STREAMS_ALL;
        }
        for (int i = SHOW_MAX_PHONE_STREAMS; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
            if (show_profile_phone_in_use(&s->profile, i)) {
                return SHOW_MAX_PHONE_STREAMS_ALL;
            }
        }
    }
    return SHOW_MAX_PHONE_STREAMS;
}

/* status.phone_streams (control-api.md "Phone-only streams"): the live profile's [phone.N] and what the hub
 * sends of them, hub streams 5..8 (5..16 with twelve entries). */
static void write_phone_streams(json_w_t *w, const console_snapshot_t *s, int n)
{
    json_w_key(w, "phone_streams");
    json_w_arr_begin(w);
    for (int i = 0; i < n; i++) {
        json_w_obj_begin(w);
        json_w_kint(w, "index", i + 1);
        json_w_kint(w, "stream", SHOW_MAX_BROADCASTS + 1 + i);
        write_phone_fields(w, &s->profile.phone[i]);
        const show_mcast_group_t g = hub_api_phone_group(&s->profile, i);
        json_w_key(w, "group");
        write_group(w, &g);
        json_w_kstr(w, "air", hub_api_phone_air_name(s->phone[i].air));
        json_w_kint(w, "copies", s->phone[i].copies);
        const show_phone_stream_t *ph = &s->profile.phone[i];
        write_version_stereo(w, s->stereo_fields, ph->stereo, ph->usb_channel, ph->mix, ph->mix_with);
        write_role(w, s->ad_fields ? &s->roles : NULL, SHOW_MAX_BROADCASTS + 1 + i);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
}

/* status.profile.line_out (control-api.md "The hall's own pair: the profile's [line_out]", 2026-11-04): the live
 * profile's section as this card plays it, as api_sim's sim_profile.line_out_public(): stream 0 = 1; the USB channels
 * -1 unless source usb (usb_channel_r -1 when not set); mono only with usb and a right channel; level_db null when
 * not set (the build's level). A show_profile without the section (no SHOW_HAS_LINE_OUT) writes no field. */
static void write_profile_line_out(json_w_t *w, const show_profile_t *p)
{
#ifdef SHOW_HAS_LINE_OUT
    const show_line_out_t *lo = &p->line_out;
    const bool usb = lo->source == SHOW_LINE_SRC_USB;
    const bool right = usb && lo->usb_channel_r >= 0;
    json_w_key(w, "line_out");
    json_w_obj_begin(w);
    json_w_kstr(w, "source", show_line_src_name(lo->source));
    json_w_kint(w, "stream", lo->stream == 0 ? 1 : lo->stream);
    json_w_kint(w, "usb_channel", usb ? lo->usb_channel : -1);
    json_w_kint(w, "usb_channel_r", right ? lo->usb_channel_r : -1);
    json_w_kbool(w, "mono", right && lo->mono);
    if (lo->level_set) {
        json_w_kint(w, "level_db", lo->level_db);
    } else {
        json_w_knull(w, "level_db");
    }
    json_w_obj_end(w);
#else
    (void)w;
    (void)p;
#endif
}

/* phones: the phone-only stream fields too (only while one is in use; control-api.md "When the fields are
 * there"); plan: the plan keys (control-api.md "The profile's plan keys in status.profile"); roles: each version's
 * role and the film's original_lang (2026-10-29; NULL = neither); stereo: each version's stereo and usb_channel_r
 * (ADR-0036, 2026-11-02); hall: the profile's [line_out] at the very end (2026-11-04). */
static void write_profile(json_w_t *w, const show_profile_t *p, int phones, bool plan, const hub_api_roles_t *roles,
                          bool stereo, bool layout, bool hall)
{
    json_w_obj_begin(w);
    json_w_kstr(w, "name", p->name);
    json_w_kint(w, "extra_delay_ms", p->extra_delay_ms);
    json_w_kint(w, "tx_power_dbm", p->tx_power_dbm);
    json_w_kstr(w, "mode", p->mode == SHOW_MODE_SHOW ? "show" : "normal");
    json_w_kint(w, "input_channels", p->input_channels);
    json_w_key(w, "broadcasts");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        json_w_obj_begin(w);
        write_bcast_fields(w, &p->bcast[i]);
        json_w_kstr(w, "broadcast_code", ""); /* never in status (docs/control-api.md) */
        json_w_kint(w, "broadcast_id", p->bcast[i].broadcast_id);
        write_version_stereo(w, stereo, p->bcast[i].stereo, p->bcast[i].usb_channel, p->bcast[i].mix,
                             p->bcast[i].mix_with);
        write_role(w, roles, i + 1);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    if (phones) {
        json_w_key(w, "phone_streams");
        json_w_arr_begin(w);
        for (int i = 0; i < phones; i++) {
            json_w_obj_begin(w);
            write_phone_fields(w, &p->phone[i]);
            write_version_stereo(w, stereo, p->phone[i].stereo, p->phone[i].usb_channel, p->phone[i].mix,
                                 p->phone[i].mix_with);
            write_role(w, roles, SHOW_MAX_BROADCASTS + 1 + i);
            json_w_obj_end(w);
        }
        json_w_arr_end(w);
    }
    json_w_key(w, "multicast");
    json_w_obj_begin(w);
    json_w_kbool(w, "enabled", p->mcast.enabled);
    json_w_key(w, "groups");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_MCAST_GROUPS; i++) {
        write_group(w, &p->mcast.group[i]);
    }
    json_w_arr_end(w);
    json_w_kbool(w, "sap", p->mcast.sap);
    json_w_kbool(w, "double_send", p->mcast.double_send);
    if (phones) {
        json_w_key(w, "phone_groups");
        json_w_arr_begin(w);
        for (int i = 0; i < phones; i++) {
            const show_mcast_group_t g = hub_api_phone_group(p, i); /* an all-zero one is its default */
            write_group(w, &g);
        }
        json_w_arr_end(w);
    }
    if (plan) {
        json_w_kint(w, "hub_encode_max", p->mcast_hub_encode_max); /* 0 = the build's K */
        json_w_kstr(w, "quality", hub_api_plan_quality_name(p->mcast_quality_kbps)); /* the INI text */
    }
    json_w_obj_end(w);
    json_w_kint(w, "presentation_ms", p->presentation_ms); /* T, 0 = off (ADR-0015) */
    if (plan) {
        char lang[SHOW_UI_LANG_MAX];
        json_w_kstr(w, "ui_lang", bounded(p->ui_lang, sizeof p->ui_lang, lang, sizeof lang)); /* "" = none */
    }
    if (roles != NULL) { /* the film's original language, the very end (2026-10-29) */
        char lang[sizeof roles->original_lang + 1];
        json_w_kstr(w, "original_lang", bounded(roles->original_lang, sizeof roles->original_lang, lang, sizeof lang));
    }
    if (layout) { /* the Auracast layout, the very end (ADR-0041, 2026-11-03) */
        json_w_kstr(w, "auracast_layout", hub_api_auracast_layout_name(p));
    }
    if (hall) { /* the hall's own pair, the very end, after the layout (2026-11-04) */
        write_profile_line_out(w, p);
    }
    json_w_obj_end(w);
}

/* status.apply: the last push to the S31s, or null. */
static void write_apply(json_w_t *w, const console_apply_t *a)
{
    if (a->id == 0) {
        json_w_knull(w, "apply");
        return;
    }
    char what[sizeof a->what + 1];
    json_w_key(w, "apply");
    json_w_obj_begin(w);
    json_w_kint(w, "id", a->id);
    json_w_kstr(w, "what", bounded(a->what, sizeof a->what, what, sizeof what));
    json_w_kint(w, "started_ms", a->started_ms);
    json_w_kint(w, "finished_ms", a->finished_ms);
    json_w_key(w, "boards");
    json_w_arr_begin(w);
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        const char board[2] = {(char)('A' + i), '\0'};
        json_w_obj_begin(w);
        json_w_kstr(w, "board", board);
        json_w_kstr(w, "state", a->board[i] != NULL ? a->board[i] : "waiting");
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    json_w_obj_end(w);
}

/* status.pending: the remote request waiting for a tap on the hub, or null. */
static void write_pending(json_w_t *w, const console_pending_t *p)
{
    if (p->id == 0) {
        json_w_knull(w, "pending");
        return;
    }
    char what[sizeof p->what + 1];
    char who[sizeof p->who + 1];
    json_w_key(w, "pending");
    json_w_obj_begin(w);
    json_w_kint(w, "id", p->id);
    json_w_kstr(w, "action", hub_api_cmd_name(p->cmd));
    json_w_kstr(w, "what", bounded(p->what, sizeof p->what, what, sizeof what));
    json_w_kstr(w, "origin", bounded(p->who, sizeof p->who, who, sizeof who));
    json_w_kint(w, "expires_ms", p->expires_ms);
    json_w_obj_end(w);
}

/* status.direct (control-api.md "The phones now"): hub_api_direct_t's fields in its order. */
static void write_direct(json_w_t *w, const hub_api_direct_t *d, const console_snapshot_t *s)
{
    json_w_key(w, "direct");
    json_w_obj_begin(w);
    json_w_kbool(w, "on", d->on);
    json_w_kint(w, "port", d->port);
    json_w_kint(w, "copies", d->copies);
    json_w_kint(w, "peak", d->peak);
    json_w_kint(w, "cap", d->cap);
    json_w_kbool(w, "full", d->full);
    json_w_key(w, "per_broadcast");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        json_w_int(w, d->per_broadcast[i]);
    }
    json_w_arr_end(w);
    json_w_kint(w, "accepted", d->accepted);
    json_w_kint(w, "refused", d->refused);
    json_w_kint(w, "refused_full", d->refused_full);
    json_w_kint(w, "expired", d->expired);
    json_w_kint(w, "send_errors", d->send_errors);
    if (s->phone_streams) { /* ADR-0019: the phones per phone-only stream, as per_broadcast */
        json_w_key(w, "per_phone_stream");
        json_w_arr_begin(w);
        for (int i = 0; i < phone_entries(s); i++) {
            json_w_int(w, s->phone[i].copies);
        }
        json_w_arr_end(w);
    }
    json_w_obj_end(w);
}

/* status.now_playing's fps: a number with up to 3 decimals (25, 23.976, 29.97), 0 = unknown. */
static void write_fps(json_w_t *w, uint32_t milli)
{
    unsigned decimals = 3;
    for (uint32_t m = milli; decimals > 0 && m % 10u == 0; m /= 10u) {
        decimals--;
    }
    json_w_key(w, "fps");
    if (decimals == 0) {
        json_w_int(w, milli / 1000u);
    } else {
        json_w_fixed(w, milli / 1000.0, decimals);
    }
}

/* status.now_playing's object (control-api.md "status.now_playing"): hub_api_np_view_t, the fields as
 * api_sim writes them. */
static void write_now_playing(json_w_t *w, const hub_api_np_view_t *v)
{
    const hub_api_np_report_t *r = &v->r;
    json_w_obj_begin(w);
    json_w_kstr(w, "origin", v->origin);
    if (v->other_origin[0] != '\0') {
        json_w_kstr(w, "other_origin", v->other_origin);
    } else {
        json_w_knull(w, "other_origin");
    }
    json_w_kint(w, "age_ms", v->age_ms);
    json_w_kbool(w, "stale", v->stale);
    json_w_kstr(w, "show", r->show);
    json_w_key(w, "item");
    if (r->item_id[0] != '\0') {
        json_w_obj_begin(w);
        json_w_kstr(w, "id", r->item_id);
        json_w_kstr(w, "title", r->title);
        json_w_kint(w, "number", r->item);
        json_w_kint(w, "count", r->items);
        json_w_obj_end(w);
    } else {
        json_w_null(w);
    }
    json_w_kstr(w, "state", hub_api_np_state_name(r->state));
    json_w_kbool(w, "running", r->running);
    json_w_kint(w, "position_ms", r->position_ms);
    json_w_kint(w, "duration_ms", r->duration_ms);
    json_w_kint(w, "out_ms", r->out_ms);
    if (v->remaining_known) {
        json_w_kint(w, "remaining_ms", v->remaining_ms);
    } else {
        json_w_knull(w, "remaining_ms");
    }
    write_fps(w, r->fps_milli);
    json_w_kint(w, "countdown_ms", r->countdown_ms);
    json_w_key(w, "next");
    if (r->next_title[0] != '\0') {
        json_w_obj_begin(w);
        json_w_kstr(w, "title", r->next_title);
        if (r->next_at[0] != '\0') {
            json_w_kstr(w, "at", r->next_at);
        } else {
            json_w_knull(w, "at");
        }
        json_w_obj_end(w);
    } else {
        json_w_null(w);
    }
    if (r->alarm[0] != '\0') {
        json_w_kstr(w, "alarm", r->alarm);
    } else {
        json_w_knull(w, "alarm");
    }
    json_w_kstr(w, "clock", r->clock);
    json_w_kint(w, "reports", v->reports);
    json_w_obj_end(w);
}

size_t console_api_now_playing_json(bool have, const hub_api_np_view_t *v, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    json_w_t w;
    json_w_init(&w, out, cap); /* cap holds the NUL */
    if (have && v != NULL) {
        write_now_playing(&w, v);
    } else {
        json_w_null(&w);
    }
    if (!json_w_ok(&w)) {
        out[0] = '\0';
        return 0;
    }
    out[w.len] = '\0';
    return w.len;
}

/* A stream's source and health at the end of its status.multicast object (ADR-0023; i: 0..3 the broadcasts'
 * streams, 4.. the phone-only ones). */
static void write_source(json_w_t *w, const console_snapshot_t *s, int i)
{
    if (s->plan_fields) {
        json_w_kstr(w, "source", hub_api_stream_source_name(s->stream[i].source));
        json_w_kstr(w, "health", hub_api_stream_health_name(s->stream[i].health));
    }
    if (s->load_fields) { /* ADR-0028 points 4-7: what the stream sends, after source and health */
        json_w_kstr(w, "sound", hub_api_sound_name(s->sound[i]));
        json_w_kint(w, "shared_with", s->shared_with[i]);
    }
    if (s->stereo_fields) { /* ADR-0036 (2026-11-02): the channels it sends now, the object's last field */
        json_w_kint(w, "channels", s->stereo.channels[i]);
    }
    if (s->stereo_fields && s->panel_fields) { /* after channels, only on such a stream (ADR-0041, 2026-11-03) */
        const char *why = hub_api_mono_reason_name(s->stereo.mono_reason[i]); /* "": none, or a number unknown here */
        if (why[0] != '\0') {
            json_w_kstr(w, "mono_reason", why);
        }
    }
}

/* status.multicast.laptop (control-api.md "status.multicast.laptop"): hub_api_laptop_t, quiet_streams as the
 * stream numbers 1.. of its bits. */
static void write_laptop(json_w_t *w, const hub_api_laptop_t *l)
{
    json_w_key(w, "laptop");
    json_w_obj_begin(w);
    json_w_kbool(w, "on", l->on);
    json_w_kbool(w, "present", l->present);
    json_w_kbool(w, "placed", l->placed);
    json_w_kint(w, "hub_encode_max", l->hub_encode_max);
    json_w_kint(w, "capacity", l->capacity);
    json_w_kbool(w, "hub_overload", l->hub_overload);
    json_w_kint(w, "handoffs", l->handoffs);
    json_w_key(w, "quiet_streams");
    json_w_arr_begin(w);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) { /* all sixteen since 2026-10-07 */
        if ((l->quiet_streams >> i) & 1u) {
            json_w_int(w, i + 1);
        }
    }
    json_w_arr_end(w);
    json_w_obj_end(w);
}

/* status.plan (control-api.md "status.plan: the plan summary"): hub_api_plan_t, its names and the line. */
static void write_plan(json_w_t *w, const console_snapshot_t *s)
{
    const hub_api_plan_t *p = &s->plan;
    char text[160]; /* the line with all four kinds of source is 139 bytes (hub_api_plan_text_card()) */
    json_w_key(w, "plan");
    json_w_obj_begin(w);
    json_w_kint(w, "streams", p->streams);
    json_w_kint(w, "planned", p->planned);
    json_w_kint(w, "hub_encoded", p->hub_encoded);
    json_w_kint(w, "laptop_encoded", p->laptop_encoded);
    json_w_kint(w, "quiet", p->quiet);
    json_w_kint(w, "bitrate_kbps", p->bitrate_kbps);
    json_w_kint(w, "complexity", p->complexity);
    json_w_kstr(w, "quality", hub_api_plan_quality_name(p->quality_kbps));
    json_w_kstr(w, "reason", hub_api_plan_reason_name(p->reason));
    json_w_kstr(w, "laptop", hub_api_laptop_state_name(p->laptop));
    if (s->encoder_fields) { /* ADR-0035: the line names the card's share; the three fields close the object */
        json_w_kstr(w, "text", hub_api_plan_text_card(p, &s->card, text, sizeof text));
        json_w_kint(w, "card_encoded", s->card.card_encoded);
        json_w_kint(w, "card_kbps", s->card.card_kbps);
        json_w_kint(w, "air_rate_mbps", s->card.air_rate_mbps);
        json_w_kint(w, "air_permille", s->card.air_permille); /* the airtime guard (2026-10-26) */
        json_w_kbool(w, "air_over", s->card.air_over);
        json_w_kint(w, "air_since_ms", (int64_t)s->card.air_since_ms);
    } else {
        json_w_kstr(w, "text", hub_api_plan_text(p, text, sizeof text));
    }
    json_w_obj_end(w);
}

/* status.captions (control-api.md "status.captions", ADR-0026): the stored lists by session, the unfinished upload,
 * the timeline (null before any report). */
static void write_captions(json_w_t *w, const console_captions_t *cc)
{
    json_w_key(w, "captions");
    json_w_obj_begin(w);
    json_w_kbool(w, "on_air", cc->on_air);
    json_w_kint(w, "stored_bytes", cc->stored_bytes);
    json_w_key(w, "sessions");
    json_w_arr_begin(w);
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        const console_cc_session_t *x = &cc->session[i];
        if (!x->used) {
            continue;
        }
        char lang[sizeof x->lang + 1];
        char label[sizeof x->label + 1];
        char hash[17];
        snprintf(hash, sizeof hash, "%08lx%08lx", (unsigned long)(x->hash >> 32),
                 (unsigned long)(x->hash & 0xffffffffu)); /* zeros for a live session */
        json_w_obj_begin(w);
        json_w_kint(w, "session", i + 1);
        json_w_kstr(w, "kind", hub_api_cc_kind_name(x->kind));
        json_w_kstr(w, "lang", bounded(x->lang, sizeof x->lang, lang, sizeof lang));
        json_w_kstr(w, "label", bounded(x->label, sizeof x->label, label, sizeof label));
        json_w_kint(w, "film", x->film);
        json_w_kstr(w, "hash", hash);
        json_w_kint(w, "bytes", x->bytes);
        json_w_kint(w, "cues", x->cues);
        json_w_kint(w, "pieces", x->pieces);
        json_w_kstr(w, "air", hub_api_cc_air_name(x->air));
        json_w_kbool(w, "plays", x->plays);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    if (cc->upload) {
        json_w_key(w, "upload");
        json_w_obj_begin(w);
        json_w_kint(w, "session", cc->upload_session);
        json_w_kint(w, "received", cc->upload_received);
        json_w_kint(w, "size", cc->upload_size);
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "upload");
    }
    if (cc->have_timeline) {
        const hub_api_cc_timeline_t *t = &cc->timeline;
        json_w_key(w, "timeline");
        json_w_obj_begin(w);
        json_w_kint(w, "film", t->film);
        json_w_kstr(w, "state", hub_api_cc_state_name(t->state));
        json_w_kint(w, "position_ms", t->position_ms);
        json_w_kint(w, "rate", t->rate);
        json_w_kbool(w, "approx", t->approx);
        json_w_kbool(w, "stale", t->stale);
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "timeline");
    }
    json_w_obj_end(w);
}

/* status.audio (control-api.md "The audio task's health: status.audio"): hub_api_stall_t, its line, its alarm. */
static void write_audio(json_w_t *w, const hub_api_stall_t *a)
{
    char text[128];
    const hub_api_block_t *b = &a->worst;
    json_w_key(w, "audio");
    json_w_obj_begin(w);
    json_w_key(w, "stall");
    json_w_obj_begin(w);
    json_w_kint(w, "block_max_us", b->block_us);
    json_w_kstr(w, "cause", b->cause != NULL ? b->cause : "none");
    json_w_kint(w, "at_ms", b->at_ms);
    json_w_key(w, "parts_us");
    json_w_obj_begin(w);
    json_w_kint(w, "input", b->in_us);
    json_w_kint(w, "trim", b->trim_us);
    json_w_kint(w, "router", b->route_us);
    json_w_kint(w, "taps", b->taps_us);
    json_w_kint(w, "delay_line", b->delay_us);
    json_w_obj_end(w);
    json_w_kstr(w, "tap", b->tap != NULL ? b->tap : "none");
    json_w_kint(w, "tap_us", b->tap_us);
    json_w_key(w, "now");
    json_w_obj_begin(w);
    json_w_kint(w, "block_us", a->now.block_us);
    json_w_kstr(w, "cause", a->now.cause != NULL ? a->now.cause : "none");
    json_w_kint(w, "at_ms", a->now.at_ms);
    json_w_obj_end(w);
    json_w_kint(w, "blocks_per_s", a->blocks_per_s);
    json_w_kint(w, "load_pct", a->load_pct);
    json_w_kint(w, "behind_s", a->behind_s);
    json_w_kint(w, "slow_blocks", a->slow_blocks);
    json_w_kint(w, "late_blocks", a->late_blocks);
    json_w_kint(w, "held_max_us", a->held_max_us);
    json_w_kbool(w, "lean", a->lean);
    json_w_kint(w, "lean_s", a->lean_s);
    json_w_kstr(w, "text", hub_api_stall_text(a, text, sizeof text));
    json_w_kbool(w, "alarm", hub_api_stall_alarm(a)); /* "When the line is an alarm" (2026-11-05) */
    json_w_obj_end(w);
    json_w_obj_end(w);
}

/* status.load (control-api.md "The kit's load and each stream's sound: status.load"): hub_api_load_t, its line. */
static void write_load(json_w_t *w, const hub_api_load_t *l)
{
    char text[96];
    json_w_key(w, "load");
    json_w_obj_begin(w);
    json_w_kint(w, "cycle_pct", l->cycle_pct);
    json_w_kint(w, "margin_pct", l->margin_pct);
    json_w_kint(w, "streams_with_sound", l->streams_with_sound);
    json_w_kint(w, "shared", l->shared);
    json_w_kint(w, "asleep", l->asleep);
    json_w_kint(w, "not_sent", l->not_sent);
    json_w_kint(w, "lost", l->lost);
    json_w_kbool(w, "short", l->short_);
    json_w_kbool(w, "saving", l->saving);
    json_w_kstr(w, "text", hub_api_load_text(l, text, sizeof text));
    json_w_obj_end(w);
}

/* One path of status.presentation (the Auracast chain, 2026-10-24); `stored` only for the Auracast path. */
static void write_path(json_w_t *w, const char *key, const hub_api_path_t *p, bool stored)
{
    json_w_key(w, key);
    json_w_obj_begin(w);
    json_w_kint(w, "latency_us", p->latency_us);
    json_w_kstr(w, "source", hub_api_path_source_name(p->source));
    if (stored) {
        json_w_kbool(w, "stored", p->stored);
    }
    json_w_kint(w, "delay_us", p->delay_us);
    json_w_kint(w, "late_us", p->late_us);
    json_w_obj_end(w);
}

/* status.chan_map (control-api.md "The Bluetooth channel map"): the setting, its map and the operator's line. */
static void write_chan_map(json_w_t *w, const hub_api_chan_map_t *m)
{
    char buf[200];
    json_w_key(w, "chan_map");
    json_w_obj_begin(w);
    json_w_key(w, "avoid_wifi");
    json_w_arr_begin(w);
    for (unsigned n = 1; n <= HUB_API_WIFI_MAX; n++) {
        if ((m->avoid_wifi >> (n - 1)) & 1u) {
            json_w_int(w, n);
        }
    }
    json_w_arr_end(w);
    json_w_kint(w, "channels", m->channels);
    json_w_kstr(w, "map", hub_api_chan_map_hex(m->map, buf));
    json_w_key(w, "excluded");
    json_w_arr_begin(w);
    for (unsigned i = 0; i < HUB_API_CHAN_COUNT; i++) {
        if (((m->map[i / 8] >> (i % 8)) & 1u) == 0) {
            json_w_int(w, i);
        }
    }
    json_w_arr_end(w);
    json_w_kbool(w, "crowded", m->crowded);
    json_w_kbool(w, "stored", m->stored);
    json_w_kstr(w, "applied", hub_api_chan_applied_name(m->applied));
    json_w_kstr(w, "text", hub_api_chan_map_text(m, buf, sizeof buf));
    json_w_obj_end(w);
}

/* status.network (control-api.md "The address now: status.network"): how the hub takes its address this boot, the
 * address it has now, where from, and the saved way of the next start. */
static void write_network(json_w_t *w, const hub_api_net_t *n, const hub_api_querier_t *querier)
{
    char buf[16];
    char text[224];
    const bool has_ip = n->ip != 0;
    json_w_key(w, "network");
    json_w_obj_begin(w);
    json_w_kstr(w, "mode", hub_api_net_mode_name((hub_api_net_mode_t)n->now.mode));
    json_w_kbool(w, "link_up", n->link_up);
    json_w_kstr(w, "address", has_ip ? hub_api_ipv4_text(n->ip, buf, sizeof buf) : "");
    json_w_kstr(w, "netmask", has_ip ? hub_api_ipv4_text(n->netmask, buf, sizeof buf) : "");
    json_w_kstr(w, "gateway", has_ip ? hub_api_ipv4_text(n->gw, buf, sizeof buf) : "");
    json_w_kstr(w, "from", hub_api_net_from_name((hub_api_net_from_t)n->from));
    json_w_kint(w, "since_ms", n->since_ms);
    json_w_kint(w, "dhcp_wait", n->now.dhcp_wait_s);
    if (n->has_next) {
        json_w_key(w, "next_start");
        json_w_obj_begin(w);
        write_net_plan(w, &n->next);
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "next_start");
    }
    json_w_kstr(w, "text", hub_api_net_text(n, text, sizeof text));
    if (querier != NULL) { /* the IGMP querier (ADR-0038; 2026-11-03), the very end */
        char line[HUB_API_QUERIER_TEXT_MAX + 1];
        json_w_key(w, "querier");
        json_w_obj_begin(w);
        json_w_kstr(w, "state", hub_api_querier_state_name(querier->state));
        json_w_kstr(w, "text", bounded(querier->text, sizeof querier->text, line, sizeof line));
        json_w_obj_end(w);
    }
    json_w_obj_end(w);
}

/* status.listeners (control-api.md "status.listeners"): the totals of hub_api_lsn_summary_t and its line. */
static void write_listeners_status(json_w_t *w, const hub_api_lsn_summary_t *l)
{
    json_w_key(w, "listeners");
    json_w_obj_begin(w);
    json_w_kbool(w, "on", l->on);
    json_w_kint(w, "phones", l->totals.phones);
    json_w_kint(w, "direct", l->totals.direct);
    json_w_kint(w, "multicast", l->totals.multicast);
    json_w_kint(w, "silent", l->totals.silent);
    json_w_kstr(w, "text", l->text);
    json_w_obj_end(w);
}

/* status.line_out (control-api.md "The line out"): what it does now, hub_api_line_out_t's fields in order. */
static void write_line_out(json_w_t *w, const console_snapshot_t *s)
{
    const hub_api_line_out_t *l = &s->line_now;
    char text[128];
    json_w_key(w, "line_out");
    json_w_obj_begin(w);
    json_w_kstr(w, "state", hub_api_line_state_name((hub_api_line_state_t)l->state));
    json_w_kstr(w, "source", hub_api_line_source_name((hub_api_line_source_t)l->source));
    json_w_kint(w, "stream", l->stream);
    json_w_kstr(w, "name", l->name);
    json_w_kint(w, "usb_channel", l->usb_channel);
    json_w_kint(w, "usb_channel_r", l->usb_channel_r);
    json_w_kbool(w, "mono", l->mono);
    json_w_kint(w, "level_db", l->level_db);
    json_w_kbool(w, "muted", l->muted);
    json_w_kstr(w, "text", hub_api_line_out_text(&s->line_info, l, text, sizeof text));
    json_w_obj_end(w);
}

static void write_status(json_w_t *w, const console_snapshot_t *s)
{
    static const char *const USB_STATE[] = {"idle", "buffering", "streaming"};
    const bool streaming = s->usb_state == CONSOLE_USB_STREAMING;
    char buf[CONSOLE_SOURCE_MAX + 8];
    const int phones = s->phone_streams ? phone_entries(s) : 0;

    json_w_obj_begin(w);
    json_w_kint(w, "api", 1);
    json_w_kbool(w, "simulated", false);
    json_w_kint(w, "uptime_ms", (int64_t)s->uptime_ms);
    json_w_kstr(w, "state", hub_api_state_name(s->state));
    json_w_kbool(w, "on_air", s->on_air);
    json_w_kstr(w, "mode", s->profile.mode == SHOW_MODE_SHOW ? "show" : "normal");

    json_w_key(w, "usb");
    json_w_obj_begin(w);
    json_w_kbool(w, "mounted", s->usb_mounted);
    json_w_kstr(w, "state", s->usb_state <= CONSOLE_USB_STREAMING ? USB_STATE[s->usb_state] : "idle");
    json_w_kint(w, "channels", s->usb_channels);
    json_w_kstr(w, "card", s->usb_card);
    json_w_kfixed(w, "fifo_ms", s->fifo_us / 1000.0, 3);
    json_w_kfixed(w, "feedback_hz", s->fb_millihz / 1000.0, 3);
    json_w_kint(w, "underruns", s->underruns);
    json_w_key(w, "inputs");
    json_w_arr_begin(w);
    for (int ch = 0; ch < s->usb_channels && ch < ROUTER_MAX_IN_CH_ALL; ch++) {
        json_w_obj_begin(w);
        json_w_kint(w, "ch", ch);
        write_meter(w, &s->in[ch], streaming && s->in[ch].silent);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    json_w_kstr(w, "port", usb_port(s));
    json_w_kbool(w, "card_decided", !s->usb_card_provisional);
    json_w_obj_end(w);

    hub_api_route_t prof[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(&s->profile, s->usb_channels, prof);
    json_w_key(w, "broadcasts");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        write_broadcast(w, s, i, prof);
    }
    json_w_arr_end(w);
    if (phones > 0) {
        write_phone_streams(w, s, phones);
    }

    json_w_key(w, "routing_check");
    json_w_obj_begin(w);
    json_w_kbool(w, "running", s->check_running);
    json_w_kint(w, "windows", s->check_windows);
    json_w_obj_end(w);

    json_w_key(w, "transmitters");
    json_w_arr_begin(w);
    for (int i = 0; i < CONSOLE_LINKS; i++) {
        write_transmitter(w, &s->tx[i], i, s);
    }
    json_w_arr_end(w);

    json_w_key(w, "multicast");
    json_w_obj_begin(w);
    json_w_kbool(w, "enabled", s->profile.mcast.enabled);
    json_w_kbool(w, "eth_up", s->mcast.eth_up);
    if (s->mcast.ip_ok) {
        const uint32_t ip = s->mcast.ip;
        snprintf(buf, sizeof buf, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 255u),
                 (unsigned)((ip >> 8) & 255u), (unsigned)(ip & 255u));
        json_w_kstr(w, "ip", buf);
    } else {
        json_w_kstr(w, "ip", "");
    }
    json_w_kbool(w, "running", s->mcast.running);
    json_w_kint(w, "dropped_blocks", s->mcast.dropped_blocks);
    json_w_key(w, "streams");
    json_w_arr_begin(w);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        json_w_obj_begin(w);
        json_w_kbool(w, "enabled", s->profile.bcast[i].enabled);
        json_w_kint(w, "packets", s->mcast.packets[i]);
        json_w_kint(w, "errors", s->mcast.errors[i]);
        write_source(w, s, i);
        json_w_obj_end(w);
    }
    json_w_arr_end(w);
    if (phones > 0) {
        json_w_key(w, "phone_streams");
        json_w_arr_begin(w);
        for (int i = 0; i < phones; i++) {
            json_w_obj_begin(w);
            json_w_kbool(w, "enabled", s->profile.phone[i].enabled);
            json_w_kint(w, "packets", s->phone[i].packets);
            json_w_kint(w, "errors", s->phone[i].errors);
            write_source(w, s, SHOW_MAX_BROADCASTS + i);
            json_w_obj_end(w);
        }
        json_w_arr_end(w);
    }
    if (s->plan_fields) {
        write_laptop(w, &s->laptop);
    }
    if (s->load_fields) { /* ADR-0028: the sender's own counters, at the end of multicast */
        json_w_kint(w, "tap_overruns", s->tap_overruns);
        json_w_kint(w, "late_blocks", s->late_blocks);
        json_w_kint(w, "log_lines_lost", s->log_lines_lost);
    }
    if (s->encoder_fields && s->encoder_card) { /* ADR-0035: the last field of multicast */
        const hub_api_encoder_t *e = &s->encoder;
        json_w_key(w, "encoder");
        json_w_obj_begin(w);
        json_w_kstr(w, "state", hub_api_encoder_state_name(e->state));
        json_w_kint(w, "channels", e->channels);
        json_w_kint(w, "streams", e->streams);
        json_w_kint(w, "kbps", e->kbps);
        json_w_kint(w, "load_permille", e->load_permille);
        json_w_kint(w, "losses", e->losses);
        json_w_obj_end(w);
        if (s->panel_fields) { /* after encoder (ADR-0041, 2026-11-03) */
            json_w_key(w, "encoder_ended");
            json_w_arr_begin(w);
            for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
                if ((s->encoder_ended >> i) & 1u) {
                    json_w_int(w, i + 1);
                }
            }
            json_w_arr_end(w);
            json_w_key(w, "encoder_late");
            json_w_arr_begin(w);
            for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
                json_w_int(w, s->encoder_late[i]);
            }
            json_w_arr_end(w);
        }
    }
    json_w_obj_end(w);

    const int mon_bc = s->monitor.broadcast >= 0 ? s->monitor.broadcast + 1 : 0;
    json_w_key(w, "tools");
    json_w_obj_begin(w);
    json_w_kbool(w, "routing_test", s->routing_test);
    json_w_kint(w, "monitor_channel", s->monitor.channel);
    json_w_kint(w, "monitor_broadcast", mon_bc);
    json_w_obj_end(w);

    json_w_key(w, "profile");
    write_profile(w, &s->profile, phones, s->plan_fields, s->ad_fields ? &s->roles : NULL, s->stereo_fields,
                  s->panel_fields, s->hall_fields);
    json_w_kstr(w, "profile_source",
                s->source[0] != '\0' ? bounded(s->source, sizeof s->source, buf, sizeof buf)
                                     : (s->profile_source != NULL ? s->profile_source : "default"));
    write_apply(w, &s->apply);
    write_pending(w, &s->pending);
    if (s->result_id != 0) {
        json_w_key(w, "pending_result");
        json_w_obj_begin(w);
        json_w_kint(w, "id", s->result_id);
        json_w_kstr(w, "result", s->result != NULL ? s->result : "expired");
        json_w_obj_end(w);
    } else {
        json_w_knull(w, "pending_result");
    }

    json_w_key(w, "monitor");
    json_w_obj_begin(w);
    json_w_kbool(w, "ready", s->monitor.ready);
    json_w_kint(w, "channel", s->monitor.channel);
    json_w_kint(w, "broadcast", mon_bc);
    json_w_kbool(w, "no_source", s->monitor.no_source);
    json_w_kint(w, "volume", s->monitor.volume);
    json_w_obj_end(w);

    write_direct(w, &s->direct, s);

    json_w_key(w, "microsd");
    json_w_obj_begin(w);
    json_w_kbool(w, "mounted", s->microsd_mounted);
    json_w_kbool(w, "read_only", s->microsd_mounted && s->microsd_read_only); /* never without a card */
    json_w_obj_end(w);

    /* status.presentation (control-api.md "Presentation time"): hub_api_presentation_t's fields in order */
    json_w_key(w, "presentation");
    json_w_obj_begin(w);
    json_w_kint(w, "presentation_ms", s->presentation.presentation_ms);
    json_w_kint(w, "announced_ms", s->presentation.announced_ms);
    if (s->presentation.paths) { /* the Auracast chain (2026-10-24): each path's figures, all or none */
        write_path(w, "auracast", &s->presentation.auracast, true);
        write_path(w, "local", &s->presentation.local, false);
        json_w_kbool(w, "changing", s->presentation.changing);
    }
    json_w_obj_end(w);
    if (s->now_playing) { /* absent until a report, and after state=off */
        json_w_key(w, "now_playing");
        write_now_playing(w, &s->np);
    }
    if (s->plan_fields) { /* ADR-0025: the very end of status */
        write_plan(w, s);
    }
    if (s->captions_fields) { /* ADR-0026 (2026-10-29): after plan, before audio */
        write_captions(w, &s->captions);
    }
    if (s->audio_fields) { /* ADR-0028 point 2: after plan (and captions) */
        write_audio(w, &s->stall);
    }
    if (s->load_fields) { /* ADR-0028 points 4-7: after audio */
        write_load(w, &s->load);
    }
    if (s->listeners_fields) { /* ADR-0034: after load */
        write_listeners_status(w, &s->listeners);
    }
    if (s->chain_fields) { /* the Auracast chain (2026-10-24): the very end, after listeners */
        write_chan_map(w, &s->chan_map);
    }
    if (s->net_fields) { /* the hub's address (2026-10-26): the very end, after chan_map */
        write_network(w, &s->network, s->panel_fields ? &s->querier : NULL);
    }
    if (s->stereo_fields) { /* the line out (ADR-0036, 2026-11-02): the very end, after network */
        write_line_out(w, s);
    }
    if (s->panel_fields) { /* the panel (ADR-0041, 2026-11-03): the very end, change_count last */
        json_w_key(w, "panel");
        json_w_obj_begin(w);
        json_w_kbool(w, "present", s->panel.present);
        json_w_kint(w, "last_ms", s->panel.last_ms);
        json_w_obj_end(w);
        json_w_kint(w, "change_count", s->change_count);
    }
    json_w_obj_end(w);
}

/* ------------------------------------------------------------------------- */
/* Requests                                                                   */
/* ------------------------------------------------------------------------- */

static bool starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* GET /profiles: the library on the card, sorted, and where the live profile came from. */
static int get_profiles(ctx_t *c)
{
    if (c->hub->profile_list == NULL || c->hub->profile_read == NULL) {
        return answer_err(c, HUB_API_ERR_NOT_SUPPORTED, NO_LIBRARY);
    }
    /* live_source: hub_ctl's, or the snapshot's (taken first: a snapshot overwrites the scratch below) */
    char name[HUB_STORAGE_PROFILE_NAME_MAX + 1];
    char live[sizeof c->snap->source + 1];
    if (c->hub->profile_source != NULL) {
        c->hub->profile_source(live, sizeof live);
        live[sizeof live - 1] = '\0';
    } else {
        const console_snapshot_t *s = snap(c);
        snprintf(live, sizeof live, "%s",
                 s->source[0] != '\0' ? bounded(s->source, sizeof s->source, name, sizeof name)
                                      : (s->profile_source != NULL ? s->profile_source : "default"));
    }
    int total = 0;
    const hub_api_err_t e = c->hub->profile_list(c->snap->files, CONSOLE_PROFILES_MAX, &total);
    if (e != HUB_API_OK) {
        return answer_err(c, e, hub_api_err_text(e));
    }
    json_w_obj_begin(c->w);
    json_w_key(c->w, "profiles");
    json_w_arr_begin(c->w);
    for (int i = 0; i < total && i < CONSOLE_PROFILES_MAX; i++) {
        const hub_storage_profile_info_t *f = &c->snap->files[i];
        json_w_obj_begin(c->w);
        json_w_kstr(c->w, "name", bounded(f->name, sizeof f->name, name, sizeof name));
        json_w_kint(c->w, "bytes", f->bytes);
        json_w_obj_end(c->w);
    }
    json_w_arr_end(c->w);
    json_w_kstr(c->w, "live_source", live[0] != '\0' ? live : "default");
    json_w_obj_end(c->w);
    return 200;
}

/* GET /profiles/<name>: the file's text as a JSON string (text/plain over HTTP); profile.ini is the live file. */
static int get_profile_file(ctx_t *c, const char *name)
{
    if (c->hub->profile_list == NULL || c->hub->profile_read == NULL) {
        return answer_err(c, HUB_API_ERR_NOT_SUPPORTED, NO_LIBRARY);
    }
    char msg[96];
    size_t len = 0;
    const hub_api_err_t e = c->hub->profile_read(name, c->snap->file, sizeof c->snap->file, &len);
    switch (e) {
        case HUB_API_OK:
            len = len < sizeof c->snap->file ? len : sizeof c->snap->file - 1;
            c->snap->file[len] = '\0';
            if (c->body != NULL) { /* the file as it is, from the scratch */
                c->sent = true;
                if (c->body->begin(c->body->arg, 200, true)) {
                    (void)c->body->write(c->body->arg, c->snap->file, len);
                }
                return 200;
            }
            json_w_str(c->w, c->snap->file);
            return 200;
        case HUB_API_ERR_BAD_ARG:
            return answer_bad_arg(c, "name", NAME_MSG);
        case HUB_API_ERR_NOT_FOUND:
            snprintf(msg, sizeof msg, "No profile %.40s on the card.", name);
            return answer_err(c, e, msg);
        case HUB_API_ERR_INVALID:
            snprintf(msg, sizeof msg, "%.40s: larger than %u bytes", name, (unsigned)HUB_STORAGE_PROFILE_MAX_BYTES);
            err_open(c, e, msg);
            json_w_kint(c->w, "line", 0);
            return err_close(c, e);
        default:
            return answer_err(c, e, hub_api_err_text(e));
    }
}

/* console_api_lan_key_checked(): hub_web checks GET /api/v1/laptop-input as a change before console_api. */
static volatile bool lan_key_checked;

void console_api_lan_key_checked(bool checked)
{
    lan_key_checked = checked;
}

/*
 * GET /api/v1/laptop-input (control-api.md "The key", ADR-0023): {port, key, hub_encode_max}. Read with the
 * rules of a change: the cable holds the hub in hand; over the LAN only when the transport checked them
 * (console_api_lan_key_checked()), else NOT_SUPPORTED without asking hub_ctl. hub_ctl journals the read; the
 * key is in this answer only (never in console_api's journal or log).
 */
static int get_laptop_key(ctx_t *c)
{
    if (c->who->from == HUB_API_FROM_LAN && !lan_key_checked) {
        return answer_err(c, HUB_API_ERR_NOT_SUPPORTED,
                          "This hub gives the laptop key over the laptop cable only (hubctl serve).");
    }
    if (c->hub->laptop_key == NULL) {
        return unknown(c, c->req->path); /* as a hub before this addition */
    }
    hub_api_laptop_key_t k;
    memset(&k, 0, sizeof k);
    const hub_api_err_t e = c->hub->laptop_key(c->who, &k);
    if (e != HUB_API_OK) {
        return answer_err(c, e,
                          e == HUB_API_ERR_NOT_SUPPORTED ? "The hub takes no laptop-encoded streams now."
                                                         : hub_api_err_text(e));
    }
    char key[sizeof k.key];
    json_w_obj_begin(c->w);
    json_w_kint(c->w, "port", k.port);
    json_w_kstr(c->w, "key", bounded(k.key, sizeof k.key, key, sizeof key));
    json_w_kint(c->w, "hub_encode_max", k.hub_encode_max);
    json_w_obj_end(c->w);
    return 200;
}

static int get(ctx_t *c)
{
    const char *path = c->req->path;
    if (strcmp(path, API_PREFIX "info") == 0) {
        write_info(c->w, c->hub, snap(c));
        return 200;
    }
    if (strcmp(path, API_PREFIX "status") == 0) {
        write_status(c->w, snap(c));
        return 200;
    }
    if (strcmp(path, API_PREFIX "events") == 0) {
        return answer_err(c, HUB_API_ERR_NOT_SUPPORTED,
                          "No event stream on the cable: poll GET /api/v1/status (hubctl serve streams it).");
    }
    if (strcmp(path, API_PREFIX "profiles") == 0) {
        return get_profiles(c);
    }
    if (starts_with(path, PROFILES_PREFIX)) {
        return get_profile_file(c, path + strlen(PROFILES_PREFIX));
    }
    if (strcmp(path, API_PREFIX "log") == 0 || strcmp(path, API_PREFIX "log.txt") == 0) {
        return get_log(c, strcmp(path, API_PREFIX "log.txt") == 0);
    }
    if (strcmp(path, API_PREFIX "laptop-input") == 0) {
        return get_laptop_key(c);
    }
    if (strcmp(path, API_PREFIX "listeners") == 0) {
        return get_listeners(c);
    }
    return unknown(c, path);
}

/*
 * The journal entry of a change request that hub_ctl did not journal: one that never reached it (a
 * field that is not a number, an unknown action), or every one without hub->act. Who asks, the
 * action and its fields as they were sent (a profile's text as its size), the result.
 */
static void journal(ctx_t *c, const char *action)
{
    if (c->hub->journal == NULL) {
        return;
    }
    char line[192];
    char who[96];
    int n = snprintf(line, sizeof line, "%s %s", hub_api_who_text(c->who, who, sizeof who), action);
    for (size_t i = 0; i < c->req->n_form && n > 0 && (size_t)n < sizeof line; i++) {
        const console_field_t *f = &c->req->form[i];
        if (strcmp(f->key, "text") == 0 || strcmp(f->key, "data") == 0) {
            /* a profile, a caption chunk: its size only (docs/control-api.md "Journal") */
            n += snprintf(line + n, sizeof line - (size_t)n, " %s=<%u bytes>", f->key, (unsigned)strlen(f->val));
        } else if (strcmp(f->key, "line1") == 0 || strcmp(f->key, "line2") == 0 || strcmp(f->key, "speaker") == 0) {
            /* a live cue is not journaled by its text (control-api.md "Live cues") */
        } else {
            n += snprintf(line + n, sizeof line - (size_t)n, " %s=%s", f->key, f->val);
        }
    }
    if (n > 0 && (size_t)n < sizeof line) {
        snprintf(line + n, sizeof line - (size_t)n, " -> %s", c->code);
    } else {
        /* too long: keep the result visible at the end */
        snprintf(line + sizeof line - 24, 24, "... -> %s", c->code);
    }
    c->hub->journal(line);
}

static int post(ctx_t *c)
{
    const char *path = c->req->path;
    if (!starts_with(path, ACTION_PREFIX)) {
        return unknown(c, path);
    }
    const char *name = path + strlen(ACTION_PREFIX);
    hub_api_req_t rq = {.broadcast = -1, .ch = -1, .ch2 = -1};
    int status;
    if (!hub_api_cmd_parse(name, &rq.cmd)) {
        char msg[96];
        snprintf(msg, sizeof msg, "Unknown action %.60s.", name);
        status = answer_err(c, HUB_API_ERR_NOT_FOUND, msg);
    } else if ((status = parse_fields(c, &rq)) == 0) {
        console_result_t res;
        memset(&res, 0, sizeof res);
        if (c->hub->act != NULL) {
            c->hub->act(c->who, &rq, &res); /* hub_ctl journals it */
            return answer_result(c, &rq, &res);
        }
        act_without_hub_ctl(c, &rq, &res);
        status = answer_result(c, &rq, &res);
    }
    if (strcmp(name, "now_playing") == 0) {
        /* No journal line for a report, taken or refused: hub_ctl writes the as-run record (starts, ends,
         * state changes), and a player sends one a second (control-api.md "Events, RAM and the journal"). */
        return status;
    }
    journal(c, name);
    return status;
}

/* The answer line around the body c->w holds: {"status":NNN,"body":<body>}, or TOO_LONG. Returns the status. */
static int wrap(ctx_t *c, int status)
{
    static const char TOO_LONG[] = "{\"status\":503,\"body\":{\"ok\":false,\"error\":\"BUSY\",\"message\":"
                                   "\"The answer is too long for the cable.\"}}";
    if (!json_w_ok(c->w) || status < 100 || status > 999) {
        memcpy(c->out, TOO_LONG, sizeof TOO_LONG);
        return 503;
    }
    char head[ANSWER_PREFIX_LEN + 1];
    snprintf(head, sizeof head, "{\"status\":%03d,\"body\":", status);
    memcpy(c->out, head, ANSWER_PREFIX_LEN);
    c->out[ANSWER_PREFIX_LEN + c->w->len] = '}';
    c->out[ANSWER_PREFIX_LEN + c->w->len + 1] = '\0';
    return status;
}

/* GET status or info for the answer cache (console_hub_t.cached): the whole line into the request's buffer. */
static size_t build_read(void *arg, char *out, size_t cap, int *status)
{
    ctx_t *c = arg;
    (void)cap; /* out and cap are c->out and c->cap */
    *status = wrap(c, get(c));
    return strlen(out);
}

/* The cache's answer of a request, -1 = none. */
static int cache_id(const console_req_t *req)
{
    if (req->method != CONSOLE_GET) {
        return -1;
    }
    if (strcmp(req->path, API_PREFIX "status") == 0) {
        return HUB_API_CACHE_STATUS;
    }
    if (strcmp(req->path, API_PREFIX "info") == 0) {
        return HUB_API_CACHE_INFO;
    }
    return -1;
}

/* The answer into out, or (sink given, a log answer) to the sink: *sent then says so. */
static int answer(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snapshot, char *line,
                  char *out, size_t cap, const console_sink_t *sink, const console_body_sink_t *body, bool *sent)
{
    static const char TOO_LONG[] = "{\"status\":503,\"body\":{\"ok\":false,\"error\":\"BUSY\",\"message\":"
                                   "\"The answer is too long for the cable.\"}}";
    *sent = false;
    if (cap < sizeof TOO_LONG) {
        if (cap > 0) {
            out[0] = '\0';
        }
        return 503;
    }
    json_w_t w;
    json_w_init(&w, out + ANSWER_PREFIX_LEN, cap - ANSWER_PREFIX_LEN - 1); /* - 1: the closing brace */
    console_req_t req;
    ctx_t c = {.hub = hub, .who = who != NULL ? who : &CONSOLE_WHO_CABLE, .snap = snapshot, .req = &req, .w = &w,
               .code = "OK", .out = out, .cap = cap, .sink = sink, .body = body};

    int status;
    int id = -1;
    const char *bad = console_req_parse(line, &req);
    if (bad != NULL) {
        status = answer_err(&c, HUB_API_ERR_BAD_REQUEST, bad);
    } else if (hub->cached != NULL && (id = cache_id(&req)) >= 0) {
        /* the polled reads: at most one build per age (control-api.md "How fresh the answers are") */
        (void)hub->cached((hub_api_cache_id_t)id, build_read, &c, out, cap, &status);
        return status;
    } else if (req.method == CONSOLE_GET) {
        status = get(&c);
    } else {
        status = post(&c);
    }
    if (c.sent) {
        *sent = true;
        return status;
    }
    return wrap(&c, status);
}

int console_api_answer_as(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snapshot, char *line,
                          char *out, size_t cap)
{
    bool sent;
    return answer(hub, who, snapshot, line, out, cap, NULL, NULL, &sent);
}

int console_api_answer(const console_hub_t *hub, console_snapshot_t *snapshot, char *line, char *out, size_t cap)
{
    return console_api_answer_as(hub, &CONSOLE_WHO_CABLE, snapshot, line, out, cap);
}

int console_api_answer_to(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snapshot, char *line,
                          char *buf, size_t cap, const console_sink_t *sink)
{
    bool sent;
    /* A buffer below the minimum still answers, the log then as console_api_answer_as() does. */
    const int status =
        answer(hub, who, snapshot, line, buf, cap, cap >= CONSOLE_STREAM_MIN ? sink : NULL, NULL, &sent);
    if (!sent && cap > 0) {
        (void)sink->write(sink->arg, buf, strlen(buf));
    }
    return status;
}

int console_api_answer_body_to(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snapshot,
                               char *line, char *buf, size_t cap, const console_body_sink_t *sink)
{
    static const char TOO_SMALL[] = "{\"ok\":false,\"error\":\"BUSY\",\"message\":"
                                    "\"The answer is too long for the hub.\"}";
    if (cap < CONSOLE_STREAM_MIN) {
        if (sink->begin(sink->arg, 503, false)) {
            (void)sink->write(sink->arg, TOO_SMALL, sizeof TOO_SMALL - 1);
        }
        return 503;
    }
    const console_sink_t pieces = {sink->write, sink->arg};
    bool sent;
    const int status = answer(hub, who, snapshot, line, buf, cap, &pieces, sink, &sent);
    if (!sent && sink->begin(sink->arg, status, false)) {
        const size_t n = strlen(buf); /* {"status":NNN,"body": <the body> } */
        if (n > ANSWER_PREFIX_LEN + 1) {
            (void)sink->write(sink->arg, buf + ANSWER_PREFIX_LEN, n - ANSWER_PREFIX_LEN - 1);
        }
    }
    return status;
}
