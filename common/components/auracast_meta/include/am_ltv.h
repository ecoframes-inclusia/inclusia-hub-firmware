/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_ltv — Length-Type-Value structures used by LE Audio: Codec_Specific_Configuration
 * and Metadata (Bluetooth Assigned Numbers, Generic Audio section).
 *
 * Wire format of one LTV: [Length = 1 + len(Value)] [Type] [Value...]; multi-octet values
 * are little-endian. All builders write into caller buffers and return the number of bytes
 * written, or a negative AM_ERR_* code.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am_presets.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Error codes shared by all auracast_meta builders/parsers. */
#define AM_ERR_NOSPACE   (-1) /* output buffer too small */
#define AM_ERR_INVALID   (-2) /* invalid argument */
#define AM_ERR_MALFORMED (-3) /* input bytes do not parse */

/* Codec_Specific_Configuration LTV types. */
#define AM_CC_SAMPLING_FREQ        0x01
#define AM_CC_FRAME_DURATION       0x02
#define AM_CC_CHANNEL_ALLOCATION   0x03
#define AM_CC_OCTETS_PER_FRAME     0x04
#define AM_CC_FRAME_BLOCKS_PER_SDU 0x05

/* Frame_Duration values. */
#define AM_FRAME_DURATION_7_5MS 0x00
#define AM_FRAME_DURATION_10MS  0x01

/* Metadata LTV types. */
#define AM_MD_PREFERRED_CONTEXTS   0x01
#define AM_MD_STREAMING_CONTEXTS   0x02
#define AM_MD_PROGRAM_INFO         0x03
#define AM_MD_LANGUAGE             0x04
#define AM_MD_CCID_LIST            0x05
#define AM_MD_PARENTAL_RATING      0x06
#define AM_MD_PROGRAM_INFO_URI     0x07
#define AM_MD_AUDIO_ACTIVE_STATE   0x08
#define AM_MD_IMMEDIATE_RENDERING  0x09 /* Broadcast_Audio_Immediate_Rendering_Flag (no value) */
#define AM_MD_ASSISTED_LISTENING   0x0A
#define AM_MD_BROADCAST_NAME       0x0B
#define AM_MD_EXTENDED             0xFE
#define AM_MD_VENDOR               0xFF

/* Context_Type bits. */
#define AM_CONTEXT_UNSPECIFIED    0x0001u
#define AM_CONTEXT_CONVERSATIONAL 0x0002u
#define AM_CONTEXT_MEDIA          0x0004u
#define AM_CONTEXT_GAME           0x0008u
#define AM_CONTEXT_INSTRUCTIONAL  0x0010u
#define AM_CONTEXT_VOICE_ASSIST   0x0020u
#define AM_CONTEXT_LIVE           0x0040u
#define AM_CONTEXT_SOUND_EFFECTS  0x0080u
#define AM_CONTEXT_NOTIFICATIONS  0x0100u
#define AM_CONTEXT_RINGTONE       0x0200u
#define AM_CONTEXT_ALERTS         0x0400u
#define AM_CONTEXT_EMERGENCY      0x0800u

/* Audio_Channel_Allocation (Audio Location) bits. 0 = mono audio (no location). */
#define AM_LOCATION_MONO        0x00000000u
#define AM_LOCATION_FRONT_LEFT  0x00000001u
#define AM_LOCATION_FRONT_RIGHT 0x00000002u

/* ---- Generic LTV ---- */

typedef struct {
    uint8_t type;
    uint8_t len;          /* length of val (excludes the type octet) */
    const uint8_t *val;   /* points into the parsed buffer */
} am_ltv_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t off;
} am_ltv_iter_t;

void am_ltv_iter_init(am_ltv_iter_t *it, const uint8_t *data, size_t len);

/** Next LTV: 1 = item returned, 0 = end, AM_ERR_MALFORMED = truncated structure.
 *  A zero Length octet (empty LTV) is skipped. */
int am_ltv_iter_next(am_ltv_iter_t *it, am_ltv_t *out);

/** True if data is a well-formed sequence of LTVs. */
bool am_ltv_validate(const uint8_t *data, size_t len);

/** Find the first LTV of the given type. */
bool am_ltv_find(const uint8_t *data, size_t len, uint8_t type, am_ltv_t *out);

/** Append one LTV to buf (current length *len, capacity cap). Returns 0 or AM_ERR_*. */
int am_ltv_append(uint8_t *buf, size_t cap, size_t *len, uint8_t type, const void *val, uint8_t val_len);

/* ---- Codec_Specific_Configuration (LC3) ---- */

typedef struct {
    uint32_t sampling_hz;              /* must map to a Sampling_Frequency code */
    uint16_t frame_duration_us;        /* 7500 or 10000 */
    bool has_channel_allocation;       /* false = omit (sink treats the stream as mono) */
    uint32_t channel_allocation;
    uint16_t octets_per_frame;
    uint8_t frame_blocks_per_sdu;      /* 0 = omit (default 1) */
} am_codec_cfg_t;

/** Sampling_Frequency code for a rate in Hz, or -1 if the rate has no code. */
int am_sampling_freq_code(uint32_t hz);

/** Rate in Hz for a Sampling_Frequency code, or 0 if unknown. */
uint32_t am_sampling_freq_hz(uint8_t code);

/** Fill cfg from a preset (mono: channel allocation omitted, 1 frame block per SDU omitted). */
void am_codec_cfg_from_preset(const am_preset_t *p, am_codec_cfg_t *cfg);

/** Serialise as LTVs. Returns bytes written or AM_ERR_*. */
int am_codec_cfg_build(const am_codec_cfg_t *cfg, uint8_t *out, size_t cap);

/** Parse LTVs into cfg (unknown types are ignored). Returns 0 or AM_ERR_MALFORMED. */
int am_codec_cfg_parse(const uint8_t *data, size_t len, am_codec_cfg_t *cfg);

/* ---- Metadata ---- */

typedef struct {
    uint16_t streaming_contexts;   /* 0 = omit; AM_CONTEXT_MEDIA for film audio */
    const char *program_info;      /* UTF-8, NULL/"" = omit */
    const char *language;          /* ISO 639-3, 3 lowercase letters ("ell"); NULL = omit */
    int16_t parental_rating;       /* < 0 = omit, else 0x00..0xFF */
    bool immediate_rendering;      /* keep false: study p.13 — receivers must honour the presentation delay */
} am_metadata_t;

/** Metadata with streaming context Media, everything else omitted. */
void am_metadata_init(am_metadata_t *m);

/** True for exactly three lowercase ASCII letters. */
bool am_language_valid(const char *iso639_3);

/** Serialise as LTVs. Returns bytes written or AM_ERR_*. */
int am_metadata_build(const am_metadata_t *m, uint8_t *out, size_t cap);

/** Parsed metadata; pointers refer to the parsed buffer. */
typedef struct {
    bool has_streaming_contexts;
    uint16_t streaming_contexts;
    const uint8_t *program_info;   /* not NUL-terminated */
    uint8_t program_info_len;
    bool has_language;
    char language[4];              /* NUL-terminated */
    int16_t parental_rating;       /* -1 if absent */
    bool immediate_rendering;
} am_metadata_view_t;

/** Parse metadata LTVs. Returns 0 or AM_ERR_MALFORMED. */
int am_metadata_parse(const uint8_t *data, size_t len, am_metadata_view_t *out);

#ifdef __cplusplus
}
#endif
