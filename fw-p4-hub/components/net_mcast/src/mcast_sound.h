/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Encode only what sounds (ADR-0028 points 4 and 5; docs/multicast.md "Encode only what sounds"): which hub-encoded
 * streams share another stream's encoder and which sleep, per 20 ms frame. The pure part, host-tested
 * (test/test_mcast_sound.c); net_mcast.c compares the frames, runs the encoders and sends the packets.
 *
 * Sharing: a stream whose 20 ms frames have been bit-identical to the same earlier stream's (stream order) for 2 s
 * follows that stream's encoder: the leader encodes once, the follower sends the same Opus frame under its own RTP
 * header. The first frame that differs ends it: the follower's own encoder first encodes the previous frame (thrown
 * away, so its state catches up with what its phones decoded) and then its own frame, in the same cycle.
 * Sleeping: a stream whose frames have been digital silence (every sample within +-MCAST_SOUND_SILENT_MAX) for 2 s
 * stops encoding and sends the pre-encoded Opus silence frame; the first frame with sound is encoded again in the same
 * cycle. A follower never sleeps by itself: it sends whatever its leader sends (the silence frame too).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_SOUND_STREAMS      16
#define MCAST_SOUND_SILENT_MAX   1     /* |sample| <= 1 in 16 bits: digital silence (peak -90.3 dBFS) */
#define MCAST_SOUND_SLEEP_FRAMES 100u  /* 2 s of silent frames: asleep */
#define MCAST_SOUND_SHARE_FRAMES 100u  /* 2 s of identical frames: shared */
#define MCAST_SOUND_LINE_CAP     160

/* A stream's state for the status (= net_mcast_sound_t's numbers, docs/multicast.md "Status: load and sound"). */
typedef enum {
    MCAST_SOUND_STATE_OFF = 0,      /* not sent (not set up, paused by the plan) */
    MCAST_SOUND_STATE_ACTIVE = 1,   /* its own encoder (the hub's or the laptop's) */
    MCAST_SOUND_STATE_SHARED = 2,   /* sends another stream's encode */
    MCAST_SOUND_STATE_ASLEEP = 3,   /* digital silence: the pre-encoded silence frame */
    MCAST_SOUND_STATE_NOT_SENT = 4, /* shed by the load governor until the next plan */
} mcast_sound_state_t;

/* What a stream does in this frame. */
typedef enum {
    MCAST_SOUND_ENCODE = 0, /* its own encoder */
    MCAST_SOUND_PRIME,      /* leaves its leader: its encoder encodes the previous frame (thrown away), then this one */
    MCAST_SOUND_FOLLOW,     /* sends its leader's Opus frame (out.leader) */
    MCAST_SOUND_SLEEP,      /* sends the pre-encoded silence frame */
} mcast_sound_action_t;

typedef struct {
    bool on;                /* hub-encoded and sent in this frame (set up, not paused or shed, not the laptop's) */
    bool silent;            /* its frame is digital silence (mcast_sound_silent) */
    int8_t same_as;         /* the first earlier `on` stream whose frame is bit-identical to this one, -1 = none */
} mcast_sound_in_t;

typedef struct {
    uint8_t action;         /* mcast_sound_action_t */
    int8_t leader;          /* FOLLOW: the stream whose Opus frame it sends; else -1 */
    bool woke;              /* ENCODE after sleeping */
} mcast_sound_out_t;

typedef struct {
    uint16_t silent;        /* consecutive silent frames (saturating) */
    uint16_t same;          /* consecutive frames identical to cand (saturating) */
    int8_t cand;            /* the earlier stream it was identical to in the last frames, -1 = none */
    int8_t leader;          /* following this stream's encoder, -1 = its own */
    bool asleep;
    uint8_t last;           /* the last frame's action (mcast_sound_action_t) */
} mcast_sound_stream_t;

typedef struct {
    bool on;                /* sharing and sleeping on (CONFIG_HUB_MCAST_SHARE_SLEEP); off: every stream encodes */
    mcast_sound_stream_t s[MCAST_SOUND_STREAMS];
    uint8_t with_sound, shared, asleep; /* the last frame: ENCODE or PRIME / FOLLOW / SLEEP */
    uint32_t sleeps, wakes, joins, leaves; /* since the start */
} mcast_sound_t;

void mcast_sound_init(mcast_sound_t *t, bool on);

/** Digital silence: every one of the n samples x[0], x[stride], ... within +-MCAST_SOUND_SILENT_MAX (stops at the first
 *  louder one). stride 1 for a mono frame, the channel count for one channel of an interleaved block. */
bool mcast_sound_silent(const int16_t *x, size_t n, size_t stride);

/** Bit-identical: a[k * stride] == b[k * stride] for the n samples (stops at the first difference). */
bool mcast_sound_same(const int16_t *a, const int16_t *b, size_t n, size_t stride);

/** One frame of n streams (stream order): each stream's action. A stream not `on` starts over (counters cleared, its
 *  own encoder: a stream that comes back encodes first). With the switch off every `on` stream encodes. */
void mcast_sound_frame(mcast_sound_t *t, const mcast_sound_in_t *in, mcast_sound_out_t *out, int n);

/** Stream i starts over (paused, shed, started, its encoder replaced). */
void mcast_sound_reset(mcast_sound_t *t, int i);

/** The state of stream i after the last frame for the status: ACTIVE, SHARED or ASLEEP (callers map OFF / NOT_SENT and
 *  the laptop's streams themselves). */
uint8_t mcast_sound_state(const mcast_sound_t *t, int i);
