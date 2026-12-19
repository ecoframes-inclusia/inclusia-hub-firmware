/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* tx_rules — see tx_rules.h. No ESP-IDF calls: built for the host tests too. */
#include "tx_rules.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* Bounded copy; the link task validates lengths first, truncation is only a last line of defence. */
static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strnlen(src, cap - 1) : 0;
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

bcast_slot_cfg_t tx_sb_wanted(const link_set_broadcast_t *m, const bcast_slot_cfg_t *cur)
{
    bcast_slot_cfg_t s = *cur;
    copy_str(s.name, sizeof s.name, m->name);
    copy_str(s.lang, sizeof s.lang, m->lang);
    copy_str(s.program_info, sizeof s.program_info, m->program_info);
    if (m->broadcast_id != 0) {
        s.broadcast_id = m->broadcast_id & 0xffffff;
    }
    s.encrypted = m->encrypted != 0;
    memcpy(s.broadcast_code, m->broadcast_code, sizeof s.broadcast_code);
    return s;
}

bool tx_sb_high_reliability(const link_set_broadcast_t *m)
{
    return strncmp(m->preset, "24_2_2", sizeof m->preset) == 0;
}

bool tx_sb_labels_equal(const bcast_slot_cfg_t *a, const bcast_slot_cfg_t *b)
{
    return strcmp(a->name, b->name) == 0 && strcmp(a->lang, b->lang) == 0 &&
           strcmp(a->program_info, b->program_info) == 0;
}

bool tx_sb_slot_equal(const bcast_slot_cfg_t *a, const bcast_slot_cfg_t *b)
{
    return tx_sb_labels_equal(a, b) && a->broadcast_id == b->broadcast_id && a->encrypted == b->encrypted &&
           memcmp(a->broadcast_code, b->broadcast_code, sizeof a->broadcast_code) == 0;
}

bool tx_sb_route_differs(const tx_sb_held_t *held, const link_set_broadcast_t *m)
{
    return held->routes && m->i2s_channel != held->tdm_slot;
}

bool tx_sb_power_differs(const tx_sb_held_t *held, const link_set_broadcast_t *m)
{
    return m->tx_power_dbm != held->tx_power_dbm;
}

bool tx_sb_preset_differs(const char *build_preset, const link_set_broadcast_t *m)
{
    return m->preset[0] != '\0' && strncmp(m->preset, build_preset ? build_preset : "", sizeof m->preset) != 0;
}

tx_sb_action_t tx_sb_decide(const tx_sb_held_t *held, const link_set_broadcast_t *m, bool show_mode)
{
    bcast_slot_cfg_t want = tx_sb_wanted(m, held->slot);
    bool labels = !tx_sb_labels_equal(&want, held->slot);
    bool route = tx_sb_route_differs(held, m);
    /* Settings in the advertising data and the BIG: changing them needs a restart. */
    bool restart = want.broadcast_id != held->slot->broadcast_id || want.encrypted != held->slot->encrypted ||
                   memcmp(want.broadcast_code, held->slot->broadcast_code, sizeof want.broadcast_code) != 0;
    /* The power is set live (advertising sets and BIS by handle), the preset is the build's. */
    bool power = tx_sb_power_differs(held, m);

    if (show_mode && (restart || power)) {
        return TX_SB_LOCKED;
    }
    if (restart) {
        return TX_SB_RECONFIGURE;
    }
    if (labels) {
        return TX_SB_RELABEL;
    }
    if (power) {
        return TX_SB_POWER;
    }
    return route ? TX_SB_ROUTE : TX_SB_SAME;
}

uint8_t tx_sb_ack(tx_sb_action_t a)
{
    return a == TX_SB_LOCKED ? LINK_ACK_LOCKED : LINK_ACK_OK;
}

tx_cm_action_t tx_chan_map_decide(const uint8_t map[LINK_CHAN_MAP_LEN], uint8_t flags,
                                  const uint8_t in_use[LINK_CHAN_MAP_LEN], bool on_air)
{
    if (!link_chan_map_valid(map)) {
        return TX_CM_BAD_ARGS;
    }
    bool same = memcmp(map, in_use, LINK_CHAN_MAP_LEN) == 0;
    if (flags & LINK_CHAN_MAP_NEXT_START) {
        return same ? TX_CM_DROP_PENDING : TX_CM_PENDING;
    }
    if (same) {
        return TX_CM_SAME;
    }
    return on_air ? TX_CM_BUSY : TX_CM_APPLY_NOW;
}

uint8_t tx_chan_map_ack(tx_cm_action_t a)
{
    return a == TX_CM_BAD_ARGS ? LINK_ACK_BAD_ARGS : a == TX_CM_BUSY ? LINK_ACK_BUSY : LINK_ACK_OK;
}

const char *tx_sb_action_name(tx_sb_action_t a)
{
    switch (a) {
        case TX_SB_SAME:
            return "same";
        case TX_SB_LATER:
            return "later";
        case TX_SB_RELABEL:
            return "relabel";
        case TX_SB_RECONFIGURE:
            return "reconfigure";
        case TX_SB_LOCKED:
            return "locked";
        case TX_SB_ROUTE:
            return "route";
        case TX_SB_POWER:
            return "power";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Transmit power                                                             */
/* ------------------------------------------------------------------------- */

static const int8_t k_level_dbm[TX_POWER_LEVELS] = {-24, -21, -18, -15, -12, -9, -6, -3, 0, 3,
                                                    6,   9,   12,  15,  16,  17, 18, 19, 20};

int8_t tx_power_level_dbm(int level)
{
    return k_level_dbm[level < 0 ? 0 : level >= TX_POWER_LEVELS ? TX_POWER_LEVELS - 1 : level];
}

int tx_power_pick(int8_t requested, int8_t dflt_dbm, int8_t max_dbm, int8_t *eff_dbm, bool *clamped)
{
    int want = requested == TX_POWER_DEFAULT_REQUEST ? dflt_dbm : requested;
    bool cut = want > max_dbm;
    if (cut) {
        want = max_dbm;
    }
    int level = 0;
    for (int i = 0; i < TX_POWER_LEVELS; i++) {
        if (k_level_dbm[i] <= want) {
            level = i;
        }
    }
    if (eff_dbm) {
        *eff_dbm = k_level_dbm[level];
    }
    if (clamped) {
        *clamped = cut;
    }
    return level;
}

/* ------------------------------------------------------------------------- */
/* Language codes                                                             */
/* ------------------------------------------------------------------------- */

typedef struct {
    char from[4];
    char to[4];
} lang_map_t;

/* ISO 639-2/B -> ISO 639-2/T (= ISO 639-3): all twenty pairs (SIL code tables). */
static const lang_map_t k_639_2b[] = {
    {"alb", "sqi"}, {"arm", "hye"}, {"baq", "eus"}, {"bur", "mya"}, {"chi", "zho"},
    {"cze", "ces"}, {"dut", "nld"}, {"fre", "fra"}, {"geo", "kat"}, {"ger", "deu"},
    {"gre", "ell"}, {"ice", "isl"}, {"mac", "mkd"}, {"mao", "mri"}, {"may", "msa"},
    {"per", "fas"}, {"rum", "ron"}, {"slo", "slk"}, {"tib", "bod"}, {"wel", "cym"},
};

/* ISO 639-1 -> ISO 639-3 for the languages a festival programme may carry. */
static const lang_map_t k_639_1[] = {
    {"af", "afr"}, {"am", "amh"}, {"ar", "ara"}, {"az", "aze"}, {"be", "bel"}, {"bg", "bul"},
    {"bn", "ben"}, {"bo", "bod"}, {"bs", "bos"}, {"ca", "cat"}, {"cs", "ces"}, {"cy", "cym"},
    {"da", "dan"}, {"de", "deu"}, {"el", "ell"}, {"en", "eng"}, {"eo", "epo"}, {"es", "spa"},
    {"et", "est"}, {"eu", "eus"}, {"fa", "fas"}, {"fi", "fin"}, {"fr", "fra"}, {"ga", "gle"},
    {"gl", "glg"}, {"ha", "hau"}, {"he", "heb"}, {"hi", "hin"}, {"hr", "hrv"}, {"hu", "hun"},
    {"hy", "hye"}, {"id", "ind"}, {"ig", "ibo"}, {"is", "isl"}, {"it", "ita"}, {"ja", "jpn"},
    {"ka", "kat"}, {"kk", "kaz"}, {"km", "khm"}, {"ko", "kor"}, {"ku", "kur"}, {"la", "lat"},
    {"lb", "ltz"}, {"lo", "lao"}, {"lt", "lit"}, {"lv", "lav"}, {"mk", "mkd"}, {"mn", "mon"},
    {"ms", "msa"}, {"mt", "mlt"}, {"my", "mya"}, {"nb", "nob"}, {"ne", "nep"}, {"nl", "nld"},
    {"nn", "nno"}, {"no", "nor"}, {"pl", "pol"}, {"ps", "pus"}, {"pt", "por"}, {"ro", "ron"},
    {"ru", "rus"}, {"si", "sin"}, {"sk", "slk"}, {"sl", "slv"}, {"so", "som"}, {"sq", "sqi"},
    {"sr", "srp"}, {"sv", "swe"}, {"sw", "swa"}, {"ta", "tam"}, {"th", "tha"}, {"tl", "tgl"},
    {"tr", "tur"}, {"uk", "ukr"}, {"ur", "urd"}, {"uz", "uzb"}, {"vi", "vie"}, {"xh", "xho"},
    {"yo", "yor"}, {"zh", "zho"}, {"zu", "zul"},
};

static const char *lang_lookup(const lang_map_t *map, size_t n, const char *code)
{
    for (size_t i = 0; i < n; i++) {
        if (strcmp(map[i].from, code) == 0) {
            return map[i].to;
        }
    }
    return NULL;
}

bool tx_lang_normalize(const char *in, char out[4])
{
    char low[4] = {0};
    size_t n = in ? strnlen(in, 4) : 0;
    if (n > 3) {
        n = 0; /* not a code: left to the caller's validation */
    }
    for (size_t i = 0; i < n; i++) {
        char ch = in[i];
        low[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
    }
    const char *to = n == 3   ? lang_lookup(k_639_2b, sizeof k_639_2b / sizeof k_639_2b[0], low)
                     : n == 2 ? lang_lookup(k_639_1, sizeof k_639_1 / sizeof k_639_1[0], low)
                              : NULL;
    if (to == NULL && n == 3) {
        to = low; /* already ISO 639-3, perhaps in capitals */
    }
    if (to == NULL) {
        copy_str(out, 4, in);
        return false;
    }
    copy_str(out, 4, to);
    return strcmp(out, in) != 0;
}

bool tx_bt_assert_boot(tx_bt_assert_t *r, bool power_on, tx_bt_assert_t *out)
{
    if (power_on || r->magic != TX_BT_ASSERT_MAGIC || r->kind > TX_BT_ASSERT_LINE || r->nparams > 2) {
        memset(r, 0, sizeof *r);
        r->magic = TX_BT_ASSERT_MAGIC;
        return false;
    }
    if (!r->pending) {
        return false;
    }
    r->pending = 0;
    if (out != NULL) {
        *out = *r;
    }
    return true;
}

int tx_bt_assert_text(const tx_bt_assert_t *r, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    const char *what = r->kind == TX_BT_ASSERT_LINE ? "controller assert at line" : "controller assert";
    int n;
    if (r->nparams == 0) {
        n = snprintf(buf, len, "%s %" PRIu32, what, r->id);
    } else if (r->nparams == 1) {
        n = snprintf(buf, len, "%s %" PRIu32 " (0x%" PRIx32 ")", what, r->id, r->p1);
    } else {
        n = snprintf(buf, len, "%s %" PRIu32 " (0x%" PRIx32 ", 0x%" PRIx32 ")", what, r->id, r->p1, r->p2);
    }
    if (n >= 0 && (size_t)n < len) {
        n += snprintf(buf + n, len - (size_t)n, ", %" PRIu32 " since power-on", r->count);
    }
    return n < 0 ? 0 : (size_t)n < len ? n : (int)len - 1;
}
