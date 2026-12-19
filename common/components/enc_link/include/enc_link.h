/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * enc_link — hub (P4 A, SPI master) <-> encoder (P4 B, SPI slave) link: contract p4-enc-link,
 * docs/p4-enc.md (ADR-0032 point 3).
 *
 * Every 5 ms one full-duplex transaction of L bytes each way (enc_link_xfer_len()):
 *   frame = header(hdr_len, 48 in v1) | payload(payload_len) | CRC-32/ISO-HDLC (LE) over both | zero padding
 *   hub -> encoder: the block (magic 'E''A'): 24-bit planar PCM, a wire-test pattern, or nothing (IDLE)
 *   encoder -> hub: the reply (magic 'E''B'): Opus records, a wire-test pattern, or nothing (IDLE)
 *
 * All multi-byte fields are little-endian and are packed byte by byte (never memcpy'd structs), so the
 * format is identical on the P4 and on a 64-bit host. Nothing here allocates.
 *
 * Also here: the session trackers of both ends (enc_link_a_t for the hub, enc_link_b_t for the encoder),
 * so the start-up, resync and error rules of docs/p4-enc.md section 7 are host-tested once.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENC_LINK_VERSION            1u
#define ENC_LINK_HDR_LEN            48u
#define ENC_LINK_CRC_LEN            4u
#define ENC_LINK_MAX_CHANNELS       16u
#define ENC_LINK_BLOCK_FRAMES       240u /* 5 ms at 48 kHz */
#define ENC_LINK_SAMPLE_BYTES       3u   /* 24-bit samples */
#define ENC_LINK_CHANNEL_BYTES      (ENC_LINK_BLOCK_FRAMES * ENC_LINK_SAMPLE_BYTES) /* 720 */
#define ENC_LINK_MAX_XFER           12288u
#define ENC_LINK_MIN_XFER           1024u
#define ENC_LINK_REC_HDR_LEN        16u
#define ENC_LINK_OPUS_MAX           1275u
#define ENC_LINK_READY_WAIT_US      500u
#define ENC_LINK_ABSENT_BLOCKS      20u
#define ENC_LINK_MAX_GAP_BLOCKS     8u
#define ENC_LINK_MAX_LATENCY_BLOCKS 8u
#define ENC_LINK_MAX_QUEUE_DEPTH    2u /* transactions an encoder may keep queued ahead (added 2026-10-25) */
#define ENC_LINK_WIRE_ALIGN         128u /* transaction lengths and DMA buffers: P4 L2 cache line (added 2026-10-25) */

/* Stereo streams (added 2026-10-30, ADR-0036, docs/p4-enc.md section 12): the block's stereo_mask / right_base, the
 * reply's stereo_max / stereo_cost_x10, the record flag ENC_REC_F_STEREO, enc_link_stereo_*(). */
#define ENC_LINK_HAS_STEREO               1
#define ENC_LINK_STEREO_MAX               8u  /* stereo streams in a block at most: 16 link channels = 8 pairs */
#define ENC_LINK_STEREO_COST_X10_MIN      10u /* the reply's stereo_cost_x10 range (docs/multicast.md: K 1.0..4.0) */
#define ENC_LINK_STEREO_COST_X10_MAX      40u
#define ENC_LINK_STEREO_NONE              (-1) /* enc_link_stereo_right(): the channel is mono */
/* Added 2026-10-31 (ADR-0036 S2 follow-ups, section 12 "Free right channels and the encoder's room"): the block's
 * stereo_flags, the reply's stereo_room_x10 / stereo_caps, enc_link_stereo_place_free(), enc_link_stereo_split(),
 * enc_link_stereo_fit(), enc_link_stereo_cores(). */
#define ENC_LINK_HAS_STEREO_ROOM          1
#define ENC_LINK_STEREO_COST_X10_DEFAULT  20u /* a K the reply does not give (= NP_STEREO_COST_X10_DEFAULT) */
#define ENC_A2B_ST_RIGHT_FREE             0x01u /* stereo_flags: the right channels are the free link channels from
                                                    right_base up (only to an encoder with ENC_B2A_CAP_RIGHT_FREE) */
#define ENC_B2A_CAP_RIGHT_FREE            0x01u /* stereo_caps: this encoder reads stereo_flags' RIGHT_FREE */

#define ENC_LINK_MAGIC_A2B 0x4145u /* bytes 'E' 'A' */
#define ENC_LINK_MAGIC_B2A 0x4245u /* bytes 'E' 'B' */

#define ENC_LINK_PATTERN_SEED_A 0x5EEDA001u
#define ENC_LINK_PATTERN_SEED_B 0x5EEDB002u

/* Hub -> encoder block types and flags. */
enum {
    ENC_A2B_IDLE = 0,
    ENC_A2B_PCM = 1,
    ENC_A2B_PATTERN = 2,
};
#define ENC_A2B_F_SESSION_START 0x0001u
#define ENC_A2B_F_DISCONT       0x0002u
#define ENC_A2B_F_ACK_VALID     0x0004u

/* Encoder -> hub reply types, states and flags. */
enum {
    ENC_B2A_IDLE = 0,
    ENC_B2A_OPUS = 1,
    ENC_B2A_PATTERN = 2,
};
enum {
    ENC_B_STATE_BOOT = 0,
    ENC_B_STATE_RUNNING = 1,
    ENC_B_STATE_OVERLOAD = 2,
};
#define ENC_B2A_F_CARRY     0x0001u
#define ENC_B2A_F_DROPPED   0x0002u
#define ENC_B2A_F_ACK_VALID 0x0004u

/* Opus record flags. */
#define ENC_REC_F_RESTART 0x01u
#define ENC_REC_F_STEREO  0x02u /* added 2026-10-30: the packet is a stereo frame (TOC s bit 1), section 12 */

/* Parse results (0 = good frame). */
typedef enum {
    ENC_LINK_OK = 0,
    ENC_LINK_E_SHORT,   /* fewer bytes than a header and a CRC */
    ENC_LINK_E_MAGIC,   /* wrong magic (also an all-zero or all-0xFF frame: nobody there) */
    ENC_LINK_E_VERSION, /* version other than 1 */
    ENC_LINK_E_HDR,     /* hdr_len below 48 */
    ENC_LINK_E_LENGTH,  /* header + payload + CRC longer than the bytes received */
    ENC_LINK_E_CRC,     /* CRC mismatch */
    ENC_LINK_E_FORMAT,  /* the type's own rules (channels, frames, payload_len, records) */
    ENC_LINK_E_COUNT
} enc_link_err_t;

/** Short name of a parse result for log lines ("ok", "short", "magic", ...). */
const char *enc_link_err_name(enc_link_err_t e);

typedef struct {
    uint8_t version;      /* parse: as received; seal: ignored (ENC_LINK_VERSION) */
    uint8_t hdr_len;      /* parse: as received; seal: ignored (ENC_LINK_HDR_LEN) */
    uint8_t type;         /* ENC_A2B_* */
    uint8_t channels;     /* 1..16 */
    uint16_t frames;      /* 240 in PCM and PATTERN, 0 in IDLE */
    uint32_t seq;
    uint16_t session;     /* never 0 */
    uint16_t flags;       /* ENC_A2B_F_* */
    uint16_t payload_len; /* channels * frames * 3, or 0 in IDLE */
    uint16_t active_mask;
    uint16_t bitrate_kbps;
    uint8_t complexity;
    uint8_t frame_blocks;
    uint64_t pos;
    uint64_t pts_us;
    uint32_t ack_b_seq;
    /* Added 2026-10-30 (ADR-0036, offsets 44 and 46, reserved bytes, 0 from older hubs = every channel mono;
     * docs/p4-enc.md section 12): bit c = encode link channel c in stereo, its left channel c, its right channel
     * right_base + j for the j-th set bit (lowest first). right_base is read only when stereo_mask is not 0. */
    uint16_t stereo_mask;
    uint8_t right_base;
    /* Added 2026-10-31 (offset 47, the last reserved byte, 0 from older hubs = the right channels are one run):
     * ENC_A2B_ST_RIGHT_FREE = the j-th set bit of stereo_mask has its right channel at the j-th link channel, counting
     * up from right_base, that is in neither active_mask nor stereo_mask. Other bits 0 (a block with one is bad). */
    uint8_t stereo_flags;
} enc_link_a2b_hdr_t;

typedef struct {
    uint8_t version;
    uint8_t hdr_len;
    uint8_t type;  /* ENC_B2A_* */
    uint8_t state; /* ENC_B_STATE_* */
    uint16_t boot_id;
    uint32_t seq;
    uint16_t session;
    uint16_t flags; /* ENC_B2A_F_* */
    uint16_t payload_len;
    uint16_t n_records;
    uint32_t ack_a_seq;
    uint32_t rx_bad;
    uint32_t rx_gaps;
    uint32_t enc_dropped;
    uint16_t load_permille;
    /* Added 2026-10-25 (offset 38, one of the reserved bytes, 0 from older encoders): transactions the encoder keeps
     * queued ahead, so the reply of a transaction acks the block `queue_depth` clocked blocks before it; 0 = 1. */
    uint8_t queue_depth;
    /* Added 2026-10-30 (ADR-0036, offsets 39 and 40, reserved bytes, 0 from older encoders; section 12): */
    uint8_t stereo_max;      /* stereo streams this encoder encodes in stereo in a block; 0 = none (older encoders) */
    uint8_t stereo_cost_x10; /* one stereo encode in mono encodes x 10, measured on this encoder (M1);
                                0 or outside 10..40 = not known (the hub then uses NP_STEREO_COST_X10_DEFAULT) */
    /* Added 2026-10-31 (offsets 41 and 42, reserved bytes, 0 from older encoders; section 12): */
    uint8_t stereo_room_x10; /* one core's room per Opus frame in mono encodes x 10 (the encoder's room rule,
                                enc_link_stereo_fit()); 0 = not announced: the hub uses stereo_max alone */
    uint8_t stereo_caps;     /* ENC_B2A_CAP_*: what the encoder reads of the block's stereo_flags */
} enc_link_b2a_hdr_t;

/* One Opus record of an OPUS reply. On parse, data points into the frame. */
typedef struct {
    uint8_t channel;
    uint8_t flags; /* ENC_REC_F_* */
    uint16_t len;  /* 1..ENC_LINK_OPUS_MAX */
    uint32_t first_seq;
    uint64_t pos;
    const uint8_t *data;
} enc_link_rec_t;

/* ---- sizes and CRC ------------------------------------------------------------------------ */

/** Transaction length L of a session with this many channels (docs/p4-enc.md section 2); 0 if > 16. */
size_t enc_link_xfer_len(unsigned channels);

/**
 * Bytes the hub clocks per transaction (added 2026-10-25, docs/p4-enc.md section 2): L rounded up to
 * ENC_LINK_WIRE_ALIGN, so the SPI DMA receives straight into the cache-line aligned buffer (an unaligned
 * length makes the ESP-IDF master allocate a private RX copy for every transaction). 0 if > 16 channels.
 */
size_t enc_link_wire_len(unsigned channels);

/** CRC-32/ISO-HDLC, zlib-style running value: start with 0, pass the previous result to continue. */
uint32_t enc_link_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t enc_link_crc32(const void *data, size_t len);
/** True when the CRC in use (the ROM's on the P4) gives the check value 0xCBF43926. */
bool enc_link_crc32_selftest(void);

/* ---- frames ------------------------------------------------------------------------------- */

/** Where a sender writes the payload (frame + ENC_LINK_HDR_LEN). */
static inline uint8_t *enc_link_payload(uint8_t *frame)
{
    return frame + ENC_LINK_HDR_LEN;
}

/**
 * Hub: write the header and the CRC around a payload already at enc_link_payload(frame)
 * (h->payload_len bytes). Returns the bytes used (header + payload + CRC), 0 if they exceed cap.
 * Does not pad: the caller's buffer of L bytes keeps its zero padding.
 */
size_t enc_link_a2b_seal(uint8_t *frame, size_t cap, const enc_link_a2b_hdr_t *h);

/** Encoder: check a received block of len bytes; on ENC_LINK_OK fills h and *payload. */
enc_link_err_t enc_link_a2b_parse(const uint8_t *frame, size_t len, enc_link_a2b_hdr_t *h, const uint8_t **payload);

/** Encoder: as enc_link_a2b_seal() for a reply (payload: records or pattern, h->payload_len bytes). */
size_t enc_link_b2a_seal(uint8_t *frame, size_t cap, const enc_link_b2a_hdr_t *h);

/** Hub: check a received reply; OPUS replies get their records walked and checked too. */
enc_link_err_t enc_link_b2a_parse(const uint8_t *frame, size_t len, enc_link_b2a_hdr_t *h, const uint8_t **payload);

/**
 * Encoder: append one record (r->data, r->len bytes) to a payload of cap bytes, *used so far.
 * False (nothing written) if it does not fit or r is invalid (channel > 15, len 0 or > 1275).
 */
bool enc_link_rec_put(uint8_t *payload, size_t cap, size_t *used, const enc_link_rec_t *r);

/** Bytes a record of len Opus bytes takes in the payload. */
static inline size_t enc_link_rec_size(size_t len)
{
    return ENC_LINK_REC_HDR_LEN + len;
}

/** Room for the payload of a reply in a transaction of L bytes (L - header - CRC). */
static inline size_t enc_link_payload_room(size_t xfer_len)
{
    return xfer_len > ENC_LINK_HDR_LEN + ENC_LINK_CRC_LEN ? xfer_len - ENC_LINK_HDR_LEN - ENC_LINK_CRC_LEN : 0;
}

/** Hub: iterate the records of a parsed OPUS reply. */
typedef struct {
    const uint8_t *p;
    size_t left;
    uint16_t remaining;
} enc_link_rec_iter_t;

void enc_link_rec_iter_init(enc_link_rec_iter_t *it, const uint8_t *payload, const enc_link_b2a_hdr_t *h);
bool enc_link_rec_next(enc_link_rec_iter_t *it, enc_link_rec_t *r);

/* ---- PCM payload (24-bit planar) ---------------------------------------------------------- */

/**
 * Hub: write link channel ch (of n_ch) from 32-bit samples with 24 bits left-aligned: src[i * stride],
 * i < frames (the wide stream tap is interleaved: stride = its channel count). The low 8 bits are dropped.
 */
void enc_link_pcm_put(uint8_t *payload, unsigned ch, unsigned frames, const int32_t *src, size_t stride);

/** Encoder: read link channel ch back as 32-bit samples, 24 bits left-aligned (low byte 0). */
void enc_link_pcm_get(const uint8_t *payload, unsigned ch, unsigned frames, int32_t *dst);

/** Encoder: read link channel ch as floats in [-1, 1) (sample / 2^23), for opus_encode_float(). */
void enc_link_pcm_get_float(const uint8_t *payload, unsigned ch, unsigned frames, float *dst);

/* ---- stereo streams (added 2026-10-30, ADR-0036, docs/p4-enc.md section 12) ---------------- */

/**
 * The block's stereo layout is valid: always for stereo_mask 0 (stereo_flags must still be 0 or RIGHT_FREE);
 * otherwise, with k = the set bits, the k right channels (right_base .. right_base + k - 1, or with RIGHT_FREE the
 * first k link channels from right_base up outside active_mask | stereo_mask) lie below h->channels, no stereo channel
 * (left) is one of them or at or above h->channels, and no right channel is in active_mask; stereo_flags has no bit
 * but RIGHT_FREE. enc_link_a2b_parse() refuses a block without it (ENC_LINK_E_FORMAT); the hub checks its own blocks
 * with it before sealing.
 */
bool enc_link_stereo_ok(const enc_link_a2b_hdr_t *h);

/** The right link channel of link channel ch in a block with a valid layout, or ENC_LINK_STEREO_NONE (mono). */
int enc_link_stereo_right(const enc_link_a2b_hdr_t *h, unsigned ch);

/**
 * Hub: choose right_base for a session of `channels` link channels whose streams (mono and stereo, by their link
 * channel) are streams_mask, stereo_mask of them stereo: the highest run of popcount(stereo_mask) link channels
 * outside streams_mask | stereo_mask. False (right_base untouched) when it does not fit or a stream is at or above
 * `channels`; then the hub sends those streams mono (rule 3's mix, section 12). stereo_mask 0: right_base 0, true.
 */
bool enc_link_stereo_place(uint8_t channels, uint16_t streams_mask, uint16_t stereo_mask, uint8_t *right_base);

/**
 * The stereo channels an encoder with room for stereo_max encodes in stereo: the lowest stereo_max bits of
 * stereo_mask (the rest are encoded mono by rule 3). The hub predicts its streams' packets with it.
 */
uint16_t enc_link_stereo_capped(uint16_t stereo_mask, unsigned stereo_max);

/**
 * Hub (added 2026-10-31): place the right channels anywhere free. First enc_link_stereo_place()'s run (flags 0: the
 * block of 2026-10-30, byte for byte); else, when free_ok (the encoder announces ENC_B2A_CAP_RIGHT_FREE), the highest
 * popcount(stereo_mask) link channels outside streams_mask | stereo_mask, as right_base + *flags RIGHT_FREE. False
 * (outputs untouched) when fewer channels are free or a stream is at or above `channels`.
 */
bool enc_link_stereo_place_free(uint8_t channels, uint16_t streams_mask, uint16_t stereo_mask, bool free_ok,
                                uint8_t *right_base, uint8_t *flags);

/**
 * The encoder's two cores (added 2026-10-31, section 12 "The encoder's room"): n_stereo stereo encodes at cost_x10
 * each, then n_mono mono encodes at 10, each to the core with fewer units so far. units_x10[0] >= units_x10[1] (the
 * worse core first). cost_x10 outside 10..40 counts ENC_LINK_STEREO_COST_X10_DEFAULT.
 */
void enc_link_stereo_split(unsigned n_mono, unsigned n_stereo, unsigned cost_x10, unsigned units_x10[2]);

/**
 * The most stereo streams of n_streams (each stream mono or stereo, link channels for each stereo stream's right
 * side) that an encoder with room_x10 per core encodes in one frame: k <= n_streams, k <= ENC_LINK_STEREO_MAX,
 * n_streams + k <= channels, and the worse core of enc_link_stereo_split(n_streams - k, k, cost_x10) <= room_x10.
 * Both ends use it: the hub asks for at most this many (the lowest stream numbers keep stereo), the encoder encodes
 * the lowest this many of the block's stereo channels in stereo (the rest by rule 3). room_x10 0 = no room rule: 0.
 */
unsigned enc_link_stereo_fit(unsigned n_streams, unsigned cost_x10, unsigned room_x10, unsigned channels);

/**
 * Encoder: which core encodes each channel of a frame (bit c = core 1): with stereo 0, channel c on core c % 2 (the
 * mono layout of 2026-10-25); else the stereo channels, then the mono ones (each lowest first), each to the core with
 * fewer units so far (a tie: c % 2). Its units are enc_link_stereo_split()'s for the same counts (host-tested).
 */
uint16_t enc_link_stereo_cores(uint16_t active, uint16_t stereo, unsigned cost_x10);

/* ---- wire-test pattern -------------------------------------------------------------------- */

void enc_link_pattern_fill(uint8_t *dst, size_t len, uint32_t seed, uint32_t seq);

typedef struct {
    uint32_t bad_bytes;
    uint32_t bad_bits;
    int32_t first_bad; /* offset of the first bad byte, -1 if none */
} enc_link_pattern_check_t;

/** Compare len bytes with the pattern; returns bad_bytes (0 = all good). */
uint32_t enc_link_pattern_check(const uint8_t *src, size_t len, uint32_t seed, uint32_t seq,
                                enc_link_pattern_check_t *out);

/* ---- hub side: sessions (docs/p4-enc.md section 7) ---------------------------------------- */

typedef enum {
    ENC_A_ABSENT = 0, /* no good reply yet, or ENC_LINK_ABSENT_BLOCKS in a row without one */
    ENC_A_PRESENT = 1,
} enc_link_a_state_t;

typedef struct {
    uint32_t blocks;        /* blocks clocked */
    uint32_t not_ready;     /* blocks not clocked: B_READY high */
    uint32_t replies_ok;
    uint32_t replies_bad[ENC_LINK_E_COUNT]; /* by parse result ([0] unused) */
    uint32_t ack_miss;      /* good replies whose ack_a_seq is not the block queue_depth clocked blocks before */
    uint32_t reply_gaps;    /* encoder reply seq jumps (replies lost or bad) */
    uint32_t b_restarts;    /* new boot_id seen */
    uint32_t sessions;      /* sessions started */
    uint32_t absent_events; /* PRESENT -> ABSENT */
} enc_link_a_stats_t;

typedef struct {
    enc_link_a_state_t state;
    uint16_t session;  /* current session, 0 before the first block */
    uint8_t channels;  /* current session's channels */
    uint32_t next_seq; /* seq of the next block */
    bool new_session;  /* the next block starts a session */
    bool numbered_start; /* the pending session has its number (its seq 0 block was numbered) */
    uint32_t numbered_seq; /* seq given by the last enc_link_a_next() */
    bool have_boot;
    uint16_t boot_id;
    bool have_reply;
    uint32_t last_reply_seq;
    bool have_ack;
    uint32_t ack_b_seq;
    bool sent_any;     /* a block of this session was clocked */
    uint32_t last_sent_seq;
    uint8_t sent_n;            /* clocked blocks of this session in sent_hist (up to ENC_LINK_MAX_QUEUE_DEPTH) */
    uint32_t sent_hist[2];     /* seq of the last two clocked blocks of this session, [0] the latest (added 2026-10-25) */
    uint32_t miss_run; /* blocks in a row without a good reply */
    bool was_present;  /* PRESENT at least once */
    enc_link_a_stats_t st;
} enc_link_a_t;

/** session_seed: the first session number (e.g. random); 0 is replaced by 1. */
void enc_link_a_init(enc_link_a_t *a, uint8_t channels, uint16_t session_seed);

/** Change the session's channel count (1..16); a change starts a new session at the next block. */
void enc_link_a_set_channels(enc_link_a_t *a, uint8_t channels);

/**
 * Number the next block: fills seq, session, channels, flags (SESSION_START, ACK_VALID) and ack_b_seq of h;
 * the caller fills type, frames, payload_len, the encoder settings, pos and pts_us. Call once per 5 ms
 * block, then exactly one of enc_link_a_sent() or enc_link_a_not_ready().
 */
void enc_link_a_next(enc_link_a_t *a, enc_link_a2b_hdr_t *h);

/** The block numbered last was not clocked (B_READY stayed high). */
void enc_link_a_not_ready(enc_link_a_t *a);

/**
 * The block numbered last was clocked; err/h are the parse of the reply that came back in the same
 * transaction (h unused unless err is ENC_LINK_OK). Returns true when the state changed (log it).
 */
bool enc_link_a_sent(enc_link_a_t *a, enc_link_err_t err, const enc_link_b2a_hdr_t *h);

/* ---- encoder side: sessions ---------------------------------------------------------------- */

typedef enum {
    ENC_B_BAD = 0,     /* bad frame: counted, not used */
    ENC_B_NEW_SESSION, /* reset every encoder; this block is seq 0 of the frame grid */
    ENC_B_NEXT,        /* the next block */
    ENC_B_GAP,         /* gap blocks missing (<= ENC_LINK_MAX_GAP_BLOCKS): encode them as silence */
    ENC_B_RESTART,     /* too many missing or DISCONT: reset the encoders, start at the next frame boundary */
    ENC_B_REPEAT,      /* seq not ahead: ignore */
} enc_link_b_action_t;

typedef struct {
    uint32_t blocks_ok;
    uint32_t rx_bad[ENC_LINK_E_COUNT];
    uint32_t rx_bad_total;
    uint32_t rx_gaps; /* blocks missing by seq */
    uint32_t repeats;
    uint32_t sessions;
    uint32_t restarts;
} enc_link_b_stats_t;

typedef struct {
    bool in_session;
    uint16_t session;
    uint8_t channels;
    uint32_t last_seq;
    uint32_t gap; /* blocks missing before the last block (ENC_B_GAP / ENC_B_RESTART) */
    bool have_ack;
    uint32_t ack_a_seq;
    uint32_t idle_blocks; /* enc_link_b_tick_idle() calls since the last good block */
    enc_link_b_stats_t st;
} enc_link_b_t;

void enc_link_b_init(enc_link_b_t *b);

/** One received block: err from enc_link_a2b_parse(); h used only when err is ENC_LINK_OK. */
enc_link_b_action_t enc_link_b_rx(enc_link_b_t *b, enc_link_err_t err, const enc_link_a2b_hdr_t *h);

/**
 * Call every 5 ms without a transaction; after ENC_LINK_ABSENT_BLOCKS of them the encoder drops its
 * session (returns true once, then waits for SESSION_START).
 */
bool enc_link_b_tick_idle(enc_link_b_t *b);

/** Fill the reply fields the tracker owns: session, ack_a_seq, ACK_VALID, rx_bad, rx_gaps. */
void enc_link_b_fill_reply(const enc_link_b_t *b, enc_link_b2a_hdr_t *h);

#ifdef __cplusplus
}
#endif
