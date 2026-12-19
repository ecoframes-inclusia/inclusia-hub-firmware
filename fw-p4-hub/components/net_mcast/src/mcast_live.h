/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Live profile changes of net_mcast (docs/multicast.md "Live profile changes", "Phone-only streams: the hub's side"):
 * the pure part of net_mcast_apply_profile() and of the sender task's step, host-tested (test/test_mcast_live.c).
 * net_mcast.c keeps the lock, the encoders, the SDPs and the sockets.
 *
 * The hub's streams are numbered 1..16 (index i = 0..15): broadcasts 1..4 = the profile's bcast[0..3], phone-only
 * streams 5..16 = phone[0..11] (ADR-0019, ADR-0025). A stream is seen through mcast_live_stream_t, the same for both
 * kinds. The hub has sound (a stream-tap channel) for streams 1..MCAST_LIVE_FEEDS only; the others come from the
 * laptop (ADR-0023) and have no feed (feed -1), which pauses a broadcast but not a phone-only stream.
 *
 * Live (the other streams untouched, no new SSRC): a stream's name, program info and language (its SDP's s=, i= and
 * a=lang: version + 1, announced at once), a broadcast's board/slot (the stream encodes the new output from the next
 * 20 ms frame), enabled -> disabled (the stream pauses: a SAP deletion, no packets, its direct copies stop) and back,
 * a stream enabled that was not streamed since the start (it starts on air when its group fits beside the streams
 * set up), double_send and sap. Only at the next start: [multicast] enabled, a streamed stream's group or port, and a
 * stream whose group does not fit the plan.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_proto.h"
#include "show_profile.h"

#define MCAST_LIVE_STREAMS (SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS_ALL) /* 16 (8 until 2026-10-07) */
#define MCAST_LIVE_PHONE0  SHOW_MAX_BROADCASTS                                /* index of phone stream 1 (stream 5) */
#define MCAST_LIVE_FEEDS   8      /* streams the hub has sound for: the 8-wide stream tap (AUDIO_HUB_STREAM_CHANNELS) */
#define MCAST_LIVE_FEED_MASK ((uint16_t)((1u << MCAST_LIVE_FEEDS) - 1u))

_Static_assert(MCAST_LIVE_STREAMS <= 16, "the stream bit masks are 16 bits");

/* What changes for one stream (mcast_live_step): */
#define MCAST_LIVE_SDP    0x01u /* s=, i=, a=lang (since 2026-10-30 also sprop-stereo, a=x-role, a=x-orig-lang): a new
                                   SDP version, announced at once */
#define MCAST_LIVE_FEED   0x02u /* board/slot: another feed output from the next frame */
#define MCAST_LIVE_PAUSE  0x04u /* disabled (or no output): a SAP deletion, then nothing until resumed */
#define MCAST_LIVE_RESUME 0x08u /* enabled again: packets and announcements again, a new SDP version */

#define MCAST_LIVE_LOG_CAP 400  /* one stream's line: two names, two program infos, the languages, the feed */

/* One stream as the phones see it, from a broadcast or a phone-only stream of the profile. */
typedef struct {
    bool enabled;
    bool phone_only;                         /* streams 5..16 (a=x-phone-only) */
    char board;                              /* a broadcast's output, for the log; 0 for a phone-only stream */
    uint8_t slot;
    int8_t feed;                             /* stream-tap channel: a broadcast's mcast_live_feed_ch(board, slot), -1
                                                when it has none; phone-only stream k: AUDIO_HUB_STREAM_PHONE_BASE + k
                                                while 4 + k < MCAST_LIVE_FEEDS, else -1 (only the laptop has it) */
    char name[SHOW_BCAST_NAME_MAX];
    char lang[SHOW_LANG_MAX];
    char program_info[SHOW_PROGRAM_INFO_MAX];
    /* (2026-10-30, ADR-0036 S2; docs/multicast.md "Stereo streams: the hub's side") what the SDP says besides the names:
     * zero-filled = today's SDP. net_mcast.c clears stereo in a build without CONFIG_HUB_MCAST_STEREO. */
    bool stereo;                             /* the version is stereo (show_profile stereo): a=fmtp sprop-stereo=1 */
    uint8_t role;                            /* show_role_t = np_role_t: a=x-role, 0 = no line */
    char orig_lang[SHOW_LANG_MAX];           /* the film's original language (ISO 639-3): a=x-orig-lang, "" = no line */
} mcast_live_stream_t;

/* The phone streams as set up: at net_mcast_start(), and a stream started on air is added (by the sender task). */
typedef struct {
    bool enabled;                          /* [multicast] enabled as started (CONFIG_HUB_MCAST_FORCE_ENABLE included) */
    bool running;                          /* the streams were set up (the plan passed, the task started) */
    bool streamed[MCAST_LIVE_STREAMS];     /* stream i has an encoder and a group */
    uint32_t group[MCAST_LIVE_STREAMS];    /* host order */
    uint16_t port[MCAST_LIVE_STREAMS];
} mcast_live_plan_t;

/* The keys of a profile that only a restart applies. */
typedef struct {
    bool enabled;                          /* [multicast] enabled differs from the start */
    uint16_t groups;                       /* bit i: streamed stream i+1 has another group or port */
    uint16_t added;                        /* bit i: stream i+1 is enabled, not streamed, and its group does not fit
                                              beside the streams set up (np_mcast_check_plan): it cannot start on air */
} mcast_live_restart_t;

/** The slots a bus (S31 board) carries in this build, as audio_hub_bus_slots(): MCAST_LIVE_BUS_SLOTS (2, stereo, the
 *  default) or MCAST_LIVE_TDM_SLOTS (4, p4-audio's s31tdm). net_mcast_start() sets it before any stream is viewed;
 *  any other value is taken as 2. */
#define MCAST_LIVE_BUS_SLOTS 2
#define MCAST_LIVE_TDM_SLOTS 4
void mcast_live_set_bus_slots(uint8_t slots);
uint8_t mcast_live_bus_slots(void);

/** The feed channel of an output (the 4-channel broadcast feed of the stream tap, audio_hub.h): (board - 'A') * 2 +
 *  slot for slots 0 and 1; with 4-slot buses also board A slot 2 / 3 -> channel 2 / 3 (audio_hub folds bus 0 slots 2-3
 *  onto those channels, hub_tdm_feed()); -1 for a board/slot that is not an output and for board B slots 2-3, which
 *  are on the TDM bus only (no phone feed: mcast_live_no_feed_why()). */
int mcast_live_feed_ch(char board, uint8_t slot);

/** Why a broadcast on board/slot has no feed (mcast_live_feed_ch() -1): "board/slot is not an output", or with 4-slot
 *  buses for board B slots 2-3 "board B slots 2-3 have no phone feed". */
const char *mcast_live_no_feed_why(char board, uint8_t slot);

/** Stream i (0..15) of profile p as the phones see it (since 2026-10-30 with its stereo flag, role and the profile's
 *  original language, as show_profile.h has them: SHOW_HAS_STEREO, SHOW_HAS_ROLE). */
void mcast_live_view(const show_profile_t *p, int i, mcast_live_stream_t *out);

/** The SDP fields stream v gives (net_mcast's build_sdp; the other fields are the caller's and left as they are):
 *  name, info, language ("" = none), phone_only, and since 2026-10-30 channels (2 for a stereo version, else 0: the
 *  SDP of before), role and orig_lang ("" = none). A view without stereo and role gives exactly the fields of before. */
void mcast_live_sdp(const mcast_live_stream_t *v, np_sdp_params_t *p);

/** The group and port of stream i (0..15) in p (host order): its [multicast] group.<i+1> (broadcasts) or
 *  group.p<i-3> (phone-only streams), or the default plan's (np_default_streams, np_default_phone_streams_all) when
 *  that entry is zeroed. */
void mcast_live_group(const show_profile_t *p, int i, uint32_t *group, uint16_t *port);

/** May stream i start with group/port beside the streams of plan that are streamed (i itself left out)? The status of
 *  np_mcast_check_plan over them, NP_MCAST_OK = yes. */
np_mcast_status_t mcast_live_fits(const mcast_live_plan_t *plan, int i, uint32_t group, uint16_t port);

/** What of next only a restart applies, against the plan; enabled = next's [multicast] enabled with
 *  CONFIG_HUB_MCAST_FORCE_ENABLE applied. Streams enabled in next and not streamed are checked one by one in stream
 *  order, each beside the streamed ones and those before it that fit (as the sender task starts them). True when
 *  anything waits for a restart (*r says what). */
bool mcast_live_restart(const mcast_live_plan_t *plan, bool enabled, const show_profile_t *next,
                        mcast_live_restart_t *r);

/** The log text of a restart result, e.g. "group of stream 2; stream 6 (group or port collides with a stream sent
 *  now)". */
void mcast_live_restart_line(const mcast_live_restart_t *r, char *out, size_t cap);

/** The line of a stream set up (at the start or on air), e.g. `stream 2 "Cinema EL" board A slot 1 (feed ch1) ->
 *  239.255.10.2:5006`, `stream 5 "Cinema CLEAR" phone only (feed ch4) -> 239.255.10.5:5012` or `stream 9 "Cinema ITA"
 *  phone only (laptop only) -> 239.255.10.9:5020`. */
void mcast_live_start_line(int i, const mcast_live_stream_t *v, uint32_t group, uint16_t port, char *out, size_t cap);

/** The sender task's step for a streamed stream: cur = it as the stream runs it, paused = the stream is paused now,
 *  next = it in the new profile. MCAST_LIVE_* bits; 0 = nothing the phones see changes (a change of a broadcast's other
 *  keys, e.g. its preset, or of a paused stream's names, which are taken quietly). */
unsigned mcast_live_step(const mcast_live_stream_t *cur, bool paused, const mcast_live_stream_t *next);

/** The log line of stream i's step (what = mcast_live_step's bits, not 0), e.g.
 *  `stream 2: name "Cinema KIDS" -> "Cinema HI", program info "" -> "Hard of hearing", lang kid -> eng`. */
void mcast_live_line(int i, const mcast_live_stream_t *cur, const mcast_live_stream_t *next, unsigned what, char *out,
                     size_t cap);

/** One streamed stream's whole step in the sender task: what = mcast_live_step(cur, *paused, next); when it is not 0,
 *  the log line goes to log (MCAST_LIVE_LOG_CAP) and the stream's state follows: *cur = *next, *paused, and *version
 *  + 1 for MCAST_LIVE_SDP or MCAST_LIVE_RESUME (the SDP to announce). A paused stream (from the pause on) keeps *cur
 *  as it was last announced, so the deletion names that SDP and the line on resuming names what changed meanwhile; a
 *  stream that plays takes next quietly when what is 0 (keys the phones do not see). Returns what. */
unsigned mcast_live_take(int i, mcast_live_stream_t *cur, bool *paused, uint32_t *version,
                         const mcast_live_stream_t *next, char *log, size_t cap);
