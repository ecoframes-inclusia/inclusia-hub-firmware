/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_chain - the Auracast chain (hub_api.h, docs/control-api.md "The Auracast chain", 2026-10-24). Pure C: the
 * measured Auracast path latency's rule and question, the Bluetooth channel map from the Wi-Fi channels to avoid
 * (research s31-auracast-20261024/channels-coexistence.md, the standard margin), the transmitters' slot words and
 * the kit settings file kit.ini. tools/api_sim/api_sim.py (--chain) follows the same rules and texts: keep both in
 * step.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hub_api.h"

#define WIFI_MARGIN_MHZ 11 /* the research's "standard" margin: the nominal 22 MHz Wi-Fi channel */

static void say(char *msg, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void say(char *msg, size_t len, const char *fmt, ...)
{
    if (msg == NULL || len == 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, len, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------- */
/* The Auracast path's latency                                                */
/* ------------------------------------------------------------------------- */

bool hub_api_latency_ok(uint32_t us)
{
    return us == 0 || (us >= HUB_API_LATENCY_US_MIN && us <= HUB_API_LATENCY_US_MAX);
}

const char *hub_api_path_source_name(hub_api_path_source_t s)
{
    switch (s) {
        case HUB_API_PATH_ESTIMATE:
            return "estimate";
        case HUB_API_PATH_MEASURED:
            return "measured";
        case HUB_API_PATH_REPORTED:
            return "reported";
    }
    return "?";
}

const char *hub_api_latency_confirm_text(uint32_t old_us, uint32_t new_us, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    if (old_us == new_us) {
        snprintf(buf, len, "Applying keeps the Auracast sound where it is.");
        return buf;
    }
    const uint32_t d = new_us > old_us ? new_us - old_us : old_us - new_us;
    const uint32_t tenths = (d + 50u) / 100u; /* 0.1 ms */
    /* A larger latency means a smaller delay on the hub: the sound comes earlier. */
    snprintf(buf, len, "Applying moves the Auracast sound %lu.%lu ms %s: Auracast listeners hear a short jump.",
             (unsigned long)(tenths / 10u), (unsigned long)(tenths % 10u), new_us > old_us ? "earlier" : "later");
    return buf;
}

/* ------------------------------------------------------------------------- */
/* The Bluetooth channel map                                                  */
/* ------------------------------------------------------------------------- */

/* Centre of Bluetooth LE data channel i (0..36) in MHz: 2404..2424 below advertising channel 38, 2428..2478 above. */
static int data_mhz(unsigned i)
{
    return i <= 10u ? 2404 + 2 * (int)i : 2428 + 2 * ((int)i - 11);
}

bool hub_api_wifi_excluded(unsigned wifi, unsigned *lo, unsigned *hi)
{
    if (wifi < 1u || wifi > HUB_API_WIFI_MAX) {
        return false;
    }
    const int centre = 2407 + 5 * (int)wifi;
    bool any = false;
    for (unsigned i = 0; i < HUB_API_CHAN_COUNT; i++) {
        const int d = data_mhz(i) - centre;
        if (d >= -WIFI_MARGIN_MHZ && d <= WIFI_MARGIN_MHZ) {
            if (!any && lo != NULL) {
                *lo = i;
            }
            if (hi != NULL) {
                *hi = i;
            }
            any = true;
        }
    }
    return any;
}

unsigned hub_api_chan_map_count(const uint8_t map[HUB_API_CHAN_MAP_LEN])
{
    unsigned n = 0;
    for (unsigned i = 0; i < HUB_API_CHAN_COUNT; i++) {
        n += (map[i / 8u] >> (i % 8u)) & 1u;
    }
    return n;
}

unsigned hub_api_chan_map_from_wifi(uint16_t avoid, uint8_t map[HUB_API_CHAN_MAP_LEN])
{
    memset(map, 0, HUB_API_CHAN_MAP_LEN);
    for (unsigned i = 0; i < HUB_API_CHAN_COUNT; i++) {
        map[i / 8u] = (uint8_t)(map[i / 8u] | (1u << (i % 8u)));
    }
    for (unsigned w = 1; w <= HUB_API_WIFI_MAX; w++) {
        unsigned lo = 0, hi = 0;
        if ((avoid & (1u << (w - 1u))) == 0 || !hub_api_wifi_excluded(w, &lo, &hi)) {
            continue;
        }
        for (unsigned i = lo; i <= hi; i++) {
            map[i / 8u] = (uint8_t)(map[i / 8u] & ~(1u << (i % 8u)));
        }
    }
    return hub_api_chan_map_count(map);
}

const char *hub_api_chan_map_hex(const uint8_t map[HUB_API_CHAN_MAP_LEN], char out[HUB_API_CHAN_MAP_HEX])
{
    for (unsigned k = 0; k < HUB_API_CHAN_MAP_LEN; k++) {
        snprintf(out + 2u * k, 3, "%02x", (unsigned)map[k]);
    }
    return out;
}

#define WIFI_SYNTAX "avoid_wifi: Wi-Fi channels 1..13, separated by commas"

static bool is_space(char c)
{
    return c == ' ' || c == '\t';
}

/* Parse n bytes of s (no NUL needed). */
static hub_api_err_t wifi_parse_n(const char *s, size_t n, uint16_t *avoid, char *msg, size_t len)
{
    uint16_t got = 0;
    size_t i = 0;
    while (i < n && is_space(s[i])) {
        i++;
    }
    if (i == n) {
        *avoid = 0; /* none */
        return HUB_API_OK;
    }
    for (;;) {
        while (i < n && is_space(s[i])) {
            i++;
        }
        unsigned v = 0, digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 3) {
            v = v * 10u + (unsigned)(s[i] - '0');
            digits++;
            i++;
        }
        if (digits == 0 || digits > 2 || v < 1u || v > HUB_API_WIFI_MAX) {
            say(msg, len, WIFI_SYNTAX);
            return HUB_API_ERR_BAD_ARG;
        }
        const uint16_t bit = (uint16_t)(1u << (v - 1u));
        if (got & bit) {
            say(msg, len, "avoid_wifi: Wi-Fi %u twice", v);
            return HUB_API_ERR_BAD_ARG;
        }
        got = (uint16_t)(got | bit);
        while (i < n && is_space(s[i])) {
            i++;
        }
        if (i == n) {
            break;
        }
        if (s[i] != ',') {
            say(msg, len, WIFI_SYNTAX);
            return HUB_API_ERR_BAD_ARG;
        }
        i++;
    }
    *avoid = got;
    return HUB_API_OK;
}

hub_api_err_t hub_api_wifi_parse(const char *s, uint16_t *avoid, char *msg, size_t len)
{
    return wifi_parse_n(s != NULL ? s : "", s != NULL ? strlen(s) : 0, avoid, msg, len);
}

const char *hub_api_wifi_list_text(uint16_t avoid, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    size_t pos = 0;
    buf[0] = '\0';
    for (unsigned w = 1; w <= HUB_API_WIFI_MAX; w++) {
        if ((avoid & (1u << (w - 1u))) == 0) {
            continue;
        }
        const int k = snprintf(buf + pos, len - pos, "%s%u", pos > 0 ? "," : "", w);
        if (k < 0 || (size_t)k >= len - pos) {
            break;
        }
        pos += (size_t)k;
    }
    return buf;
}

/* "1", "1 and 6", "1, 6 and 11": the operator's words. */
static void wifi_words(uint16_t avoid, char *buf, size_t len)
{
    unsigned total = 0, done = 0;
    for (unsigned w = 1; w <= HUB_API_WIFI_MAX; w++) {
        total += (avoid >> (w - 1u)) & 1u;
    }
    size_t pos = 0;
    buf[0] = '\0';
    for (unsigned w = 1; w <= HUB_API_WIFI_MAX; w++) {
        if ((avoid & (1u << (w - 1u))) == 0) {
            continue;
        }
        const char *sep = done == 0 ? "" : (done + 1u == total ? " and " : ", ");
        const int k = snprintf(buf + pos, len - pos, "%s%u", sep, w);
        if (k < 0 || (size_t)k >= len - pos) {
            break;
        }
        pos += (size_t)k;
        done++;
    }
}

const char *hub_api_chan_applied_name(hub_api_chan_applied_t a)
{
    switch (a) {
        case HUB_API_CHAN_APPLIED_UNKNOWN:
            return "unknown";
        case HUB_API_CHAN_APPLIED_WAITING:
            return "waiting";
        case HUB_API_CHAN_APPLIED_ALL:
            return "all";
    }
    return "?";
}

static bool map_zero(const uint8_t m[HUB_API_CHAN_MAP_LEN])
{
    for (unsigned k = 0; k < HUB_API_CHAN_MAP_LEN; k++) {
        if (m[k] != 0) {
            return false;
        }
    }
    return true;
}

hub_api_chan_applied_t hub_api_chan_map_applied(const uint8_t venue[HUB_API_CHAN_MAP_LEN], const hub_api_tx_map_t *tx,
                                                unsigned n)
{
    unsigned with_status = 0;
    bool all_reported = true;
    for (unsigned i = 0; i < n; i++) {
        if (!tx[i].have_status) {
            continue;
        }
        with_status++;
        if (map_zero(tx[i].map)) {
            all_reported = false; /* a STATUS without the map (older firmware) */
            continue;
        }
        if (tx[i].pending || memcmp(tx[i].map, venue, HUB_API_CHAN_MAP_LEN) != 0) {
            return HUB_API_CHAN_APPLIED_WAITING;
        }
    }
    return with_status == 0 || !all_reported ? HUB_API_CHAN_APPLIED_UNKNOWN : HUB_API_CHAN_APPLIED_ALL;
}

hub_api_err_t hub_api_chan_map_set_mask(uint16_t avoid, hub_api_chan_map_t *out, char *msg, size_t len)
{
    uint8_t map[HUB_API_CHAN_MAP_LEN];
    avoid = (uint16_t)(avoid & HUB_API_WIFI_ALL);
    const unsigned n = hub_api_chan_map_from_wifi(avoid, map);
    if (n < HUB_API_CHAN_MIN) {
        char words[48];
        wifi_words(avoid, words, sizeof words);
        say(msg, len, "Avoiding Wi-Fi %s leaves %u Bluetooth channels; at least %u are needed.", words, n,
            (unsigned)HUB_API_CHAN_MIN); /* at most 107 bytes: hub_ctl_result_t.message holds 128 */
        return HUB_API_ERR_BAD_ARG;
    }
    out->avoid_wifi = avoid;
    memcpy(out->map, map, sizeof map);
    out->channels = (uint8_t)n;
    out->crowded = n < HUB_API_CHAN_GOOD;
    out->stored = false;
    out->applied = HUB_API_CHAN_APPLIED_UNKNOWN;
    return HUB_API_OK;
}

hub_api_err_t hub_api_chan_map_set(const char *avoid_wifi, hub_api_chan_map_t *out, char *msg, size_t len)
{
    uint16_t avoid = 0;
    const hub_api_err_t e = hub_api_wifi_parse(avoid_wifi, &avoid, msg, len);
    return e != HUB_API_OK ? e : hub_api_chan_map_set_mask(avoid, out, msg, len);
}

const char *hub_api_chan_map_text(const hub_api_chan_map_t *m, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return buf;
    }
    const char *waiting =
        m->applied == HUB_API_CHAN_APPLIED_WAITING ? " The transmitters take it at their next start." : "";
    if (m->avoid_wifi == 0) {
        snprintf(buf, len, "Bluetooth channels: all %u (no Wi-Fi channel avoided).%s", (unsigned)HUB_API_CHAN_COUNT,
                 waiting);
        return buf;
    }
    char words[48];
    wifi_words(m->avoid_wifi, words, sizeof words);
    snprintf(buf, len, "Bluetooth channels: %u of %u, avoiding Wi-Fi %s%s.%s", (unsigned)m->channels,
             (unsigned)HUB_API_CHAN_COUNT, words,
             m->crowded ? " (fewer than 22: more collisions between the transmitters)" : "", waiting);
    return buf;
}

/* ------------------------------------------------------------------------- */
/* The transmitters' slots                                                    */
/* ------------------------------------------------------------------------- */

hub_api_tx_state_t hub_api_tx_health_state(uint8_t flags, uint8_t input_state)
{
    if (flags & HUB_API_HEALTH_NOT_FED) {
        return HUB_API_TX_NOT_FED;
    }
    if (input_state != HUB_API_INPUT_LOCKED) {
        return HUB_API_TX_NO_INPUT;
    }
    if (flags & (HUB_API_HEALTH_SILENT | HUB_API_HEALTH_DIGITAL_ZERO)) {
        return HUB_API_TX_SILENT;
    }
    if (flags & HUB_API_HEALTH_CLIPPED) {
        return HUB_API_TX_CLIPPING;
    }
    return HUB_API_TX_OK;
}

const char *hub_api_tx_health_state_name(hub_api_tx_state_t s)
{
    switch (s) {
        case HUB_API_TX_OK:
            return "ok";
        case HUB_API_TX_CLIPPING:
            return "clipping";
        case HUB_API_TX_SILENT:
            return "silent";
        case HUB_API_TX_NO_INPUT:
            return "no_input";
        case HUB_API_TX_NOT_FED:
            return "not_fed";
    }
    return "?";
}

const char *hub_api_tx_input_name(uint8_t input_state)
{
    static const char *const NAMES[] = {"no_clock", "locking", "locked"};
    return input_state <= HUB_API_INPUT_LOCKED ? NAMES[input_state] : "?";
}

float hub_api_dbfs_x10(int16_t x10)
{
    if (x10 <= HUB_API_DBFS_X10_FLOOR) {
        return -120.0f;
    }
    if (x10 >= 0) {
        return 0.0f;
    }
    return (float)x10 / 10.0f;
}

int hub_api_broadcast_at(const show_profile_t *p, char board, unsigned slot)
{
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        if (b->enabled && b->board == board && b->slot == slot) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* kit.ini                                                                    */
/* ------------------------------------------------------------------------- */

#define KIT_LATENCY_RULE "path_latency_us: 0 or 20000..1000000"

typedef enum { SEC_NONE = 0, SEC_AURACAST, SEC_RADIO, SEC_OTHER } kit_section_t;

static void trim(const char **s, const char **e)
{
    while (*s < *e && (is_space(**s) || **s == '\r')) {
        (*s)++;
    }
    while (*e > *s && (is_space((*e)[-1]) || (*e)[-1] == '\r')) {
        (*e)--;
    }
}

static bool word_is(const char *s, const char *e, const char *w)
{
    const size_t n = strlen(w);
    return (size_t)(e - s) == n && memcmp(s, w, n) == 0;
}

/* The first refusal is the one reported. */
static void refuse(bool *ok, int *bad_line, int line, char *msg, size_t len, const char *rule)
{
    if (*ok) {
        *ok = false;
        if (bad_line != NULL) {
            *bad_line = line;
        }
        say(msg, len, "%s", rule);
    }
}

bool hub_api_kit_parse(const char *text, size_t len, hub_api_kit_t *out, int *bad_line, char *msg, size_t msg_len)
{
    memset(out, 0, sizeof *out);
    if (bad_line != NULL) {
        *bad_line = 0;
    }
    if (msg != NULL && msg_len > 0) {
        msg[0] = '\0';
    }
    bool ok = true;
    if (len > HUB_API_KIT_MAX_BYTES) {
        refuse(&ok, bad_line, 0, msg, msg_len, "larger than 1024 bytes");
        return false;
    }
    const char *p = text, *end = text + len;
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3; /* a UTF-8 BOM (Windows Notepad) */
    }
    kit_section_t sec = SEC_NONE;
    unsigned seen_latency = 0, seen_avoid = 0;
    int line = 0;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *s = p, *e = nl != NULL ? nl : end;
        p = nl != NULL ? nl + 1 : end;
        line++;
        trim(&s, &e);
        if (s == e || *s == ';' || *s == '#') {
            continue;
        }
        if (*s == '[') {
            if (word_is(s, e, "[auracast]")) {
                sec = SEC_AURACAST;
            } else if (word_is(s, e, "[radio]")) {
                sec = SEC_RADIO;
            } else {
                sec = SEC_OTHER;
            }
            continue;
        }
        const char *eq = memchr(s, '=', (size_t)(e - s));
        if (eq == NULL) {
            continue; /* not a key: ignored, as other keys */
        }
        const char *ks = s, *ke = eq, *vs = eq + 1, *ve = e;
        trim(&ks, &ke);
        trim(&vs, &ve);
        if (sec == SEC_AURACAST && word_is(ks, ke, "path_latency_us")) {
            if (++seen_latency > 1) {
                out->has_latency = false;
                refuse(&ok, bad_line, line, msg, msg_len, "path_latency_us: set twice");
                continue;
            }
            uint32_t v = 0;
            bool good = (ve - vs) <= 7;
            for (const char *c = vs; good && c < ve; c++) {
                good = *c >= '0' && *c <= '9';
                v = v * 10u + (uint32_t)(*c - '0');
            }
            if (!good || !hub_api_latency_ok(v)) {
                refuse(&ok, bad_line, line, msg, msg_len, KIT_LATENCY_RULE);
            } else if (v != 0) { /* empty or 0: the estimate */
                out->has_latency = true;
                out->latency_us = v;
            }
        } else if (sec == SEC_RADIO && word_is(ks, ke, "avoid_wifi")) {
            if (++seen_avoid > 1) {
                out->has_avoid = false;
                out->avoid_wifi = 0;
                refuse(&ok, bad_line, line, msg, msg_len, "avoid_wifi: set twice");
                continue;
            }
            uint16_t avoid = 0;
            char why[160];
            hub_api_chan_map_t m;
            if (wifi_parse_n(vs, (size_t)(ve - vs), &avoid, why, sizeof why) != HUB_API_OK ||
                hub_api_chan_map_set_mask(avoid, &m, why, sizeof why) != HUB_API_OK) {
                refuse(&ok, bad_line, line, msg, msg_len, why);
            } else {
                out->has_avoid = true;
                out->avoid_wifi = avoid;
            }
        }
    }
    return ok;
}

size_t hub_api_kit_format(const hub_api_kit_t *k, char *buf, size_t cap)
{
    char list[40] = "";
    char lat[12] = "";
    if (k->has_avoid) {
        hub_api_wifi_list_text(k->avoid_wifi, list, sizeof list);
    }
    if (k->has_latency) {
        snprintf(lat, sizeof lat, "%lu", (unsigned long)k->latency_us);
    }
    const int n = snprintf(buf, cap,
                           "; Inclusia kit settings, written by the hub (docs/control-api.md \"The Auracast chain\").\n"
                           "; The hub rewrites this whole file when a setting changes: lines it does not know are not "
                           "kept.\n"
                           "[auracast]\n"
                           "path_latency_us = %s\n"
                           "[radio]\n"
                           "avoid_wifi = %s\n",
                           lat, list);
    return n < 0 || (size_t)n >= cap ? 0 : (size_t)n;
}
