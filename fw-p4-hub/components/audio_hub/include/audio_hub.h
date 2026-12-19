/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * audio_hub — the P4 audio engine (study pp.18-20, 32):
 *
 *   USB FIFO (laptop, 4 ch; 8 in an 8-channel build) ──► [hub_audio task, core 0, highest priority,
 *        paced by I2S DMA]
 *        router (map + stereo->mono mixes + meters + clip/silence detect + routing check +
 *                routing-test overrides)
 *        ──► I2S bus 0 (master) ──► S31 #1   (L = INT, R = EL)
 *        ──► I2S bus 1 (master) ──► S31 #2   (L = AD,  R = KIDS)
 *        ──► phone feeds 1..4 (the profile's phone-only streams, ADR-0019) ──► stream tap ──► net_mcast
 *
 * The P4 is the audio clock master: the laptop follows it through the USB asynchronous feedback,
 * computed here from the USB FIFO level at each I2S block. When USB stops (laptop asleep, cable
 * out) the buses carry silence and the clocks never stop, so the broadcasts stay on air (p.36).
 *
 * Routing changes (audio_hub_set_map) crossfade over ROUTER_XFADE_MS_DEFAULT (20 ms), so a change on
 * air never clicks and the broadcasts keep running. Taps: the USB input as it arrives
 * (audio_hub_add_tap), and the "broadcast feed", the four outputs exactly as they go to the S31s,
 * mixes included (audio_hub_add_feed_tap).
 *
 * Contract "audio-hub-taps-and-channel-order": additions only.
 * Added 2026-09-26 (router-mix): audio_hub_add_feed_tap(), AUDIO_HUB_FEED_CHANNELS,
 * AUDIO_HUB_MAX_FEED_TAPS, audio_hub_map_settled(), the out_* fields of audio_hub_stats_t; and
 * audio_hub_set_map() now never drops a valid map (the latest one wins).
 * Added 2026-09-26 (router-check): the clipping / out_clipping fields of audio_hub_stats_t and
 * audio_hub_take_check_window(). The routing check only measures and reports: nothing in the audio
 * engine changes a route by itself.
 * Added 2026-09-27 (fifo-range): the fifo_min_us / fifo_max_us fields of audio_hub_stats_t.
 * Added 2026-09-28 (clock-check): audio_hub_clk_t and the clk* fields of audio_hub_stats_t.
 * Added 2026-09-29 (usb-stop, bench L1b and the film run): the clk_suspects and underruns_at_stop
 * fields. underruns now counts only gaps inside a stream (a dry FIFO at a stop goes to
 * underruns_at_stop), the stop's final drain no longer lowers fifo_min_us, and clk_warn needs a
 * confirmed deviation (both measures, or two windows in a row); the first clock window starts 100 ms
 * after start. The audio task no longer writes log lines itself (a monitor task prints them).
 * Added 2026-10-01 (presentation, ADR-0015): the presentation time T (audio_hub_set_presentation_ms(),
 * audio_hub_set_path_latency_us(), audio_hub_get_presentation(), audio_hub_presentation_t,
 * audio_hub_path_t, AUDIO_HUB_PRESENTATION_*, AUDIO_HUB_*_LATENCY_US_EST) and the local-output tap
 * (audio_hub_add_local_tap(), AUDIO_HUB_MAX_LOCAL_TAPS). With T off (0, the default) nothing changes.
 * Added 2026-10-05 (phone-feeds, ADR-0019 points 2-3): the phone feeds of the phone-only streams
 * ([phone.1..4], router.h ROUTER_PHONE_FEEDS) next to the four broadcasts: the stream tap
 * (audio_hub_add_stream_tap(), AUDIO_HUB_STREAM_CHANNELS, AUDIO_HUB_STREAM_PHONE_BASE,
 * AUDIO_HUB_MAX_STREAM_TAPS), the local stream tap (audio_hub_add_local_stream_tap(),
 * AUDIO_HUB_MAX_LOCAL_STREAM_TAPS) and the phone_* fields of audio_hub_stats_t. The phone feeds go to the
 * stream taps only: never to an I2S bus (the S31s), never to the broadcast-feed or local-output taps. A
 * profile without [phone.N] sections leaves every phone feed off (silent) and every older tap as it was.
 * The delay line of T now holds the 8 stream channels (about 1.5 MB of PSRAM while T is on, was 770 KB).
 * Added 2026-10-07 (block-pos, ADR-0023 plan B, for p4-mcast's laptop-encoded streams): the USB position of
 * the block a tap callback carries (AUDIO_HUB_BLOCK_POS, audio_hub_block_pos_t, audio_hub_block_pos()).
 * Nothing in the audio changes; the audio task keeps two counters.
 * Added 2026-10-07 (wide16, ADR-0020 point 2: the 16-channel 24-bit card and sixteen versions;
 * docs/runbooks/p4-audio-hub16.md): the wide stream tap (audio_hub_tap32_fn, audio_hub_add_wide_stream_tap(),
 * AUDIO_HUB_WIDE_STREAM_CHANNELS, AUDIO_HUB_MAX_WIDE_STREAM_TAPS): 32-bit samples, the four broadcasts and twelve
 * phone feeds; audio_hub_input_channels(), audio_hub_input_bits(), audio_hub_phone_feeds(); and at the end of
 * audio_hub_stats_t in_channels, in_bits, phone_feeds and the in16_* / phone12_* meters for all 16 USB channels
 * and 12 phone feeds. The 4- and 8-channel builds run exactly as before (16-bit, 4 phone feeds); every older
 * field and tap keeps its layout (ROUTER_MAX_IN_CH 8, AUDIO_HUB_STREAM_CHANNELS 8).
 * Added 2026-10-08 (stall, ADR-0028 point 2; docs/runbooks/p4-audio-stall.md): the stall watchdog:
 * audio_hub_stall_cause_t, audio_hub_tap_kind_t, audio_hub_stall_t, audio_hub_stall_cause_name(),
 * audio_hub_tap_kind_name() and at the end of audio_hub_stats_t stall, stall_recent, slow_blocks, late_blocks,
 * blocks_per_s, load_pct, behind_s, held_us_max, held_at_ms, lean, lean_s. The audio task times its parts (two
 * esp_timer reads per tap callback more than before). Lean mode (router.h router_set_lean()) thins the meters and
 * the routing check while the task is behind or at 90 % load; the audio itself never changes.
 * Added 2026-10-24 (s31tdm; our layout of 2026-10-22, Option A: each S31 sends 4 languages, 2 BIGs x 2 BIS,
 * so one S31 per bus with 4 slots; docs/runbooks/p4-audio-s31tdm.md): audio_hub_bus_slots(), AUDIO_HUB_TDM_BCLK_HZ,
 * and at the end of audio_hub_stats_t bus_slots, bus_bits and the tdm_* fields. With CONFIG_AUDIO_HUB_S31TDM (bench
 * variant s31tdm, off by default) both buses are TDM masters, 4 x 32-bit slots carrying 24-bit samples (Philips
 * TDM, BCLK 6.144 MHz, one APLL at 98.304 MHz for both); the router renders 4 slots a bus (router.h bus_slots) and
 * maps from router_map_from_profile_slots() put a broadcast on board A/B slot 0..3 on bus 0/1 slot 0..3. Every tap
 * keeps its layout (below: what the 4-channel broadcast feed carries then), and the Auracast path's delay line keeps
 * 24 bits. Without it (every other build) nothing changes: stereo 16-bit I2S, bus_slots 2, bus_bits 16.
 * Added 2026-10-26 (tap-idle, the show-ready hub margin): audio_hub_tap_set_idle(), a raw tap that takes nothing for
 * now is not called, and while no raw tap is busy the wide path's 16-bit copy of the input for them is skipped
 * (bench-47: raw16 ~0.3 ms of a 5 ms block, for monitor_out's tap even while the monitor played a broadcast or
 * nothing). Taps never set idle run exactly as before.
 * Added 2026-10-27 (tdm-pause, show-blocking: the S31 slot rotation after an S31 restart; docs/runbooks/
 * p4-audio-s31tdm.md section 9): audio_hub_tdm_pause(), AUDIO_HUB_TDM_PAUSE_MS_DEFAULT/MIN/MAX and at the end of
 * audio_hub_stats_t tdm_pauses. Nothing changes until a caller (hub_link, after an S31 restart) asks for a pause.
 * Added 2026-10-29 (stereo, ADR-0036 phase S1; router.h "Stereo versions"): the pair tap (audio_hub_add_pair_tap(),
 * AUDIO_HUB_MAX_PAIR_TAPS, AUDIO_HUB_PAIR_CHANNELS_MAX), audio_hub_feed_stereo() and at the end of audio_hub_stats_t
 * feeds and feed_stereo. A stereo version's feed stays its mono mix (rule 3) in every tap, bus and meter; its left
 * and right go to the pair taps only. Nothing changes until a profile has a stereo version and a pair tap is
 * registered (phase S2).
 * Added 2026-10-30 (stereo phone streams, ADR-0036 phase S2; docs/runbooks/p4-audio-stereo.md section 4.1): the
 * stereo stream tap (audio_hub_add_stereo_stream_tap(), AUDIO_HUB_MAX_STEREO_STREAM_TAPS, AUDIO_HUB_STEREO_PAIRS_MAX,
 * AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX, audio_hub_stereo_stream_feeds(), audio_hub_stereo_left()): the wide stream
 * tap's 16 channels and, only while a feed is stereo, its left and right after them. Without a stereo feed its block
 * IS the wide stream tap's block (no extra work). Nothing changes until a consumer registers one.
 * Added 2026-10-31 (the PCM5122 line out, variant dac5122; docs/runbooks/p4-audio-dac5122.md): audio_hub_line_out_t,
 * audio_hub_line_state_t, AUDIO_HUB_LINE_CHIP_MAX, audio_hub_get_line_out() (at the end of this file). Without the
 * variant it reports "absent"; nothing else changes.
 * Added 2026-11-04 (the hall's own pair, contract/audio-hub-line-source; docs/runbooks/p4-audio-dac5122.md section 9):
 * audio_hub_line_src_t, audio_hub_line_set_t, AUDIO_HUB_LINE_KEEP, audio_hub_set_line_out(); at the end of
 * audio_hub_line_out_t: source, usb_l, usb_r, mono. Without a call the line out plays CONFIG_AUDIO_HUB_LINE_OUT_STREAM as
 * before.
 *
 * Presentation time (ADR-0015, docs/runbooks/p4-audio-presentation.md): everything the audience hears
 * plays T after the sound reaches the hub over USB (i.e. leaves the laptop, which shows the picture T
 * after it sends the sound). The phones get T through the multicast announcement (p4-mcast: P = T minus
 * its send offset); audio_hub holds its own two paths to T with a delay line on the four outputs:
 *
 *   router outputs ─┬─► broadcast-feed taps (phones: never delayed here, they apply P themselves)
 *   + phone feeds   ├─► stream taps (the same, 8 wide: the phone-only streams too; never delayed here)
 *                   └─► delay line (PSRAM, 16-bit, 8 stream channels, only while T is on)
 *                          ├─ Auracast reader, delay T − L_auracast ─► I2S buses ─► S31s ─► receivers
 *                          └─ local reader,    delay T − L_local    ─► local-output taps ─► kit speaker
 *                                                                     (local stream taps: 8 wide)
 *
 * L is each path's own latency, from the USB input to the sound (estimates until the bench measures
 * them, see AUDIO_HUB_*_LATENCY_US_EST). A path slower than T plays as early as it can (delay 0) and
 * reports how late (audio_hub_presentation_t.late_us); it is never cut.
 *
 * Audio clock (clock-check, 2026-09-28; docs/runbooks/p4-audio-clock.md): bench L1 measured the
 * APLL-clocked buses at about 47.1 kHz instead of 48 kHz on an ESP32-P4 v1.3 (-18750 ppm), though
 * ESP-IDF programs 48 kHz within 1 ppm on paper. At start, audio_hub measures each clock candidate on
 * bus 0 for 200 ms against esp_timer (the 40 MHz crystal): frames the I2S DMA sent, and WS edges on the
 * pin itself (PCNT). It uses the first candidate within 500 ppm in the order APLL (the design), XTAL,
 * APLL at 384 fs (CONFIG_AUDIO_HUB_CLK_* can force one), logs every result, and then checks the clock
 * once a minute: a warning beyond 100 ppm (CLK_CHECK_WARN_PPM) once confirmed.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "router.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int bclk_gpio[ROUTER_BUSES];
    int ws_gpio[ROUTER_BUSES];
    int dout_gpio[ROUTER_BUSES];
} audio_hub_pins_t;

typedef enum {
    HUB_IN_IDLE = 0,    /* no USB stream: silence */
    HUB_IN_PREFILL,     /* stream opened, filling the FIFO to the target level */
    HUB_IN_RUN,
} audio_hub_in_state_t;

/* The I2S clock of both S31 buses (clock-check, 2026-09-28). */
typedef enum {
    AUDIO_HUB_CLK_NONE = 0,     /* not started */
    AUDIO_HUB_CLK_APLL,         /* APLL 24.576 MHz, MCLK = 256 fs = APLL / 2 (the design, study p.38) */
    AUDIO_HUB_CLK_XTAL,         /* 40 MHz crystal, MCLK = 256 fs by the fractional divider 3 + 49/192 */
    AUDIO_HUB_CLK_APLL_384,     /* APLL 36.864 MHz, MCLK = 384 fs: other APLL coefficients */
} audio_hub_clk_t;

#define AUDIO_HUB_CLK_COUNT 4

/* The stall watchdog (stall, 2026-10-08, ADR-0028 point 2): what took a block's time, its largest part. */
typedef enum {
    AUDIO_HUB_STALL_NONE = 0, /* no block on record yet */
    AUDIO_HUB_STALL_INPUT,    /* the USB read (TinyUSB's FIFO and the 16-channel card's ring), fades */
    AUDIO_HUB_STALL_TRIM,     /* the catch-up trim's extra read and splice: the USB FIFO was above its target,
                                 usually because the task had fallen behind */
    AUDIO_HUB_STALL_ROUTER,   /* the router: meters, silence and clip checks, the routing check, mixes, crossfades */
    AUDIO_HUB_STALL_TAPS,     /* building the tap blocks and the tap callbacks (audio_hub_stall_t.tap: the slowest) */
    AUDIO_HUB_STALL_DELAY,    /* the presentation time's delay line (T on) */
} audio_hub_stall_cause_t;

#define AUDIO_HUB_STALL_CAUSES 6

/* The kinds of tap, for audio_hub_stall_t.tap. */
typedef enum {
    AUDIO_HUB_TAP_NONE = 0,
    AUDIO_HUB_TAP_RAW,          /* audio_hub_add_tap(): the USB input (monitor_out) */
    AUDIO_HUB_TAP_FEED,         /* audio_hub_add_feed_tap() */
    AUDIO_HUB_TAP_LOCAL,        /* audio_hub_add_local_tap() (monitor_out) */
    AUDIO_HUB_TAP_STREAM,       /* audio_hub_add_stream_tap() (net_mcast) */
    AUDIO_HUB_TAP_LOCAL_STREAM, /* audio_hub_add_local_stream_tap() */
    AUDIO_HUB_TAP_WIDE,         /* audio_hub_add_wide_stream_tap() */
} audio_hub_tap_kind_t;

/* One block on record. block_us = in_us + route_us + taps_us + delay_us (the processing time, the I2S wait not
 * included, as block_us_max); trim_us is the catch-up trim's share of in_us; tap_max_us the slowest single tap
 * callback (kind tap) inside taps_us; at_ms the block's start in esp_timer ms since boot. */
typedef struct {
    uint32_t block_us;
    uint32_t in_us;
    uint32_t trim_us;
    uint32_t route_us;
    uint32_t taps_us;
    uint32_t delay_us;
    uint32_t tap_max_us;
    uint8_t cause;              /* audio_hub_stall_cause_t */
    uint8_t tap;                /* audio_hub_tap_kind_t */
    uint32_t at_ms;
} audio_hub_stall_t;

/** Short English names ("input", "trim", "router", "taps", "delay line", "none"; "raw", "feed", "local",
 *  "stream", "local stream", "wide", "none") for logs and status texts. Never NULL. */
const char *audio_hub_stall_cause_name(audio_hub_stall_cause_t cause);
const char *audio_hub_tap_kind_name(audio_hub_tap_kind_t kind);

typedef struct {
    audio_hub_in_state_t state;
    uint32_t fifo_us;          /* USB FIFO level at the last block */
    int32_t fb_millihz;        /* feedback sent to the laptop */
    uint32_t underruns;        /* gaps inside a stream: the FIFO ran dry while running and data came again
                                  before the stream closed (counted when the data comes; see
                                  underruns_at_stop) */
    uint32_t blocks;
    uint32_t block_us_max;     /* processing time per 5 ms block (excluding I2S wait) */
    float peak_dbfs[ROUTER_MAX_IN_CH];      /* peak of the last 5 ms block */
    float hold_dbfs[ROUTER_MAX_IN_CH];      /* held peak (router meter ballistics: no missed peaks) */
    float rms_dbfs[ROUTER_MAX_IN_CH];
    uint32_t clips[ROUTER_MAX_IN_CH];
    bool silent[ROUTER_MAX_IN_CH];
    /* router-mix (2026-09-26): the four outputs as sent to the S31s, after routing, mixing and
     * crossfades. [bus][side] = board A/B (0/1), slot 0/1 (L/R): what each broadcast carries. */
    float out_peak_dbfs[ROUTER_BUSES][ROUTER_SIDES];
    float out_hold_dbfs[ROUTER_BUSES][ROUTER_SIDES];
    float out_rms_dbfs[ROUTER_BUSES][ROUTER_SIDES];
    uint32_t out_clips[ROUTER_BUSES][ROUTER_SIDES];
    bool out_silent[ROUTER_BUSES][ROUTER_SIDES];
    /* router-check (2026-09-26): clip lights, held ROUTER_CLIP_HOLD_MS_DEFAULT (2 s) after a clip.
     * clipping[ch]: USB channel ch clipped (a sample at full scale). out_clipping[bus][side]: what the
     * broadcast carries clipped, i.e. the output itself or a channel it plays (both halves of a mix). */
    bool clipping[ROUTER_MAX_IN_CH];
    bool out_clipping[ROUTER_BUSES][ROUTER_SIDES];
    /* fifo-range (2026-09-27): the lowest and highest fifo_us of the blocks that ran (HUB_IN_RUN)
     * since the USB stream last started, so a dip between two reads of the stats is not missed (soak
     * tests). Taken at the same point as fifo_us, the level a block finds before it reads: a minimum
     * near 5000 us (one block) means the FIFO nearly ran dry, below it the next block underran. An
     * underrun's refill (RUN -> PREFILL -> RUN) does not reset them, so the dip that caused it stays;
     * the next stream (after HUB_IN_IDLE) does, at its first running block. 0 until a stream first
     * runs; kept after it stops. usb-stop (2026-09-29): when the stream closes, the levels of its last
     * fall (those that only went down since the last one that did not: the laptop's final drain after
     * its last packet) leave fifo_min_us; while it plays, fifo_min_us includes the current fall. */
    uint32_t fifo_min_us;
    uint32_t fifo_max_us;
    /* clock-check (2026-09-28): the audio clock measured against esp_timer (the 40 MHz crystal), in
     * one-minute windows from start. clk_millihz: audio frames per second the I2S DMA of bus 0 sent
     * (end-of-block interrupts; what paces the audio task, the taps, the multicast streams and the USB
     * feedback), in mHz, 48000000 = 48 kHz. clk_wire_millihz: WS edges on bus 0's pin (PCNT), i.e. the
     * frame clock the S31s get; 0 when it could not be counted. The ppm fields are the same against
     * 48 kHz. clk_warn: the last window was beyond +-100 ppm (CLK_CHECK_WARN_PPM), confirmed (usb-stop,
     * 2026-09-29): in both measures in that window, or in the same measure in two windows in a row;
     * clk_warnings counts such windows. All 0 until the first window closes, about one minute after
     * start (the first window starts 100 ms after start). */
    audio_hub_clk_t clk;        /* the clock in use (boot probe or CONFIG_AUDIO_HUB_CLK_*) */
    uint32_t clk_checks;        /* windows closed */
    uint32_t clk_millihz;
    int32_t clk_ppm;
    uint32_t clk_wire_millihz;
    int32_t clk_wire_ppm;
    bool clk_warn;
    uint32_t clk_warnings;
    /* usb-stop (2026-09-29; bench L1b and the film run, docs/runbooks/p4-audio-clock.md section 6).
     * clk_suspects: windows beyond +-100 ppm in one measure only and not confirmed (no warning), e.g.
     * L1b's check 34, the wire exactly 30000 edges (one PCNT accumulation step) too high while the DMA
     * count was exact; a clock fault moves both measures and lasts. underruns_at_stop: streams whose
     * FIFO ran dry after the laptop's last packet and before it closed the stream (SET_INTERFACE
     * alt 0); not underruns, nothing was missing. */
    uint32_t clk_suspects;
    uint32_t underruns_at_stop;
    /* phone-feeds (2026-10-05, ADR-0019): phone feed i = the profile's [phone.<i+1>] (the hub's stream 5 + i)
     * as sent to the phones, after routing, mixing and crossfades; the same meters, clip lights (held 2 s)
     * and silence flag as the out_* fields of a broadcast. phone_on[i]: the map playing feeds it (an
     * enabled phone stream, or a routing-test override); false = off, the feed carries silence. */
    bool phone_on[ROUTER_PHONE_FEEDS];
    float phone_peak_dbfs[ROUTER_PHONE_FEEDS];
    float phone_hold_dbfs[ROUTER_PHONE_FEEDS];
    float phone_rms_dbfs[ROUTER_PHONE_FEEDS];
    uint32_t phone_clips[ROUTER_PHONE_FEEDS];
    bool phone_silent[ROUTER_PHONE_FEEDS];
    bool phone_clipping[ROUTER_PHONE_FEEDS];
    /* wide16 (2026-10-07, ADR-0020): the input and the phone feeds as the router has them (audio_hub_input_*(),
     * audio_hub_phone_feeds()), and the meters of every USB channel and every phone feed. in16_*[c] for c <
     * in_channels is USB channel c + 1, the same meters as peak_dbfs[c] .. clipping[c] for c < 8 (those stay
     * for the code written before); phone12_*[i] for i < phone_feeds is phone feed i, the same as phone_*[i]
     * for i < 4. Entries past in_channels / phone_feeds are 0 / false. */
    uint8_t in_channels;
    uint8_t in_bits;
    uint8_t phone_feeds;
    float in16_peak_dbfs[ROUTER_MAX_IN_CH_ALL];
    float in16_hold_dbfs[ROUTER_MAX_IN_CH_ALL];
    float in16_rms_dbfs[ROUTER_MAX_IN_CH_ALL];
    uint32_t in16_clips[ROUTER_MAX_IN_CH_ALL];
    bool in16_silent[ROUTER_MAX_IN_CH_ALL];
    bool in16_clipping[ROUTER_MAX_IN_CH_ALL];
    bool phone12_on[ROUTER_PHONE_FEEDS_ALL];
    float phone12_peak_dbfs[ROUTER_PHONE_FEEDS_ALL];
    float phone12_hold_dbfs[ROUTER_PHONE_FEEDS_ALL];
    float phone12_rms_dbfs[ROUTER_PHONE_FEEDS_ALL];
    uint32_t phone12_clips[ROUTER_PHONE_FEEDS_ALL];
    bool phone12_silent[ROUTER_PHONE_FEEDS_ALL];
    bool phone12_clipping[ROUTER_PHONE_FEEDS_ALL];
    /* stall (2026-10-08, ADR-0028 point 2; docs/runbooks/p4-audio-stall.md): the stall watchdog. stall is the
     * slowest block since start (stall.block_us == block_us_max) with its parts, cause and time; stall_recent the
     * slowest block of the last full 10 s window (all 0 until the first window closed, 10 s after the first
     * block), what a status shows as "now". slow_blocks / late_blocks: blocks over 5 ms (one block period) / over
     * 10 ms (the DMA's cushion: the buses may have carried silence) since start. blocks_per_s and load_pct: the
     * last full second, blocks scaled to one second (200 = real time) and the processing time in % of the second
     * (block_us summed; the task's own work, not the time it waited for the I2S). behind_s: seconds below 199
     * blocks since start, i.e. the task fell behind real time and every output played silence in between (the
     * kit on 2026-10-07/08: about 147 a second while the 16-channel card played). held_us_max / held_at_ms: the
     * longest time from the end of a block's I2S writes to the next block's start (its bookkeeping and anything
     * that took the CPU from it, e.g. an interrupt that printed for 100 ms) and when it began. The records are
     * read consistently (never half of one block and half of another). lean: lean mode is on (router_set_lean(): the
     * router meters and checks one block in four while the task is behind or at 90 % load or more; off after 10 s
     * at 60 % or less; the sound is never touched); lean_s: seconds spent in it since start. */
    audio_hub_stall_t stall;
    audio_hub_stall_t stall_recent;
    uint32_t slow_blocks;
    uint32_t late_blocks;
    uint16_t blocks_per_s;
    uint8_t load_pct;
    uint32_t behind_s;
    uint32_t held_us_max;
    uint32_t held_at_ms;
    bool lean;
    uint32_t lean_s;
    /* s31tdm (2026-10-24; docs/runbooks/p4-audio-s31tdm.md): the S31 buses as they leave the hub. bus_slots: the slots
     * a bus carries (audio_hub_bus_slots(): 2 = stereo I2S, 4 = TDM); bus_bits: the valid bits a slot carries (16, or
     * 24 on the TDM buses). The tdm_* fields are 0 / false unless bus_slots is 4:
     *   tdm_bclk_hz          the bit clock (AUDIO_HUB_TDM_BCLK_HZ);
     *   tdm_underruns[bus]   DMA blocks the bus sent that the audio task had not refilled since start (the driver's
     *                        auto-clear sent zeros: the S31 heard silence for 5 ms);
     *   tdm_overflows[bus]   blocks the audio task could not hand to the bus's DMA within 100 ms since start (the
     *                        bus did not take data: a stalled DMA);
     *   tdm_windows          5 s level windows closed; tdm_rms_dbfs / tdm_peak_dbfs[bus][slot] are the last one's,
     *                        each slot as it is sent (after the delay line, the one-board fold and the 24-bit rounding;
     *                        dBFS as the router's meters, DSP_DBFS_FLOOR -120 for silence);
     *   tdm_one_board        the dev kit's one S31 on bus A: board B's slots 0-1 are added to bus A's slots 2-3
     *                        (CONFIG_AUDIO_HUB_S31TDM_ONE_BOARD: on while the last map has a board B slot, i.e.
     *                        the profile has a board B broadcast; or the console's "hub fold" until the next map). */
    uint8_t bus_slots;
    uint8_t bus_bits;
    bool tdm_one_board;
    uint32_t tdm_bclk_hz;
    uint32_t tdm_underruns[ROUTER_BUSES];
    uint32_t tdm_overflows[ROUTER_BUSES];
    uint32_t tdm_windows;
    float tdm_rms_dbfs[ROUTER_BUSES][ROUTER_TDM_SLOTS];
    float tdm_peak_dbfs[ROUTER_BUSES][ROUTER_TDM_SLOTS];
    /* tdm-pause (2026-10-27; audio_hub_tdm_pause()): clock pauses finished per bus since start (the bus runs again);
     * 0 unless bus_slots is 4. */
    uint32_t tdm_pauses[ROUTER_BUSES];
    /* stereo (2026-10-29, ADR-0036): the router's feeds (router_feeds(): 8, 16 or 20) and which of them keep a stereo
     * pair now (bit k = feed k, audio_hub_feed_stereo()). 0 before start; 0 for feed_stereo while no map has a
     * stereo version (every profile before contract/profile-stereo). */
    uint8_t feeds;
    uint32_t feed_stereo;
    /* fifo-paced (2026-11-03): fifo_us of the same block less the audio task's lag behind its I2S pace (hub_pace.h, 0 while
     * the pace is unknown or off). A lagging task leaves the USB data waiting, so fifo_us reads high for a moment by the
     * lag (bench 2026-11-02: FIFO 44 ms with a lag of 23.3 ms over a normal 20.3 ms) though the input has no more than
     * before. Read this one to take "the input's level" from a single sample: a block tapped during the lag carries the
     * lag in its tap time already. Equal to fifo_us when the task is on pace. */
    uint32_t fifo_paced_us;
} audio_hub_stats_t;

esp_err_t audio_hub_start(const audio_hub_pins_t *pins, const router_map_t *map);

/**
 * Audio tap: called from the audio task with every 5 ms block of the USB input (interleaved s16,
 * `channels` wide = audio_hub_input_channels(), 16 in the wide16 build with its samples rounded to 16 bits;
 * silence while no stream). Used by the multicast sender (stage 3) and the local
 * monitor output (stage 2). It MUST NOT block: copy into your own SPSC ring (audio_ring) and
 * return; if you fall behind, drop — "the network never stalls the audio" (study p.32).
 */
typedef void (*audio_hub_tap_fn)(void *ctx, const int16_t *frames, size_t n_frames, uint8_t channels);

#define AUDIO_HUB_MAX_TAPS 2

/** Register a tap before or after start, from any task; returns false if all slots are taken. */
bool audio_hub_add_tap(audio_hub_tap_fn fn, void *ctx);

/**
 * tap-idle (2026-10-26, block-cost; for monitor_out): a raw tap (audio_hub_add_tap) that takes nothing for now says so,
 * e.g. while the monitor plays a broadcast or nothing. An idle tap is not called; while every raw tap is idle (or none
 * is registered) the audio task skips the raw taps' 16-bit copy of the input too, which on the 16-channel card is
 * 3840 samples a block. A tap is busy when it is added; idle = false makes it busy again from the next block. Any
 * task, any time. Returns false when fn is not a registered raw tap. Nothing else changes: the other taps, the
 * buses and the meters are the same whether a raw tap is idle or not.
 */
bool audio_hub_tap_set_idle(audio_hub_tap_fn fn, bool idle);

/**
 * Broadcast-feed tap (router-mix, 2026-09-26): same rules as audio_hub_tap_fn, but it gets every 5 ms
 * block of the four router outputs, exactly what goes to the S31s (routing, stereo->mono mixes,
 * crossfades and routing-test tones included), taken before the presentation time's delay line (and the
 * Auracast extra delay, extra_delay_ms) so a stream to phones is not delayed by it. Interleaved s16, `channels` = AUDIO_HUB_FEED_CHANNELS
 * in output order: 0 = board A slot 0, 1 = board A slot 1, 2 = board B slot 0, 3 = board B slot 1,
 * i.e. channel (board - 'A') * 2 + slot carries the broadcast with that board and slot.
 */
#define AUDIO_HUB_FEED_CHANNELS ROUTER_OUTPUTS
#define AUDIO_HUB_MAX_FEED_TAPS 2

/** Register a broadcast-feed tap before or after start, from any task; false if all slots are taken. */
bool audio_hub_add_feed_tap(audio_hub_tap_fn fn, void *ctx);

/**
 * s31tdm (2026-10-24): the slots of each S31 bus in this build, fixed per build (any task, also before start):
 * ROUTER_SIDES (2, stereo 16-bit I2S, every build before) or ROUTER_TDM_SLOTS (4, CONFIG_AUDIO_HUB_S31TDM: TDM, 4 x
 * 32-bit slots, 24-bit samples left-aligned). Build router maps with router_map_from_profile_slots(p, channels,
 * audio_hub_bus_slots(), &map) so a broadcast on slot 2 or 3 is played (router_map_from_profile() places slots 0 and
 * 1 only, which is the same map for every profile with slots 0 and 1).
 *
 * The 4-channel broadcast feed with 4-slot buses (the broadcast-feed, local-output and stream taps' channels 0..3, the
 * wide stream tap's 0..3): channel (board - 'A') * 2 + slot as before, for the broadcasts a profile can name today
 * and for board A slots 2 and 3: channel 0, 1 = bus 0 slot 0, 1; channel 2, 3 = bus 1 slot 0, 1 plus bus 0 slot 2, 3
 * (a profile uses one of the two: they share that channel number). Board B slots 2 and 3 are on the TDM bus only
 * (not in the 4-channel feed: phones need a wider feed for them, a later contract with eight broadcasts).
 */
uint8_t audio_hub_bus_slots(void);

#define AUDIO_HUB_TDM_BCLK_HZ 6144000u /* 48 kHz x 4 slots x 32 bits */

/**
 * tdm-pause (2026-10-27, show-blocking; docs/runbooks/p4-audio-s31tdm.md section 9): give one S31 a clock gap. The
 * S31's TDM receiver takes the first word after its start as slot 0, so an S31 that restarted into the running clock
 * may air its four languages rotated by 0-3 slots; it restarts its receiver in every clock gap
 * (s31-audio/slot-rotation). This stops bus `bus`'s BCLK and WS (0 = I2S0 = board A / S31 #1, 1 = I2S1 = board B /
 * S31 #2) for `ms` milliseconds (0 = AUDIO_HUB_TDM_PAUSE_MS_DEFAULT, 100: more than the S31's 20 ms read timeout plus
 * one 5 ms chunk; AUDIO_HUB_TDM_PAUSE_MS_MIN..MAX), then starts it again at a frame start (the transmitter reset, as
 * at boot), first 15 ms of zeros, then the audio exactly where the other bus plays it.
 *
 * Only that bus's broadcasts are silent for the gap (plus 15 ms); the router, the delay line of T, the phone streams,
 * every tap and the local output run on untouched, and the other bus too. Nothing calls it by itself: hub_link calls
 * it once per "S31 #n restarted" (that broadcast is off the air then anyway), after the handshake and the settings
 * push. A second call while the bus is stopped makes the gap last at least `ms` from then on.
 *
 * Any task; returns at once (the audio task stops the bus at its next block, within 5 ms, and logs "TDM bus A: clock
 * stopped ..." and "... started again ..."; audio_hub_stats_t.tdm_pauses counts the finished ones). ESP_OK;
 * ESP_ERR_INVALID_ARG for another bus or ms out of range; ESP_ERR_NOT_SUPPORTED without CONFIG_AUDIO_HUB_S31TDM (the
 * stereo buses: no TDM receiver to realign); ESP_ERR_INVALID_STATE before audio_hub_start().
 */
#define AUDIO_HUB_TDM_PAUSE_MS_DEFAULT 100u
#define AUDIO_HUB_TDM_PAUSE_MS_MIN     30u
#define AUDIO_HUB_TDM_PAUSE_MS_MAX     1000u
esp_err_t audio_hub_tdm_pause(int bus, uint32_t ms);

/**
 * Stream tap (phone-feeds, 2026-10-05, ADR-0019): same rules as audio_hub_tap_fn (never block). Every 5 ms
 * block of every stream the hub sends to phones, taken where the broadcast feed is (before the presentation
 * time's delay line: the phones apply P themselves). Interleaved s16, `channels` = AUDIO_HUB_STREAM_CHANNELS:
 *   0..3  the broadcast feed, exactly as audio_hub_add_feed_tap() gives it (channel (board - 'A') * 2 + slot);
 *   4..7  phone feed 0..3 = channel AUDIO_HUB_STREAM_PHONE_BASE + i = the profile's [phone.<i+1>] (the
 *         hub's stream 5 + i): its USB channel, or the mono mix (usb_channel + mix_with) / 2, routing-test
 *         tones and 20 ms crossfades included; silence while the stream is off.
 * All 8 channels of a block come from the same USB input frames, so a phone-only stream and a broadcast
 * play in step, and the phones' presentation time (net_mcast's P) holds for both. For net_mcast (p4-mcast).
 */
#define AUDIO_HUB_STREAM_CHANNELS   ROUTER_FEEDS
#define AUDIO_HUB_STREAM_PHONE_BASE ROUTER_OUTPUTS
#define AUDIO_HUB_MAX_STREAM_TAPS   2

/** Register a stream tap before or after start, from any task; false if all slots are taken. */
bool audio_hub_add_stream_tap(audio_hub_tap_fn fn, void *ctx);

/* ------------------------------------------------------------------------- */
/* Sixteen versions (wide16, 2026-10-07, ADR-0020 point 2)                   */
/* ------------------------------------------------------------------------- */

/**
 * A tap of 32-bit samples: the same rules as audio_hub_tap_fn (the audio task, never block, copy and return).
 * Each sample is a signed 32-bit value with the audio MSB-justified: a 24-bit sample in bits 31..8 (the low byte
 * 0), a 16-bit one in bits 31..16 (s16 << 16), so full scale is the same for both and int32 >> 8 gives 24 bits.
 */
typedef void (*audio_hub_tap32_fn)(void *ctx, const int32_t *frames, size_t n_frames, uint8_t channels);

/**
 * Wide stream tap: every 5 ms block of all the streams the hub can send to phones, 32-bit, taken where the stream
 * tap is (the same pass, the same USB frames, before the presentation time's delay line; audio_hub_block_pos()
 * describes its block too). Interleaved, `channels` = AUDIO_HUB_WIDE_STREAM_CHANNELS (16):
 *   0..3   the broadcast feed, as the stream tap's channels 0..3 (channel (board - 'A') * 2 + slot);
 *   4..15  phone feed 0..11 = channel AUDIO_HUB_STREAM_PHONE_BASE + i = the profile's [phone.<i+1>], the hub's
 *          stream 5 + i; silence while the stream is off, and always for i >= audio_hub_phone_feeds().
 * Channels 0..7 carry what the stream tap carries: sample for sample (s16 << 16) in the 16-bit builds; with
 * audio_hub_input_bits() 24 (the 16-channel card with CONFIG_AUDIO_HUB_WIDE16) all 24 bits, which the 16-bit
 * stream tap rounds to 16. Built only while a wide stream tap is registered (16 x 240 x 4 = 15 KB of PSRAM,
 * taken at start). For net_mcast's streams 9..16 and a 24-bit encoder (p4-mcast).
 */
#define AUDIO_HUB_WIDE_STREAM_CHANNELS ROUTER_FEEDS_ALL
#define AUDIO_HUB_MAX_WIDE_STREAM_TAPS 2

/** Register a wide stream tap before or after start, from any task; false if all slots are taken. */
bool audio_hub_add_wide_stream_tap(audio_hub_tap32_fn fn, void *ctx);

/**
 * Pair tap (stereo, 2026-10-29, ADR-0036 points 2-4; router.h "Stereo versions"): the output pair of every feed, for
 * the stereo destinations (a stereo phone stream's encoder: the encoder card's block chan / chan_r, multicast.md
 * "Stereo streams"; later the line out and the S3 slot pair). The same rules as audio_hub_tap32_fn (the audio task,
 * never block, copy and return) and the same block as the wide stream tap (the same pass, the same USB frames, before
 * the presentation time's delay line; audio_hub_block_pos() describes it). Interleaved 32-bit (MSB-justified as the
 * wide stream tap), `channels` = 2 x the router's feeds (stats.feeds: 32 with the stereo buses, 40 with CONFIG_AUDIO_HUB_
 * S31TDM; at most AUDIO_HUB_PAIR_CHANNELS_MAX):
 *   channel 2k = feed k's left, 2k + 1 = its right, feed k as the router numbers them (router_feed_meter()): 0..3 the
 *   broadcast feed (channel (board - 'A') * 2 + slot of the other taps), 4..15 phone feed 0..11 (the wide stream tap's
 *   channel k for k < 16), 16..19 with the TDM buses bus slots 2-3 (router_slot_feed()).
 * A feed that keeps a stereo pair (bit k of audio_hub_feed_stereo()): the version's left and right USB channels (all
 * 24 bits), crossfaded with the feed on a route change; its feed in every other tap stays the pair's mono mix (rule 3),
 * so the hub's own mono encoder (the fallback, ADR-0035 answer 5) and the speaker read that, unchanged. Every other
 * feed: its own samples on both sides (the wide stream tap's channel k twice).
 * Only the wide path (CONFIG_AUDIO_HUB_WIDE16 with its blocks) renders pairs: elsewhere audio_hub_add_pair_tap()
 * returns false, and a pair tap registered on a hub whose wide path got no memory is never called. The first
 * registration takes the block from PSRAM (2 x 20 x 240 x 4 = 38 KB, kept); false without it. While no pair tap is
 * registered the audio task runs exactly as before (router_process_feeds()); with one, the router renders the pairs
 * too (router_process_pairs(): the feeds, buses, meters and every other tap bit for bit the same). For net_mcast's stereo
 * streams (p4-mcast, phase S2).
 */
#define AUDIO_HUB_MAX_PAIR_TAPS     2
#define AUDIO_HUB_PAIR_CHANNELS_MAX (2 * ROUTER_FEEDS_MAX)

/** Register a pair tap before or after start, from any task; false without the wide path, without PSRAM for its block,
 *  or if all slots are taken. */
bool audio_hub_add_pair_tap(audio_hub_tap32_fn fn, void *ctx);

/** Bit k: feed k keeps a stereo pair in the map playing now (router_feed_stereo()); any task, also inside a tap
 *  callback. 0 before audio_hub_start() and while no stereo version is routed. */
uint32_t audio_hub_feed_stereo(void);

/**
 * Stereo stream tap (stereo phone streams, 2026-10-30, ADR-0036 S2; runbook p4-audio-stereo.md section 4.1): ONE block
 * with everything a phone stream's encoders read, mono and stereo, for net_mcast (its own encoders, the hub's fallback)
 * and the encoder card's block (net_mcast_enc_block_t: frames / channels / chan / chan_r). The same rules and the same
 * block as the wide stream tap (the audio task, never block, copy and return; the same pass and USB frames, before the
 * presentation time's delay line; audio_hub_block_pos() describes it), 32-bit MSB-justified:
 *   0..15   exactly the wide stream tap's channels 0..15 (AUDIO_HUB_WIDE_STREAM_CHANNELS: broadcast feed 0..3, phone
 *           feed 0..11). A stereo version's channel here is its MONO MIX, rule 3 ((L + R) at -6 dB, bit for bit the
 *           router's router_mono_s32()): the channel the hub's own FALLBACK encoder reads (ADR-0036 point 4), the
 *           speaker's and every mono destination's;
 *   16..    only for the stereo feeds among channels 0..15 (bit k of audio_hub_stereo_stream_feeds()), in feed order,
 *           two channels each: the j-th one's LEFT at 16 + 2j, its RIGHT at 17 + 2j (audio_hub_stereo_left()), the
 *           version's USB channels with all 24 bits, crossfaded with the feed on a route change.
 *   channels = 16 + 2 x the stereo feeds (16..AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX). Read `channels` and the feeds every
 *   block (a new map may change them between two blocks; stereo changes between films only, ADR-0036 point 4).
 * So stream s of a stereo feed k (s = k + 1) is chan[s-1] = 16 + 2j and chan_r[s-1] = 17 + 2j for the card and the
 * hub's own stereo encoder, and channel k for the hub's mono fallback; a mono stream is channel k, as on the wide tap.
 * Cost: a block without a stereo feed is the wide stream tap's block itself (the same pointer, packed once for both,
 * no copy); with stereo feeds the 16 channels are packed straight into this tap's wider block (not a second time unless
 * a wide stream tap is registered too) and each stereo feed adds its two channels (copies, no mix: its mix is the feed
 * the router renders anyway). Built on the wide path (CONFIG_AUDIO_HUB_WIDE16 with its blocks); on a build or a card
 * without it, every block is the wide stream tap's (16 channels, no pairs). The first registration on the wide path
 * takes the block from PSRAM (240 x 32 x 4 = 30 KB, kept); false without it, or if all slots are taken.
 */
#define AUDIO_HUB_MAX_STEREO_STREAM_TAPS     2
#define AUDIO_HUB_STEREO_PAIRS_MAX           8  /* 16 USB channels hold 8 pairs; a later stereo feed stays mono here */
#define AUDIO_HUB_STEREO_STREAM_CHANNELS_MAX (AUDIO_HUB_WIDE_STREAM_CHANNELS + 2 * AUDIO_HUB_STEREO_PAIRS_MAX) /* 32 */

/** Register a stereo stream tap before or after start, from any task. */
bool audio_hub_add_stereo_stream_tap(audio_hub_tap32_fn fn, void *ctx);

/** Bit k (k < 16): channel k of the stereo stream tap's block being tapped is a stereo feed whose left and right
 *  follow at audio_hub_stereo_left(); 0 = no pairs (channels 16). Inside a stereo stream tap callback; elsewhere the
 *  last block's. */
uint32_t audio_hub_stereo_stream_feeds(void);

/** The stereo stream tap's channel of feed k's LEFT (its right is the next one) for the feeds mask `feeds`
 *  (audio_hub_stereo_stream_feeds()), or -1 when feed k has no pair there (a mono feed: read channel k). */
static inline int audio_hub_stereo_left(uint32_t feeds, unsigned k)
{
    if (k >= AUDIO_HUB_WIDE_STREAM_CHANNELS || ((feeds >> k) & 1u) == 0) {
        return -1;
    }
    int j = 0;
    for (unsigned b = 0; b < k; b++) {
        j += (int)((feeds >> b) & 1u);
    }
    return AUDIO_HUB_WIDE_STREAM_CHANNELS + 2 * j;
}

/**
 * The input as the router takes it, fixed at audio_hub_start() (0 before it); any task.
 *   audio_hub_input_channels(): USB channels the router, the meters and the routing check see: usb_audio_channels()
 *     (4 or 8) in every build but the 16-channel one with CONFIG_AUDIO_HUB_WIDE16, where it is 16 while
 *     usb_audio_channels() stays 8. Build router maps (router_map_from_profile()) and the routing check
 *     (router_check_init()) for this count, not usb_audio_channels(), so channels 9..16 can be routed.
 *   audio_hub_input_bits(): 16, or 24 with CONFIG_AUDIO_HUB_WIDE16 and p4-usb's 24-bit read.
 *   audio_hub_phone_feeds(): the router's phone feeds: ROUTER_PHONE_FEEDS (4), or ROUTER_PHONE_FEEDS_ALL (12) with
 *     CONFIG_AUDIO_HUB_WIDE16. A map's phone feeds above it are ignored (silent, never refused).
 */
uint8_t audio_hub_input_channels(void);
uint8_t audio_hub_input_bits(void);
uint8_t audio_hub_phone_feeds(void);

/**
 * USB position of the block being tapped (block-pos, 2026-10-07, ADR-0023; docs/multicast.md "How the hub
 * places a frame" point 1; docs/runbooks/p4-audio-usb-input.md section 9). For net_mcast (p4-mcast): a
 * laptop-encoded frame names the USB position of its first sample (frames the laptop wrote to the card since
 * its card stream started), and this says which USB frames a 5 ms tap block carries.
 *
 * Call it from INSIDE a tap callback: a stream tap (audio_hub_add_stream_tap), a broadcast-feed tap or a raw
 * USB tap (audio_hub_add_tap), or a wide stream tap (audio_hub_add_wide_stream_tap, wide16); they all get the
 * same block, built from the same USB frames in the same pass of the audio task. It describes that block. It does not describe the blocks of the local-output and local stream
 * taps while T is on (those blocks are delayed; with T off they are the same block). Called from any other task
 * it returns all zero (running false): it never reads a half-written value. Never blocks; a copy of 24 bytes.
 *
 *   running  the block carries frames of a USB stream: it was read while the input ran (HUB_IN_RUN), a dry
 *            block's partial read included. False while idle and while the FIFO fills (prefill at the start,
 *            refill after a dry FIFO): those blocks are silence and carry no USB frames (read 0).
 *   stream   USB streams started since boot: +1 each time the laptop opens the card's stream (the streaming
 *            interface goes active, HUB_IN_IDLE -> HUB_IN_PREFILL), 1 for the first; 0 before any. Kept while
 *            idle, so a block with running false still names the last stream.
 *   pos      frames of this stream the hub took from the USB FIFO before this block (read or trimmed): the USB
 *            position of the block's first frame read; 0 at the stream's first running block. The hub takes
 *            the FIFO's frames in order and drops none, so pos is the laptop's position as long as USB itself
 *            loses nothing: frames the host never delivered (the laptop's "bad mode" without p4-usb's gap fill
 *            CONFIG_HUB_USB_GAP_FILL) put pos behind by that many; the gap fill's frames count as the frames
 *            they stand in for, so with it pos stays exact.
 *   read     frames read from USB into this block; they come first in the block (0..240).
 *   pad      frames of silence after them (240 - read): a dry FIFO's rest, or a whole block while not running.
 *   skipped  frames the catch-up trim took after the block's read (CONFIG_AUDIO_HUB_USB_CUSHION, at most one
 *            block): the block crossfades from USB frames pos .. pos+read-1 to pos+skipped .. pos+read+skipped-1
 *            (hub_input_splice), so its last frame is USB frame pos + read + skipped - 1 and the next block
 *            starts at pos + read + skipped. 0 without the trim, and in every dry block.
 *
 * A full block is running with read 240, pad 0; its first frame is USB frame pos (at most a fade of 1 ms after
 * a refill) and the next block's pos is pos + 240 + skipped. A block that is not full makes the position of
 * the blocks after it known again only from the next full block (pad frames are not USB frames).
 */
#define AUDIO_HUB_BLOCK_POS 1

typedef struct {
    bool running;
    uint32_t stream;
    uint64_t pos;
    uint16_t read;
    uint16_t pad;
    uint16_t skipped;
} audio_hub_block_pos_t;

void audio_hub_block_pos(audio_hub_block_pos_t *out);

/**
 * Change routing from the control task. The audio task takes the map at its next block, or when a
 * running crossfade ends; outputs that change fade over 20 ms. Never drops a valid map: a map that
 * was not taken yet is replaced (the latest one wins). False only for an invalid map (router_map_valid).
 */
bool audio_hub_set_map(const router_map_t *map);

/**
 * True when the last map given to audio_hub_set_map() is the one playing and no crossfade runs: the
 * sources of earlier maps (override buffers, generator contexts) are no longer read. Any task.
 * Added by router-mix.
 */
bool audio_hub_map_settled(void);

void audio_hub_get_stats(audio_hub_stats_t *out);

/**
 * Routing check (router_check.h): take the latest ROUTER_CHECK_MS_DEFAULT (1 s) analysis window of
 * the USB input, for router_check_feed(). False when no window completed since the last call (call it
 * at least once per second not to miss any). One caller only: the control task. Added by router-check.
 */
bool audio_hub_take_check_window(router_check_window_t *out);

/* ------------------------------------------------------------------------- */
/* Presentation time T (ADR-0015; added 2026-10-01, contract/audio-hub-taps-presentation)              */
/* ------------------------------------------------------------------------- */

/**
 * Local-output tap: same rules and the same 4-channel block as the broadcast-feed tap
 * (audio_hub_add_feed_tap(): channel (board - 'A') * 2 + slot, mixes included, never block), delayed by
 * the local path's delay (audio_hub_presentation_t.delay_us[AUDIO_HUB_PATH_LOCAL]) so the kit's own
 * speaker plays at T. With T off it is sample for sample the broadcast feed of the same block. It is
 * for the kit's local output (monitor_out) when it plays a broadcast; a raw USB channel (audio_hub_add_tap)
 * is never delayed.
 */
#define AUDIO_HUB_MAX_LOCAL_TAPS 2

/** Register a local-output tap before or after start, from any task; false if all slots are taken. */
bool audio_hub_add_local_tap(audio_hub_tap_fn fn, void *ctx);

/**
 * Local stream tap (phone-feeds, 2026-10-05): the local-output tap in the stream tap's layout
 * (AUDIO_HUB_STREAM_CHANNELS wide, phone feeds at AUDIO_HUB_STREAM_PHONE_BASE + i), delayed like the
 * local-output tap, so the kit's speaker can play a phone-only stream at T when the operator chooses one;
 * nothing plays a phone feed locally by itself. Channels 0..3 are sample for sample the local-output tap's.
 */
#define AUDIO_HUB_MAX_LOCAL_STREAM_TAPS 2

/** Register a local stream tap before or after start, from any task; false if all slots are taken. */
bool audio_hub_add_local_stream_tap(audio_hub_tap_fn fn, void *ctx);

/** T: 0 = off, else AUDIO_HUB_PRESENTATION_MIN_MS..MAX_MS (show-profile.md presentation_ms). */
#define AUDIO_HUB_PRESENTATION_MIN_MS 100
#define AUDIO_HUB_PRESENTATION_MAX_MS 2000
/** A change of T (or of a path's latency) while on: each path moves to its new delay over this crossfade. */
#define AUDIO_HUB_PRESENTATION_XFADE_MS 20

/** The paths audio_hub holds to T. */
typedef enum {
    AUDIO_HUB_PATH_AURACAST = 0,  /* I2S buses -> S31s -> Auracast earbuds and hearing aids */
    AUDIO_HUB_PATH_LOCAL,         /* local-output taps -> monitor_out -> the kit's speaker */
} audio_hub_path_t;

#define AUDIO_HUB_PATHS 2

/**
 * Each path's own latency, from a sample's arrival over USB to its sound, while nobody has set a measured
 * one: ESTIMATES from the code and the specifications, for the bench to measure (ADR-0015 measurement
 * plan). The parts and their sources: docs/runbooks/p4-audio-presentation.md.
 *   Auracast 125.5 ms: USB FIFO 13 (target 8 + the 5 ms block read) + P4 I2S DMA 15 (3 descriptors)
 *     + S31 I2S ring 20 (drift target) + LC3 frame and lookahead 12.5 + encode and ISO wait 15
 *     + transport 10 (24_2_1) + BAP presentation delay 40 (in the BASE).
 *   Local 41.5 ms: USB FIFO 13 + monitor_out ring and I2S2 DMA 27.5 +-2.5 (CONFIG_MONITOR_OUT_CUSHION_MS;
 *     the DMA is filled from the ring, docs/monitor-out.md "Latency") + ES8311 DAC filters about 1. Was
 *     54 ms (ring 20 + DMA 20) until 2026-10-05; monitor_out reports its own value, this is the fallback.
 */
#define AUDIO_HUB_AURACAST_LATENCY_US_EST 125500u
#define AUDIO_HUB_LOCAL_LATENCY_US_EST    41500u

/**
 * Set T, from one task (the control task: hub_app at start, hub_ctl on a profile reload), never from the
 * audio task or an ISR; before or after audio_hub_start() (applied from its first block).
 *   0 = off (the default): no delay line and no PSRAM, the paths play exactly as without this function.
 *   AUDIO_HUB_PRESENTATION_MIN_MS..MAX_MS: each path is delayed by max(0, T - its latency) (whole frames
 *     of 1/48 ms). The delay line takes about 1.5 MB of PSRAM (MAX_MS for the AUDIO_HUB_STREAM_CHANNELS
 *     stream channels at 16 bit, whatever T is, so a later change never reallocates; 770 KB for the 4
 *     outputs before phone-feeds), allocated when T goes on and freed when it goes off.
 * One log line gives T and each path's latency and delay; a path slower than T is logged once per setting.
 * Returns ESP_OK; ESP_ERR_INVALID_ARG for another value (T unchanged); ESP_ERR_NO_MEM when the delay line
 * cannot be allocated (T stays off; on the contract branch alone, before p4-audio/presentation, it was
 * ESP_ERR_NOT_SUPPORTED for T other than 0). Turning T off waits for the running crossfade (about 20 ms) before it
 * frees the memory; it may block up to about 100 ms.
 *
 * A live change (any T to any other, on air) is allowed. What a listener hears on each path:
 *   - T up by d (on -> on): the path steps back by d: the last d of the film is heard again;
 *   - T down by d (on -> on): d of the film is skipped;
 *   both joined by a AUDIO_HUB_PRESENTATION_XFADE_MS crossfade (no click);
 *   - off -> on: the path fades out and is silent for its delay D (the new delay line starts empty), then
 *     the film goes on from where it faded: nothing is skipped;
 *   - on -> off: the path skips its delay D, joined by the crossfade.
 * The phones change their way (p4-mcast announces the new P), and the laptop's lead only when the show
 * runner starts again (show-profile.md "sync"): the picture is off by the change until then, so change T
 * between screenings.
 */
esp_err_t audio_hub_set_presentation_ms(uint32_t t_ms);

/**
 * Replace a path's built-in latency estimate by a measured or reported one (us, 1..MAX_MS * 1000); 0 goes
 * back to the estimate. Same task rules as audio_hub_set_presentation_ms(). While T is on, the path moves
 * to its new delay as a live change of T would (by the difference, with the crossfade). Meant for
 * monitor_out (its own ring and codec) and for values the bench measured. ESP_ERR_INVALID_ARG for an
 * unknown path or a value out of range.
 * s31tdm (2026-10-24): the TDM buses keep the stereo buses' DMA depth (3 x 5 ms), so the Auracast estimate stays
 * 125.5 ms; to calibrate it from measurements the variant's UART console sets it at run time ("hub lat auracast
 * <us>", "hub lat auracast 0" = back to the estimate, "hub lat" prints T and both paths; not kept over a restart).
 * Callers are serialized by the setter's lock, so the console and the control task may both call it.
 */
esp_err_t audio_hub_set_path_latency_us(audio_hub_path_t path, uint32_t us);

/** Presentation state for hub_ctl's status and the logs (any task). */
typedef struct {
    uint32_t presentation_ms;                 /* T in effect; 0 = off */
    uint32_t latency_us[AUDIO_HUB_PATHS];     /* each path's own latency (USB input -> sound) */
    bool latency_set[AUDIO_HUB_PATHS];        /* true: from audio_hub_set_path_latency_us(); false: the
                                                 built-in estimate (AUDIO_HUB_*_LATENCY_US_EST) */
    uint32_t delay_us[AUDIO_HUB_PATHS];       /* the delay applied: T - latency in whole frames, 0 when the
                                                 path is slower than T or T is off */
    uint32_t late_us[AUDIO_HUB_PATHS];        /* latency - T when the path is slower than T (it plays this
                                                 much after T), else 0 */
    uint32_t ring_bytes;                      /* PSRAM held by the delay line; 0 while off */
    bool changing;                            /* a crossfade to new delays is still running */
} audio_hub_presentation_t;

void audio_hub_get_presentation(audio_hub_presentation_t *out);

/* ------------------------------------------------------------------------- */
/* The line out (added 2026-10-31, p4-audio/dac5122; docs/runbooks/p4-audio-dac5122.md)                       */
/* ------------------------------------------------------------------------- */

/*
 * The PCM5122 line out of the variant dac5122 (CONFIG_AUDIO_HUB_LINE_OUT): a stereo analog output to a venue's sound
 * system, the hub stream CONFIG_AUDIO_HUB_LINE_OUT_STREAM at T (the presentation time) like the kit speaker. What it
 * reports is what control-api.md's info.line_out / status.line_out need (p4-ctl maps it in hub_ctl_get_line_out():
 * the stream's name and USB channels come from the live profile there). Without the variant `built` is false and
 * every other field reads its default (absent): hub_ctl keeps hub_api_line_out_none().
 */
typedef enum {
    AUDIO_HUB_LINE_ABSENT = 0, /* not in this build, or no PCM5122 answered at boot (= HUB_API_LINE_ABSENT) */
    AUDIO_HUB_LINE_OFF,        /* present, plays nothing (stream 0): silence */
    AUDIO_HUB_LINE_ON,         /* plays its stream */
    AUDIO_HUB_LINE_ERROR,      /* the board stopped answering (three failed checks in a row) */
} audio_hub_line_state_t;

#define AUDIO_HUB_LINE_CHIP_MAX 16 /* = HUB_API_LINE_CHIP_MAX */

typedef struct {
    bool built;                         /* CONFIG_AUDIO_HUB_LINE_OUT */
    bool present;                       /* the DAC answered at boot (fixed for a boot: info.line_out.present) */
    char chip[AUDIO_HUB_LINE_CHIP_MAX]; /* "PCM5122" when present, else "" */
    uint8_t outputs;                    /* 2 when present (left, right), else 0 */
    uint8_t state;                      /* audio_hub_line_state_t */
    uint8_t stream;                     /* the hub stream 1..16 it plays (on), else 0 */
    int8_t channel;                     /* the wide stream channel it reads (stream - 1), -1 = none */
    bool stereo;                        /* the last block played the stream's own left/right pair */
    int8_t level_db;                    /* HUB_API_LINE_LEVEL_MIN_DB..0 (the hub sets it: info.line_out.level) */
    bool muted;
    uint32_t latency_us;                /* the line's path latency in use (estimate or `hub dac lat`) */
    uint32_t delay_us;                  /* its delay at T (0 while T is off) */
    /* added 2026-11-04 (hall-pair): what it plays (audio_hub_set_line_out()); with state ON or ERROR, else the defaults */
    uint8_t source;                     /* audio_hub_line_src_t: STREAM (stream, channel above), USB, or OFF */
    int8_t usb_l;                       /* source USB: the left USB channel, 0-based; -1 otherwise */
    int8_t usb_r;                       /* source USB: the right one, 0-based; -1 = usb_l on both sides, or not USB */
    bool mono;                          /* source USB: both outputs carry the same signal (one channel, or a pair's mix) */
} audio_hub_line_out_t;

/** The line out now; any task (a copy of what the audio and monitor tasks published). */
void audio_hub_get_line_out(audio_hub_line_out_t *out);

/*
 * The line out's source and level (added 2026-11-04, hall-pair; the profile's [line_out], show-profile.md): the hall's
 * own pair, independent of the broadcasts and phone streams. AUDIO_HUB_LINE_SRC_USB plays USB channels as they come
 * (before any route, gain or mix) at the line out's own delay at T: the hub encodes and sends nothing more for it.
 * A change of source dips the line out (10 ms down, 10 ms up: no click); a change of level is the DAC's own ramp.
 */
typedef enum {
    AUDIO_HUB_LINE_SRC_STREAM = 0, /* a hub stream 1..16 with its route and mix (before: CONFIG_AUDIO_HUB_LINE_OUT_STREAM) */
    AUDIO_HUB_LINE_SRC_USB = 1,    /* USB channels: a pair (usb_l left, usb_r right), one channel (usb_r -1), or a mix */
    AUDIO_HUB_LINE_SRC_OFF = 2,    /* silence (state OFF) */
} audio_hub_line_src_t;

#define AUDIO_HUB_LINE_KEEP          1 /* audio_hub_line_set_t.level_db / .muted: leave as they are */
#define AUDIO_HUB_LINE_LEVEL_DEFAULT 2 /* .level_db: the build's level (CONFIG_AUDIO_HUB_LINE_OUT_LEVEL_DB, -6 dB) */

typedef struct {
    uint8_t source;  /* audio_hub_line_src_t */
    uint8_t stream;  /* STREAM: 1..16 (0 = off) */
    int8_t usb_l;    /* USB: 0-based, 0..15 (a channel the card does not have plays silence) */
    int8_t usb_r;    /* USB: 0-based, 0..15; -1 = usb_l on both sides (usb_r == usb_l is the same) */
    bool mono;       /* USB with usb_r: both sides (L + R) / 2, -6 dB (ADR-0036 rule 3) */
    int8_t level_db; /* -60..0 (whole dB below full scale), AUDIO_HUB_LINE_KEEP or AUDIO_HUB_LINE_LEVEL_DEFAULT */
    int8_t muted;    /* 0, 1, or AUDIO_HUB_LINE_KEEP */
} audio_hub_line_set_t;

/**
 * Set what the line out plays (any task but the audio task; a level or mute waits for the shared I2C bus, a few ms).
 * The source takes effect at the next block, also when called before audio_hub_start() or without a DAC; level and
 * mute are kept for a DAC that starts later. ESP_ERR_INVALID_ARG: a source, stream, channel or level out of range
 * (nothing changed); ESP_ERR_NOT_SUPPORTED: a build without the line out (variant dac5122); an I2C error while setting
 * the level or mute comes back as it is (the source is set all the same).
 */
esp_err_t audio_hub_set_line_out(const audio_hub_line_set_t *set);

#ifdef __cplusplus
}
#endif
