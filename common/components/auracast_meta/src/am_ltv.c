/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_ltv.h"

#include <string.h>

#include "am_internal.h"

/* ---- Generic LTV ---- */

void am_ltv_iter_init(am_ltv_iter_t *it, const uint8_t *data, size_t len)
{
    it->data = data;
    it->len = data != NULL ? len : 0;
    it->off = 0;
}

int am_ltv_iter_next(am_ltv_iter_t *it, am_ltv_t *out)
{
    while (it->off < it->len) {
        uint8_t l = it->data[it->off];
        if (l == 0) {
            it->off++; /* empty LTV: skip */
            continue;
        }
        if (it->off + 1u + l > it->len) {
            return AM_ERR_MALFORMED;
        }
        out->type = it->data[it->off + 1];
        out->len = (uint8_t)(l - 1u);
        out->val = &it->data[it->off + 2];
        it->off += 1u + l;
        return 1;
    }
    return 0;
}

bool am_ltv_validate(const uint8_t *data, size_t len)
{
    am_ltv_iter_t it;
    am_ltv_t ltv;
    int rc;
    am_ltv_iter_init(&it, data, len);
    while ((rc = am_ltv_iter_next(&it, &ltv)) == 1) {
    }
    return rc == 0;
}

bool am_ltv_find(const uint8_t *data, size_t len, uint8_t type, am_ltv_t *out)
{
    am_ltv_iter_t it;
    am_ltv_t ltv;
    am_ltv_iter_init(&it, data, len);
    while (am_ltv_iter_next(&it, &ltv) == 1) {
        if (ltv.type == type) {
            if (out != NULL) {
                *out = ltv;
            }
            return true;
        }
    }
    return false;
}

int am_ltv_append(uint8_t *buf, size_t cap, size_t *len, uint8_t type, const void *val, uint8_t val_len)
{
    if (buf == NULL || len == NULL || (val == NULL && val_len != 0) || val_len > 254u) {
        return AM_ERR_INVALID;
    }
    if (*len + 2u + val_len > cap) {
        return AM_ERR_NOSPACE;
    }
    buf[*len] = (uint8_t)(val_len + 1u);
    buf[*len + 1] = type;
    if (val_len != 0) {
        memcpy(&buf[*len + 2], val, val_len);
    }
    *len += 2u + val_len;
    return 0;
}

/* ---- Codec_Specific_Configuration ---- */

static const uint32_t freq_table[] = {
    0u,      /* 0x00 RFU */
    8000u,   11025u, 16000u,  22050u,  24000u,  32000u, 44100u,
    48000u,  88200u, 96000u, 176400u, 192000u, 384000u,
};

int am_sampling_freq_code(uint32_t hz)
{
    for (size_t i = 1; i < sizeof freq_table / sizeof freq_table[0]; i++) {
        if (freq_table[i] == hz) {
            return (int)i;
        }
    }
    return -1;
}

uint32_t am_sampling_freq_hz(uint8_t code)
{
    if (code == 0 || code >= sizeof freq_table / sizeof freq_table[0]) {
        return 0;
    }
    return freq_table[code];
}

void am_codec_cfg_from_preset(const am_preset_t *p, am_codec_cfg_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    if (p == NULL) {
        return;
    }
    cfg->sampling_hz = p->sampling_hz;
    cfg->frame_duration_us = p->frame_duration_us;
    cfg->octets_per_frame = p->octets_per_frame;
}

int am_codec_cfg_build(const am_codec_cfg_t *cfg, uint8_t *out, size_t cap)
{
    if (cfg == NULL || out == NULL) {
        return AM_ERR_INVALID;
    }
    int freq = am_sampling_freq_code(cfg->sampling_hz);
    uint8_t dur;
    if (cfg->frame_duration_us == 7500u) {
        dur = AM_FRAME_DURATION_7_5MS;
    } else if (cfg->frame_duration_us == 10000u) {
        dur = AM_FRAME_DURATION_10MS;
    } else {
        return AM_ERR_INVALID;
    }
    if (freq < 0 || cfg->octets_per_frame == 0) {
        return AM_ERR_INVALID;
    }

    size_t len = 0;
    uint8_t f = (uint8_t)freq, tmp[4];
    int rc = am_ltv_append(out, cap, &len, AM_CC_SAMPLING_FREQ, &f, 1);
    if (rc == 0) {
        rc = am_ltv_append(out, cap, &len, AM_CC_FRAME_DURATION, &dur, 1);
    }
    if (rc == 0 && cfg->has_channel_allocation) {
        am_put_le32(tmp, cfg->channel_allocation);
        rc = am_ltv_append(out, cap, &len, AM_CC_CHANNEL_ALLOCATION, tmp, 4);
    }
    if (rc == 0) {
        am_put_le16(tmp, cfg->octets_per_frame);
        rc = am_ltv_append(out, cap, &len, AM_CC_OCTETS_PER_FRAME, tmp, 2);
    }
    if (rc == 0 && cfg->frame_blocks_per_sdu != 0) {
        rc = am_ltv_append(out, cap, &len, AM_CC_FRAME_BLOCKS_PER_SDU, &cfg->frame_blocks_per_sdu, 1);
    }
    return rc == 0 ? (int)len : rc;
}

int am_codec_cfg_parse(const uint8_t *data, size_t len, am_codec_cfg_t *cfg)
{
    am_ltv_iter_t it;
    am_ltv_t ltv;
    int rc;

    memset(cfg, 0, sizeof *cfg);
    am_ltv_iter_init(&it, data, len);
    while ((rc = am_ltv_iter_next(&it, &ltv)) == 1) {
        switch (ltv.type) {
            case AM_CC_SAMPLING_FREQ:
                if (ltv.len != 1) {
                    return AM_ERR_MALFORMED;
                }
                cfg->sampling_hz = am_sampling_freq_hz(ltv.val[0]);
                break;
            case AM_CC_FRAME_DURATION:
                if (ltv.len != 1) {
                    return AM_ERR_MALFORMED;
                }
                cfg->frame_duration_us = ltv.val[0] == AM_FRAME_DURATION_7_5MS  ? 7500u
                                         : ltv.val[0] == AM_FRAME_DURATION_10MS ? 10000u
                                                                                : 0u;
                break;
            case AM_CC_CHANNEL_ALLOCATION:
                if (ltv.len != 4) {
                    return AM_ERR_MALFORMED;
                }
                cfg->has_channel_allocation = true;
                cfg->channel_allocation = am_get_le32(ltv.val);
                break;
            case AM_CC_OCTETS_PER_FRAME:
                if (ltv.len != 2) {
                    return AM_ERR_MALFORMED;
                }
                cfg->octets_per_frame = am_get_le16(ltv.val);
                break;
            case AM_CC_FRAME_BLOCKS_PER_SDU:
                if (ltv.len != 1) {
                    return AM_ERR_MALFORMED;
                }
                cfg->frame_blocks_per_sdu = ltv.val[0];
                break;
            default:
                break; /* unknown / vendor types are ignored */
        }
    }
    return rc == 0 ? 0 : AM_ERR_MALFORMED;
}

/* ---- Metadata ---- */

void am_metadata_init(am_metadata_t *m)
{
    memset(m, 0, sizeof *m);
    m->streaming_contexts = AM_CONTEXT_MEDIA;
    m->parental_rating = -1;
}

bool am_language_valid(const char *iso639_3)
{
    if (iso639_3 == NULL) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (iso639_3[i] < 'a' || iso639_3[i] > 'z') {
            return false;
        }
    }
    return iso639_3[3] == '\0';
}

int am_metadata_build(const am_metadata_t *m, uint8_t *out, size_t cap)
{
    if (m == NULL || out == NULL) {
        return AM_ERR_INVALID;
    }
    size_t len = 0, pi_len = m->program_info != NULL ? strlen(m->program_info) : 0;
    uint8_t tmp[2];
    int rc = 0;

    if (pi_len > 253u || (pi_len > 0 && !am_utf8_valid((const uint8_t *)m->program_info, pi_len))) {
        return AM_ERR_INVALID;
    }
    if (m->language != NULL && !am_language_valid(m->language)) {
        return AM_ERR_INVALID;
    }
    if (m->parental_rating > 0xFF) {
        return AM_ERR_INVALID;
    }

    if (m->streaming_contexts != 0) {
        am_put_le16(tmp, m->streaming_contexts);
        rc = am_ltv_append(out, cap, &len, AM_MD_STREAMING_CONTEXTS, tmp, 2);
    }
    if (rc == 0 && pi_len > 0) {
        rc = am_ltv_append(out, cap, &len, AM_MD_PROGRAM_INFO, m->program_info, (uint8_t)pi_len);
    }
    if (rc == 0 && m->language != NULL) {
        rc = am_ltv_append(out, cap, &len, AM_MD_LANGUAGE, m->language, 3);
    }
    if (rc == 0 && m->parental_rating >= 0) {
        uint8_t r = (uint8_t)m->parental_rating;
        rc = am_ltv_append(out, cap, &len, AM_MD_PARENTAL_RATING, &r, 1);
    }
    if (rc == 0 && m->immediate_rendering) {
        rc = am_ltv_append(out, cap, &len, AM_MD_IMMEDIATE_RENDERING, NULL, 0);
    }
    return rc == 0 ? (int)len : rc;
}

int am_metadata_parse(const uint8_t *data, size_t len, am_metadata_view_t *out)
{
    am_ltv_iter_t it;
    am_ltv_t ltv;
    int rc;

    memset(out, 0, sizeof *out);
    out->parental_rating = -1;
    am_ltv_iter_init(&it, data, len);
    while ((rc = am_ltv_iter_next(&it, &ltv)) == 1) {
        switch (ltv.type) {
            case AM_MD_STREAMING_CONTEXTS:
                if (ltv.len != 2) {
                    return AM_ERR_MALFORMED;
                }
                out->has_streaming_contexts = true;
                out->streaming_contexts = am_get_le16(ltv.val);
                break;
            case AM_MD_PROGRAM_INFO:
                out->program_info = ltv.val;
                out->program_info_len = ltv.len;
                break;
            case AM_MD_LANGUAGE:
                if (ltv.len != 3) {
                    return AM_ERR_MALFORMED;
                }
                out->has_language = true;
                memcpy(out->language, ltv.val, 3);
                out->language[3] = '\0';
                break;
            case AM_MD_PARENTAL_RATING:
                if (ltv.len != 1) {
                    return AM_ERR_MALFORMED;
                }
                out->parental_rating = ltv.val[0];
                break;
            case AM_MD_IMMEDIATE_RENDERING:
                out->immediate_rendering = true;
                break;
            default:
                break;
        }
    }
    return rc == 0 ? 0 : AM_ERR_MALFORMED;
}
