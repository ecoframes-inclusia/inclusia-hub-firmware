/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * bcast_layout — the pure part of bcast (no Bluetooth calls; host tests in test/test_bcast_layout.c):
 *   - which slots go into which broadcast (BIG), within the ESP32-S31 controller limits;
 *   - the LC3 presets bcast can put on air (24_2_x and every 48 kHz set of BAP Table 6.4);
 *   - the extended-advertising data of one broadcast (Broadcast Audio Announcement, Public
 *     Broadcast Announcement, Broadcast_Name);
 *   - the BASE size budget: the BASE goes into the periodic advertising as ONE AD structure, so
 *     with UUID 0x1851 it can never exceed 254 octets (the AD Length octet is at most 255).
 *
 * Controller limits of ESP-IDF 188e3e55 (tools/versions.lock), all from Kconfig ranges:
 *   BT_LE_ISO_BIG, BT_NIMBLE_ISO_BIG, BT_ISO_MAX_BIG      "range 1 2"  -> 2 BIGs per board
 *   BT_LE_ISO_BIS, BT_NIMBLE_ISO_BIS                      "range 1 6"  -> 6 BIS per board
 *   BT_NIMBLE_MAX_EXT_ADV_INSTANCES                       "range 0 4"  -> 4 advertising sets
 * A BIG needs its own advertising set (extended + periodic advertising), so the BIG limit is
 * the one that binds: more versions per board can only be more BIS (subgroups) per BIG.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am_presets.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BCAST_LAY_MAX_BIGS 2 /* ESP32-S31 controller: BIGs per board */
#define BCAST_LAY_MAX_BIS  6 /* ESP32-S31 controller: BIS per board (all BIGs) */

/* BASE inside one AD structure: Length (1) = AD type (1) + 254 octets (UUID 0x1851 included). */
#define BCAST_LAY_BASE_MAX 254
/* BASE that keeps the periodic advertising in ONE AUX_SYNC_IND: the PDU holds 255 octets, of which the
 * extended header takes 1 + flags 1 + the BIGInfo AD in the ACAD 35 (+ ADI 2 if the controller sends
 * one), and the BASE's AD structure 2 more. Bench 2026-10-22: a 247-octet BASE (chained PA) was not
 * found by one receiver maker's app, a 201-octet one was. */
#define BCAST_LAY_BASE_SINGLE_PDU 214
/* Level-2 Codec_Specific_Configuration of the ESP-BLE-AUDIO LC3 presets (BT_AUDIO_CODEC_CFG_LC3_DATA):
 * Sampling_Frequency 3 + Frame_Duration 3 + Audio_Channel_Allocation 6 + Octets_Per_Codec_Frame 4.
 * Codec_Frame_Blocks_Per_SDU is left out when it is 1 (COND_CODE_1 in lc3.h), as in every preset:
 * the bench's 4-subgroup BASE was 201 octets, which is this model (test_base_matches_bench_log). */
#define BCAST_LAY_LC3_CC_LEN 16
/* BIS-level Audio_Channel_Allocation LTV of a stereo pair (BAP level 3). */
#define BCAST_LAY_BIS_ALLOC_LEN 6
/* Subgroup metadata that is always there: Streaming_Audio_Contexts (4) + Language (5). */
#define BCAST_LAY_META_FIXED_LEN 9
/* Program_Info LTV header (length + type). */
#define BCAST_LAY_PI_HDR_LEN 2
/* A Program_Info cut shorter than this is left out of the BASE instead. */
#define BCAST_LAY_PI_MIN 4
/* Largest extended-advertising data NimBLE accepts while the set is advertising (one HCI op). */
#define BCAST_LAY_EXT_ADV_LIVE_MAX 251

/** One broadcast (BIG) of the plan: slots first_slot .. first_slot + n_slots - 1, one BIS each. */
typedef struct {
    uint8_t first_slot;
    uint8_t n_slots;
} bcast_lay_big_t;

/**
 * Split slot_count slots into broadcasts of per_big slots (the last one may be shorter).
 * Separate named broadcasts: per_big = 1; one broadcast with subgroups: per_big = slot_count.
 * Returns the number of BIGs, or 0 when the split is empty or exceeds the controller limits.
 */
unsigned bcast_lay_plan(unsigned slot_count, unsigned per_big, bcast_lay_big_t out[BCAST_LAY_MAX_BIGS]);

/**
 * The preset to put on air. name: NULL or "" = 24_2_1 (24_2_2 with high_reliability); a family
 * "24_2" or "48_1".."48_6" = its _1 set (_2 with high_reliability); or a full name ("48_2_2").
 * Returns NULL for anything else (other rates are not offered: the S31 encodes 24 or 48 kHz).
 */
const am_preset_t *bcast_lay_preset(const char *name, bool high_reliability);

/**
 * Extended-advertising data of one broadcast: BAA (0x1852 + Broadcast_ID), PBA (0x1856 + features
 * + Program_Info metadata, none when program_info is NULL or empty) and Broadcast_Name.
 * The PBA quality bit follows the preset (SQ for 24_2_x, HQ for 48_x_x).
 * Returns bytes written, or a negative AM_ERR_* code.
 */
int bcast_lay_ext_adv(uint8_t *out, size_t cap, uint32_t broadcast_id, const char *name, bool encrypted,
                      const char *program_info, const am_preset_t *preset);

/**
 * Size of the BASE (UUID 0x1851 included) that ESP-BLE-AUDIO builds for n_subgroups subgroups of
 * one BIS each, with LC3 preset configuration, context + language metadata and pi_len[i] octets
 * of Program_Info in subgroup i (0 = no Program_Info LTV; pi_len may be NULL = none anywhere).
 */
size_t bcast_lay_base_len(unsigned n_subgroups, const uint8_t *pi_len);

/** As bcast_lay_base_len() with bis_per_subgroup BIS per subgroup (2 = a stereo pair, each BIS with
 *  its Front Left / Front Right allocation LTV). */
size_t bcast_lay_base_len_bis(unsigned n_subgroups, const uint8_t *pi_len, unsigned bis_per_subgroup);

/**
 * Program_Info lengths that keep the BASE within BCAST_LAY_BASE_MAX. When everything fits the
 * texts stay whole; otherwise every text is cut to one common cap, the largest that fits, on a
 * UTF-8 character boundary (0 = left out of the BASE; so is a cut shorter than BCAST_LAY_PI_MIN). The slot keeps its full text for the
 * extended advertising and later restarts. Returns false when even without any Program_Info
 * the BASE does not fit (too many subgroups).
 */
bool bcast_lay_base_fit(unsigned n_subgroups, const char *const program_info[], uint8_t out_len[]);

/** As bcast_lay_base_fit() with bis_per_subgroup BIS per subgroup and a BASE limit of max_len octets
 *  (BCAST_LAY_BASE_MAX or BCAST_LAY_BASE_SINGLE_PDU); false also beyond 6 BIS. */
bool bcast_lay_base_fit_bis(unsigned n_subgroups, const char *const program_info[], uint8_t out_len[],
                            unsigned bis_per_subgroup, size_t max_len);

/**
 * ASCII-only Program_Info (bench option AURACAST_TX_BENCH_ASCII_LABELS): an ASCII text stays as
 * it is; otherwise its ASCII lead-in (e.g. "2 ") followed by the English name of the language
 * ("Greek" for ell; the code itself for a language not in the table). Returns the length written.
 */
size_t bcast_lay_ascii_program_info(const char *lang, const char *program_info, char *out, size_t cap);

/**
 * Estimated airtime of n_bis BIS of preset p with retransmission number rtn, in per mille of the
 * ISO interval (LE 2M, tools/airtime model: (RTN + 1) * ((octets + 11) * 4 us + 150 us) per BIS).
 * Over 1000 the controller cannot schedule the BIG(s) (bench 2026-10-22: 4 x 48_2_1 at RTN 4 =
 * 1188, 'CreateBigFail'). 0 for invalid arguments.
 */
unsigned bcast_lay_airtime_permille(const am_preset_t *p, unsigned rtn, unsigned n_bis, bool encrypted);

/**
 * Static random address (LSB first, two most significant bits 11, random part neither all 0
 * nor all 1) for advertising set `set`, derived from the public address: stable across boots
 * and different per set (AURACAST_TX_ADV_RANDOM_ADDR).
 */
void bcast_lay_static_addr(const uint8_t public_lsb[6], uint8_t set, uint8_t out_lsb[6]);

/** Remove every LTV of  from data (len octets); returns the new length (len if malformed).
 *  AURACAST_TX_MONO_AS_OMITTED drops Audio_Channel_Allocation (0x03) this way: the SIG way to say
 *  mono is to leave the allocation out, not to write 0. */
size_t bcast_lay_ltv_remove(uint8_t *data, size_t len, uint8_t type);

/**
 * Host channel classification that avoids one 20 MHz Wi-Fi channel (1..13; 0 = none): bit k of the
 * 37-bit map is set for LE data channel k when it lies outside the Wi-Fi channel (+- 11 MHz around
 * its centre). For HCI LE Set Host Channel Classification (AURACAST_TX_AVOID_WIFI_CHANNEL).
 * Returns the number of channels left in use.
 */
unsigned bcast_lay_wifi_chan_map(unsigned wifi_channel, uint8_t map[5]);

/* GAP Appearance AD type and the "Broadcast Audio Source" appearance (Assigned Numbers 0x0885). */
#define BCAST_LAY_AD_TYPE_APPEARANCE        0x19
#define BCAST_LAY_APPEARANCE_BROADCAST_SRC  0x0885

/** Append an Appearance AD structure to extended-advertising data of len octets (cap = buffer size).
 *  Returns the new length or a negative AM_ERR_* code (AURACAST_TX_BENCH_APPEARANCE). */
int bcast_lay_ext_adv_add_appearance(uint8_t *buf, size_t len, size_t cap, uint16_t appearance);

/** Length of s cut to at most max octets without splitting a UTF-8 character. */
size_t bcast_lay_utf8_cut(const char *s, size_t max);

/* ---- 2026-10-24: live relabel, allocation per broadcast, channel map, best practices ---------- */

/* An encrypted BIG's BIGInfo is 24 octets longer (57 instead of 33): less room for the BASE. */
#define BCAST_LAY_BIGINFO_ENC_EXTRA 24
#define BCAST_LAY_BASE_SINGLE_PDU_ENC (BCAST_LAY_BASE_SINGLE_PDU - BCAST_LAY_BIGINFO_ENC_EXTRA)
/* Largest periodic-advertising data NimBLE accepts while the train runs (one HCI op, complete data). */
#define BCAST_LAY_PER_ADV_LIVE_MAX 252

/** BASE limit: one AD structure (254), or one AUX_SYNC_IND next to the BIGInfo (214; 190 encrypted). */
size_t bcast_lay_base_budget(bool single_pdu, bool encrypted);

/** Replace the Audio_Channel_Allocation LTV (0x03) of a level-2 codec configuration: removed, then
 *  appended with `value` when `present`. Returns the new length (len unchanged when cap is short). */
size_t bcast_lay_alloc_apply(uint8_t *data, size_t len, size_t cap, bool present, uint32_t value);

/**
 * Check a BASE as get_base() returns it (UUID 0x1851 first): n_subgroups subgroups, subgroup i with
 * exactly the metadata meta[i] (meta_len[i] octets). Returns 0 when it matches, i + 1 for the first
 * subgroup that differs, -1 when the BASE does not parse or the subgroup count differs.
 */
int bcast_lay_base_check(const uint8_t *base, size_t len, unsigned n_subgroups, const uint8_t *const meta[],
                         const size_t meta_len[]);

/**
 * ASCII-safe Program_Info (AURACAST_TX_PI_ASCII_*; an Auracast speaker we tested did not join a broadcast with a Greek
 * UTF-8 Program_Info in its PBA, bench 2026-10-22): Greek and Cyrillic transliterated (ELOT 743 /
 * common Latin spelling, e.g. "Ο Θίασος" -> "O Thiasos"), Latin letters without their accents,
 * typographic quotes and dashes as ASCII, other characters left out. When no letter or digit is
 * left, the English name of the language ("Greek"; the code when unknown). Returns the length.
 */
size_t bcast_lay_pi_ascii_safe(const char *lang, const char *program_info, char *out, size_t cap);

/** Used channels (bits 0..36) of a 37-bit channel map. */
unsigned bcast_lay_chan_map_used(const uint8_t map[5]);

/** All 37 LE data channels. */
void bcast_lay_chan_map_all(uint8_t map[5]);

/** Log text of a map, e.g. "0x1fffe007ff, 26 of 37 used, unused 11-21". Returns the length. */
size_t bcast_lay_chan_map_describe(const uint8_t map[5], char *out, size_t cap);

/* Advertising intervals against the SIG / Zephyr advice (research M10): extended about 30-60 ms,
 * periodic 60-100 ms. */
#define BCAST_LAY_ADV_EXT_SLOW 0x01u /* extended slower than 60 ms: receivers find it later */
#define BCAST_LAY_ADV_EXT_FAST 0x02u /* extended faster than 30 ms: airtime taken from the BIGs */
#define BCAST_LAY_ADV_PA_SLOW  0x04u /* periodic slower than 100 ms: slower sync to the BIG */
#define BCAST_LAY_ADV_PA_FAST  0x08u /* periodic faster than 60 ms */
unsigned bcast_lay_adv_advice(uint32_t ext_min_us, uint32_t ext_max_us, uint32_t pa_min_us, uint32_t pa_max_us);

#ifdef __cplusplus
}
#endif
