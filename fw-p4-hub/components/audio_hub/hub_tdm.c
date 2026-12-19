/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_tdm.h"

#include <math.h>
#include <string.h>

#define METER_SHIFT  12                         /* word >> 12: 20-bit samples */
#define METER_FS     (1u << (31 - METER_SHIFT)) /* full scale at 20 bits: 2^19 */
#define METER_FLOOR  (-120.0f)                  /* = DSP_DBFS_FLOOR */

void hub_tdm_feed(const int32_t *bus0, const int32_t *bus1, int32_t *out0, int32_t *out1, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const int32_t *a = bus0 + (size_t)i * HUB_TDM_SLOTS;
        const int32_t *b = bus1 + (size_t)i * HUB_TDM_SLOTS;
        out0[i * 2] = a[0];
        out0[i * 2 + 1] = a[1];
        out1[i * 2] = hub_tdm_add_sat(b[0], a[2]);
        out1[i * 2 + 1] = hub_tdm_add_sat(b[1], a[3]);
    }
}

void hub_tdm_pack(int32_t *bus0, int32_t *bus1, uint32_t n, bool one_board, bool tag)
{
    for (uint32_t i = 0; i < n; i++) {
        int32_t *a = bus0 + (size_t)i * HUB_TDM_SLOTS;
        int32_t *b = bus1 + (size_t)i * HUB_TDM_SLOTS;
        if (one_board) {
            a[2] = hub_tdm_add_sat(a[2], b[0]);
            a[3] = hub_tdm_add_sat(a[3], b[1]);
        }
        for (int s = 0; s < HUB_TDM_SLOTS; s++) {
            a[s] = hub_tdm_word24(a[s]);
            b[s] = hub_tdm_word24(b[s]);
        }
    }
    if (tag) {
        hub_tdm_tag_frames(bus0, n, HUB_TDM_SLOTS);
        hub_tdm_tag_frames(bus1, n, HUB_TDM_SLOTS);
    }
}

void hub_tdm_fold_init(hub_tdm_fold_t *f, bool built)
{
    memset(f, 0, sizeof *f);
    f->built = built;
    f->auto_on = built; /* until the first map: the boot default as before */
}

bool hub_tdm_map_uses_board_b(const router_map_t *m)
{
    for (int s = 0; s < ROUTER_SIDES; s++) {
        if (m->src[1][s] != ROUTER_SILENCE) {
            return true;
        }
    }
    for (int j = 0; j < ROUTER_HI_SLOTS; j++) {
        if (m->hi_on[1][j] && m->hi_src[1][j] != ROUTER_SILENCE) {
            return true;
        }
    }
    return false;
}

bool hub_tdm_fold_map(hub_tdm_fold_t *f, const router_map_t *m)
{
    const bool on = f->built && hub_tdm_map_uses_board_b(m);
    const bool log = !f->decided || on != f->auto_on || f->overridden;
    f->decided = true;
    f->auto_on = on;
    f->overridden = false;
    return log;
}

void hub_tdm_fold_override(hub_tdm_fold_t *f, bool on)
{
    f->overridden = true;
    f->forced_on = on;
}

bool hub_tdm_fold_on(const hub_tdm_fold_t *f)
{
    return f->overridden ? f->forced_on : f->auto_on;
}

void hub_tdm_join(const int32_t *bus0, const int32_t *bus1, int32_t *out8, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        memcpy(out8 + (size_t)i * HUB_TDM_WIDE, bus0 + (size_t)i * HUB_TDM_SLOTS, HUB_TDM_SLOTS * sizeof(int32_t));
        memcpy(out8 + (size_t)i * HUB_TDM_WIDE + HUB_TDM_SLOTS, bus1 + (size_t)i * HUB_TDM_SLOTS,
               HUB_TDM_SLOTS * sizeof(int32_t));
    }
}

void hub_tdm_split(const int32_t *in8, int32_t *bus0, int32_t *bus1, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        memcpy(bus0 + (size_t)i * HUB_TDM_SLOTS, in8 + (size_t)i * HUB_TDM_WIDE, HUB_TDM_SLOTS * sizeof(int32_t));
        memcpy(bus1 + (size_t)i * HUB_TDM_SLOTS, in8 + (size_t)i * HUB_TDM_WIDE + HUB_TDM_SLOTS,
               HUB_TDM_SLOTS * sizeof(int32_t));
    }
}

void hub_tdm_delay(hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *bus0, int32_t *bus1, uint32_t n)
{
    int32_t *first = NULL;
    int32_t *second = NULL;
    const uint32_t n1 = hub_delay_line32_spans(l, n, &first, &second);
    hub_tdm_join(bus0, bus1, first, n1);
    if (second != NULL) {
        hub_tdm_join(bus0 + (size_t)n1 * HUB_TDM_SLOTS, bus1 + (size_t)n1 * HUB_TDM_SLOTS, second, n - n1);
    }
    hub_delay_line32_commit(l, n);
    hub_delay_line32_read_split(l, rd, bus0, bus1, n);
}

static void join_less_pair(const int32_t *bus0, const int32_t *bus1, int32_t *out6, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++, bus0 += HUB_TDM_SLOTS, bus1 += HUB_TDM_SLOTS, out6 += HUB_TDM_WIDE_LESS_PAIR) {
        out6[0] = bus0[0];
        out6[1] = bus0[1];
        out6[2] = bus0[2];
        out6[3] = bus0[3];
        out6[4] = bus1[0];
        out6[5] = bus1[1];
    }
}

void hub_tdm_delay_less_pair(hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *bus0, int32_t *bus1, uint32_t n)
{
    int32_t *first = NULL;
    int32_t *second = NULL;
    const uint32_t n1 = hub_delay_line32_spans(l, n, &first, &second);
    join_less_pair(bus0, bus1, first, n1);
    if (second != NULL) {
        join_less_pair(bus0 + (size_t)n1 * HUB_TDM_SLOTS, bus1 + (size_t)n1 * HUB_TDM_SLOTS, second, n - n1);
    }
    hub_delay_line32_commit(l, n);
    hub_delay_line32_read_4_2(l, rd, bus0, bus1, n);
}

void hub_tdm_from_stereo16(const int16_t *s0, const int16_t *s1, int32_t *bus0, int32_t *bus1, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        int32_t *a = bus0 + (size_t)i * HUB_TDM_SLOTS;
        int32_t *b = bus1 + (size_t)i * HUB_TDM_SLOTS;
        a[0] = (int32_t)s0[i * 2] * 65536;
        a[1] = (int32_t)s0[i * 2 + 1] * 65536;
        b[0] = (int32_t)s1[i * 2] * 65536;
        b[1] = (int32_t)s1[i * 2 + 1] * 65536;
        a[2] = a[3] = b[2] = b[3] = 0;
    }
}

void hub_tdm_meter_reset(hub_tdm_meter_t *m)
{
    memset(m, 0, sizeof *m);
}

/* One bus's running sums over a block, slot by slot in locals (block-cost 2026-10-26: as arrays they lived on the stack,
 * a load and a store per sample and sum; ~24 instructions a sample on the P4). */
typedef struct {
    uint64_t sq0, sq1, sq2, sq3;
    uint32_t pk0, pk1, pk2, pk3;
} meter_acc_t;

static inline void acc_word(uint64_t *sq, uint32_t *pk, int32_t word)
{
    const int32_t v = word >> METER_SHIFT;
    const uint32_t a = (uint32_t)(v < 0 ? -v : v);
    *sq += (uint64_t)((int64_t)v * v);
    if (a > *pk) {
        *pk = a;
    }
}

static inline void acc_frame(meter_acc_t *c, const int32_t *w)
{
    acc_word(&c->sq0, &c->pk0, w[0]);
    acc_word(&c->sq1, &c->pk1, w[1]);
    acc_word(&c->sq2, &c->pk2, w[2]);
    acc_word(&c->sq3, &c->pk3, w[3]);
}

static void acc_into(hub_tdm_meter_t *m, int bus, const meter_acc_t *c)
{
    const uint64_t sq[HUB_TDM_SLOTS] = {c->sq0, c->sq1, c->sq2, c->sq3};
    const uint32_t pk[HUB_TDM_SLOTS] = {c->pk0, c->pk1, c->pk2, c->pk3};
    for (int s = 0; s < HUB_TDM_SLOTS; s++) {
        m->sumsq[bus][s] += sq[s];
        if (pk[s] > m->peak[bus][s]) {
            m->peak[bus][s] = pk[s];
        }
    }
}

static void meter_bus(hub_tdm_meter_t *m, int bus, const int32_t *w, uint32_t n)
{
    meter_acc_t c = {0};
    for (uint32_t i = 0; i < n; i++, w += HUB_TDM_SLOTS) {
        acc_frame(&c, w);
    }
    acc_into(m, bus, &c);
}

void hub_tdm_meter_add(hub_tdm_meter_t *m, const int32_t *bus0, const int32_t *bus1, uint32_t n)
{
    meter_bus(m, 0, bus0, n);
    meter_bus(m, 1, bus1, n);
    m->frames += n;
}

void hub_tdm_pack_meter(hub_tdm_meter_t *m, int32_t *bus0, int32_t *bus1, uint32_t n, bool one_board, bool tag)
{
    /* The slot tags as OR masks (a packed word's low byte is 0), 0 without tag: no branch in the loops. */
    const int32_t t0 = tag ? (int32_t)(HUB_TDM_TAG_MARK | 0u) : 0;
    const int32_t t1 = tag ? (int32_t)(HUB_TDM_TAG_MARK | 1u) : 0;
    const int32_t t2 = tag ? (int32_t)(HUB_TDM_TAG_MARK | 2u) : 0;
    const int32_t t3 = tag ? (int32_t)(HUB_TDM_TAG_MARK | 3u) : 0;
    /* Bus 0 first: the fold adds bus 1's slots 0, 1 as they came from the router, before bus 1 is packed. */
    meter_acc_t c = {0};
    int32_t *a = bus0;
    const int32_t *b = bus1;
    for (uint32_t i = 0; i < n; i++, a += HUB_TDM_SLOTS, b += HUB_TDM_SLOTS) {
        if (one_board) {
            a[2] = hub_tdm_add_sat(a[2], b[0]);
            a[3] = hub_tdm_add_sat(a[3], b[1]);
        }
        a[0] = hub_tdm_word24(a[0]);
        a[1] = hub_tdm_word24(a[1]);
        a[2] = hub_tdm_word24(a[2]);
        a[3] = hub_tdm_word24(a[3]);
        acc_frame(&c, a);
        a[0] |= t0;
        a[1] |= t1;
        a[2] |= t2;
        a[3] |= t3;
    }
    acc_into(m, 0, &c);
    meter_acc_t d = {0};
    int32_t *w = bus1;
    for (uint32_t i = 0; i < n; i++, w += HUB_TDM_SLOTS) {
        w[0] = hub_tdm_word24(w[0]);
        w[1] = hub_tdm_word24(w[1]);
        w[2] = hub_tdm_word24(w[2]);
        w[3] = hub_tdm_word24(w[3]);
        acc_frame(&d, w);
        w[0] |= t0;
        w[1] |= t1;
        w[2] |= t2;
        w[3] |= t3;
    }
    acc_into(m, 1, &d);
    m->frames += n;
}

static float db_or_floor(float db)
{
    return db < METER_FLOOR ? METER_FLOOR : db;
}

void hub_tdm_meter_dbfs(const hub_tdm_meter_t *m, float rms[HUB_TDM_BUSES][HUB_TDM_SLOTS],
                        float peak[HUB_TDM_BUSES][HUB_TDM_SLOTS])
{
    for (int b = 0; b < HUB_TDM_BUSES; b++) {
        for (int s = 0; s < HUB_TDM_SLOTS; s++) {
            rms[b][s] = METER_FLOOR;
            peak[b][s] = METER_FLOOR;
            if (m->frames == 0) {
                continue;
            }
            if (m->sumsq[b][s] > 0) {
                const float ms = (float)((double)m->sumsq[b][s] / m->frames) / ((float)METER_FS * (float)METER_FS);
                rms[b][s] = db_or_floor(10.0f * log10f(ms));
            }
            if (m->peak[b][s] > 0) {
                peak[b][s] = db_or_floor(20.0f * log10f((float)m->peak[b][s] / (float)METER_FS));
            }
        }
    }
}
