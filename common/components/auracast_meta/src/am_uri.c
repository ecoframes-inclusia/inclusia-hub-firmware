/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_uri.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "am_adv.h"
#include "am_ltv.h"

int am_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = 4 * ((len + 2) / 3);
    if (out == NULL || (in == NULL && len != 0) || need + 1 > cap) {
        return AM_ERR_NOSPACE;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (i + 2 < len) {
            v |= in[i + 2];
        }
        out[o++] = tbl[(v >> 18) & 0x3F];
        out[o++] = tbl[(v >> 12) & 0x3F];
        out[o++] = i + 1 < len ? tbl[(v >> 6) & 0x3F] : '=';
        out[o++] = i + 2 < len ? tbl[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return (int)o;
}

void am_uri_init(am_uri_t *u, const char *broadcast_name)
{
    memset(u, 0, sizeof *u);
    u->broadcast_name = broadcast_name;
    u->sq = -1;
    u->hq = -1;
    u->adv_sid = -1;
    u->pa_interval = -1;
}

typedef struct {
    char *p;
    size_t cap;
    size_t len;
    bool overflow;
} sb_t;

static void sb_printf(sb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void sb_printf(sb_t *b, const char *fmt, ...)
{
    if (b->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= b->cap - b->len) {
        b->overflow = true;
        return;
    }
    b->len += (size_t)n;
}

static void sb_base64_field(sb_t *b, const char *id, const uint8_t *data, size_t len)
{
    if (b->overflow) {
        return;
    }
    sb_printf(b, "%s:", id);
    if (b->overflow) {
        return;
    }
    int n = am_base64_encode(data, len, b->p + b->len, b->cap - b->len);
    if (n < 0) {
        b->overflow = true;
        return;
    }
    b->len += (size_t)n;
    sb_printf(b, ";");
}

int am_uri_build(const am_uri_t *u, char *out, size_t cap)
{
    if (u == NULL || out == NULL || cap == 0 || !am_broadcast_name_valid(u->broadcast_name) ||
        u->sq > 1 || u->hq > 1 || u->adv_sid > 15 || u->pa_interval > 0xFFFF ||
        (u->addr != NULL && (u->addr_type < 0 || u->addr_type > 1)) ||
        (u->has_broadcast_id && u->broadcast_id > 0xFFFFFFu) ||
        (u->broadcast_code != NULL && (u->broadcast_code_len == 0 || u->broadcast_code_len > 16)) ||
        (u->num_subgroups != 0 && u->subgroups == NULL) || u->num_subgroups > 31) {
        return AM_ERR_INVALID;
    }
    sb_t b = {.p = out, .cap = cap};

    sb_printf(&b, "BLUETOOTH:UUID:184F;");
    sb_base64_field(&b, "BN", (const uint8_t *)u->broadcast_name, strlen(u->broadcast_name));
    if (u->sq >= 0) {
        sb_printf(&b, "SQ:%d;", u->sq);
    }
    if (u->hq >= 0) {
        sb_printf(&b, "HQ:%d;", u->hq);
    }
    if (u->addr != NULL) {
        sb_printf(&b, "AT:%d;AD:%02X%02X%02X%02X%02X%02X;", u->addr_type, u->addr[0], u->addr[1], u->addr[2],
                  u->addr[3], u->addr[4], u->addr[5]);
    }
    if (u->adv_sid >= 0) {
        sb_printf(&b, "AS:%X;", (unsigned)u->adv_sid);
    }
    if (u->has_broadcast_id) {
        sb_printf(&b, "BI:%06" PRIX32 ";", u->broadcast_id);
    }
    if (u->broadcast_code != NULL) {
        sb_base64_field(&b, "BC", u->broadcast_code, u->broadcast_code_len);
    }
    if (u->pa_interval >= 0) {
        sb_printf(&b, "PI:%04" PRIX32 ";", (uint32_t)u->pa_interval);
    }
    if (u->emit_num_subgroups) {
        sb_printf(&b, "NS:%X;", (unsigned)u->num_subgroups);
    }
    for (unsigned i = 0; i < u->num_subgroups; i++) {
        const am_uri_subgroup_t *sg = &u->subgroups[i];
        if (sg->bis_sync != 0) {
            sb_printf(&b, "BS:%" PRIX32 ";", sg->bis_sync);
        }
        if (sg->num_bis != 0) {
            sb_printf(&b, "NB:%X;", (unsigned)sg->num_bis);
        }
        if (sg->metadata != NULL) {
            sb_base64_field(&b, "SM", sg->metadata, sg->metadata_len);
        }
    }
    if (u->pba_metadata != NULL) {
        sb_base64_field(&b, "PM", u->pba_metadata, u->pba_metadata_len);
    }
    sb_printf(&b, ";");
    return b.overflow ? AM_ERR_NOSPACE : (int)b.len;
}
