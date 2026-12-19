/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * bcast — Auracast broadcast source for fw-s31-tx (ESP-BLE-AUDIO + NimBLE).
 *
 * Two layouts, chosen in Kconfig (see docs/decisions/0002-broadcast-layout.md):
 *   - SEPARATE_BIGS (variant B, default): every slot is its own broadcast (own BIG, own
 *     advertising set, own Broadcast_Name / Broadcast_ID). Max 2 slots (controller limit: 2 BIGs).
 *   - SUBGROUPS (variant A): one broadcast, one BIG, one subgroup + one BIS per slot, the
 *     language/program info differing per subgroup. Max 4 slots.
 *
 * Threading: all Bluetooth calls happen in the task that calls bcast_* (setup) or in the ISO
 * task (periodic send). The encoder task only calls bcast_push_frame(), which is a lock-free
 * single-producer/single-consumer hand-off per slot. The tick callback runs in the ISO task and
 * must only notify (never block) — "Bluetooth callbacks only post messages" (study p.32).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BCAST_MAX_SLOTS         4
#define BCAST_NAME_MAX          32
#define BCAST_PROGRAM_INFO_MAX  40   /* bounded by CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE */
#define BCAST_MAX_SDU           155  /* largest LC3 frame of the BAP presets (48_6_x) */

typedef enum {
    BCAST_STATE_IDLE = 0,
    BCAST_STATE_STARTING,
    BCAST_STATE_ON_AIR,
    BCAST_STATE_ERROR,
} bcast_state_t;

typedef struct {
    char name[BCAST_NAME_MAX + 1];                   /* Broadcast_Name, UTF-8, 4..32 bytes */
    char lang[4];                                    /* ISO 639-3, lowercase, e.g. "ell" */
    char program_info[BCAST_PROGRAM_INFO_MAX + 1];   /* UTF-8, may be empty */
    uint32_t broadcast_id;                           /* 24-bit, stable across reboots */
    bool encrypted;
    uint8_t broadcast_code[16];
} bcast_slot_cfg_t;

typedef struct {
    uint8_t slot_count;          /* 1..2 (SEPARATE_BIGS) or 1..4 (SUBGROUPS) */
    bool high_reliability;       /* 24_2_2 (RTN 4) instead of 24_2_1 (RTN 2) */
    int8_t adv_tx_power_dbm;     /* 127 = controller default */
    /* Called in the ISO task once per SDU interval, after the frames were handed to the
     * controller. Must not block: notify the encoder task and return. */
    void (*tick_cb)(void *arg);
    void *tick_arg;
    /* Added 2026-10-22 (BCAST_HAS_PRESETS). LC3 preset by name: NULL or "" = as before (24_2_1, or
     * 24_2_2 with high_reliability); a family "24_2", "48_1".."48_6" (its _1 set, _2 with
     * high_reliability); or a full BAP name such as "48_2_2". The Kconfig bench option
     * AURACAST_TX_PRESET overrides it. bcast_init() fails with ESP_ERR_NOT_SUPPORTED otherwise. */
    const char *preset;
} bcast_init_cfg_t;

typedef struct {
    bcast_state_t state;
    uint32_t sdu_sent;       /* SDUs handed to the controller */
    uint32_t sdu_underrun;   /* no encoded frame was ready: the silence frame was sent instead */
    uint32_t send_err;       /* esp_ble_audio_bap_stream_send() failures */
    uint32_t drift_events;   /* controller-reported drift (extra SDU sent) */
    uint32_t tx_completed;   /* packets reported completed by the controller */
    uint32_t tx_not_sent;    /* packets reported not transmitted (flushed) */
} bcast_stats_t;

/** Bring up controller, NimBLE host and the LE Audio stack. Call once. */
esp_err_t bcast_init(const bcast_init_cfg_t *cfg);

/** Configure a slot. Only allowed while the broadcast is stopped. */
esp_err_t bcast_set_slot(uint8_t slot, const bcast_slot_cfg_t *cfg);

/** Broadcast_Name used for the single broadcast in SUBGROUPS layout (ignored otherwise). */
esp_err_t bcast_set_group_name(const char *name);

/** Encoded silence frame sent whenever a slot has no frame ready (must be sdu_octets long). */
esp_err_t bcast_set_silence_frame(const uint8_t *frame, uint16_t len);

/** Create the source(s), start advertising and the BIG(s). */
esp_err_t bcast_start(void);

/** Stop BIG(s) and advertising; the sources are deleted so the slots can be reconfigured. */
esp_err_t bcast_stop(void);

/** True between a successful bcast_start() and bcast_stop(). */
bool bcast_on_air(void);

/** Encoder task: queue one encoded SDU for a slot. Returns false if the slot queue is full. */
bool bcast_push_frame(uint8_t slot, const uint8_t *sdu, uint16_t len);

/** Frames currently queued for a slot (encoder uses it to keep ~2 frames in flight). */
uint32_t bcast_queued_frames(uint8_t slot);

/** SDU size in octets of the active preset (60 for 24_2_x). */
uint16_t bcast_sdu_octets(void);

/** LC3 parameters of the active preset. */
uint32_t bcast_sample_rate_hz(void);
uint32_t bcast_frame_duration_us(void);

uint8_t bcast_slot_count(void);

void bcast_get_stats(uint8_t slot, bcast_stats_t *out);

/** Public Bluetooth address (MSB first, as printed on labels). */
void bcast_get_address(uint8_t addr_msb_first[6]);

/* ---- Additions 2026-10-22 (s31-bcast/more-channels): presets, layout size ---------------------
 *
 * ESP32-S31 controller limits in ESP-IDF 188e3e55 (BT_LE_ISO_BIG / BT_NIMBLE_ISO_BIG / BT_ISO_MAX_BIG
 * "range 1 2", BT_LE_ISO_BIS / BT_NIMBLE_ISO_BIS "range 1 6"): one board sends at most 2 broadcasts
 * (BIGs), each with its own name and advertising set, and at most 6 BIS in total. More versions per
 * board are therefore more BIS (one subgroup each) in a broadcast:
 *   SEPARATE_BIGS  AURACAST_TX_BIG_COUNT broadcasts (1..2, default 2) of AURACAST_TX_SLOTS_PER_BIG
 *                  slots each (1..2, default 1); a broadcast with 2 slots is named after its first
 *                  slot and carries both as subgroups (language + Program_Info per subgroup).
 *   SUBGROUPS      one broadcast (bcast_set_group_name) with one subgroup per slot (1..4).
 * In the BASE, Program_Info texts are shortened (on a UTF-8 boundary, a common cap) when the four
 * subgroups would not fit the 254 octets of one AD structure; the slots keep their full texts.
 */
#define BCAST_HAS_PRESETS     1
#define BCAST_CTRL_MAX_BIGS   2 /* controller limit, see above */
#define BCAST_CTRL_MAX_BIS    6 /* controller limit, see above */

/** Slots this build's layout carries (tx_app's slot count): SEPARATE_BIGS BIG_COUNT x SLOTS_PER_BIG
 *  (2 by default), SUBGROUPS CONFIG_AURACAST_TX_SUBGROUP_SLOTS. Valid before bcast_init(). */
uint8_t bcast_layout_max_slots(void);

/** Broadcasts (BIGs) of the active configuration (after bcast_init()). */
uint8_t bcast_big_count(void);

/** BAP name of the active preset, e.g. "24_2_1" or "48_2_2" (after bcast_init()). */
const char *bcast_preset_name(void);

/* ---- Additions 2026-10-24 (s31-bcast/relabel): live relabel, allocation per broadcast, channel map --
 *
 * Live relabel (BCAST_HAS_UPDATE_LABELS; s31-app's request of 2026-10-05, U16 names between films):
 *   bcast_update_slot_labels() takes name, lang and program_info of one slot while on air. Only the
 *   slot's own broadcast is touched, and its BIG keeps running: the extended advertising
 *   (Broadcast_Name, the PBA's Program_Info) and the periodic advertising (the BASE: Language and
 *   Program_Info of the slot's subgroup) are rewritten in place. If the stack does not take the new
 *   BASE in place, that one broadcast is restarted (a short drop on it; the board's other broadcast
 *   stays on air) and the call still returns ESP_OK. Every other field of cfg must equal the slot's
 *   (broadcast_id, encrypted, broadcast_code): ESP_ERR_INVALID_ARG otherwise, as for invalid texts.
 *   Not on air: ESP_ERR_INVALID_STATE (bcast_set_slot() is the call then). The new texts stay the
 *   slot's configuration for later starts. Any other error: the caller restarts the board as before.
 *
 * Audio_Channel_Allocation per broadcast (BCAST_HAS_ALLOCATION; research M5, decision D2):
 *   by default every broadcast announces the build's choice (Kconfig AURACAST_TX_ALLOCATION);
 *   bcast_set_allocation() picks another one for one broadcast (BIG) while stopped. FL is what a
 *   tested speaker plays; NONE (LTV left out) is the SIG's way to say mono. Ignored with the bench option
 *   AURACAST_TX_STEREO_PAIR (its BIS carry FL and FR).
 *
 * Channel map (BCAST_HAS_CHANNEL_MAP; research "channels-coexistence", our start-up channel
 *   idea): 37 bits, bit k (map[k / 8] bit k % 8) = LE data channel k may be used. bcast_start() sends
 *   it to the controller (HCI LE Set Host Channel Classification) BEFORE it starts the advertising and
 *   the BIGs, and logs the map in use. Not changed on air (receivers may not follow an on-air map
 *   update): ESP_ERR_INVALID_STATE then. Fewer than BCAST_CHAN_MAP_MIN_USED channels:
 *   ESP_ERR_INVALID_ARG. NULL = all 37 again. The map is RAM only (no flash writes); after an S31
 *   reset the sender sends it again.
 */
#define BCAST_HAS_UPDATE_LABELS 1
#define BCAST_HAS_ALLOCATION    1
#define BCAST_HAS_CHANNEL_MAP   1

/** New name / lang / program_info of one slot on air, without stopping its BIG (see above). */
esp_err_t bcast_update_slot_labels(uint8_t slot, const bcast_slot_cfg_t *cfg);

typedef enum {
    BCAST_ALLOC_BUILD = 0, /* the build's choice (Kconfig AURACAST_TX_ALLOCATION) */
    BCAST_ALLOC_NONE,      /* Audio_Channel_Allocation LTV left out: mono (SIG, BAP) */
    BCAST_ALLOC_MONO,      /* allocation 0 (Mono Audio) */
    BCAST_ALLOC_FL,        /* Front Left */
    BCAST_ALLOC_FR,        /* Front Right */
    BCAST_ALLOC_FC,        /* Front Center */
    BCAST_ALLOC_FLFR,      /* Front Left | Front Right (strictly: 2 channels per frame block) */
} bcast_alloc_t;

/** Allocation announced by broadcast `big` (< bcast_big_count()); only while stopped. */
esp_err_t bcast_set_allocation(uint8_t big, bcast_alloc_t alloc);

/** Allocation setting of broadcast `big` (BCAST_ALLOC_BUILD unless set). */
bcast_alloc_t bcast_get_allocation(uint8_t big);

#define BCAST_CHAN_MAP_LEN      5  /* 37 bits, LE data channels 0..36 */
#define BCAST_CHAN_MAP_MIN_USED 2  /* Core Vol 6 Part B 4.5.8.1; the NimBLE controller refuses fewer */

/** Channel map for the next bcast_start() (after bcast_init(), while not on air; NULL = all 37). */
esp_err_t bcast_set_channel_map(const uint8_t map[BCAST_CHAN_MAP_LEN]);

/** The map bcast_start() uses (all 37 unless set); returns its number of used channels. */
uint8_t bcast_get_channel_map(uint8_t map[BCAST_CHAN_MAP_LEN]);

#ifdef __cplusplus
}
#endif
