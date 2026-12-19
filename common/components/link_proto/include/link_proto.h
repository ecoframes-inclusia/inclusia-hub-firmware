/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * link_proto — P4 <-> S31 UART control link (framing, CRC, messages).
 *
 * Wire format (see docs/link-protocol.md):
 *   raw frame  = header(5) | payload(0..LINK_MAX_PAYLOAD) | CRC-16/CCITT-FALSE (LE) over header+payload
 *   on the wire: COBS(raw frame) followed by a single 0x00 delimiter.
 *   header     = proto_ver u8 | type u8 | seq u8 | flags u8 | payload_len u8
 *
 * All multi-byte fields are little-endian and are packed byte by byte (never memcpy'd structs),
 * so the format is identical on the 32-bit targets and on a 64-bit host.
 *
 * Nothing here allocates; the decoder works from a fixed buffer inside link_rx_t.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_PROTO_VERSION 1u
#define LINK_HEADER_LEN    5u
#define LINK_CRC_LEN       2u
#define LINK_MAX_PAYLOAD   240u
#define LINK_MAX_RAW       (LINK_HEADER_LEN + LINK_MAX_PAYLOAD + LINK_CRC_LEN)
/* Worst-case COBS size of n bytes (one overhead byte per started 254-byte block). */
#define LINK_COBS_MAX(n)   ((n) + ((n) / 254u) + 1u)
/* Largest encoded frame including the trailing 0x00 delimiter. */
#define LINK_MAX_ENCODED   (LINK_COBS_MAX(LINK_MAX_RAW) + 1u)

/* header.flags */
#define LINK_FLAG_ACK_REQUESTED 0x01u
#define LINK_FLAG_RESPONSE      0x02u

typedef enum {
    LINK_MSG_HELLO = 0x01,
    LINK_MSG_HELLO_ACK = 0x02,
    LINK_MSG_PING = 0x03,
    LINK_MSG_PONG = 0x04,
    LINK_MSG_SET_BROADCAST = 0x10,
    LINK_MSG_START = 0x11,
    LINK_MSG_STOP = 0x12,
    LINK_MSG_SET_MODE = 0x13,
    LINK_MSG_SET_INPUT = 0x14,
    LINK_MSG_SET_CHAN_MAP = 0x15, /* board-wide LE data channel map (2026-10-24) */
    LINK_MSG_STATUS = 0x20,
    LINK_MSG_GET_STATUS = 0x21,
    LINK_MSG_MONITOR_REPORT = 0x22, /* fw-s31-monitor -> P4: reception quality of one broadcast */
    LINK_MSG_EVENT = 0x30,
    LINK_MSG_OTA_FIRST = 0x40, /* 0x40..0x4F reserved for OTA over UART, unused */
    LINK_MSG_OTA_LAST = 0x4F,
    LINK_MSG_PANEL_REQUEST = 0x50, /* panel -> hub: one control API request line (ADR-0041, 2026-11-03) */
    LINK_MSG_PANEL_ANSWER = 0x51,  /* hub -> panel: one piece of the answer */
    LINK_MSG_PANEL_LEVELS = 0x52,  /* hub -> panel: meters, clip, silent, change counter, pending id, 10 Hz */    LINK_MSG_ACK = 0x7E,
} link_msg_type_t;

typedef struct {
    uint8_t proto_ver;
    uint8_t type;
    uint8_t seq;
    uint8_t flags;
    uint8_t payload_len;
} link_header_t;

/* ------------------------------------------------------------------------------------------ */
/* CRC and COBS                                                                               */
/* ------------------------------------------------------------------------------------------ */

/** CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xorout 0. */
uint16_t link_crc16(const uint8_t *data, size_t len);
uint16_t link_crc16_update(uint16_t crc, const uint8_t *data, size_t len);

/** COBS-encode len bytes (no delimiter appended). Returns encoded length, 0 if cap is too small. */
size_t link_cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

/** COBS-decode (input must not contain the 0x00 delimiter). Returns false on malformed input. */
bool link_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap, size_t *out_len);

/* ------------------------------------------------------------------------------------------ */
/* Frame encoder                                                                              */
/* ------------------------------------------------------------------------------------------ */

/**
 * Build one wire frame: COBS(header|payload|crc) + 0x00.
 * Returns the number of bytes written to out (including the delimiter), 0 on error
 * (payload too long or out too small). LINK_MAX_ENCODED bytes always suffice.
 */
size_t link_encode(uint8_t *out, size_t cap, uint8_t type, uint8_t seq, uint8_t flags, const uint8_t *payload,
                   size_t len);

/* ------------------------------------------------------------------------------------------ */
/* Streaming decoder                                                                          */
/* ------------------------------------------------------------------------------------------ */

typedef struct {
    uint32_t frames_ok;    /* frames delivered to the callback with the current protocol version */
    uint32_t err_cobs;     /* malformed COBS */
    uint32_t err_crc;      /* CRC mismatch */
    uint32_t err_overflow; /* more than LINK_MAX_ENCODED bytes before a delimiter */
    uint32_t err_short;    /* decoded frame shorter than header + CRC */
    uint32_t err_length;   /* header.payload_len disagrees with the frame length, or > LINK_MAX_PAYLOAD */
    uint32_t err_version;  /* frames with a foreign proto_ver (HELLO/HELLO_ACK are still delivered) */
} link_rx_stats_t;

/**
 * Called once per valid frame. payload points into the decoder and is valid only during the call.
 * A frame whose hdr->proto_ver != LINK_PROTO_VERSION is only ever a HELLO or HELLO_ACK, delivered so
 * the application can report the version mismatch (see link_header_version_ok()).
 */
typedef void (*link_frame_cb_t)(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len);

typedef struct {
    uint8_t enc[LINK_MAX_ENCODED]; /* encoded bytes collected until the next 0x00 */
    size_t enc_len;
    bool discarding;               /* overflowed: drop bytes until the next delimiter */
    uint8_t raw[LINK_MAX_RAW];
    link_rx_stats_t stats;
} link_rx_t;

void link_rx_init(link_rx_t *rx);

/** Feed received bytes; the callback runs for each complete valid frame. Resyncs on every 0x00. */
void link_rx_feed(link_rx_t *rx, const uint8_t *data, size_t n, link_frame_cb_t cb, void *ctx);

static inline bool link_header_version_ok(const link_header_t *hdr)
{
    return hdr->proto_ver == LINK_PROTO_VERSION;
}

/* ------------------------------------------------------------------------------------------ */
/* Messages                                                                                   */
/* ------------------------------------------------------------------------------------------ */
/*
 * link_pack_*   return the payload length written to out, or -1 if cap is too small.
 * link_unpack_* return false if the payload is shorter than the message (or inconsistent).
 *               Trailing extra bytes are ignored (fields may only ever be appended).
 *               Strings are fixed-size NUL-padded fields; unpack always NUL-terminates.
 */

#define LINK_FW_VERSION_LEN   24u
#define LINK_PRESET_LEN       8u
#define LINK_BCAST_CODE_LEN   16u
#define LINK_NAME_LEN         33u /* 32 UTF-8 bytes + NUL */
#define LINK_LANG_LEN         4u  /* ISO 639-3 + NUL */
#define LINK_PROGRAM_INFO_LEN 64u
#define LINK_EVENT_TEXT_LEN   64u
#define LINK_MAX_SLOTS        4u
#define LINK_MAX_HEALTH       6u  /* STATUS health entries (a board may carry up to 6 broadcasts) */
#define LINK_TDM_SLOTS        4u  /* SET_BROADCAST.i2s_channel 0..3 with a TDM input */
#define LINK_CHAN_MAP_LEN     5u  /* 37 LE data channels, bit i = channel i */
#define LINK_CHAN_COUNT       37u
#define LINK_CHAN_MAP_MIN_USED 15u /* SET_CHAN_MAP with fewer usable channels answers BAD_ARGS */

typedef struct {
    uint8_t proto_ver;
    char fw_version[LINK_FW_VERSION_LEN];
    uint32_t git_hash;
} link_hello_t;

/* LINK_ROLE_HUB: HELLO_ACK of the hub answering the panel (slot_count 0, bd_addr zero; 2026-11-03). */
typedef enum { LINK_ROLE_A = 0, LINK_ROLE_B = 1, LINK_ROLE_MONITOR = 2, LINK_ROLE_HUB = 3 } link_board_role_t;

typedef struct {
    uint8_t proto_ver;
    uint8_t board_role; /* link_board_role_t */
    uint8_t slot_count;
    uint8_t chip_rev_major;
    uint8_t chip_rev_minor;
    uint8_t bd_addr[6];
    char fw_version[LINK_FW_VERSION_LEN];
    uint32_t git_hash;
} link_hello_ack_t;

typedef struct {
    uint32_t t_ms;
} link_ping_t; /* also PONG (echoed t_ms) */

typedef enum { LINK_I2S_LEFT = 0, LINK_I2S_RIGHT = 1 } link_i2s_channel_t;

typedef struct {
    uint8_t slot;
    uint8_t enabled;
    char preset[LINK_PRESET_LEN]; /* e.g. "24_2_1" */
    uint8_t rtn;                  /* 0 = preset default */
    uint32_t presentation_delay_us;
    uint32_t broadcast_id; /* 24 bits used; 0 = let the transmitter choose/keep its stored one */
    uint8_t encrypted;
    uint8_t broadcast_code[LINK_BCAST_CODE_LEN];
    char name[LINK_NAME_LEN];
    char lang[LINK_LANG_LEN];
    char program_info[LINK_PROGRAM_INFO_LEN];
    int8_t tx_power_dbm;
    uint8_t i2s_channel; /* link_i2s_channel_t; with a TDM input 0..LINK_TDM_SLOTS-1 = the TDM slot */
} link_set_broadcast_t;

typedef struct {
    uint8_t slot_mask;
} link_slot_mask_t; /* START and STOP */

typedef enum { LINK_MODE_NORMAL = 0, LINK_MODE_SHOW = 1 } link_mode_t;

typedef struct {
    uint8_t mode;
} link_set_mode_t;

typedef enum { LINK_INPUT_I2S = 0, LINK_INPUT_TONE = 1, LINK_INPUT_SILENCE = 2 } link_input_source_t;

typedef struct {
    uint8_t source;
} link_set_input_t;

/* SET_CHAN_MAP (P4 -> S31, board-wide): data channel map for periodic advertising and the BIGs.
 * Rules (at least LINK_CHAN_MAP_MIN_USED channels, apply now vs at the next start, RAM only):
 * docs/link-protocol.md. */
#define LINK_CHAN_MAP_NEXT_START 0x01u /* flags: keep the map until the board next starts from idle */

typedef struct {
    uint8_t chan_map[LINK_CHAN_MAP_LEN]; /* bit i (byte i/8, bit i%8) = data channel i usable; bits 37..39 0 */
    uint8_t flags;                       /* LINK_CHAN_MAP_NEXT_START */
} link_set_chan_map_t;

typedef enum { LINK_IN_NO_CLOCK = 0, LINK_IN_LOCKING = 1, LINK_IN_LOCKED = 2 } link_input_state_t;
typedef enum { LINK_SLOT_IDLE = 0, LINK_SLOT_STARTING = 1, LINK_SLOT_ON_AIR = 2, LINK_SLOT_ERROR = 3 } link_slot_state_t;

typedef struct {
    uint8_t state; /* link_slot_state_t */
    uint8_t error_code;
    uint32_t sdu_sent;
    uint32_t sdu_late;
} link_slot_status_t;

/* STATUS health entry flags */
#define LINK_HEALTH_SILENT       0x01u /* RMS under -60 dBFS for the whole window */
#define LINK_HEALTH_DIGITAL_ZERO 0x02u /* only exact zeros in the window */
#define LINK_HEALTH_CLIPPED      0x04u /* a full-scale sample in the window */
#define LINK_HEALTH_NOT_FED      0x08u /* no encoder: the slot sends the silence frame */
#define LINK_HEALTH_SOURCE_NONE  255u  /* health.source: no input feeds the slot */
#define LINK_DBFS_X10_FLOOR      (-1200) /* digital silence */

/* STATUS chan_map_flags */
#define LINK_CHAN_MAP_PENDING 0x01u /* a SET_CHAN_MAP map waits for the next start */

typedef struct {
    uint8_t source;        /* TDM slot 0..3 or I2S channel 0..1 feeding the slot; LINK_HEALTH_SOURCE_NONE */
    uint8_t input_state;   /* link_input_state_t of that input */
    int16_t rms_dbfs_x10;  /* 0.1 dBFS over the window, LINK_DBFS_X10_FLOOR = digital silence */
    int16_t peak_dbfs_x10; /* 0.1 dBFS */
    uint8_t flags;         /* LINK_HEALTH_* */
    uint32_t clips;        /* full-scale samples since the input started */
} link_slot_health_t;

typedef struct {
    uint32_t uptime_ms;
    uint8_t input_state; /* link_input_state_t */
    uint8_t slot_count;  /* <= LINK_MAX_SLOTS; only that many slot entries are on the wire */
    link_slot_status_t slot[LINK_MAX_SLOTS];
    uint32_t ring_level_us;
    int32_t drift_mppm; /* milli-ppm, + = the P4's I2S clock runs faster than the S31 (drift.h ppm_milli) */
    uint32_t slips;
    uint32_t inserts;
    uint8_t cpu_enc_pct;
    uint8_t cpu_other_pct;
    uint32_t heap_internal_free;
    int8_t tx_power_dbm;
    uint32_t i2s_overruns;
    uint16_t resets;
    /* Appended 2026-10-24. An older sender's shorter STATUS unpacks with these all zero. */
    uint8_t chan_map[LINK_CHAN_MAP_LEN];        /* map in use; all zero = not reported */
    uint8_t chan_map_flags;                     /* LINK_CHAN_MAP_PENDING */
    uint8_t chan_map_hci;                       /* HCI status of the last map given to the controller */
    uint16_t level_window_ms;                   /* window of the health level figures */
    uint8_t health_count;                       /* <= LINK_MAX_HEALTH, may exceed slot_count */
    link_slot_health_t health[LINK_MAX_HEALTH]; /* per broadcast slot */
} link_status_t;

typedef enum { LINK_EVT_DEBUG = 0, LINK_EVT_INFO = 1, LINK_EVT_WARN = 2, LINK_EVT_ERROR = 3 } link_event_level_t;

/* EVENT codes shared by the firmwares (docs/link-protocol.md, table "Event codes": level, slot_mask and
 * value of each). 0x8000..0xFFFF are free for one firmware's own debug events. */
typedef enum {
    LINK_EVC_NONE = 0x0000,              /* free text only */
    LINK_EVC_INPUT_LOST = 0x0101,        /* value: ms since the last good input */
    LINK_EVC_INPUT_BACK = 0x0102,        /* value: ms the input was missing */
    LINK_EVC_ENCODER_LATE = 0x0201,      /* value: SDUs late since the last one (max 1 per 10 s per slot) */
    LINK_EVC_BIG_RESTART = 0x0301,       /* value: link_big_restart_reason_t */
    LINK_EVC_BIG_START_FAILED = 0x0302,  /* value: esp_err_t or HCI status */
    LINK_EVC_CHAN_MAP_APPLIED = 0x0401,  /* value: channels used */
    LINK_EVC_CHAN_MAP_FAILED = 0x0402,   /* value: HCI status */
    LINK_EVC_IMAGE_CONFIRMED = 0x0501,   /* value: git_hash of the image */
    LINK_EVC_IMAGE_ROLLED_BACK = 0x0502, /* value: git_hash of the rejected image, 0 = unknown */
    LINK_EVC_PRIVATE_FIRST = 0x8000,
} link_event_code_t;

typedef enum {
    LINK_BIG_RESTART_RELABEL = 1, /* an in-place relabel was not possible: fallback restart */
    LINK_BIG_RESTART_CONTROLLER = 2,
    LINK_BIG_RESTART_SETTINGS = 3,
    LINK_BIG_RESTART_STALL = 4,
} link_big_restart_reason_t;

typedef struct {
    uint8_t level; /* link_event_level_t */
    uint16_t code; /* link_event_code_t */
    char text[LINK_EVENT_TEXT_LEN];
    /* Appended 2026-10-24 (an older sender's EVENT unpacks with both 0). */
    uint8_t slot_mask; /* broadcast slots concerned, bit n = slot n; 0 = the whole board */
    int32_t value;     /* number that goes with the code */
} link_event_t;

/* MONITOR_REPORT (fw-s31-monitor -> P4): counters of the most recent monitoring window of one
 * broadcast. The monitor syncs to one broadcast at a time and rotates; window_ms says how long
 * the counters were accumulated (0 = never synced yet, counters are then 0). */
typedef struct {
    uint32_t broadcast_id;      /* 24 bits used */
    char name[LINK_NAME_LEN];   /* Broadcast_Name, UTF-8, NUL-terminated */
    int8_t rssi_dbm;            /* smoothed RSSI of the advertising / periodic train, 127 = unknown */
    uint32_t window_ms;         /* duration of the counted window */
    uint32_t recv;              /* SDUs received (all BIS of the broadcast) */
    uint32_t lost;              /* SDUs flagged lost by the controller */
    uint32_t err;               /* SDUs flagged possibly erroneous */
    uint16_t sync_losses;       /* PA/BIG sync losses since boot */
    uint8_t bis_count;          /* BIS synced in the window */
} link_monitor_report_t;

typedef enum {
    LINK_ACK_OK = 0,
    LINK_ACK_UNSUPPORTED = 1,
    LINK_ACK_BAD_ARGS = 2,
    LINK_ACK_BUSY = 3,
    LINK_ACK_LOCKED = 4,
} link_ack_result_t;

typedef struct {
    uint8_t acked_seq;
    uint8_t acked_type;
    uint8_t result; /* link_ack_result_t */
} link_ack_t;

/* The panel link (ADR-0041, added 2026-11-03; rules and numbers: docs/link-protocol.md, "The panel link"). Point to
 * point, so no addressing. HELLO, HELLO_ACK (LINK_ROLE_HUB), PING and PONG are the messages above. */
#define LINK_PANEL_REQUEST_HDR    2u   /* id */
#define LINK_PANEL_REQUEST_MAX    (LINK_MAX_PAYLOAD - LINK_PANEL_REQUEST_HDR) /* 238: longest request line */
#define LINK_PANEL_ANSWER_HDR     5u   /* id, piece, flags */
#define LINK_PANEL_ANSWER_MAX     (LINK_MAX_PAYLOAD - LINK_PANEL_ANSWER_HDR)  /* 235: data in one piece */
#define LINK_PANEL_ANSWER_LAST    0x01u /* flags: the answer is complete after this piece */
#define LINK_PANEL_MAX_STREAMS    16u  /* hub streams 1..16: the broadcasts, then the phone streams */
#define LINK_PANEL_MAX_INPUTS     16u  /* USB channels */
#define LINK_PANEL_LEVEL_MAX      120u /* a level code: (dBFS + 60) x 2, 0 = -60 dBFS or below, 120 = 0 dBFS */
#define LINK_PANEL_LEVEL_NONE     255u /* no meter (a stream that is off) */
#define LINK_PANEL_LEVELS_MS      100u  /* the hub sends LEVELS this often */
#define LINK_PANEL_SILENCE_MS     2000u /* hub: no valid frame for this long, GPIO back to input, LEVELS stop */
#define LINK_PANEL_BAD_FRAMES_MAX 20u   /* hub: over this many bad frames in a second, RX off */
#define LINK_PANEL_RX_BYTES_MAX   4096u /* hub: over this many received bytes in a second, RX off */
#define LINK_PANEL_RX_OFF_MS      1000u /* hub: how long RX interrupts stay off */

typedef struct {
    uint16_t id;                            /* the panel's counter, new for every request and retry */
    uint8_t len;                            /* bytes of line, 1..LINK_PANEL_REQUEST_MAX */
    char line[LINK_PANEL_REQUEST_MAX + 1u]; /* a control API request line; unpack NUL-terminates it */
} link_panel_request_t;

typedef struct {
    uint16_t id;         /* the request's id */
    uint16_t piece;      /* 0, 1, 2, ... */
    uint8_t flags;       /* LINK_PANEL_ANSWER_LAST */
    uint8_t len;         /* bytes of data, 0..LINK_PANEL_ANSWER_MAX; 0 only in a LAST piece, by custom */
    const uint8_t *data; /* pack: copied from here. unpack: points into the payload, valid as long as it */
} link_panel_answer_t;

typedef struct {
    uint8_t rms;  /* level code */
    uint8_t peak; /* level code */
} link_panel_level_t;

typedef struct {
    uint32_t change;       /* the control API's change counter */
    uint32_t pending_id;   /* status.pending.id, 0 = nothing pending */
    uint8_t stream_count;  /* <= LINK_PANEL_MAX_STREAMS; only that many entries are on the wire */
    uint8_t input_count;   /* <= LINK_PANEL_MAX_INPUTS */
    uint16_t stream_clip;  /* bit i = stream i + 1's clip light */
    uint16_t stream_silent;
    uint16_t input_clip;   /* bit i = USB channel i + 1's clip light */
    uint16_t input_silent;
    link_panel_level_t stream[LINK_PANEL_MAX_STREAMS];
    link_panel_level_t input[LINK_PANEL_MAX_INPUTS];
} link_panel_levels_t;

/* Payload sizes (fixed messages; STATUS depends on slot_count). */
#define LINK_HELLO_SIZE         (1u + LINK_FW_VERSION_LEN + 4u)
#define LINK_HELLO_ACK_SIZE     (5u + 6u + LINK_FW_VERSION_LEN + 4u)
#define LINK_PING_SIZE          4u
#define LINK_SET_BROADCAST_SIZE (1u + 1u + LINK_PRESET_LEN + 1u + 4u + 4u + 1u + LINK_BCAST_CODE_LEN + LINK_NAME_LEN + \
                                 LINK_LANG_LEN + LINK_PROGRAM_INFO_LEN + 1u + 1u)
#define LINK_SLOT_MASK_SIZE     1u
#define LINK_SET_MODE_SIZE      1u
#define LINK_SET_INPUT_SIZE     1u
#define LINK_SET_CHAN_MAP_SIZE  (LINK_CHAN_MAP_LEN + 1u)
/* STATUS: LINK_STATUS_SIZE is the first layout (the shortest STATUS a decoder accepts); the packer
 * appends LINK_STATUS_EXT_SIZE(health_count) bytes after it. */
#define LINK_STATUS_SIZE(slots) (6u + 10u * (slots) + 29u)
#define LINK_HEALTH_ENTRY_SIZE  11u
#define LINK_STATUS_EXT_SIZE(health) (LINK_CHAN_MAP_LEN + 1u + 1u + 2u + 1u + LINK_HEALTH_ENTRY_SIZE * (health))
#define LINK_STATUS_FULL_SIZE(slots, health) (LINK_STATUS_SIZE(slots) + LINK_STATUS_EXT_SIZE(health))
/* EVENT: LINK_EVENT_SIZE is the first layout (accepted), LINK_EVENT_FULL_SIZE what the packer writes. */
#define LINK_EVENT_SIZE         (1u + 2u + LINK_EVENT_TEXT_LEN)
#define LINK_EVENT_FULL_SIZE    (LINK_EVENT_SIZE + 1u + 4u)
#define LINK_MONITOR_REPORT_SIZE (4u + LINK_NAME_LEN + 1u + 4u + 4u + 4u + 4u + 2u + 1u)
#define LINK_ACK_SIZE           3u
#define LINK_PANEL_LEVELS_SIZE(streams, inputs) (18u + 2u * (streams) + 2u * (inputs))
int link_pack_hello(const link_hello_t *m, uint8_t *out, size_t cap);
bool link_unpack_hello(const uint8_t *p, size_t len, link_hello_t *m);

int link_pack_hello_ack(const link_hello_ack_t *m, uint8_t *out, size_t cap);
bool link_unpack_hello_ack(const uint8_t *p, size_t len, link_hello_ack_t *m);

/* PING and PONG share the payload layout. */
int link_pack_ping(const link_ping_t *m, uint8_t *out, size_t cap);
bool link_unpack_ping(const uint8_t *p, size_t len, link_ping_t *m);

int link_pack_set_broadcast(const link_set_broadcast_t *m, uint8_t *out, size_t cap);
bool link_unpack_set_broadcast(const uint8_t *p, size_t len, link_set_broadcast_t *m);

/* START and STOP share the payload layout. */
int link_pack_slot_mask(const link_slot_mask_t *m, uint8_t *out, size_t cap);
bool link_unpack_slot_mask(const uint8_t *p, size_t len, link_slot_mask_t *m);

int link_pack_set_mode(const link_set_mode_t *m, uint8_t *out, size_t cap);
bool link_unpack_set_mode(const uint8_t *p, size_t len, link_set_mode_t *m);

int link_pack_set_input(const link_set_input_t *m, uint8_t *out, size_t cap);
bool link_unpack_set_input(const uint8_t *p, size_t len, link_set_input_t *m);

int link_pack_set_chan_map(const link_set_chan_map_t *m, uint8_t *out, size_t cap);
bool link_unpack_set_chan_map(const uint8_t *p, size_t len, link_set_chan_map_t *m);

/** Usable channels in a map (bits 0..36; bits above 36 are not counted). */
unsigned link_chan_map_count(const uint8_t map[LINK_CHAN_MAP_LEN]);
/** A map SET_CHAN_MAP accepts: no bit above 36 and at least LINK_CHAN_MAP_MIN_USED channels. */
bool link_chan_map_valid(const uint8_t map[LINK_CHAN_MAP_LEN]);
/** All 37 data channels (the controller default). */
void link_chan_map_all(uint8_t map[LINK_CHAN_MAP_LEN]);

/**
 * Packs m->slot_count slot entries, then the appended fields with m->health_count health entries;
 * fails (-1) if slot_count > LINK_MAX_SLOTS or health_count > LINK_MAX_HEALTH. A cap that holds the
 * first layout but not the appended fields gets the first layout only (callers that sized their buffer
 * with LINK_STATUS_SIZE keep working); size new buffers with
 * LINK_STATUS_FULL_SIZE(LINK_MAX_SLOTS, LINK_MAX_HEALTH).
 * Unpack accepts the first layout alone (appended fields read 0) and rejects a health_count above
 * LINK_MAX_HEALTH or a payload too short for its health entries.
 */
int link_pack_status(const link_status_t *m, uint8_t *out, size_t cap);
bool link_unpack_status(const uint8_t *p, size_t len, link_status_t *m);

/** Writes LINK_EVENT_FULL_SIZE bytes; a cap of LINK_EVENT_SIZE..FULL_SIZE-1 gets the first layout only. */
int link_pack_event(const link_event_t *m, uint8_t *out, size_t cap);
bool link_unpack_event(const uint8_t *p, size_t len, link_event_t *m);

int link_pack_monitor_report(const link_monitor_report_t *m, uint8_t *out, size_t cap);
bool link_unpack_monitor_report(const uint8_t *p, size_t len, link_monitor_report_t *m);

int link_pack_ack(const link_ack_t *m, uint8_t *out, size_t cap);
bool link_unpack_ack(const uint8_t *p, size_t len, link_ack_t *m);

/** Fails (-1) for a len of 0 or above LINK_PANEL_REQUEST_MAX. Unpack rejects an empty line and a NUL inside one. */
int link_pack_panel_request(const link_panel_request_t *m, uint8_t *out, size_t cap);
bool link_unpack_panel_request(const uint8_t *p, size_t len, link_panel_request_t *m);

/** Fails (-1) for a len above LINK_PANEL_ANSWER_MAX. Unpack: m->data points into p, m->len is what p holds. */
int link_pack_panel_answer(const link_panel_answer_t *m, uint8_t *out, size_t cap);
bool link_unpack_panel_answer(const uint8_t *p, size_t len, link_panel_answer_t *m);

/** Fails (-1) for counts above 16. Unpack rejects them and a payload too short for its counts. */
int link_pack_panel_levels(const link_panel_levels_t *m, uint8_t *out, size_t cap);
bool link_unpack_panel_levels(const uint8_t *p, size_t len, link_panel_levels_t *m);

/** Level code of a level in 0.1 dBFS (-183 = -18.3 dBFS), to the nearest 0.5 dB, clamped to 0..LINK_PANEL_LEVEL_MAX. */
uint8_t link_panel_level_from_x10(int dbfs_x10);

/** Human-readable message name ("SET_BROADCAST", ...), "UNKNOWN" otherwise. */
const char *link_msg_name(uint8_t type);

#ifdef __cplusplus
}
#endif
