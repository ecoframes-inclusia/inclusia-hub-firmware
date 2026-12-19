/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_adv.h"

#include <string.h>

#include "am_base.h"
#include "am_internal.h"
#include "am_ltv.h"

/* Decode one code point; returns its length in bytes or 0 if invalid. */
static size_t utf8_next(const uint8_t *s, size_t len, uint32_t *cp)
{
    uint8_t c = s[0];
    size_t n;
    uint32_t v, min;

    if (c < 0x80) {
        *cp = c;
        return 1;
    } else if ((c & 0xE0) == 0xC0) {
        n = 2;
        v = c & 0x1Fu;
        min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3;
        v = c & 0x0Fu;
        min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4;
        v = c & 0x07u;
        min = 0x10000;
    } else {
        return 0;
    }
    if (n > len) {
        return 0;
    }
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return 0;
        }
        v = (v << 6) | (s[i] & 0x3Fu);
    }
    if (v < min || v > 0x10FFFFu || (v >= 0xD800u && v <= 0xDFFFu)) {
        return 0;
    }
    *cp = v;
    return n;
}

int am_utf8_codepoints(const uint8_t *s, size_t len)
{
    int count = 0;
    size_t off = 0;
    uint32_t cp;
    if (s == NULL) {
        return -1;
    }
    while (off < len) {
        size_t n = utf8_next(&s[off], len - off, &cp);
        if (n == 0) {
            return -1;
        }
        off += n;
        count++;
    }
    return count;
}

bool am_utf8_valid(const uint8_t *s, size_t len)
{
    return am_utf8_codepoints(s, len) >= 0;
}

bool am_broadcast_name_valid(const char *name)
{
    if (name == NULL) {
        return false;
    }
    size_t len = strlen(name);
    if (len > AM_BROADCAST_NAME_MAX_BYTES) {
        return false;
    }
    int chars = am_utf8_codepoints((const uint8_t *)name, len);
    if (chars < AM_BROADCAST_NAME_MIN_CHARS || chars > AM_BROADCAST_NAME_MAX_CHARS) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if ((uint8_t)name[i] < 0x20 || (uint8_t)name[i] == 0x7F) {
            return false; /* human-readable only */
        }
    }
    return true;
}

int am_ad_append(uint8_t *buf, size_t cap, size_t *len, uint8_t ad_type, const void *data, size_t data_len)
{
    if (buf == NULL || len == NULL || (data == NULL && data_len != 0) || data_len > 254u) {
        return AM_ERR_INVALID;
    }
    if (*len + 2u + data_len > cap) {
        return AM_ERR_NOSPACE;
    }
    buf[*len] = (uint8_t)(data_len + 1u);
    buf[*len + 1] = ad_type;
    if (data_len != 0) {
        memcpy(&buf[*len + 2], data, data_len);
    }
    *len += 2u + data_len;
    return 0;
}

int am_svcdata_broadcast_audio(uint32_t broadcast_id, uint8_t *out, size_t cap)
{
    if (out == NULL || broadcast_id > 0xFFFFFFu) {
        return AM_ERR_INVALID;
    }
    if (cap < 5) {
        return AM_ERR_NOSPACE;
    }
    am_put_le16(out, AM_UUID_BROADCAST_AUDIO_ANNOUNCE);
    am_put_le24(&out[2], broadcast_id);
    return 5;
}

uint8_t am_pba_features(bool encrypted, bool sq, bool hq)
{
    return (uint8_t)((encrypted ? AM_PBA_FEATURE_ENCRYPTED : 0u) | (sq ? AM_PBA_FEATURE_SQ : 0u) |
                     (hq ? AM_PBA_FEATURE_HQ : 0u));
}

int am_svcdata_pba(uint8_t features, const uint8_t *metadata, uint8_t metadata_len, uint8_t *out, size_t cap)
{
    if (out == NULL || (metadata == NULL && metadata_len != 0) || (features & 0xF8u) != 0 ||
        (metadata_len != 0 && !am_ltv_validate(metadata, metadata_len))) {
        return AM_ERR_INVALID;
    }
    size_t total = 4u + metadata_len;
    if (cap < total) {
        return AM_ERR_NOSPACE;
    }
    am_put_le16(out, AM_UUID_PUBLIC_BROADCAST_ANNOUNCE);
    out[2] = features;
    out[3] = metadata_len;
    if (metadata_len != 0) {
        memcpy(&out[4], metadata, metadata_len);
    }
    return (int)total;
}

int am_auracast_adv_build(const am_auracast_adv_t *a, uint8_t *out, size_t cap)
{
    if (a == NULL || out == NULL || !am_broadcast_name_valid(a->broadcast_name)) {
        return AM_ERR_INVALID;
    }
    uint8_t sd[4 + 255];
    size_t len = 0;
    int n = am_svcdata_broadcast_audio(a->broadcast_id, sd, sizeof sd);
    if (n < 0) {
        return n;
    }
    int rc = am_ad_append(out, cap, &len, AM_AD_TYPE_SERVICE_DATA16, sd, (size_t)n);
    if (rc != 0) {
        return rc;
    }
    n = am_svcdata_pba(am_pba_features(a->encrypted, a->sq, a->hq), a->pba_metadata, a->pba_metadata_len, sd,
                       sizeof sd);
    if (n < 0) {
        return n;
    }
    if ((size_t)n > 254u) {
        return AM_ERR_INVALID;
    }
    rc = am_ad_append(out, cap, &len, AM_AD_TYPE_SERVICE_DATA16, sd, (size_t)n);
    if (rc == 0) {
        rc = am_ad_append(out, cap, &len, AM_AD_TYPE_BROADCAST_NAME, a->broadcast_name, strlen(a->broadcast_name));
    }
    return rc == 0 ? (int)len : rc;
}

uint32_t am_broadcast_id_derive(const uint8_t addr[6], uint8_t slot)
{
    /* FNV-1a 32 over a fixed tag, the address and the slot, folded to 24 bits. */
    static const uint8_t tag[4] = {'A', 'C', 'B', 'I'};
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof tag; i++) {
        h = (h ^ tag[i]) * 16777619u;
    }
    for (size_t i = 0; i < 6; i++) {
        h = (h ^ (addr != NULL ? addr[i] : 0u)) * 16777619u;
    }
    h = (h ^ slot) * 16777619u;
    uint32_t id = (h ^ (h >> 24)) & 0xFFFFFFu;
    if (id == 0u) {
        id = 0x000001u;
    } else if (id == 0xFFFFFFu) {
        id = 0xFFFFFEu;
    }
    return id;
}
