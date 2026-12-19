/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_uri — Broadcast Audio URI (Bluetooth SIG BAU v1.0), used for the QR code on each seat
 * (study p.12). Syntax:
 *
 *   BLUETOOTH:UUID:184F;<ID>:<data>;...;;
 *
 * Fields written (in this order, optional ones only when set):
 *   BN  Broadcast_Name, base64 of UTF-8 (mandatory)
 *   SQ / HQ  quality flags 0/1
 *   AT  address type 0 = public, 1 = random     AD  address, 12 upper-case hex, MSB first
 *   AS  Advertising_SID (hex)                   BI  Broadcast_ID, 6 hex
 *   BC  Broadcast_Code, base64                  PI  PA interval, 4 hex (FFFF = unknown)
 *   NS  Num_Subgroups (hex), then per subgroup: BS BIS_Sync (hex), NB Num_BIS (hex), SM metadata (base64)
 *   PM  Public Broadcast Announcement metadata, base64
 * Hex values other than AD/BI/PI are written without leading zeros, as in the spec examples.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t bis_sync;          /* BS; 0 = omit */
    uint8_t num_bis;            /* NB; 0 = omit */
    const uint8_t *metadata;    /* SM; NULL = omit */
    uint8_t metadata_len;
} am_uri_subgroup_t;

typedef struct {
    const char *broadcast_name;          /* BN, required */
    int sq;                              /* SQ: -1 omit, 0/1 */
    int hq;                              /* HQ: -1 omit, 0/1 */
    const uint8_t *addr;                 /* AD: 6 bytes MSB first (as displayed); NULL = omit AD and AT */
    int addr_type;                       /* AT: 0 public, 1 random */
    int adv_sid;                         /* AS: -1 omit, 0..15 */
    bool has_broadcast_id;
    uint32_t broadcast_id;               /* BI */
    const uint8_t *broadcast_code;       /* BC: NULL = omit, 1..16 bytes */
    uint8_t broadcast_code_len;
    int32_t pa_interval;                 /* PI: -1 omit, 0..0xFFFF */
    bool emit_num_subgroups;             /* NS written only when true */
    uint8_t num_subgroups;               /* entries in subgroups[] */
    const am_uri_subgroup_t *subgroups;
    const uint8_t *pba_metadata;         /* PM: NULL = omit */
    uint8_t pba_metadata_len;
} am_uri_t;

/** All optional fields off (sq/hq/adv_sid/pa_interval = -1). */
void am_uri_init(am_uri_t *u, const char *broadcast_name);

/** Build the URI string (NUL-terminated). Returns its length or AM_ERR_*. */
int am_uri_build(const am_uri_t *u, char *out, size_t cap);

/** Standard base64 with '=' padding. Returns the encoded length (excluding NUL) or AM_ERR_NOSPACE. */
int am_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
