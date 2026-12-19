/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_rules — which SET_BROADCAST the transmitter takes, and how (pure logic, host-tested).
 *
 * Show mode locks the configuration (study p.37), with one exception since 2026-10-05 (U16,
 * ADR-0019 wave C, docs/control-api.md "Names between films in show mode (U16)"): a SET_BROADCAST
 * that changes only the texts of a slot (Broadcast_Name, Program_Info, language) is taken, so the
 * names can follow each film between films. Since 2026-10-24 the TDM slot that feeds a broadcast
 * (i2s_channel, TDM builds) follows the films the same way. Everything else stays locked:
 *
 *   field of SET_BROADCAST          normal mode                 show mode
 *   name, lang, program_info        relabel                     relabel
 *   i2s_channel (TDM builds)        route (live, no restart)    route (live, no restart)
 *   broadcast_id (0 = keep)         reconfigure (restart)       LOCKED
 *   encrypted, broadcast_code       reconfigure (restart)       LOCKED
 *   tx_power_dbm                    power (live, no restart)    LOCKED
 *   preset                          not taken: the build decides (logged, EVENT warn), not compared
 *   slot >= slot count              BAD_ARGS (link task)        BAD_ARGS
 *   enabled, rtn, presentation      not honoured yet: not       not compared
 *   delay; i2s_channel (I2S builds) compared (when one becomes a setting it joins the locked set)
 *
 * The preset (2026-10-24, bench series 2): the BUILD decides it, not the P4's profile. The sample
 * rate, frame, the slots per broadcast and the RTN are compiled into the S31 image together (layout,
 * tx_audio's encoder rate, the airtime plan: Option A = 48_2_2), and bcast_init() reads the preset
 * once. Before, any preset string but "24_2_2" was read as "not high reliability" and stored, so the
 * profile's default "24_2_1" silently turned a 48_2_2 build into 48_2_1 after the next reboot. Now a
 * different preset is logged once per value and announced (EVENT TX_EVT_PRESET) and changes nothing;
 * the stored high_reliability of older firmware is ignored. A preset chosen by the P4 (layout A/B) will
 * be its own message, not a side effect of SET_BROADCAST.
 *
 * Transmit power (2026-10-24): a change of only the power (and/or texts, route) is applied on air
 * without restarting a BIG (TX_SB_POWER, or TX_SB_RELABEL with tx_sb_power_differs()).
 *
 * An identical re-send (the P4 re-sends the profile after every reconnect) is SAME in both modes
 * and changes nothing. A relabel updates the slot on air without a restart where the broadcast
 * component can (bcast_update_slot_labels, BCAST_HAS_UPDATE_LABELS), else it restarts the board's
 * broadcast; in show mode it is persisted at the next STOP (no flash write on air). A route change
 * comes with whatever else the message changes (relabel, reconfigure); the transmitter switches the
 * slot's TDM source from the next 10 ms tick.
 *
 * Also here: the transmit power the controller is given (tx_power_pick) and the language codes the
 * BASE carries (tx_lang_normalize).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bcast.h"
#include "link_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TX_SB_SAME = 0,    /* nothing differs: ACK OK, nothing to do */
    TX_SB_LATER,       /* no longer returned (2026-10-24: the build decides the preset) */
    TX_SB_RELABEL,     /* name / lang / program_info differ (+ route, + power in normal mode): live */
    TX_SB_RECONFIGURE, /* broadcast_id / encryption differ (normal mode): restart the broadcast */
    TX_SB_LOCKED,      /* show mode and something but the texts and the route differs: ACK LOCKED */
    TX_SB_ROUTE,       /* only the TDM slot differs: switch the source live */
    TX_SB_POWER,       /* (2026-10-24) only the TX power differs (+ route), normal mode: set it live */
} tx_sb_action_t;

/* What the transmitter holds now. */
typedef struct {
    const bcast_slot_cfg_t *slot; /* the addressed slot */
    bool high_reliability;        /* not compared since 2026-10-24 (the build decides the preset) */
    int8_t tx_power_dbm;          /* as asked (127 = the transmitter's default) */
    /* Added 2026-10-24. */
    bool routes;                  /* i2s_channel is honoured (TDM builds): it picks the slot's TDM slot */
    uint8_t tdm_slot;             /* the addressed slot's TDM slot (when routes) */
} tx_sb_held_t;

/** The slot configuration a SET_BROADCAST asks for (broadcast_id 0 keeps the held one). */
bcast_slot_cfg_t tx_sb_wanted(const link_set_broadcast_t *m, const bcast_slot_cfg_t *cur);

/** True when the message's preset is the high-reliability one (24_2_2). */
bool tx_sb_high_reliability(const link_set_broadcast_t *m);

/** True when name, lang and program_info of a and b are the same. */
bool tx_sb_labels_equal(const bcast_slot_cfg_t *a, const bcast_slot_cfg_t *b);

/** True when every field of a and b is the same. */
bool tx_sb_slot_equal(const bcast_slot_cfg_t *a, const bcast_slot_cfg_t *b);

/** True when routes are honoured and the message picks another TDM slot than the held one. */
bool tx_sb_route_differs(const tx_sb_held_t *held, const link_set_broadcast_t *m);

/** True when the message asks for another transmit power than the held one. */
bool tx_sb_power_differs(const tx_sb_held_t *held, const link_set_broadcast_t *m);

/** True when the message names a preset ("" = none) other than the build's `build_preset` (e.g. "48_2_2"). */
bool tx_sb_preset_differs(const char *build_preset, const link_set_broadcast_t *m);

/** What to do with SET_BROADCAST m (already validated) in the given mode. */
tx_sb_action_t tx_sb_decide(const tx_sb_held_t *held, const link_set_broadcast_t *m, bool show_mode);

/** The ACK result for an action (LINK_ACK_OK or LINK_ACK_LOCKED). */
uint8_t tx_sb_ack(tx_sb_action_t a);

/** Short name for logs ("same", "later", "relabel", "reconfigure", "locked", "route", "power"). */
const char *tx_sb_action_name(tx_sb_action_t a);

/* ---- SET_CHAN_MAP (added 2026-10-24, docs/link-protocol.md "SET_CHAN_MAP") -----------------------
 *
 * Board-wide data channel map. The broadcast component sends a map to the controller in bcast_start(),
 * before the advertising and the BIGs, and never changes it on air; tx_app keeps a NEXT_START map as
 * pending (RAM only) and hands it to bcast when the board next starts from idle. */
typedef enum {
    TX_CM_BAD_ARGS = 0, /* fewer than 15 channels or a bit above 36: ACK 2, nothing changes */
    TX_CM_SAME,         /* apply now, the map in use: ACK 0 (a pending map is dropped) */
    TX_CM_APPLY_NOW,    /* apply now, nothing starting or on air: ACK 0, the map is used from the next start */
    TX_CM_BUSY,         /* apply now with another map while on air: ACK 3, nothing changes */
    TX_CM_PENDING,      /* NEXT_START: kept until the next start from idle, ACK 0 (replaces a pending map) */
    TX_CM_DROP_PENDING, /* NEXT_START with the map in use: ACK 0, a pending map is dropped */
} tx_cm_action_t;

/** What to do with SET_CHAN_MAP (map, flags); `in_use` = the map the board uses, `on_air` = a slot
 *  is starting or on air. */
tx_cm_action_t tx_chan_map_decide(const uint8_t map[LINK_CHAN_MAP_LEN], uint8_t flags,
                                  const uint8_t in_use[LINK_CHAN_MAP_LEN], bool on_air);

/** The ACK result for a channel-map action (LINK_ACK_OK, LINK_ACK_BAD_ARGS or LINK_ACK_BUSY). */
uint8_t tx_chan_map_ack(tx_cm_action_t a);

/* ---- Transmit power (added 2026-10-24) ---------------------------------------------------------
 *
 * One setting for advertising and the BIGs/BIS. The ESP32-S31 controller takes a level index
 * (esp_power_level_t of components/bt/include/esp32s31/include/esp_bt.h, ESP-IDF 188e3e55):
 * index 0..18 = -24, -21, ... -3, 0, +3, ... +15, +16, +17, +18, +19, +20 dBm. */
#define TX_POWER_DEFAULT_REQUEST 127 /* SET_BROADCAST / stored value: the transmitter's default */
#define TX_POWER_LEVELS          19

/** dBm of controller level `level` (0..TX_POWER_LEVELS-1). */
int8_t tx_power_level_dbm(int level);

/**
 * The controller level for a requested conducted power: 127 takes dflt_dbm; anything above max_dbm
 * is cut to max_dbm (the regulatory ceiling); then the highest level at or below it (never above;
 * below -24 dBm gives the lowest level). *eff_dbm gets that level's dBm, *clamped whether max_dbm
 * cut the request (both may be NULL).
 */
int tx_power_pick(int8_t requested, int8_t dflt_dbm, int8_t max_dbm, int8_t *eff_dbm, bool *clamped);

/* ---- Language codes (added 2026-10-24) ---------------------------------------------------------
 *
 * The BASE's Language LTV is ISO 639-3, three lowercase letters (PBP, Zephyr assigned_numbers.h).
 * Film containers carry ISO 639-2/B (MKV: "gre", "ger", "fre", ...) or two-letter ISO 639-1 codes;
 * a wrong code silently breaks a receiver's language matching. tx_lang_normalize lowercases the code
 * and maps both forms to ISO 639-3 (639-2/B -> /T, which 639-3 uses; 639-1 -> its 639-3 code, the
 * macrolanguage where there is one: "zh" -> "zho", "ar" -> "ara"). */

/**
 * Writes the ISO 639-3 form of `in` to out (4 bytes, NUL-terminated). Returns true when it changed
 * the code (mapped or lowercased); false leaves out = in (also for codes it does not know, which
 * the caller then validates as before).
 */
bool tx_lang_normalize(const char *in, char out[4]);

/* ---- Bluetooth controller asserts (added 2026-10-26) --------------------------------------------
 *
 * The closed controller library checks its state with wr_btdm_compressed_assert_x0/x1/x2(cond, id,
 * ...) and wr_btdm_assert(file, line, ...) (ESP-IDF bt/porting_btdm/.../btdm_log.c): a failed check
 * prints "bt assertion id:N" and aborts, the board reboots and is back on air about 1.2 s later
 * (bench 2026-10-26 05:09:33: id 2841, params 0x0 0x40000, after 30 h on air; docs/research/
 * s31-app-bt-assert-2841.md). Only the serial console saw the id. tx_app wraps those functions at link
 * time, notes the failed check here (RTC memory, kept across the reset) and, after the reboot, tells
 * the P4 (EVENT TX_EVT_BT_ASSERT, value = id), so the hub's log names every controller assert of a show.
 *
 * tx_bt_assert_note runs inside the controller (IRAM, maybe in an interrupt, cache maybe off): it is
 * always inlined and only stores words. */
#define TX_BT_ASSERT_MAGIC 0xB7A5E271u

typedef enum {
    TX_BT_ASSERT_ID = 0,   /* compressed assert: id + up to two parameters */
    TX_BT_ASSERT_LINE = 1, /* wr_btdm_assert: id = the source line, p1/p2 = its two parameters */
} tx_bt_assert_kind_t;

typedef struct {
    uint32_t magic;   /* TX_BT_ASSERT_MAGIC when the record is valid (RTC memory is random at power-on) */
    uint32_t count;   /* failed controller checks since power-on */
    uint32_t pending; /* 1: the last one is not reported yet */
    uint32_t kind;    /* tx_bt_assert_kind_t */
    uint32_t id;
    uint32_t nparams; /* 0..2 */
    uint32_t p1, p2;
} tx_bt_assert_t;

/** Notes a failed controller check (called right before the controller aborts). */
static inline __attribute__((always_inline)) void tx_bt_assert_note(tx_bt_assert_t *r, uint32_t kind, uint32_t id,
                                                                    uint32_t nparams, uint32_t p1, uint32_t p2)
{
    if (r->magic != TX_BT_ASSERT_MAGIC) {
        r->count = 0;
    }
    r->kind = kind;
    r->id = id;
    r->nparams = nparams;
    r->p1 = p1;
    r->p2 = p2;
    r->count++;
    r->pending = 1;
    r->magic = TX_BT_ASSERT_MAGIC;
}

/**
 * At boot: true (and *out = the record) when a controller assert is waiting to be reported; it is then
 * marked reported. A power-on (or a record that is not valid) clears the record and returns false.
 */
bool tx_bt_assert_boot(tx_bt_assert_t *r, bool power_on, tx_bt_assert_t *out);

/** The event text, e.g. "controller assert 2841 (0x0, 0x40000), 1 since power-on". Returns the length. */
int tx_bt_assert_text(const tx_bt_assert_t *r, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
