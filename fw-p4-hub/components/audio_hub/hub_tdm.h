/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_tdm: the S31 TDM buses' blocks (s31tdm, 2026-10-24; our layout Option A: one S31 per bus, 4 languages
 * each; docs/runbooks/p4-audio-s31tdm.md), pure C for the host tests (test/test_hub_tdm.c). audio_hub.h has the
 * contract.
 *
 * A TDM bus block is interleaved int32, HUB_TDM_SLOTS a frame: slot s of bus b carries the router's bus slot (b, s)
 * (router.h, router_cfg_t.bus_slots 4). On the wire each slot is a 32-bit word with a 24-bit sample left-aligned
 * (bits 31..8, low byte 0), as Test 3.1b step 2 sent to S31 board A bit-exact for 10 minutes (Philips TDM, 4 x 32,
 * BCLK 6.144 MHz).
 *
 *   router bus slots ──┬─► hub_tdm_feed(): the 4-channel broadcast feed (taps, phones, local output)
 *                      └─► [delay line while T is on: hub_tdm_delay(), the slots into hub_delay_line32 and back]
 *                              └─► hub_tdm_pack(): one-board fold, 24-bit words ─► I2S0 / I2S1 ─► S31 A / S31 B
 *                                      └─► hub_tdm_meter_add(): per-slot RMS and peak of what is sent
 *                                      └─► slot tag (CONFIG_AUDIO_HUB_TDM_SLOT_TAG): low byte 0xA0 | slot, after the meter
 *
 * Slot tag (2026-10-27, contract docs/research/integ-tdm-s31.md section 7): the S31's slave receiver has no frame mark,
 * and the bench saw the four languages rotate by one slot after S31 restarts and mid-run. With tag on, the low byte of
 * slot k's word is 0xA0 | k (k = the wire slot, 0..7), the 24-bit sample stays in bits 31..8, so the S31's aligner can
 * find the frame start; receivers that take 24 bits (every S31 image so far, the meters here: word >> 12) ignore it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_delay.h"
#include "router.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_TDM_BUSES 2   /* = ROUTER_BUSES */
#define HUB_TDM_SLOTS 4   /* = ROUTER_TDM_SLOTS */
#define HUB_TDM_SIDES 2   /* = ROUTER_SIDES: slots 0 and 1, the stereo buses' L/R */
#define HUB_TDM_BITS  24  /* valid bits a slot carries */
#define HUB_TDM_WIDE  (HUB_TDM_BUSES * HUB_TDM_SLOTS) /* hub_tdm_join()'s frame: bus 0 slots 0..3, bus 1 slots 0..3 */
#define HUB_TDM_WIDE_LESS_PAIR (HUB_TDM_WIDE - 2)    /* dac5122: the same less bus 1's slots 2 and 3 (hub_tdm_delay_less_pair()) */

/** A 32-bit sample (MSB-justified: a 24-bit sample in bits 31..8, a 16-bit one in 31..16) as the 24-bit word a slot
 *  carries: rounded to 24 bits (half up), saturated at +full scale, low byte 0. A 24-bit sample passes unchanged. */
static inline int32_t hub_tdm_word24(int32_t s)
{
    /* floor((s + 128) / 256) * 256 in 32 bits (block-cost 2026-10-26: the int64 form took ~12 instructions a sample on
     * the RV32 P4): s + 128 overflows only where the 24-bit word saturates, and the low byte is cleared with the mask,
     * which floors negative values too. test_hub_tdm.c checks it against the int64 form. */
    return s >= 0x7FFFFF80 ? 0x7FFFFF00 : (int32_t)((uint32_t)(s + 0x80) & 0xFFFFFF00u);
}

#define HUB_TDM_TAG_MARK      0xA0u /* bits 7..4 of a tagged word's low byte */
#define HUB_TDM_TAG_MAX_SLOTS 8     /* the contract's k = 0..7 */

/** The word with its low byte replaced by slot's tag, 0xA0 | slot (slot 0..7); bits 31..8 unchanged. */
static inline int32_t hub_tdm_tag(int32_t word, unsigned slot)
{
    return (int32_t)(((uint32_t)word & 0xFFFFFF00u) | HUB_TDM_TAG_MARK | (slot & 0x0Fu));
}

/** Tag n interleaved frames of `slots` words (1..HUB_TDM_TAG_MAX_SLOTS) in place: word s of each frame gets slot s's
 *  tag. The packing below does the same for its 4 slots a bus (tag on). */
static inline void hub_tdm_tag_frames(int32_t *w, uint32_t n, unsigned slots)
{
    for (uint32_t i = 0; i < n; i++, w += slots) {
        for (unsigned s = 0; s < slots; s++) {
            w[s] = hub_tdm_tag(w[s], s);
        }
    }
}

/** a + b saturated to int32 (the sum rules below: one of the two is silent in a validated profile). */
static inline int32_t hub_tdm_add_sat(int32_t a, int32_t b)
{
    int32_t v;
    if (__builtin_add_overflow(a, b, &v)) { /* 32 bits (block-cost 2026-10-26): both had the sign of the overflow */
        return a < 0 ? INT32_MIN : INT32_MAX;
    }
    return v;
}

/**
 * The 4-channel broadcast feed (audio_hub.h: channel (board - 'A') * 2 + slot) as two stereo 32-bit buses (the wide
 * path's s_w.bus, interleaved L/R) from the two TDM buses' n frames: out0 = bus 0 slots 0, 1; out1 = bus 1 slots 0, 1
 * plus bus 0 slots 2, 3 (saturated). So channel 2 and 3 carry board B slot 0 and 1 or board A slot 2 and 3, which
 * share the channel number (board - 'A') * 2 + slot that the feed's consumers compute; a profile uses one of them.
 * Board B slots 2 and 3 are not in the 4-channel feed.
 */
void hub_tdm_feed(const int32_t *bus0, const int32_t *bus1, int32_t *out0, int32_t *out1, uint32_t n);

/**
 * The words the buses send, in place on the two TDM blocks (n frames each): with one_board (the dev kit's one S31 on
 * bus A) bus 0 slots 2 and 3 first get bus 1 slots 0 and 1 added (saturated), so the four broadcasts of a profile
 * with board A slots 0-1 and board B slots 0-1 all reach bus A; then every slot of both buses becomes
 * hub_tdm_word24(). Bus 1 keeps its own slots either way. With tag, every word of both buses then gets its slot's tag
 * (hub_tdm_tag(): 0xA0 | s in the low byte); without, the low byte stays 0.
 */
void hub_tdm_pack(int32_t *bus0, int32_t *bus1, uint32_t n, bool one_board, bool tag);

/*
 * The one-board fold, decided per profile (2026-10-25, our 16 phones + 4 Auracast on the one-S31 kit): built
 * with CONFIG_AUDIO_HUB_S31TDM_ONE_BOARD the fold is on only while the profile has a broadcast on board B, and off
 * when every broadcast is on board A (e.g. kit_one_s31.ini: board A slots 0..3), so a board-A-only profile never gets
 * board B's slots added to its slots 2-3. audio_hub sees a profile as the router map hub_ctl builds from it at every
 * profile load or apply (and at a route change or the routing test), so the decision reads the map: board B is used
 * when a bus 1 slot plays an input (src or hi_on; the routing test's generators do not count). An enabled board-B
 * broadcast is in the map; a disabled one plays nothing either way. The console's "hub fold on|off" overrides the
 * decision until the next map.
 */
typedef struct {
    bool built;      /* CONFIG_AUDIO_HUB_S31TDM_ONE_BOARD: without it the fold is only ever on by the override */
    bool decided;    /* a map has been seen */
    bool auto_on;    /* the decision: built and the last map uses board B (built, before any map) */
    bool overridden; /* "hub fold on|off" since the last map */
    bool forced_on;  /* the override's value */
} hub_tdm_fold_t;

void hub_tdm_fold_init(hub_tdm_fold_t *f, bool built);
/** True when the map plays an input on a bus 1 (board B) slot. */
bool hub_tdm_map_uses_board_b(const router_map_t *m);
/** Decide for a new map and drop the override. True when it is worth one log line: the first map, a changed
 *  decision, or an override dropped. */
bool hub_tdm_fold_map(hub_tdm_fold_t *f, const router_map_t *m);
/** The console's "hub fold on|off": holds until the next hub_tdm_fold_map(). */
void hub_tdm_fold_override(hub_tdm_fold_t *f, bool on);
/** What hub_tdm_pack() gets: the override while there is one, else the decision. */
bool hub_tdm_fold_on(const hub_tdm_fold_t *f);

/** n frames of both buses as one HUB_TDM_WIDE-wide block (bus 0 slots 0..3, then bus 1 slots 0..3), and back. */
void hub_tdm_join(const int32_t *bus0, const int32_t *bus1, int32_t *out8, uint32_t n);
void hub_tdm_split(const int32_t *in8, int32_t *bus0, int32_t *bus1, uint32_t n);

/**
 * T on: the two TDM blocks (n frames each, n <= the line's cap) through the Auracast path's 24-bit line (HUB_TDM_WIDE
 * wide), in place: their 8 slots joined straight into the line, then the reader's n frames split straight back into
 * them. The same samples as hub_tdm_join() into a block, hub_delay_line32_write(), hub_delay_line32_read() and
 * hub_tdm_split() (taps-cost 2026-10-26: that block was in PSRAM, two of its four 7.5 KB copies PSRAM to PSRAM).
 */
void hub_tdm_delay(hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *bus0, int32_t *bus1, uint32_t n);

/**
 * dac5122 (lock-dac 2026-11-03): hub_tdm_delay() of a line HUB_TDM_WIDE_LESS_PAIR wide: bus 0's slots 0..3 and bus 1's slots
 * 0..1 through the line; bus 1's slots 2 and 3 (the line out's pair, which has its own line) are not touched. Those six
 * slots read as hub_tdm_delay() reads them.
 */
void hub_tdm_delay_less_pair(hub_delay_line32_t *l, hub_delay_reader_t *rd, int32_t *bus0, int32_t *bus1, uint32_t n);

/** The TDM blocks from two stereo 16-bit buses (the 16-bit path, when the wide path has no memory): slots 0 and 1 =
 *  s16 << 16, slots 2 and 3 silent. */
void hub_tdm_from_stereo16(const int16_t *s0, const int16_t *s1, int32_t *bus0, int32_t *bus1, uint32_t n);

/* Per-slot level of the words sent, over a window (the audio task adds every block; the 5 s status line). Samples are
 * taken at 20 bits (word >> 12): the sum of squares of 5 s cannot overflow, the floor is below -110 dBFS. */
typedef struct {
    uint64_t sumsq[HUB_TDM_BUSES][HUB_TDM_SLOTS];
    uint32_t peak[HUB_TDM_BUSES][HUB_TDM_SLOTS];   /* |sample| at 20 bits */
    uint32_t frames;
} hub_tdm_meter_t;

void hub_tdm_meter_reset(hub_tdm_meter_t *m);
/** Add n frames of the packed words of both buses. */
void hub_tdm_meter_add(hub_tdm_meter_t *m, const int32_t *bus0, const int32_t *bus1, uint32_t n);

/** hub_tdm_pack() then hub_tdm_meter_add() on the words, in one pass a bus (block-cost 2026-10-26: what tdm_prepare()
 *  runs every block; the words and the meter come out exactly as from the two calls, test_hub_tdm.c). The meter reads
 *  each word before its tag (the contract's "after the meters"; it takes word >> 12, so the tag never shows anyway). */
void hub_tdm_pack_meter(hub_tdm_meter_t *m, int32_t *bus0, int32_t *bus1, uint32_t n, bool one_board, bool tag);
/** RMS and peak in dBFS (full scale = 0 dBFS peak, a full-scale sine -3.01 dBFS RMS, as dsp_meter); -120 for silence
 *  or no frames. */
void hub_tdm_meter_dbfs(const hub_tdm_meter_t *m, float rms[HUB_TDM_BUSES][HUB_TDM_SLOTS],
                        float peak[HUB_TDM_BUSES][HUB_TDM_SLOTS]);

#ifdef __cplusplus
}
#endif
