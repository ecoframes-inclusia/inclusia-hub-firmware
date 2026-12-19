/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_base — Broadcast Audio Source Endpoint (BASE) builder and parser (BAP 3.7.2.2).
 *
 * The BASE is carried in periodic advertising as Service Data with the Basic Audio
 * Announcement Service UUID 0x1851:
 *
 *   Presentation_Delay (3, LE, us) | Num_Subgroups (1)
 *   per subgroup:  Num_BIS (1) | Codec_ID (5) | CC_Len (1) | Codec_Specific_Configuration (level 2)
 *                  | Metadata_Len (1) | Metadata
 *     per BIS:     BIS_index (1) | CC_Len (1) | Codec_Specific_Configuration (level 3)
 *
 * The parser does not copy: every pointer refers to the parsed buffer. fw-s31-monitor uses it
 * to find our broadcasts and read language / program info per subgroup.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am_ltv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AM_UUID_BASS                   0x184Fu /* Broadcast Audio Scan Service (also the BAU "UUID") */
#define AM_UUID_BASIC_AUDIO_ANNOUNCE   0x1851u /* carries the BASE */
#define AM_UUID_BROADCAST_AUDIO_ANNOUNCE 0x1852u
#define AM_UUID_PUBLIC_BROADCAST_ANNOUNCE 0x1856u

#define AM_BASE_MAX_SUBGROUPS 8
#define AM_BASE_MAX_BIS       8 /* per subgroup */

#define AM_CODEC_ID_LC3 0x06

typedef struct {
    uint8_t bis_index;           /* 1..31, unique within the BIG */
    const uint8_t *codec_cfg;    /* level-3 LTVs (e.g. channel allocation); may be NULL */
    uint8_t codec_cfg_len;
} am_base_bis_t;

typedef struct {
    uint8_t codec_id[5];         /* Coding_Format, Company_ID (LE), Vendor_Codec_ID (LE) */
    const uint8_t *codec_cfg;    /* level-2 LTVs */
    uint8_t codec_cfg_len;
    const uint8_t *metadata;     /* level-2 metadata LTVs (language, program info...) */
    uint8_t metadata_len;
    uint8_t num_bis;
    am_base_bis_t bis[AM_BASE_MAX_BIS];
} am_base_subgroup_t;

typedef struct {
    uint32_t presentation_delay_us; /* 24-bit */
    uint8_t num_subgroups;
    am_base_subgroup_t subgroups[AM_BASE_MAX_SUBGROUPS];
} am_base_t;

/** Set codec_id to LC3 (06 0000 0000). */
void am_base_set_lc3(am_base_subgroup_t *sg);

/**
 * Serialise the BASE. With include_uuid the output starts with the 16-bit UUID 0x1851
 * (LE), i.e. it is the complete Service Data payload. Returns bytes written or AM_ERR_*.
 */
int am_base_build(const am_base_t *base, bool include_uuid, uint8_t *out, size_t cap);

/**
 * Parse a BASE (with or without the leading 0x1851 UUID). Validates structure, LTV
 * well-formedness and BIS index range/uniqueness. Returns 0 or AM_ERR_*.
 */
int am_base_parse(const uint8_t *data, size_t len, bool has_uuid, am_base_t *out);

/** Total number of BIS across all subgroups. */
unsigned am_base_bis_count(const am_base_t *base);

#ifdef __cplusplus
}
#endif
