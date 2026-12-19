/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_adv — extended-advertising payload of an Auracast (PBP) broadcast source.
 *
 * An Auracast source advertises (AD structures, each [Length][AD type][data]):
 *   0x16 Service Data 16-bit: 0x1852 Broadcast Audio Announcement + Broadcast_ID (3, LE)
 *   0x16 Service Data 16-bit: 0x1856 Public Broadcast Announcement
 *                             + features (bit0 encrypted, bit1 SQ, bit2 HQ)
 *                             + Metadata_Length + Metadata (Program_Info recommended)
 *   0x30 Broadcast_Name: UTF-8, 4..32 characters
 *
 * The BASE itself goes into the periodic advertising train (see am_base.h).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am_presets.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AM_AD_TYPE_SERVICE_DATA16 0x16
#define AM_AD_TYPE_BROADCAST_NAME 0x30

#define AM_PBA_FEATURE_ENCRYPTED 0x01u
#define AM_PBA_FEATURE_SQ        0x02u
#define AM_PBA_FEATURE_HQ        0x04u

#define AM_BROADCAST_NAME_MIN_CHARS 4
#define AM_BROADCAST_NAME_MAX_CHARS 32
#define AM_BROADCAST_NAME_MAX_BYTES (AM_BROADCAST_NAME_MAX_CHARS * 4)

/** Strict UTF-8 check (no overlongs, no surrogates, max U+10FFFF). */
bool am_utf8_valid(const uint8_t *s, size_t len);

/** Number of code points in valid UTF-8, or -1 if invalid. */
int am_utf8_codepoints(const uint8_t *s, size_t len);

/** Broadcast_Name rule: valid UTF-8, 4..32 characters, no control characters. */
bool am_broadcast_name_valid(const char *name);

/** Append one AD structure [1 + data_len][ad_type][data]. Returns 0 or AM_ERR_*. */
int am_ad_append(uint8_t *buf, size_t cap, size_t *len, uint8_t ad_type, const void *data, size_t data_len);

/** Service data payload 0x1852 + Broadcast_ID (5 bytes). Returns bytes written or AM_ERR_*. */
int am_svcdata_broadcast_audio(uint32_t broadcast_id, uint8_t *out, size_t cap);

/** Features byte of the Public Broadcast Announcement. */
uint8_t am_pba_features(bool encrypted, bool sq, bool hq);

/** Service data payload 0x1856 + features + Metadata_Length + metadata. Returns bytes or AM_ERR_*. */
int am_svcdata_pba(uint8_t features, const uint8_t *metadata, uint8_t metadata_len, uint8_t *out, size_t cap);

typedef struct {
    uint32_t broadcast_id;          /* 24-bit, see am_broadcast_id_derive() */
    const char *broadcast_name;     /* required, am_broadcast_name_valid() */
    bool encrypted;
    bool sq;                        /* stream(s) use a Standard Quality setting (24_2_1 ...) */
    bool hq;                        /* stream(s) use a High Quality setting (48_x_x) */
    const uint8_t *pba_metadata;    /* metadata LTVs for the PBA (Program_Info...), may be NULL */
    uint8_t pba_metadata_len;
} am_auracast_adv_t;

/** Complete extended-advertising data (the three AD structures above). Returns bytes or AM_ERR_*. */
int am_auracast_adv_build(const am_auracast_adv_t *a, uint8_t *out, size_t cap);

/**
 * Stable 24-bit Broadcast_ID from the device address and a slot number (0/1 per board),
 * so a restarted transmitter comes back with the same ID (study p.36).
 * Never returns 0x000000 or 0xFFFFFF.
 */
uint32_t am_broadcast_id_derive(const uint8_t addr[6], uint8_t slot);

#ifdef __cplusplus
}
#endif
