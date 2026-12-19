/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_mcast - the versions (4 broadcasts, up to 12 phone-only: ADR-0019, ADR-0025) as Opus/RTP multicast on Ethernet +
 * SAP catalogue, for phones on the 5 GHz Wi-Fi (study pp.24-35). Core 1, own ring from the audio_hub stream tap; drops rather than
 * waits.
 *
 * Per enabled broadcast i of the profile: its router output (board/slot, exactly what goes to that S31
 * slot: routing, stereo->mono mixes and routing test included; route changes on air follow without a
 * restart), independent of the USB card's channel count -> Opus 48 kHz mono, CBR at the plan's step (128 / 96 /
 * 64 kbit/s, ADR-0025), 20 ms,
 * application AUDIO, no FEC/DTX -> RTP (PT 96, ts +960) -> profile.mcast.group[i] (default
 * 239.255.10.1..4 : 5004..5010), TTL 1, DSCP EF, never blocking. SAP/SDP announcements every 2 s to
 * 239.255.255.255:9875, with the venue details (net_mcast_set_venue). Paced by the audio clock (the tap
 * data), not by a timer.
 * Direct copies to each phone (ADR-0014, net_mcast_set_direct, off by default): a unicast copy of its stream
 * to each phone that asks on the direct port.
 * Presentation time (ADR-0015, net_mcast_set_presentation, not announced by default): every SDP tells receivers
 * when to play the audio (a=x-presentation:P, P = the show's T minus the hub's send offset).
 * Film title (net_mcast_set_title, none by default): every SDP names the film being played (a=x-title), for the
 * listener app; copies that ask also get their stream's SAP announcement on the copy.
 * Live profile changes (net_mcast_apply_profile): a stream's name, program info and language reach the phones on
 * air (its SDP only, version + 1, announced at once) without touching the audio of any stream.
 * Phone-only streams (ADR-0019): next to the broadcasts' streams 1..4, one stream per enabled [phone.1..4] of the
 * profile, streams 5..8 (its phone feed from audio_hub's stream tap, group.p1..p4, default 239.255.10.5..8 :
 * 5012..5018, SDP with a=x-phone-only); none while the profile has none (the default).
 * Laptop-encoded streams (ADR-0023, plan B; CONFIG_HUB_MCAST_LAPTOP, off by default): the hub encodes the first K streams
 * sent itself and takes the rest from the show laptop's Opus frames (UDP 5100, SipHash-tagged), placed on its own clock
 * so the send offset and P stay the same; quiet with a clear status without them (net_mcast_set_laptop).
 * Captions on phones (ADR-0026; CONFIG_HUB_MCAST_CAPTIONS, off by default): up to 8 caption sessions (a cue list per
 * language and kind, or live cues), each announced by SAP and sent as a carousel of pieces on its own group, with the
 * timeline (the film position at the streams' RTP timestamps) from the player's position reports
 * (net_mcast_caption_set, net_mcast_caption_position, net_mcast_caption_live).
 * Encoder-card streams (ADR-0035; nothing until hub_enc registers): a second P4 encodes the streams and hands back their
 * Opus frames, sent like the laptop's; the hub encodes again when it goes (net_mcast_enc_*).
 * Details and network settings: docs/multicast.md ("Firmware implementation").
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "hub_api.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NET_MCAST_STREAMS (SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS) /* 8: broadcasts 1..4, phone-only 5..8 */
#define NET_MCAST_STREAMS_ALL 16 /* broadcasts 1..4, phone-only 5..16 = [phone.1..12] (ADR-0025; NP_MAX_STREAMS) */
#define NET_MCAST_CAPTION_SESSIONS 8 /* caption sessions 1..8 (ADR-0026; NP_CAPTION_MAX_SESSIONS) */

typedef struct {
    bool link_up;                                /* Ethernet link */
    bool running;                                /* multicast enabled and the sender task started */
    uint32_t packets_sent[SHOW_MAX_BROADCASTS];  /* RTP packets handed to lwIP (duplicates included) */
    uint32_t send_errors[SHOW_MAX_BROADCASTS];   /* sendto() failures (packet dropped, never retried) */
    uint32_t dropped_blocks;                     /* 5 ms blocks not streamed: tap ring full or sender late */
    /* --- additions (stage 3) --- */
    bool ip_ok;                                  /* an IPv4 address is configured / obtained */
    uint32_t ip_addr;                            /* host order, e.g. 0xC0A8320A = 192.168.50.10 */
    uint8_t streams;                             /* active streams */
    uint32_t sap_sent;                           /* SAP announcements sent (all streams) */
    uint32_t frames_encoded;                     /* 20 ms Opus frames (all streams) */
    uint32_t encode_errors;
    uint32_t enc_us_avg;                         /* encoder time per 20 ms cycle, all streams */
    uint32_t enc_us_max;
    /* --- additions (2026-09-29, ADR-0014): direct copies to each phone; all 0 while they are off --- */
    bool direct_on;                              /* the kit setting, as applied by the sender task */
    uint16_t direct_port;                        /* UDP port of a=x-direct; 0 while off */
    uint16_t direct_copies;                      /* phones with a copy now */
    uint16_t direct_peak;                        /* most at once since they were turned on */
    uint16_t direct_max;                         /* the cap */
    uint16_t direct_per_stream[SHOW_MAX_BROADCASTS];
    uint32_t direct_packets;                     /* unicast RTP packets handed to lwIP */
    uint32_t direct_send_errors;                 /* sendto() failures (copy packet dropped) */
    uint32_t direct_messages;                    /* messages received on the direct port */
    uint32_t direct_accepted;                    /* new copies */
    uint32_t direct_refused;                     /* REFUSED answers (full, not_local, unknown_stream, off, version) */
    uint32_t direct_refused_full;
    uint32_t direct_expired;                     /* copies stopped without STOP (no renew for 8 s) */
    uint32_t direct_rate_limited;                /* messages dropped by the rate limits */
    uint32_t direct_us_avg;                      /* time to send all copies per 20 ms cycle */
    uint32_t direct_us_max;
    /* --- additions (2026-09-30, ADR-0015): presentation time and the hub's send offset --- */
    uint16_t presentation_t_ms;                  /* T as set (net_mcast_set_presentation), 0 = none */
    uint16_t presentation_ms;                    /* P announced (a=x-presentation), 0 = not announced */
    uint32_t send_offset_nominal_us;             /* O used for P: NET_MCAST_SEND_OFFSET_US */
    uint32_t send_offset_us[SHOW_MAX_BROADCASTS]; /* O measured per stream: lowest of the last second, 0 = none */
    uint32_t send_offset_max_us;                 /* highest O of any stream in the last second */
    /* --- additions (2026-10-02, "Film title") --- */
    uint16_t title_len;                          /* bytes of the announced a=x-title, 0 = none */
    uint32_t direct_announcements;               /* SAP announcements sent to copies that asked (flag bit 0) */
    /* --- additions (2026-10-02, "Encoder complexity") --- */
    uint32_t cycles_over;                        /* 20 ms cycles whose work (encoders, sending, copies) took longer */
    /* --- additions (2026-10-05, "Live profile changes") --- */
    uint32_t live_changes;                       /* stream changes taken on air (names, output, pause, resume) */
    uint8_t paused_streams;                      /* bit i: stream i+1 paused (its broadcast disabled on air) */
    bool profile_restart;                        /* the last profile given has phone-stream keys only a restart applies */
    /* --- additions (2026-10-05, ADR-0019): the phone-only streams 5..8 = the profile's phone[0..3]. paused_streams
     * above has bits 4..7 for them; streams counts them; the arrays above stay the broadcasts' (1..4). --- */
    uint8_t phone_on;                            /* bit k: phone stream k+1 (stream 5+k) is set up and not paused: encoded
                                                    and announced (while the link is up) */
    uint8_t start_failed;                        /* bit i: stream i+1 is enabled but not sent: its group does not fit the
                                                    plan (waits for a restart) or its encoder could not be opened */
    uint32_t phone_packets_sent[SHOW_MAX_PHONE_STREAMS];  /* as packets_sent */
    uint32_t phone_send_errors[SHOW_MAX_PHONE_STREAMS];   /* as send_errors */
    uint16_t phone_direct_per_stream[SHOW_MAX_PHONE_STREAMS]; /* as direct_per_stream: direct_copies is the sum of both */
    uint32_t phone_send_offset_us[SHOW_MAX_PHONE_STREAMS];    /* as send_offset_us */
    /* --- additions (2026-10-06, ADR-0023): laptop-encoded streams (docs/multicast.md "Laptop-encoded streams"). Index
     * i = stream i+1 (1..4 broadcasts, 5..8 phone-only). All 0 while the laptop input is off (CONFIG_HUB_MCAST_LAPTOP=n,
     * or net_mcast_set_laptop(false)), except stream_source: 1 (hub) for every stream sent. --- */
    bool laptop_on;                              /* the laptop input port is open */
    bool laptop_present;                         /* an authentic message from the laptop in the last 3 s */
    bool laptop_placed;                          /* its card stream (epoch) is placed on the hub's USB stream */
    uint8_t hub_encode_max;                      /* K in force: the hub encodes the first K streams sent */
    uint8_t capacity;                            /* streams the hub could encode now with margin (0 = not measured) */
    bool hub_overload;                           /* alarm: the hub's encoder missed its deadline and nothing could be
                                                    handed to the laptop */
    uint8_t laptop_streams;                      /* bit i: stream i+1's packets come from the laptop now */
    uint8_t quiet_streams;                       /* bit i: stream i+1 should come from the laptop and is quiet */
    uint8_t stream_source[NET_MCAST_STREAMS];    /* np_laptop_source_t: 0 off, 1 hub, 2 laptop, 3 none (quiet) */
    uint8_t stream_health[NET_MCAST_STREAMS];    /* np_laptop_health_t: 0 ok, 1 waiting, 2 late, 3 missing, 4 unmapped,
                                                    5 overload */
    uint32_t laptop_packets[NET_MCAST_STREAMS];  /* laptop frames sent (each once; double send counts in packets_sent) */
    uint32_t laptop_late[NET_MCAST_STREAMS];     /* ... of them sent after their time */
    uint32_t laptop_dropped[NET_MCAST_STREAMS];  /* laptop frames not sent: too early, too late, stale, not placed */
    uint32_t laptop_refused;                     /* messages refused: malformed, wrong tag, wrong codec */
    uint32_t laptop_handoffs;                    /* hub streams handed to the laptop on overload */
    int32_t laptop_lead_min_us;                  /* the last second: the least time a frame arrived before its send
                                                    time (negative = late); 0 = none */
    /* --- additions (2026-10-07, ADR-0025, docs/multicast.md "Film audio plan: sixteen streams, quality steps, airtime
     * guard"): the quality step and why (control-api.md status.plan), and every stream 1..16. The fields above keep
     * streams 1..8 exactly as before. --- */
    uint16_t enc_kbps;                           /* the hub encoders' Opus bitrate now, kbit/s (after both guards) */
    uint8_t enc_complexity;                      /* their complexity */
    uint8_t quality_reason;                      /* np_quality_reason_t: 0 build, 1 cpu, 2 airtime, 3 forced
                                                    (= hub_api_plan_reason_t) */
    uint16_t quality_kbps;                       /* the profile's [multicast] quality in force: 0 = auto */
    uint16_t step_kbps;                          /* the hub's step before the guards (the table, or forced) */
    uint16_t laptop_kbps;                        /* the bitrate the laptop's streams should have; 0 = none from it */
    uint16_t airtime_permille;                   /* the plan's multicast airtime estimate after the guard */
    uint16_t airtime_limit_permille;             /* the guard's limit (CONFIG_HUB_MCAST_AIRTIME_LIMIT_PCT x 10) */
    bool airtime_single;                         /* the guard sends each packet once although double_send */
    bool airtime_over;                           /* still above the limit at 64 kbit/s, single send */
    uint8_t overload_steps;                      /* steps the overload guard lowered since the plan */
    uint32_t cycles_shed;                        /* 20 ms frames skipped at the lowest step (overload) since the start */
    uint8_t hub_feeds;                           /* streams the hub has sound for (1..hub_feeds; 8) */
    uint8_t streams_max;                         /* streams the hub can send (NET_MCAST_STREAMS_ALL, 16) */
    uint16_t sent_all;                           /* bit i: stream i+1 is sent now (set up, not paused; any source) */
    uint16_t paused_all;                         /* bit i: stream i+1 paused */
    uint16_t start_failed_all;                   /* bit i: stream i+1 enabled but not sent */
    uint16_t laptop_all;                         /* bit i: stream i+1's packets come from the laptop now */
    uint16_t quiet_all;                          /* bit i: stream i+1 should come from the laptop and is quiet */
    uint8_t source_all[NET_MCAST_STREAMS_ALL];   /* np_laptop_source_t per stream 1..16 */
    uint8_t health_all[NET_MCAST_STREAMS_ALL];   /* np_laptop_health_t per stream 1..16 */
    uint32_t packets_all[NET_MCAST_STREAMS_ALL]; /* as packets_sent / phone_packets_sent */
    uint32_t send_errors_all[NET_MCAST_STREAMS_ALL];
    uint16_t direct_all[NET_MCAST_STREAMS_ALL];  /* copies per stream (direct_copies is their sum) */
    uint32_t send_offset_all_us[NET_MCAST_STREAMS_ALL];
    /* --- additions (2026-10-07, ADR-0026, docs/multicast.md "The hub's side: captions"); all 0 in a build without
     * CONFIG_HUB_MCAST_CAPTIONS --- */
    bool cc_on;                                  /* the build sends captions */
    uint8_t cc_sessions;                         /* bit s-1: caption session s is announced */
    uint8_t cc_lists;                            /* ... and has a cue list (the others: live cues only) */
    uint32_t cc_list_bytes;                      /* the lists held (PSRAM) */
    uint32_t cc_pieces;                          /* pieces sent to the caption groups */
    uint32_t cc_timelines;                       /* timelines sent to the caption groups */
    uint32_t cc_live;                            /* live-cue messages sent to the caption groups (3 per cue) */
    uint32_t cc_push;                            /* caption messages sent to direct copies that asked */
    uint32_t cc_send_errors;
    bool cc_report;                              /* a position report was taken */
    bool cc_approx;                              /* ... placed by its arrival (no USB position for its epoch) */
    bool cc_stale;                               /* ... more than 5 s ago */
    uint8_t cc_state;                            /* its state: 0 stopped, 1 playing, 2 paused */
    uint32_t cc_film;                            /* its film (0 = none) */
    uint32_t cc_position_ms;                     /* its position */
    /* --- additions (2026-10-08, ADR-0028 I2, docs/multicast.md "The stats line"): dropped_blocks in its two parts,
     * a stalled hub (the tap found the ring full) against a slow sender (it skipped what was older than 100 ms) --- */
    uint32_t tap_overruns;                       /* 5 ms blocks the tap could not put in the full ring */
    uint32_t late_blocks;                        /* 5 ms blocks the sender skipped, more than 100 ms behind */
    uint32_t log_lines_lost;                     /* periodic log lines dropped: the log task's ring was full */
    /* --- additions (2026-10-08, ADR-0028, docs/multicast.md "Encode only what sounds"): the load and each stream's
     * sound. sound_all, the load and frames_lost are filled in every build; sharing, sleeping and the governor's
     * sheds only with CONFIG_HUB_MCAST_SHARE_SLEEP (share_sleep). --- */
    bool share_sleep;                            /* this build shares, sleeps and runs the load governor */
    uint8_t sound_all[NET_MCAST_STREAMS_ALL];    /* net_mcast_sound_t per stream 1..16 */
    uint8_t share_leader_all[NET_MCAST_STREAMS_ALL]; /* a shared stream: the stream number it follows; else 0 */
    uint8_t load_cycle_pct;                      /* the last second: the sender's whole cycle over 20 ms, in % */
    uint8_t load_margin_pct;                     /* the governor's margin (CONFIG_HUB_MCAST_LOAD_MARGIN_PCT) */
    uint8_t streams_with_sound;                  /* streams sent and active (the hub's or the laptop's encoder) */
    uint8_t streams_shared;                      /* ... shared (another stream's encode) */
    uint8_t streams_asleep;                      /* ... asleep (the silence frame) */
    uint8_t streams_not_sent;                    /* streams shed by the governor now */
    bool governor_short;                         /* the last second was above the margin (or 3 cycles over 20 ms) */
    uint32_t governor_sheds;                     /* streams shed since the start */
    uint32_t frames_lost;                        /* stream frames due and not sent since the start (late, core 0 late,
                                                    shed frames, encode errors) */
    uint32_t sleeps, wakes, joins, leaves;       /* since the start */
    /* --- additions (2026-10-09, docs/multicast.md "Transients and recovery"): why the governor shed a stream and when
     * it came back. Only with CONFIG_HUB_MCAST_SHARE_SLEEP. --- */
    uint32_t governor_returns;                   /* shed streams the governor sent again by itself since the start */
    uint8_t governor_last_stream;                /* the stream (1..16) of the last shed or return, 0 none yet */
    uint8_t governor_last_event;                 /* net_mcast_gov_event_t */
    uint8_t governor_last_load_pct;              /* the load of the second that decided it */
    uint8_t governor_last_secs;                  /* shed: seconds above the margin in a row; back: calm seconds */
    uint32_t governor_last_ms;                   /* when, ms since the hub started */
    uint16_t governor_back_after_s;              /* the calm seconds (15 points under the margin) a shed stream waits */
    uint8_t governor_hold_s;                     /* seconds left in a hold (a wake, a return, a new plan): no lever */
    bool governor_waiting;                       /* the last second was short and the governor pulled nothing */
    /* --- additions (2026-10-25, ADR-0035, docs/multicast.md "Encoder-card streams"): the encoder card (a second P4)
     * as a source of streams 1..16. All 0 until hub_enc registers (net_mcast_enc_register). source_all / health_all /
     * stream_source / stream_health above carry NP_LAPTOP_SRC_ENCODER (4) for its streams, with health ok, waiting (no
     * frame yet), late (frames dropped as later than their send time in the last second), missing (no usable frame
     * for NET_MCAST_ENC_TIMEOUT_MS), unmapped (a frame's position is not on the tap any more) or overload (the card
     * says OVERLOAD). --- */
    bool encoder_registered;                     /* hub_enc registered (the block feed runs, the send offset grew) */
    bool encoder_up;                             /* hub_enc's last link report: up */
    bool encoder_adopted;                        /* the card counts as there: up, registered, frames not timed out */
    uint8_t encoder_state;                       /* the card's own state as hub_enc reports it: 0 boot, 1 running,
                                                    2 overload (enc_link reply state) */
    uint16_t encoder_boot_id;                    /* the card's boot_id (a new value = it restarted) */
    uint16_t encoder_load_permille;              /* the card's CPU load of the last second */
    uint8_t encoder_channels;                    /* streams the card gets sound for: 16 (wide tap) or 8 */
    uint8_t encoder_complexity;                  /* the Opus complexity asked of the card */
    uint16_t encoder_kbps;                       /* the bitrate asked of the card (the plan's step after the guard) */
    uint16_t encoder_all;                        /* bit i: stream i+1 comes from the card now */
    uint16_t encoder_ended;                      /* bit i: stream i+1 is in the plan but not sent: nobody could fill it
                                                    after the card went (its announcement ended) */
    uint32_t encoder_budget_us;                  /* the card's time budget: every stream's send offset is
                                                    NET_MCAST_SEND_OFFSET_US + this while registered */
    uint32_t encoder_blocks;                     /* 5 ms blocks handed to hub_enc */
    uint32_t encoder_packets[NET_MCAST_STREAMS_ALL]; /* card frames sent (each once; double send in packets_all) */
    uint32_t encoder_late[NET_MCAST_STREAMS_ALL];    /* card frames dropped: they came after their send time */
    uint32_t encoder_dropped[NET_MCAST_STREAMS_ALL]; /* card frames dropped otherwise: malformed, not after the last
                                                        one, a stream not from the card, unplaceable, inbox full */
    int32_t encoder_lead_min_us;                 /* the last second: the least time a card frame came before its send
                                                    time (negative: it came late and was dropped); 0 = none */
    uint32_t encoder_adoptions;                  /* times the card took streams (a plan, or back during a film) */
    uint32_t encoder_losses;                     /* times it went (link down, unregistered, frames timed out) */
    uint32_t encoder_last_change_ms;             /* the last adoption or loss, ms since the hub started */
    /* --- additions (2026-10-25, docs/multicast.md "The access points' multicast rate"): the airtime guard at the
     * venue's multicast rate, and the encoder card's streams counted apart in the plan. --- */
    uint8_t air_rate_mbps;                       /* the rate the guard estimates at (6 = the basic rate) */
    uint8_t plan_card_streams;                   /* the plan's streams from the encoder card (in the guard as the
                                                    laptop's class; laptop_kbps is 0 when only the card sends them,
                                                    encoder_kbps is their bitrate) */
    /* --- additions (2026-10-28, ADR-0036, docs/multicast.md "Stereo streams"): 0 = every stream mono (always 0 until
     * the stereo round S2). A stream's channels for the control API: 2 if its stereo_sent bit, else 1 when sent --- */
    uint16_t stereo_all;                         /* bit i: stream i+1 is announced stereo (sprop-stereo=1) */
    uint16_t stereo_sent;                        /* bit i: ... and its packets are stereo now (np_encsrc_t
                                                    stereo_sent); announced stereo but not here = sent mono (L + R at
                                                    -6 dB: the hub's own encoder, the fallback) */
    /* --- additions (2026-10-30, ADR-0036 S2, docs/multicast.md "Stereo streams: the hub's side"; NET_MCAST_STEREO).
     * Filled in every build; without CONFIG_HUB_MCAST_STEREO every stream is mono (stereo_build false, stereo_cap 0,
     * channels_all 1 for each stream sent). --- */
    bool stereo_build;                           /* this build announces and sends stereo streams
                                                    (CONFIG_HUB_MCAST_STEREO) */
    uint8_t channels_all[NET_MCAST_STREAMS_ALL]; /* each stream's channels now (index stream - 1): 0 not sent, 1 mono,
                                                    2 stereo (its stereo_sent bit) */
    uint8_t stereo_cap;                          /* stereo phone streams the firmware can carry now, with the current
                                                    plan's streams: the encoder card's stereo_max while it is adopted,
                                                    else 0 (the hub's own encoders send every stream mono, ADR-0036
                                                    point 4); a laptop that sends codec 2 is not counted (the player
                                                    knows its own). Not the hub's limit for a smaller plan: see
                                                    encoder_stereo_room_x10 */
    uint16_t encoder_stereo;                     /* bit i: the card is asked to encode stream i+1 in stereo (the block's
                                                    stereo bits before audio_hub's pairs: np_encsrc_in_t.enc_stereo) */
    uint8_t encoder_stereo_max;                  /* the card's stereo_max (net_mcast_enc_link_t), 0 = none / older */
    uint8_t stereo_cost_x10;                     /* K x 10 counted for a stereo encode: the card's when it gave one,
                                                    else CONFIG_HUB_MCAST_STEREO_COST_X10 (NP_STEREO_COST_X10_DEFAULT) */
    /* --- additions (2026-11-02, docs/multicast.md "The encoder's room and why a stream is sent mono";
     * NET_MCAST_STEREO_ROOM) --- */
    uint8_t encoder_stereo_room_x10;             /* the card's core room in mono encodes x 10 while it is adopted on the
                                                    stereo tap, else 0. Not 0: a plan of n streams can carry
                                                    enc_link_stereo_fit(n, stereo_cost_x10, this, 16) stereo streams */
    uint8_t mono_reason_all[NET_MCAST_STREAMS_ALL]; /* net_mcast_mono_reason_t (index stream - 1): why a stream announced
                                                    stereo is sent mono now; NET_MCAST_MONO_NONE for every other one */
} net_mcast_stats_t;

#define NET_MCAST_STEREO 1 /* net_mcast_stats_t has stereo_build .. stereo_cost_x10 and net_mcast_enc_link_t stereo_max /
                              stereo_cost_x10 / enc_stereo (hub_ctl and hub_enc test it with #ifdef; 2026-10-30) */
#define NET_MCAST_STEREO_ROOM 1 /* net_mcast_stats_t has encoder_stereo_room_x10 and mono_reason_all, and
                                   net_mcast_enc_link_t stereo_room_x10 / enc_mono_cap / enc_mono_room (hub_ctl and hub_enc
                                   test it with #ifdef; 2026-11-02) */

/* Why a stream announced stereo is sent mono (net_mcast_stats_t.mono_reason_all; the word in quotes is for the control
 * API; docs/multicast.md "The encoder's room and why a stream is sent mono"). */
typedef enum {
    NET_MCAST_MONO_NONE = 0,            /* no reason: sent stereo, mono by its version, or not sent */
    NET_MCAST_MONO_HUB_ENCODER = 1,     /* "hub_encoder": the hub's own encoders send it (always mono) */
    NET_MCAST_MONO_LAPTOP = 2,          /* "laptop_mono": the laptop sends it and said codec 1 */
    NET_MCAST_MONO_CARD_NO_STEREO = 3,  /* "card_no_stereo": the card sends it, stereo_max 0 and no room */
    NET_MCAST_MONO_CARD_FULL = 4,       /* "card_full": the card sends it, over its room for the plan's streams */
    NET_MCAST_MONO_NO_LINK_CHANNEL = 5, /* "no_link_channel": no free link channel for its right side (older encoder) */
    NET_MCAST_MONO_NO_PAIR = 6,         /* "no_pair": the card is asked for stereo, its feed has no pair in the block */
} net_mcast_mono_reason_t;

/* The governor's last event (net_mcast_stats_t.governor_last_event; addition 2026-10-09). */
typedef enum {
    NET_MCAST_GOV_EVENT_NONE = 0,
    NET_MCAST_GOV_EVENT_SHED = 1,  /* a stream was shed: not sent */
    NET_MCAST_GOV_EVENT_BACK = 2,  /* a shed stream was sent again by the governor (the load fell) */
    NET_MCAST_GOV_EVENT_PLAN = 3,  /* a shed stream was sent again by a new plan */
} net_mcast_gov_event_t;

/* A stream's sound (net_mcast_stats_t.sound_all; control-api status per stream "sound"). */
typedef enum {
    NET_MCAST_SOUND_OFF = 0,      /* not sent by the plan (not set up, paused) */
    NET_MCAST_SOUND_ACTIVE = 1,   /* its own encoder: the hub's, or the laptop's */
    NET_MCAST_SOUND_SHARED = 2,   /* sends the encode of stream share_leader_all[i] */
    NET_MCAST_SOUND_ASLEEP = 3,   /* digital silence: the pre-encoded Opus silence frame */
    NET_MCAST_SOUND_NOT_SENT = 4, /* shed by the load governor (until it sends it again or the next plan) */
} net_mcast_sound_t;

/* Laptop-encoded streams (ADR-0023): the input as hub_ctl hands it to the player. */
typedef struct {
    bool on;                                     /* the port is open */
    uint16_t port;                               /* UDP, CONFIG_HUB_MCAST_LAPTOP_PORT */
    uint8_t key[16];                             /* the SipHash-2-4 key of the frames' tags (random per boot): secret */
    uint8_t hub_encode_max;                      /* K */
} net_mcast_laptop_input_t;

/* Captions (ADR-0026): what net_mcast_caption_set() found in a list (np_caption_list_check). */
typedef struct {
    uint8_t error;                               /* np_caption_list_error_t: 0 ok, else the first rule broken ... */
    uint32_t offset;                             /* ... found at this byte (names: np_caption_error_name) */
    char lang[4];                                /* ISO 639-3 */
    uint8_t kind;                                /* 1 subtitles, 2 SDH */
    uint32_t film;
    uint32_t cues;
    uint32_t bytes;
    uint16_t pieces;
    uint64_t hash;                               /* np_caption_list_hash: the list's name in the SAP and the pieces */
} net_mcast_caption_info_t;

/* Captions (ADR-0026): the player's position report (control API): film position X at USB position N
 * of the laptop's card stream E (the PCM-tap positions of ADR-0023). */
typedef struct {
    uint32_t film;                               /* the film's number in the show (as in its cue lists); 0 = stopped */
    uint32_t position_ms;                        /* X: the media time of the audio sample at N */
    uint8_t state;                               /* np_caption_state_t: 0 stopped, 1 playing, 2 paused */
    uint8_t reason;                              /* np_caption_reason_t: 0 tick (the periodic one), 1 seek, 2 pause,
                                                    3 play, 4 film, 5 play_now, 6 stop */
    uint32_t rate;                               /* film ms per ms of sound, 16.16 (65536 = 1.0); 0 = 1.0 */
    uint32_t epoch;                              /* E, 0 = no USB position: the hub places X by the report's arrival */
    uint64_t usb_pos;                            /* N: frames written to the hub's card since E started */
} net_mcast_caption_report_t;

/* The Opus lookahead (OPUS_GET_LOOKAHEAD): the decoded frame starts this long before the frame's first input
 * sample. 6.5 ms in the AUDIO application (CELT's 2.5 ms + 4 ms kept for switching to SILK), 2.5 ms with
 * CONFIG_HUB_MCAST_OPUS_LOWDELAY (RESTRICTED_LOWDELAY, docs/multicast.md "Encoder budget for sixteen streams"). */
#ifdef CONFIG_HUB_MCAST_OPUS_LOWDELAY
#define NET_MCAST_OPUS_LOOKAHEAD_US 2500u
#else
#define NET_MCAST_OPUS_LOOKAHEAD_US 6500u
#endif

/* The hub's nominal send offset O (ADR-0015, docs/multicast.md "Presentation time"): from a sample entering the
 * hub over USB to the packet whose decoded frame starts with it leaving: the Opus lookahead + the 20 ms frame
 * + the USB FIFO level minus one 5 ms block + CONFIG_HUB_MCAST_SEND_WAIT_US (32 ms with the defaults, 28 ms with
 * CONFIG_HUB_MCAST_OPUS_LOWDELAY). */
#define NET_MCAST_SEND_OFFSET_US                                                                                       \
    (NET_MCAST_OPUS_LOOKAHEAD_US + 20000u + (uint32_t)CONFIG_HUB_USB_TARGET_MS * 1000u - 5000u +                       \
     (uint32_t)CONFIG_HUB_MCAST_SEND_WAIT_US)

/**
 * Start multicast for the profile (no-op returning ESP_OK when profile->mcast.enabled is false and
 * CONFIG_HUB_MCAST_FORCE_ENABLE is off). Ethernet is brought up inside the core-1 sender task, so
 * this returns quickly; link/IP problems are reported in the stats, never as a failure of the show.
 */
esp_err_t net_mcast_start(const show_profile_t *profile);

void net_mcast_get_stats(net_mcast_stats_t *out);

/**
 * The venue details every stream's SDP announces (ADR-0012; docs/multicast.md "Venue details"): the audience
 * Wi-Fi name, the venue name and the venue's web page, from the hub's settings. NULL or "" = the default
 * ("Cinema Wi-Fi", "EcoFrames", "http://ecoframes.gr": net_proto's NP_VENUE_*_DEFAULT); without a call the
 * defaults are announced. The page's scheme may come in any case ("HTTP://" is sent as "http://"). A value
 * net_proto refuses (np_venue_ok: Wi-Fi name over 32 bytes, venue name over 64, page over 128, not UTF-8, a
 * control character, a page that is not http:// or https://) is replaced by its default with a log line, and
 * the call returns ESP_ERR_INVALID_ARG; the other values still apply.
 * Any task, before or after net_mcast_start(), also on air: the SAP announcement right after the change
 * carries the new values (the SDP's o= version goes up by one). Not the show profile's venue (the prefix of the
 * Broadcast Names, CONFIG_HUB_VENUE_NAME).
 */
esp_err_t net_mcast_set_venue(const char *wifi_name, const char *venue_name, const char *venue_url);

/**
 * The kit setting "direct copies to each phone" (ADR-0014; docs/multicast.md "Direct copies to each phone").
 * on false (the default, CONFIG_HUB_MCAST_DIRECT=n): exactly as before ADR-0014 - the same SDP, no stream port,
 * no unicast. on true: every SDP carries a=x-direct:CONFIG_HUB_MCAST_DIRECT_PORT, the hub answers requests on
 * that UDP port and sends each phone that asks a copy of its stream (the same RTP packets as the multicast, once,
 * DSCP EF). max_copies: the cap, 0 = CONFIG_HUB_MCAST_DIRECT_MAX_COPIES (also the most allowed); frames: 20 ms
 * Opus frames per packet at most, 0 = CONFIG_HUB_MCAST_DIRECT_FRAMES, else 1..3. Returns ESP_ERR_INVALID_ARG
 * (and changes nothing) for max_copies above the Kconfig maximum or frames above 3.
 * Any task, before or after net_mcast_start(), also on air: the sender task applies it with the next frame
 * (turned off: every copy stops with STOPPED off; on or off: the SDPs are announced again with version + 1).
 * Without a call the Kconfig defaults apply. Needs the multicast running (profile [multicast] or FORCE_ENABLE).
 */
esp_err_t net_mcast_set_direct(bool on, uint16_t max_copies, uint8_t frames);

/**
 * The show's presentation time T (ADR-0015; docs/multicast.md "Presentation time"): ms from a sample entering the
 * hub over USB (leaving the laptop) to the audience hearing it; the show profile's value. The hub announces
 * P = T - NET_MCAST_SEND_OFFSET_US (rounded to ms) as a=x-presentation:P in every SDP, so receivers play each
 * packet at their anchor + P minus their own output latency. t_ms 0 (the default, also without a call): not
 * announced, the SDPs exactly as before (ADR-0015 point 7). t_ms at or below the send offset: not announced,
 * a log line, ESP_ERR_INVALID_ARG. t_ms above NP_PRESENTATION_MAX_MS (5000): ESP_ERR_INVALID_ARG, unchanged.
 * Any task, before or after net_mcast_start(), also on air: the SAP announcement right after a change carries it
 * (the SDP's o= version goes up by one). Only the announcement: the hub's own outputs (Auracast, local output)
 * are held to T by audio_hub, not here.
 */
esp_err_t net_mcast_set_presentation(uint16_t t_ms);

/**
 * The access points' multicast rate in Mbit/s (added 2026-10-25; docs/multicast.md "The access points' multicast
 * rate"): the airtime guard estimates every plan at this rate (6, 9, 12, 18, 24, 36, 48 or 54; 0 = the build's
 * CONFIG_HUB_MCAST_AIR_RATE_MBPS, 6 by default). The venue's setting (control.ini [venue] multicast_rate), handed at
 * boot; it must be what the access points really do. Any task, never blocks, before or after net_mcast_start(): the
 * sender takes it within 100 ms and re-plans (a new plan input: the step and single send as the guard says, without a
 * click). ESP_ERR_INVALID_ARG (unchanged, a log line) for another rate.
 */
esp_err_t net_mcast_set_air_rate(uint8_t mbps);

/**
 * The film being played (docs/multicast.md "Film title"), from hub_ctl's now-playing report: every stream's SDP
 * carries a=x-title:<title> so the listener app shows it (playing screen, media notification, lock screen).
 * NULL or "" (the default, also without a call) = no film: no line, the SDPs exactly as before. Any length and any
 * bytes are accepted: the title is cleaned as net_proto's np_title_clean() does (broken UTF-8 -> U+FFFD, control
 * characters and line breaks -> a space, at most NP_TITLE_MAX = 160 bytes, cut at a character boundary with an
 * ellipsis), so CR, LF and NUL never reach an SDP. Always returns ESP_OK.
 * Any task, before or after net_mcast_start(), also on air; the value is copied under a lock and the sender task
 * takes it with the next 20 ms frame: a changed title rebuilds the SDPs (o= version + 1) and announces them at
 * once; the same title again changes nothing. RAM only: never written to flash; none after a restart until set.
 */
esp_err_t net_mcast_set_title(const char *title);

/**
 * The live show profile changed (docs/multicast.md "Live profile changes"; hub_ctl calls it with every profile it
 * takes, e.g. a reload or the names of the next film, U16). The phone streams follow what they can on air, with the
 * next 20 ms frame, and touch only the streams concerned (the broadcasts' streams 1..4 and the phone-only streams
 * 5..8 = [phone.1..4], ADR-0019, alike):
 *  - a stream's name, program_info or lang (Applies `bcast`, `phone`): its SDP's s=, i=, a=lang; that SDP's o= version
 *    + 1 and its SAP announcement at once (then every 2 s as always; direct copies that asked get it within 2 s).
 *    Its RTP stream goes on untouched (same SSRC, sequence and timing: no gap); the other streams' SDPs keep their
 *    version and are not announced again early. The same values again change nothing.
 *  - a broadcast's board/slot: the stream encodes the new output from the next frame (same SSRC).
 *  - a stream disabled: it pauses (a SAP deletion at once and with the next 2 announcements, no packets, its direct
 *    copies stop with STOPPED unknown_stream); enabled again: it resumes (version + 1, announced at once, same SSRC,
 *    the sequence numbers jump by the time it was paused).
 *  - a stream enabled that was not streamed since the start (disabled then, e.g. a phone-only stream the next film
 *    uses): it starts (its encoder opened by the sender task, a new SSRC, o= version 1, announced at once) when its
 *    group fits beside the streams sent (np_mcast_check_plan); net_mcast_stats_t.start_failed otherwise.
 *  - [multicast] double_send and sap: from the next frame.
 * Only a restart applies: [multicast] enabled, a streamed stream's group (or port), and a stream to start whose group
 * collides with a stream sent; these are logged and the call returns ESP_ERR_INVALID_STATE (the rest is applied all
 * the same; net_mcast_stats_t.profile_restart says so until a profile without them is given).
 * Any task, also on air; cheap (the profile is copied under a spinlock, the sender task compares). Before
 * net_mcast_start() it does nothing and returns ESP_OK: the profile given to net_mcast_start() is the start.
 * ESP_ERR_INVALID_ARG for NULL. RAM only. The caller decides when (U16: between films only); net_mcast applies
 * whatever it is given at once.
 */
esp_err_t net_mcast_apply_profile(const show_profile_t *profile);

/**
 * Laptop-encoded streams (ADR-0023, plan B; docs/multicast.md "Laptop-encoded streams"): on = take the streams after
 * the first hub_encode_max (K, 1..8; 0 = CONFIG_HUB_MCAST_HUB_ENCODE_MAX) from the show laptop's Opus frames; the hub
 * always encodes the first K streams itself. off = the hub encodes every stream (as before ADR-0023). Without a call,
 * CONFIG_HUB_MCAST_LAPTOP decides (on, K from Kconfig). Before net_mcast_start(): taken at the start. On air: taken with
 * the next net_mcast_apply_profile() (between films, U16), never in the middle of a film. ESP_ERR_NOT_SUPPORTED in a
 * build without CONFIG_HUB_MCAST_LAPTOP, ESP_ERR_INVALID_ARG for K above 8.
 */
esp_err_t net_mcast_set_laptop(bool on, uint8_t hub_encode_max);

/**
 * Captions on phones (ADR-0026; docs/multicast.md "Captions on phones", "The hub's side: captions"): caption session
 * `session` (1..8) sends cue list `list` (len bytes, the "ACU" format, at most NP_CAPTION_LIST_MAX = 204 800 bytes):
 * announced by SAP (a=x-cc: kind, language, film, hash, size) on its default group (239.255.10.16 + session : 5034 +
 * 2 x session), its pieces in the carousel, the timeline and live cues of its language. label: the caption menu's name
 * (s=, NULL or "" = "<LANG> subtitles" / "<LANG> SDH"; cleaned like a title, cut to 64 bytes). The list is checked
 * here (*info: its fields, or the rule it breaks and where; info may be NULL) and copied (PSRAM); the sender task takes
 * it with the next 20 ms frame. The same list again changes nothing on the wire; another one goes out at once (SDP
 * version + 1, the carousel from its first piece). list NULL or len 0: the session ends (3 SAP deletions).
 * Any task, before or after net_mcast_start(), also on air. RAM only: after a restart the player uploads again.
 * ESP_ERR_INVALID_ARG (session, or a list that breaks a rule: nothing changes), ESP_ERR_NO_MEM, ESP_ERR_NOT_SUPPORTED
 * in a build without CONFIG_HUB_MCAST_CAPTIONS.
 */
esp_err_t net_mcast_caption_set(uint8_t session, const char *label, const uint8_t *list, size_t len,
                                net_mcast_caption_info_t *info);

/**
 * The player's position report (ADR-0026): about once a second, and at once on a seek, pause, resume, PLAY NOW, film
 * change or stop. The hub places N on its tap (as a laptop frame, ADR-0023; by the report's arrival when it cannot:
 * "approx") and sends the timeline (film ms X at each stream's RTP timestamp) on every caption session's group about
 * once a second, and at once and twice more on an event. The newest report wins; an event not yet taken keeps its
 * reason. Any task. ESP_ERR_INVALID_ARG for a state, reason or rate (above 8.0) out of range, or film 0 while not
 * stopped; ESP_ERR_NOT_SUPPORTED without CONFIG_HUB_MCAST_CAPTIONS.
 */
esp_err_t net_mcast_caption_position(const net_mcast_caption_report_t *r);

/**
 * A live cue (ADR-0026: an introduction, a Q&A, an operator's message) in language `lang` (ISO 639-3): to every caption
 * session of that language, or a new live session (label as in net_mcast_caption_set; it ends 10 minutes after its last
 * live cue). kind: 0 dialogue, 1 sound, 2 music; speaker and line2 may be NULL; line1 NULL or "": clear the live cue.
 * show_ms: how long phones show it (0 = until the next one; at most 600 000). Sent 3 times, 100 ms apart; not stored.
 * Any task. ESP_ERR_INVALID_ARG (language, text the cue rules refuse: control characters, broken UTF-8, a speaker
 * over 32 or a line over 200 bytes), ESP_ERR_NO_MEM (4 cues already waiting for the sender task),
 * ESP_ERR_NOT_SUPPORTED without CONFIG_HUB_MCAST_CAPTIONS. A cue for a new language while all 8 sessions are taken is
 * dropped with a log line.
 */
esp_err_t net_mcast_caption_live(const char *lang, const char *label, uint8_t kind, const char *speaker,
                                 const char *line1, const char *line2, uint32_t show_ms);

/**
 * The laptop input for hub_ctl to hand to the player (the key is secret: only to an authenticated client).
 * ESP_ERR_INVALID_STATE (out->on false) while the input is off or multicast is not running.
 */
esp_err_t net_mcast_get_laptop_input(net_mcast_laptop_input_t *out);

/*
 * The phones' reports (ADR-0034; docs/multicast.md "Reports from the phones: the hub's side"; control-api.md
 * "Listeners"). CONFIG_HUB_MCAST_REPORTS (off by default): every SDP carries a=x-report:<direct port>,
 * the direct port stays open with direct copies off too, and the hub keeps each reporting phone's last REPORT in RAM by
 * its random show id (never an address; forgotten HUB_API_LSN_KEEP_MS after its last REPORT; at most
 * HUB_API_LSN_PHONES_MAX = 500, 62 bytes each in PSRAM). hub_ctl aggregates a copy with hub_api_lsn_* (p4-ctl).
 */
#define NET_MCAST_REPORTS 1 /* this net_mcast has net_mcast_get_reports() (hub_ctl tests it with #ifdef) */

typedef struct {
    bool on;            /* the hub takes REPORTs now (the switch on, the sender running, the direct port open) */
    uint32_t reports;   /* REPORTs taken since boot */
    uint32_t rejected;  /* type-4 messages refused: malformed, over the rate limit, another version, not local */
    uint32_t dropped;   /* new phones not kept: the table was full (HUB_API_LSN_PHONES_MAX) */
    /* agreed with p4-ctl 2026-10-19: */
    uint32_t now_ms;    /* the uptime (esp_timer ms, uint32) after the copy: the clock of every last_ms */
    bool sent[HUB_API_LSN_STREAMS]; /* by stream number 1..16: the streams the hub sends now; [0] false */
} net_mcast_reports_t;

/**
 * Copies at most max kept phones into out (table order, forgotten ones never; hub_api_lsn_phone_t's rules: stream =
 * the hub's stream number 1..16, 0 for a stream it does not send; last_ms on the esp_timer ms clock) and the counters
 * into *c (may be NULL). out may be NULL with max 0 (counters only). Returns the count copied. Any task; it copies 8
 * phones at a time under net_mcast's spinlock (a few microseconds each), never allocates, never waits otherwise.
 * Without CONFIG_HUB_MCAST_REPORTS: 0 phones, on false, counters 0.
 */
size_t net_mcast_get_reports(hub_api_lsn_phone_t *out, size_t max, net_mcast_reports_t *c);

/*
 * Encoder-card streams (2026-10-25, ADR-0035; docs/multicast.md "Encoder-card streams"). The encoder card (a second P4:
 * the bench kit over SPI, contract p4-enc-link, docs/p4-enc.md; later the motherboard's encoder card) encodes the phone
 * streams. Its link component, hub_enc (part p4-enc), registers here; net_mcast hands it every 5 ms block of the
 * streams' sound from its own tap, stamped with the tap position (the RTP timeline), and hub_enc hands back each
 * stream's 20 ms Opus frames with that position. net_mcast places and sends them exactly like the laptop's frames
 * (ADR-0023): its own SSRC, sequence and timestamps, one send offset and P for every stream, double send, direct
 * copies, reports, SAP, live renames. The source rule is net_proto's np_encsrc_rule(): while the card is adopted
 * every stream it has sound for comes from it and the hub's own encoders do not run; when it goes the hub takes back
 * the streams it has a feed for (1..8) within about a second, the others come from the laptop if it is there, else
 * their announcement ends; a card that comes back during a film takes only streams that are not on air, and all of
 * them at the next plan (net_mcast_apply_profile, between films). Without a registration nothing of this runs and
 * nothing changes (zero cost).
 */
#define NET_MCAST_ENCODER 1 /* this net_mcast has net_mcast_enc_*() (hub_enc tests it with #ifdef) */

#define NET_MCAST_ENC_BLOCK_FRAMES   240u    /* frames of a 5 ms block (= ENC_LINK_BLOCK_FRAMES) */
#define NET_MCAST_ENC_FRAME_BLOCKS   4u      /* blocks of a 20 ms Opus frame (enc_link frame_blocks) */
#define NET_MCAST_ENC_KBPS           128u    /* the card's bitrate unless the plan's quality step says less */
#define NET_MCAST_ENC_COMPLEXITY     1u      /* the card's Opus complexity (measured 2026-10-25: 16 x 128k c1 fit) */
#define NET_MCAST_ENC_BUDGET_US      45000u  /* default budget: enc_link's 40 ms latency limit + one 5 ms block */
#define NET_MCAST_ENC_TIMEOUT_MS     300u    /* no usable card frame of any of its streams for this long = it went */
#define NET_MCAST_ENC_PAYLOAD_MAX    512u    /* bytes of a frame the hub takes (as a laptop frame: 204 kbit/s) */
#define NET_MCAST_ENC_NO_CHANNEL     0xFFu   /* net_mcast_enc_block_t.chan: no sound for this stream */
#define NET_MCAST_ENC_FLAG_RESTART   0x01u   /* net_mcast_enc_frame_t.flags: the card's encoder of this stream was reset
                                                before this frame (enc_link record flag RESTART; counted, sent) */

/* One 5 ms block of the streams' sound, as net_mcast's tap took it. */
typedef struct {
    uint64_t pos;               /* tap position of the block's first frame: 48 kHz frames net_mcast's tap has taken
                                   since it started, +240 a block, never jumps (also through idle and dry blocks).
                                   The RTP timeline: a stream's RTP timestamp is (uint32_t)pos + its random offset.
                                   enc_link's block `pos`; the card returns it in each record (`pos` of the frame's
                                   first block), and hub_enc hands it back in net_mcast_enc_frame_t.pos */
    int64_t t_us;               /* esp_timer time the tap took the block */
    const int32_t *frames;      /* n_frames x channels, interleaved: 24-bit samples left-aligned in 32 bits (the wide
                                   stream tap's format; the 8-wide stream tap's s16 << 16). Valid during the call only */
    uint16_t n_frames;          /* NET_MCAST_ENC_BLOCK_FRAMES */
    uint8_t channels;           /* the tap's width: 16 (audio_hub's wide stream tap, CONFIG_AUDIO_HUB_WIDE16) or 8;
                                   (S2, CONFIG_HUB_MCAST_STEREO) 16 + 2 x the pairs of the stereo stream tap, up to 32 */
    uint8_t chan[NET_MCAST_STREAMS_ALL]; /* stream s reads channel chan[s-1] of frames (its broadcast's output or its
                                   phone feed, as the hub's own encoder would; route changes follow block by block);
                                   NET_MCAST_ENC_NO_CHANNEL = no sound for it in this build */
    uint16_t active;            /* bit s-1: the card should encode stream s now (it is sent from the card); 0 = none.
                                   enc_link's active_mask with link channel c = stream c+1 */
    uint16_t kbps;              /* every stream's Opus bitrate (enc_link bitrate_kbps) */
    uint8_t complexity;         /* (enc_link complexity) */
    uint8_t frame_blocks;       /* NET_MCAST_ENC_FRAME_BLOCKS: frames start at pos multiples of 960 */
    /* --- additions (2026-10-28, ADR-0036, docs/multicast.md "Stereo streams"): 0 = every stream mono. Set since S2
     * (2026-10-30, CONFIG_HUB_MCAST_STEREO) for the streams announced stereo, sent by the card, within its stereo_max
     * (lowest stream numbers first), whose feed has a pair in this block (audio_hub's stereo stream tap); then frames
     * is that tap's block (channels 16 + 2 x its pairs) and chan[s-1] the pair's left --- */
    uint16_t stereo;            /* bit s-1: encode stream s in stereo, left = chan[s-1], right = chan_r[s-1] */
    uint8_t chan_r[NET_MCAST_STREAMS_ALL]; /* the right channel of a stereo stream; read only where its stereo bit is
                                   set */
} net_mcast_enc_block_t;

/* Called from the audio task inside net_mcast's tap with every block, once registered: copy what you need (e.g.
 * enc_link_pcm_put(payload, c, b->n_frames, b->frames + b->chan[c], b->channels) per active stream) and return; never
 * block, never log. */
typedef void (*net_mcast_enc_block_fn)(void *ctx, const net_mcast_enc_block_t *b);

typedef struct {
    net_mcast_enc_block_fn block; /* required */
    void *ctx;
    uint16_t lookahead;         /* the card's Opus lookahead in samples at 48 kHz (OPUS_GET_LOOKAHEAD); 0 = the hub's
                                   own (the same esp_audio_codec Opus): a lower one is sent later by the difference, as
                                   a laptop frame, so the decoded sound starts where the hub's would */
    uint32_t budget_us;         /* the card's latency budget: from the tap time of a frame's last block to the latest
                                   time its frame may reach net_mcast; 0 = NET_MCAST_ENC_BUDGET_US. Every stream's
                                   send offset is NET_MCAST_SEND_OFFSET_US + this for the whole boot (one P) */
    const char *name;           /* for the log, e.g. "encoder P4 (SPI)"; NULL = "encoder" */
} net_mcast_enc_source_t;

/**
 * Register the encoder card's link (hub_enc, once, at start-up). Must come BEFORE net_mcast_start(): from then net_mcast
 * takes its blocks from audio_hub's wide stream tap when the build has one (16 channels; its own encoders read the
 * first 8 rounded to 16 bits, sample for sample what the stream tap gives) or else the 8-wide stream tap, and calls
 * src->block with every block; P is announced with the larger send offset; the hub's own frames wait for the same send
 * time as the card's. Registering is not adopting: until net_mcast_enc_set_link() says up the hub encodes as without
 * the card. ESP_ERR_INVALID_ARG (src or block NULL, lookahead above 960, budget above 200 000 us),
 * ESP_ERR_INVALID_STATE (after net_mcast_start, or a second registration), ESP_ERR_NO_MEM (the frame inbox and queues:
 * about 170 KB of PSRAM; the stream ring then takes 256 KB instead of 128), ESP_ERR_NOT_SUPPORTED (a net_mcast without
 * the implementation).
 */
esp_err_t net_mcast_enc_register(const net_mcast_enc_source_t *src);

/**
 * The card is gone for good (hub_enc stops): as a loss (its streams go back as np_encsrc_rule LOST says) and the block
 * callback is not called after this returns (it waits for a running call, at most one block). The send offset stays
 * for the rest of the boot. Any task. ESP_ERR_INVALID_STATE when not registered.
 */
esp_err_t net_mcast_enc_unregister(void);

/* The card's link as hub_enc sees it (docs/p4-enc.md section 7). */
typedef struct {
    bool up;                    /* a session runs with intact replies (false: absent after ENC_LINK_ABSENT_BLOCKS, not
                                   started, or refused) */
    uint16_t boot_id;           /* the card's boot_id, 0 = none yet */
    uint8_t state;              /* the card's reply state: 0 boot, 1 running, 2 overload */
    uint8_t channels;           /* channels of the link session */
    uint16_t load_permille;     /* the card's load_permille */
    uint32_t dropped;           /* the card's enc_dropped */
    /* --- additions (2026-10-30, ADR-0036 S2; docs/p4-enc.md section 12, NET_MCAST_STEREO): 0 = an encoder without
     * stereo (every encoder before S2): net_mcast then asks for no stereo stream --- */
    uint8_t stereo_max;         /* stereo streams the card encodes in stereo: an encoder that announces stereo_room_x10,
                                   the cap for the frame's streams (enc_link_stereo_fit: 8 of 8, 2 of 14 at K 1.8; 8 while
                                   no stream is active); any other encoder, its reply stereo_max */
    uint8_t stereo_cost_x10;    /* the encoder's K x 10 (reply stereo_cost_x10); 0 or outside 10..40 = not known */
    uint16_t enc_stereo;        /* bit s-1: hub_enc set stream s's stereo bit in the current frame (placed, within
                                   stereo_max): its packets are stereo (net_mcast_stats_t.stereo_sent, channels_all) */
    /* --- additions (2026-11-02, docs/p4-enc.md section 12 "Free right channels and the encoder's room",
     * NET_MCAST_STEREO_ROOM): 0 = an encoder without the room rule, or the link down --- */
    uint8_t stereo_room_x10;    /* the card's core room in mono encodes x 10 (reply stereo_room_x10) */
    uint16_t enc_mono_cap;      /* bit s-1: stream s asked in stereo, sent mono by the card's frame: over the encoder's
                                   room for the frame's streams */
    uint16_t enc_mono_room;     /* bit s-1: asked in stereo, sent mono: no free link channel for its right side (only
                                   with an older encoder) */
} net_mcast_enc_link_t;

/**
 * hub_enc reports the link: on every change of up, boot_id or state, and about once a second otherwise. up false = the
 * card went (a loss now; a short absence also loses its streams: the hub takes them back); up true = it is there and
 * adopted: while nothing plays (no film title, no USB stream) every stream at once as at a plan, else idle roles at once
 * (np_encsrc_rule BACK) and every stream at the next plan. A new boot_id while up is counted and logged; its streams
 * stay with the card unless no frame comes for NET_MCAST_ENC_TIMEOUT_MS. A card lost that way while it still says up is
 * adopted again only after a report down, or with a new boot_id. Any task, cheap (copied under a spinlock; the sender
 * task acts on it within 20 ms). ESP_ERR_INVALID_STATE when not registered.
 */
esp_err_t net_mcast_enc_set_link(const net_mcast_enc_link_t *l);

/* One Opus frame of one stream from the card (an enc_link record). */
typedef struct {
    uint8_t stream;             /* 1..16 (link channel + 1) */
    uint8_t flags;              /* NET_MCAST_ENC_FLAG_RESTART */
    uint16_t len;               /* 1..NET_MCAST_ENC_PAYLOAD_MAX */
    uint64_t pos;               /* the tap position of the frame's first sample: net_mcast_enc_block_t.pos of its first
                                   block (a multiple of 960 from the card's session start) */
    const uint8_t *data;        /* one Opus packet: one 20 ms frame, mono, TOC code 0 (copied). (ADR-0036) A stream
                                   whose block stereo bit is set sends a stereo frame (TOC s bit 1) instead: taken since
                                   S2 for a stream announced stereo (CONFIG_HUB_MCAST_STEREO); a stereo frame of any
                                   other stream is dropped (encoder_dropped) */
} net_mcast_enc_frame_t;

/**
 * Hand over n frames (one link reply's records). Each is checked and copied into net_mcast's inbox (PSRAM) at once;
 * the sender task places it on the tap clock (due = the tap time of the frame's end + the send wait + the budget +
 * the lookahead difference + the USB FIFO's part, as a laptop frame) and sends it then; a frame that comes after its
 * due time is dropped (encoder_late, health late: never sent late, the phones conceal), one not after the stream's last
 * frame, malformed, of a stream that is not from the card now, or with the inbox full is dropped and counted
 * (encoder_dropped). Any task (hub_enc's link task), never blocks: a spinlock per call. Returns ESP_OK (also when
 * frames were dropped: see the stats), ESP_ERR_INVALID_ARG (f NULL with n > 0), ESP_ERR_INVALID_STATE (not registered
 * or not running).
 */
esp_err_t net_mcast_enc_frames(const net_mcast_enc_frame_t *f, size_t n);

/* ---- addition 2026-10-26: the hub's address (docs/multicast.md "The hub's address"; decision "fixed hub
 * address to settings": control.ini [venue] hub_address .. hub_dhcp_wait, docs/storage.md "The hub's address") ---- */

#define NET_MCAST_HUB_ADDRESS 1 /* this net_mcast has net_mcast_set_address() (hub_app / hub_ctl test it with #ifdef) */

#define NET_MCAST_ADDR_DHCP_OFF   0u /* = HUB_STORAGE_HUB_DHCP_OFF: the set address at once, no DHCP */
#define NET_MCAST_ADDR_DHCP_FIRST 1u /* = HUB_STORAGE_HUB_DHCP_FIRST: DHCP first, the set address after the wait */

/* How the hub gets its address (net_mcast_addr_t.mode; control-api status.network "mode"). */
typedef enum {
    NET_MCAST_ADDR_MODE_BUILD = 0,      /* "build": nothing set, a static build: CONFIG_HUB_MCAST_STATIC_IP as before */
    NET_MCAST_ADDR_MODE_DHCP = 1,       /* "dhcp": nothing set, a DHCP build: DHCP with the DHCP guard as before */
    NET_MCAST_ADDR_MODE_FIXED = 2,      /* "fixed": hub_dhcp = off, the set address at once, no DHCP */
    NET_MCAST_ADDR_MODE_DHCP_FIRST = 3, /* "dhcp_first": DHCP first, the set address after hub_dhcp_wait s */
} net_mcast_addr_mode_t;

/* Where the address in use came from (net_mcast_addr_t.from; status.network "from"). */
typedef enum {
    NET_MCAST_ADDR_FROM_NONE = 0,    /* "none": no address now (link down, waiting for DHCP, Ethernet not started) */
    NET_MCAST_ADDR_FROM_DHCP = 1,    /* "dhcp": a DHCP lease */
    NET_MCAST_ADDR_FROM_SETTING = 2, /* "setting": the fixed address of the setting (fixed, or dhcp_first's fallback) */
    NET_MCAST_ADDR_FROM_BUILD = 3,   /* "build": the build's static address */
} net_mcast_addr_from_t;

typedef struct {
    uint8_t mode;          /* net_mcast_addr_mode_t */
    uint8_t from;          /* net_mcast_addr_from_t of the address in use */
    bool fell_back;        /* dhcp_first: no lease came within the wait, the set address is in use until the next
                              link-up (the DHCP client stopped) */
    uint32_t ip;           /* the address in use, HOST order as net_mcast_stats_t.ip_addr (np_ipv4_format prints it);
                              0 with from NONE */
    uint32_t netmask;      /* host order; 0 with from NONE */
    uint32_t gw;           /* host order; 0 = none (or from NONE) */
    uint32_t since_ms;     /* when this address came into use, ms since boot (esp_timer); 0 with from NONE */
    uint32_t set_ip;       /* the setting (fixed, dhcp_first) or the build's address (build), host order; 0 in dhcp */
    uint32_t set_netmask;
    uint32_t set_gw;       /* 0 = none */
    uint8_t dhcp_wait_s;   /* dhcp_first: the wait; 0 otherwise */
    uint32_t fallbacks;    /* dhcp_first: times the set address was taken after the wait, since boot */
    uint32_t late_leases;  /* dhcp_first: leases that came after a fallback and were ignored, since boot */
    bool refused;          /* net_mcast_set_address() refused a setting this boot: the build's way is used */
} net_mcast_addr_t;

/**
 * The hub's address from the venue's setting (control.ini [venue] hub_address, hub_netmask, hub_gateway, hub_dhcp,
 * hub_dhcp_wait as hub_storage_venue_t carries them: ip, netmask, gw in NETWORK byte order as esp_ip4_addr_t.addr,
 * dhcp NET_MCAST_ADDR_DHCP_OFF / _FIRST, dhcp_wait_s). Called once at boot, after the microSD mount and before
 * net_mcast_start() (Ethernet starts in the sender task right after it); only with hub_addr_src SET.
 * ip 0 = not set: ESP_OK, the build's way exactly as before (no call at all is the same). Checked with net_proto's
 * np_hub_addr_ok() (the same rule as hub_storage's) plus dhcp OFF or FIRST and, with FIRST, dhcp_wait_s 2..120 (OFF
 * ignores it): a refused setting gives the build's way, one log line, ESP_ERR_INVALID_ARG (status: refused).
 * ESP_ERR_INVALID_STATE (nothing changes) once Ethernet started. Every call before Ethernet starts begins from the
 * build's way (a second call replaces the first). Any task, never blocks.
 * - OFF ("fixed"): the address at once, the DHCP client stopped, kept over link down and up (the DHCP guard off).
 * - FIRST ("dhcp_first"): DHCP (with the DHCP guard) first; no lease dhcp_wait_s after the link came up, or after a
 *   lease was lost with the link up: the DHCP client stopped and the set address taken until the next link-up (a lease
 *   that still comes is ignored, the guard is off); the next link-up asks DHCP first again.
 * Log lines: one at Ethernet start naming the mode, the address and where it came from (also without a setting); one
 * when FIRST falls back. Nothing written to flash: the setting is the card's.
 */
esp_err_t net_mcast_set_address(uint32_t ip, uint32_t netmask, uint32_t gw, uint8_t dhcp, uint8_t dhcp_wait_s);

/** The address state for the control API's status.network (p4-ctl): mode, the address in use and where it came from,
 *  since when. Any task, never blocks (a copy under a spinlock); before Ethernet is up (or with multicast off) the mode
 *  and the setting are there and from is NONE. */
void net_mcast_get_address(net_mcast_addr_t *out);

/** "build", "dhcp", "fixed", "dhcp_first"; NULL if unknown. */
const char *net_mcast_addr_mode_name(uint8_t mode);

/** "none", "dhcp", "setting", "build"; NULL if unknown. */
const char *net_mcast_addr_from_name(uint8_t from);

#ifdef __cplusplus
}
#endif
