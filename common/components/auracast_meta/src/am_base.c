/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_base.h"

#include <string.h>

#include "am_internal.h"

void am_base_set_lc3(am_base_subgroup_t *sg)
{
    memset(sg->codec_id, 0, sizeof sg->codec_id);
    sg->codec_id[0] = AM_CODEC_ID_LC3;
}

unsigned am_base_bis_count(const am_base_t *base)
{
    unsigned n = 0;
    for (unsigned i = 0; base != NULL && i < base->num_subgroups && i < AM_BASE_MAX_SUBGROUPS; i++) {
        n += base->subgroups[i].num_bis;
    }
    return n;
}

typedef struct {
    uint8_t *p;
    size_t cap;
    size_t len;
    bool overflow;
} wr_t;

static void wr_u8(wr_t *w, uint8_t v)
{
    if (w->len + 1 > w->cap) {
        w->overflow = true;
        return;
    }
    w->p[w->len++] = v;
}

static void wr_mem(wr_t *w, const uint8_t *src, size_t n)
{
    if (n == 0) {
        return;
    }
    if (w->len + n > w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(&w->p[w->len], src, n);
    w->len += n;
}

int am_base_build(const am_base_t *base, bool include_uuid, uint8_t *out, size_t cap)
{
    if (base == NULL || out == NULL || base->num_subgroups == 0 || base->num_subgroups > AM_BASE_MAX_SUBGROUPS ||
        base->presentation_delay_us > 0xFFFFFFu) {
        return AM_ERR_INVALID;
    }
    uint32_t seen = 0; /* BIS index bitmap */
    wr_t w = {.p = out, .cap = cap};
    uint8_t tmp[3];

    if (include_uuid) {
        am_put_le16(tmp, AM_UUID_BASIC_AUDIO_ANNOUNCE);
        wr_mem(&w, tmp, 2);
    }
    am_put_le24(tmp, base->presentation_delay_us);
    wr_mem(&w, tmp, 3);
    wr_u8(&w, base->num_subgroups);

    for (unsigned s = 0; s < base->num_subgroups; s++) {
        const am_base_subgroup_t *sg = &base->subgroups[s];
        if (sg->num_bis == 0 || sg->num_bis > AM_BASE_MAX_BIS ||
            (sg->codec_cfg_len != 0 && (sg->codec_cfg == NULL || !am_ltv_validate(sg->codec_cfg, sg->codec_cfg_len))) ||
            (sg->metadata_len != 0 && (sg->metadata == NULL || !am_ltv_validate(sg->metadata, sg->metadata_len)))) {
            return AM_ERR_INVALID;
        }
        wr_u8(&w, sg->num_bis);
        wr_mem(&w, sg->codec_id, 5);
        wr_u8(&w, sg->codec_cfg_len);
        wr_mem(&w, sg->codec_cfg, sg->codec_cfg_len);
        wr_u8(&w, sg->metadata_len);
        wr_mem(&w, sg->metadata, sg->metadata_len);
        for (unsigned b = 0; b < sg->num_bis; b++) {
            const am_base_bis_t *bis = &sg->bis[b];
            if (bis->bis_index < 1 || bis->bis_index > 31 || (seen & (1u << bis->bis_index)) != 0 ||
                (bis->codec_cfg_len != 0 &&
                 (bis->codec_cfg == NULL || !am_ltv_validate(bis->codec_cfg, bis->codec_cfg_len)))) {
                return AM_ERR_INVALID;
            }
            seen |= 1u << bis->bis_index;
            wr_u8(&w, bis->bis_index);
            wr_u8(&w, bis->codec_cfg_len);
            wr_mem(&w, bis->codec_cfg, bis->codec_cfg_len);
        }
    }
    return w.overflow ? AM_ERR_NOSPACE : (int)w.len;
}

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t off;
} rd_t;

static bool rd_u8(rd_t *r, uint8_t *v)
{
    if (r->off + 1 > r->len) {
        return false;
    }
    *v = r->p[r->off++];
    return true;
}

static bool rd_ptr(rd_t *r, size_t n, const uint8_t **v)
{
    if (r->off + n > r->len) {
        return false;
    }
    *v = n != 0 ? &r->p[r->off] : NULL;
    r->off += n;
    return true;
}

int am_base_parse(const uint8_t *data, size_t len, bool has_uuid, am_base_t *out)
{
    if (data == NULL || out == NULL) {
        return AM_ERR_INVALID;
    }
    memset(out, 0, sizeof *out);
    rd_t r = {.p = data, .len = len};
    const uint8_t *p;
    uint32_t seen = 0;

    if (has_uuid) {
        if (!rd_ptr(&r, 2, &p) || am_get_le16(p) != AM_UUID_BASIC_AUDIO_ANNOUNCE) {
            return AM_ERR_MALFORMED;
        }
    }
    if (!rd_ptr(&r, 3, &p) || !rd_u8(&r, &out->num_subgroups)) {
        return AM_ERR_MALFORMED;
    }
    out->presentation_delay_us = am_get_le24(p);
    if (out->num_subgroups == 0 || out->num_subgroups > AM_BASE_MAX_SUBGROUPS) {
        return AM_ERR_MALFORMED;
    }

    for (unsigned s = 0; s < out->num_subgroups; s++) {
        am_base_subgroup_t *sg = &out->subgroups[s];
        if (!rd_u8(&r, &sg->num_bis) || sg->num_bis == 0 || sg->num_bis > AM_BASE_MAX_BIS ||
            !rd_ptr(&r, 5, &p)) {
            return AM_ERR_MALFORMED;
        }
        memcpy(sg->codec_id, p, 5);
        if (!rd_u8(&r, &sg->codec_cfg_len) || !rd_ptr(&r, sg->codec_cfg_len, &sg->codec_cfg) ||
            !am_ltv_validate(sg->codec_cfg, sg->codec_cfg_len)) {
            return AM_ERR_MALFORMED;
        }
        if (!rd_u8(&r, &sg->metadata_len) || !rd_ptr(&r, sg->metadata_len, &sg->metadata) ||
            !am_ltv_validate(sg->metadata, sg->metadata_len)) {
            return AM_ERR_MALFORMED;
        }
        for (unsigned b = 0; b < sg->num_bis; b++) {
            am_base_bis_t *bis = &sg->bis[b];
            if (!rd_u8(&r, &bis->bis_index) || bis->bis_index < 1 || bis->bis_index > 31 ||
                (seen & (1u << bis->bis_index)) != 0) {
                return AM_ERR_MALFORMED;
            }
            seen |= 1u << bis->bis_index;
            if (!rd_u8(&r, &bis->codec_cfg_len) || !rd_ptr(&r, bis->codec_cfg_len, &bis->codec_cfg) ||
                !am_ltv_validate(bis->codec_cfg, bis->codec_cfg_len)) {
                return AM_ERR_MALFORMED;
            }
        }
    }
    /* Trailing bytes are not allowed: the BASE fills the service data exactly. */
    return r.off == r.len ? 0 : AM_ERR_MALFORMED;
}
