/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router_check — the routing check: what the USB audio itself says about the routing (router-check,
 * 2026-09-26, ADR-0010, docs/decisions/0010-routing-check-suggests-only.md).
 *
 * The router's audio task measures every input channel in windows (router.h, router_check_window_t,
 * 1 s in audio_hub). This module, run by the control task, keeps the evidence of the last
 * ROUTER_CHECK_HISTORY windows and compares it with the routing that plays (a router_map_t):
 *
 *   - neighbouring channels that behave like a stereo pair: both play, correlated, similar level;
 *   - neighbours in anti-phase (a mono mix of them cancels) or unrelated (two different versions?);
 *   - silent channels: silent while other channels play (a film's own silence is silent everywhere);
 *   - duplicated channels: bit-identical samples.
 *
 * Differences become findings, at most one per output (or feed), each with a suggested source when the audio
 * points to exactly one. A finding is a suggestion for the operator to confirm: nothing here changes
 * a route, and the control task must never apply a suggestion by itself (on air or off air).
 *
 * What the audio cannot tell: which version a channel carries (the routing test with spoken names
 * does); two dubbed versions that share the music and effects are correlated in the windows without
 * dialogue, so a pair verdict needs a clear majority of the windows (thresholds in router_check_cfg_t,
 * first guesses to calibrate at H4 with media's masters). Mixes of two channels that are not
 * neighbours are checked for silence only.
 *
 * Threading: one control task owns a router_check_t; feed it router_take_check_window() windows.
 * Contract "audio-hub-taps-and-channel-order": additions only.
 * Added 2026-10-05 (phone-feeds, ADR-0019): the phone feeds (router.h ROUTER_FEEDS) are judged like the
 * outputs by router_check_run_feeds(), ROUTER_CHECK_MAX_FEED_FINDINGS, router_check_feed_of() and
 * router_check_other_feed_of(). router_check_run() still reports the four outputs only, but counts the
 * phone feeds of the map as on air: it never suggests a channel a phone feed plays, and a PAIR_SPLIT whose
 * other half is a phone feed has other_bus/other_side -1 (router_check_run_feeds() names it).
 * Added 2026-10-07 (hub16, ADR-0020): 16 input channels (router.h ROUTER_MAX_IN_CH; a router_check_t is about
 * 1 KB larger), router_check_run_feeds_all() and ROUTER_CHECK_MAX_FEED_FINDINGS_ALL for the twelve phone feeds
 * (router.h ROUTER_FEEDS_ALL). router_check_run() and router_check_run_feeds() report what they reported (4 and
 * 8 feeds), and every phone feed of the map that is on, 1..12, counts as on air in all three.
 * Added 2026-10-29 (stereo, ADR-0036; router.h "Stereo versions"): a stereo feed is judged as what it is on every mono
 * destination, the mix of its pair (MIX_HALF_SILENT, MIX_ANTIPHASE, MIX_NOT_PAIR as any mix: an anti-phase pair
 * cancels in the speaker and the mono copy too). A pair that a stereo feed of the map keeps (any feed, bus slots 2-3
 * included) is never PAIR_UNMIXED or PAIR_SPLIT: feeds that play one half of it alone are its left and right (ADR-0036
 * layout S: front left and front right slots next to the mono copy). No new finding kind, no struct change; a map
 * without stereo feeds gets exactly the findings it got before. A stereo feed that is not a pair is refused before it
 * plays (router_map_valid(), router_stereo_pair_check()).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "router.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ROUTER_CHECK_HISTORY      64 /* windows of evidence (64 s with 1 s windows) */
#define ROUTER_CHECK_SAME_PAIRS   (ROUTER_MAX_IN_CH * (ROUTER_MAX_IN_CH - 1) / 2)
#define ROUTER_CHECK_SAME_PAIRS_ALL (ROUTER_MAX_IN_CH_ALL * (ROUTER_MAX_IN_CH_ALL - 1) / 2) /* hub16 */
#define ROUTER_CHECK_MAX_FINDINGS ROUTER_OUTPUTS /* one per output at most */
#define ROUTER_CHECK_MAX_FEED_FINDINGS ROUTER_FEEDS /* router_check_run_feeds(): one per feed at most */
#define ROUTER_CHECK_MAX_FEED_FINDINGS_ALL ROUTER_FEEDS_ALL /* router_check_run_feeds_all() (hub16, 2026-10-07) */

typedef struct {
    float active_dbfs;      /* a channel plays in a window when its RMS reaches this (default -60) */
    float pair_corr;        /* stereo-like window: correlation >= this (default 0.5) ... */
    float pair_level_db;    /* ... levels within this many dB, and not identical (default 6) */
    float unrelated_corr;   /* unrelated window: |correlation| < this (default 0.2) */
    uint8_t pair_percent;   /* pair, anti-phase, unrelated verdicts: this share of the windows where
                               both play (default 80) ... */
    uint8_t min_windows;    /* ... and at least this many such windows (default 30, <= HISTORY) */
    uint8_t silent_windows; /* silent: the last this-many windows with programme (default 10, <= HISTORY) */
    uint8_t same_windows;   /* duplicate: the last this-many windows where both play (default 10, <= HISTORY) */
} router_check_cfg_t;

/* Evidence: bit 0 is the latest window, bit k the window k windows earlier. Private to router_check.c. */
typedef struct {
    router_check_cfg_t cfg;
    uint8_t in_channels;
    uint32_t windows;                              /* windows fed */
    uint64_t prog;                                 /* some channel played */
    uint64_t plays[ROUTER_MAX_IN_CH_ALL];
    uint64_t pair_like[ROUTER_PAIRS_ALL];          /* pair c = channels (c, c + 1) */
    uint64_t anti[ROUTER_PAIRS_ALL];
    uint64_t unrelated[ROUTER_PAIRS_ALL];
    uint64_t same[ROUTER_CHECK_SAME_PAIRS_ALL];    /* both played, identical */
    float rms_dbfs[ROUTER_MAX_IN_CH_ALL];          /* latest window */
    float corr[ROUTER_PAIRS_ALL];                  /* latest window; 0 unless both played */
} router_check_t;

typedef enum {
    ROUTER_CHECK_SILENT = 1,      /* its source is silent while other channels play */
    ROUTER_CHECK_DUPLICATE,       /* it carries the same audio as an earlier output (other_*) */
    ROUTER_CHECK_PAIR_UNMIXED,    /* it plays one half of a stereo pair whose other half no output plays */
    ROUTER_CHECK_PAIR_SPLIT,      /* it and another output (other_*) play the two halves of one stereo pair */
    ROUTER_CHECK_MIX_HALF_SILENT, /* it mixes a silent channel with a playing one: 6 dB too quiet */
    ROUTER_CHECK_MIX_ANTIPHASE,   /* it mixes two neighbours in anti-phase: the mix cancels */
    ROUTER_CHECK_MIX_NOT_PAIR,    /* it mixes two neighbours that are unrelated (two versions?) */
} router_check_kind_t;

typedef struct {
    router_check_kind_t kind;
    uint8_t bus, side;            /* the output concerned: board A/B = bus 0/1, slot 0/1 = side */
    int8_t ch, ch2;               /* what it plays now: USB channel (0-based); ch2 = second channel of a mix, or -1 */
    int8_t other_bus, other_side; /* the other output (DUPLICATE, PAIR_SPLIT), or -1 */
    int8_t sug_ch, sug_ch2;       /* suggested source: sug_ch -1 = none (the operator chooses);
                                     sug_ch2 = second channel of a suggested mix, or -1 */
} router_check_finding_t;

/**
 * The feed a finding concerns (router.h, phone-feeds 2026-10-05): bus * ROUTER_SIDES + side. From
 * router_check_run() always an output (0..3); from router_check_run_feeds() also a phone feed: feed 4 + i
 * (phone feed i) comes as bus 2 + i / 2, side i % 2, i.e. bus >= ROUTER_BUSES means "not an output" (bus 2..3
 * from router_check_run_feeds(), 2..7 from router_check_run_feeds_all()).
 */
static inline int router_check_feed_of(const router_check_finding_t *f)
{
    return f->bus * ROUTER_SIDES + f->side;
}

/** The other feed (DUPLICATE, PAIR_SPLIT), encoded the same way, or -1. */
static inline int router_check_other_feed_of(const router_check_finding_t *f)
{
    return f->other_bus < 0 ? -1 : f->other_bus * ROUTER_SIDES + f->other_side;
}

/** What the evidence says about the channels, e.g. for a display or a log line. hub16 (2026-10-07): the arrays
 *  hold ROUTER_MAX_IN_CH_ALL channels (ROUTER_PAIRS_ALL pairs); entries past the check's channels are 0 / -1. */
typedef struct {
    float rms_dbfs[ROUTER_MAX_IN_CH_ALL];  /* latest window */
    float corr[ROUTER_PAIRS_ALL];          /* latest window, pair c = (c, c + 1); 0 unless both played */
    bool silent[ROUTER_MAX_IN_CH_ALL];     /* silent in the last silent_windows windows with programme */
    bool pair[ROUTER_PAIRS_ALL];           /* stereo pair verdict */
    bool anti[ROUTER_PAIRS_ALL];           /* anti-phase verdict */
    int8_t same_as[ROUTER_MAX_IN_CH_ALL];  /* lowest other channel with identical audio, or -1 */
} router_check_view_t;

void router_check_default_cfg(router_check_cfg_t *cfg);

/** cfg NULL = defaults. False for in_channels outside 2..ROUTER_MAX_IN_CH_ALL (16 since hub16) or a window count >
 *  HISTORY. */
bool router_check_init(router_check_t *ck, const router_check_cfg_t *cfg, uint8_t in_channels);

/** Add one window (router_take_check_window). Ignored if empty or for another channel count. */
void router_check_feed(router_check_t *ck, const router_check_window_t *w);

/**
 * Compare the evidence with a map (the one playing: the profile's routing plus live route changes).
 * Outputs playing an override (routing test) or silence are skipped. Writes at most `max` findings
 * in output order (bus 0 L, bus 0 R, bus 1 L, bus 1 R) and returns their number. Changes nothing.
 */
size_t router_check_run(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                        size_t max);

/**
 * As router_check_run(), for every feed: the four outputs, then the phone feeds that are on (at most
 * ROUTER_CHECK_MAX_FEED_FINDINGS findings, in feed order). Feeds are encoded in bus/side and other_bus/
 * other_side as router_check_feed_of() reads them (a phone feed: bus 2 or 3). A duplicate is reported on the
 * later feed (a phone feed that copies a broadcast). For the outputs it returns what router_check_run()
 * returns, except that a PAIR_SPLIT with a phone feed names it. Added by phone-feeds (2026-10-05).
 */
size_t router_check_run_feeds(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                              size_t max);

/**
 * As router_check_run_feeds(), for all ROUTER_FEEDS_ALL feeds: the four outputs, then phone feeds 0..11 that are on
 * (at most ROUTER_CHECK_MAX_FEED_FINDINGS_ALL findings, in feed order; phone feed i as bus 2 + i / 2, side i % 2).
 * For the first ROUTER_FEEDS feeds it returns what router_check_run_feeds() returns, except that a PAIR_SPLIT whose
 * other half is phone feed 4..11 names it. Added by hub16 (2026-10-07).
 */
size_t router_check_run_feeds_all(const router_check_t *ck, const router_map_t *map, router_check_finding_t *out,
                                  size_t max);

void router_check_view(const router_check_t *ck, router_check_view_t *out);

#ifdef __cplusplus
}
#endif
