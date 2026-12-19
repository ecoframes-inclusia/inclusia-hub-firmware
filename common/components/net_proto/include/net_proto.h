/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_proto — wire formats for the P4 multicast streams to phones (study pp.24-35):
 * RTP (RFC 3550, Opus payload per RFC 7587), SDP text (RFC 4566) and SAP announcements
 * (RFC 2974), plus the default multicast plan and address checks (RFC 2365 / RFC 4541).
 *
 * Pure C, no sockets: the ESP-IDF component net_mcast owns the sockets and timing.
 * IPv4 addresses are uint32_t in host order (192.168.50.10 == 0xC0A8320A).
 * Everything on the wire is big-endian (network order).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_ERR_NOSPACE   (-1)
#define NP_ERR_INVALID   (-2)
#define NP_ERR_MALFORMED (-3)

/* ---------------- IPv4 helpers ---------------- */

#define NP_IPV4(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/** Parse dotted-quad "a.b.c.d" (no leading/trailing garbage). */
bool np_ipv4_parse(const char *s, uint32_t *out);

/** Format as dotted quad; returns length or NP_ERR_NOSPACE (needs up to 16 bytes). */
int np_ipv4_format(uint32_t ip, char *out, size_t cap);

/* ---------------- RTP (RFC 3550 / RFC 7587) ---------------- */

#define NP_RTP_HEADER_LEN     12
#define NP_RTP_PT_OPUS        96
#define NP_OPUS_CLOCK_HZ      48000u /* RFC 7587: 48 kHz clock for all Opus modes */
#define NP_OPUS_TS_STEP_20MS  960u

typedef struct {
    bool marker;
    uint8_t payload_type; /* 0..127 */
    uint16_t seq;
    uint32_t timestamp;
    uint32_t ssrc;
} np_rtp_header_t;

/** Write a 12-byte header (V=2, no padding/extension/CSRC). Returns 12 or NP_ERR_*. */
int np_rtp_pack(const np_rtp_header_t *h, uint8_t *out, size_t cap);

/** Parse a header; *payload_off gets the payload offset (CSRCs/extension skipped).
 *  Returns 0 or NP_ERR_MALFORMED. */
int np_rtp_parse(const uint8_t *in, size_t len, np_rtp_header_t *h, size_t *payload_off);

/** Caller-supplied random source (e.g. esp_random). */
typedef uint32_t (*np_rng_fn)(void *ctx);

typedef struct {
    uint8_t payload_type;
    uint32_t ssrc;
    uint16_t next_seq;
    uint32_t next_ts;
    uint32_t ts_step;    /* timestamp increment per packet (960 for 20 ms Opus) */
    bool first;          /* marker bit on the first packet after (re)start */
} np_rtp_stream_t;

/** New stream: random SSRC, random initial sequence number and timestamp (RFC 3550 5.1). */
void np_rtp_stream_init(np_rtp_stream_t *s, uint8_t payload_type, uint32_t ts_step, np_rng_fn rng, void *ctx);

/** Header for the next packet, then advance seq/ts. Returns 12 or NP_ERR_*.
 *  For duplicate sending (study p.33) re-send the same packet bytes; do not call this twice. */
int np_rtp_stream_next(np_rtp_stream_t *s, uint8_t *out, size_t cap);

/** Advance the timestamp without sending (e.g. a dropped frame keeps the clock continuous). */
void np_rtp_stream_skip(np_rtp_stream_t *s, uint32_t packets);

/** Serial-number comparison: true if a is newer than b (RFC 1982 style, 16-bit). */
bool np_rtp_seq_newer(uint16_t a, uint16_t b);

/* ---------------- SDP (RFC 4566) ---------------- */

typedef struct {
    uint32_t session_id;       /* stable per stream (o= sess-id), e.g. 1002 */
    uint32_t session_version;  /* bump when any setting changes */
    uint32_t origin_ip;        /* P4 address (o=) */
    const char *name;          /* s= (UTF-8), e.g. "«Χώρος» EL" */
    const char *info;          /* i= (UTF-8), NULL/"" = omit */
    uint32_t group;            /* c= multicast group */
    uint8_t ttl;               /* c= /ttl, 1 keeps the stream on the local network */
    const char *language;      /* ISO 639-3 ("ell"); written as BCP 47 a=lang; NULL = omit */
    uint16_t port;             /* m= port (even) */
    uint8_t payload_type;      /* 96 */
    uint16_t ptime_ms;         /* 20; 0 = omit */
    /* --- additions (2026-09-29, ADR-0012): session-level venue details, NULL/"" = omit the line --- */
    const char *venue_wifi;    /* a=x-venue-wifi: the audience Wi-Fi name */
    const char *venue_name;    /* a=x-venue-name: the venue name */
    const char *venue_url;     /* a=x-venue-url: the venue's web page (http:// or https://) */
    /* --- addition (2026-09-29, ADR-0014): session-level a=x-direct:<port>, 0 = omit the line --- */
    uint16_t direct_port;      /* the hub's direct-copy port (docs/multicast.md "Direct copies") */
    /* --- addition (2026-09-30, ADR-0015): session-level a=x-presentation:<ms>, 0 = omit the line --- */
    uint16_t presentation_ms;  /* P, 1..NP_PRESENTATION_MAX_MS (docs/multicast.md "Presentation time") */
    /* --- addition (2026-10-02): session-level a=x-title:<title>, NULL/"" = omit the line --- */
    const char *title;         /* the film; must pass np_title_ok (clean it with np_title_clean first) */
    /* --- addition (2026-10-05, ADR-0019): session-level a=x-phone-only, false = omit the line --- */
    bool phone_only;           /* a phone-only stream (5..8): no Auracast broadcast carries it */
    /* --- addition (2026-10-18, ADR-0034): session-level a=x-report:<port>, 0 = omit the line --- */
    uint16_t report_port;      /* the hub takes REPORTs on this UDP port (docs/multicast.md "Reports from the phones") */
    /* --- addition (2026-10-28, ADR-0036): the audio format's channels; 0 = mono, so existing callers write the same
     * bytes --- */
    uint8_t channels;          /* 0 or 1 = mono: a=fmtp sprop-stereo=0 (as before); 2 = stereo: sprop-stereo=1; the
                                  rtpmap stays opus/48000/2 (RFC 7587); above 2 = NP_ERR_INVALID */
    /* --- additions (2026-10-29, docs/multicast.md "The version's role"): session level; 0 / NULL / "" = omit --- */
    uint8_t role;              /* a=x-role:<name>, np_role_t; 0 (unknown) = omit; above NP_ROLE_MAX = NP_ERR_INVALID */
    const char *orig_lang;     /* a=x-orig-lang:<lang3>, the film's original language, ISO 639-3 (3 letters a-z,
                                  else NP_ERR_INVALID) */
} np_sdp_params_t;

/* The version's role (added 2026-10-29): media's audio_roles (tools/media/tracks_rules.json). 0 = unknown: no
 * a=x-role line, or a value the reader does not know. */
typedef enum {
    NP_ROLE_UNKNOWN = 0,
    NP_ROLE_ORIGINAL = 1,      /* the film's own sound */
    NP_ROLE_DUB = 2,           /* dubbed into another language */
    NP_ROLE_AD = 3,            /* audio description: the film's sound with the describer */
    NP_ROLE_HOH = 4,           /* clear dialogue, for the hard of hearing */
    NP_ROLE_KIDS = 5,
    NP_ROLE_EASY = 6,          /* easy language */
    NP_ROLE_COMMENTARY = 7,
    NP_ROLE_SPOKEN = 8,        /* spoken subtitles */
} np_role_t;
#define NP_ROLE_MAX NP_ROLE_SPOKEN

/** "unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary", "spoken"; NULL above NP_ROLE_MAX. */
const char *np_role_name(uint8_t role);

/* Film title (added 2026-10-02): a=x-title:<title>, rules in docs/multicast.md "Film title". */
#define NP_TITLE_MAX 160 /* bytes of UTF-8 */

/** The title as announced, from len bytes (no NUL needed; in NULL = none): ill-formed UTF-8 -> U+FFFD per maximal
 *  subpart; C0/C1 controls, DEL, U+2028/U+2029 -> a space; runs of spaces -> one, none at the start or end; above
 *  NP_TITLE_MAX bytes cut after a whole character with U+2026 added. Writes a NUL-terminated string (cap at least
 *  NP_TITLE_MAX + 1, else NP_ERR_NOSPACE) and returns its length; 0 = no title. */
int np_title_clean(const char *in, size_t len, char *out, size_t cap);

/** Is s (len bytes) a title np_title_clean leaves unchanged (1..NP_TITLE_MAX bytes)? Senders send only these. */
bool np_title_ok(const char *s, size_t len);

/* Presentation time (added 2026-09-30, ADR-0015): P in a=x-presentation:<ms>, rules in docs/multicast.md. */
#define NP_PRESENTATION_MAX_MS 5000u

/* Venue details (added 2026-09-29, ADR-0012): rules in docs/multicast.md "Venue details". */

#define NP_VENUE_WIFI_MAX 32  /* bytes of UTF-8 (an 802.11 SSID) */
#define NP_VENUE_NAME_MAX 64  /* bytes of UTF-8 */
#define NP_VENUE_URL_MAX  128 /* bytes of ASCII */
#define NP_VENUE_WIFI_DEFAULT "Cinema Wi-Fi"
#define NP_VENUE_NAME_DEFAULT "EcoFrames"
#define NP_VENUE_URL_DEFAULT  "http://ecoframes.gr"

typedef enum {
    NP_VENUE_WIFI,
    NP_VENUE_NAME,
    NP_VENUE_URL,
} np_venue_field_t;

/** May s (len bytes, no NUL needed) be sent and shown as this venue field? Wi-Fi and venue name: 1..max
 *  bytes of well-formed UTF-8 without control characters; web page: 1..128 bytes, "http://" or "https://"
 *  (lowercase), a host, only the characters RFC 3986 allows. Same check for senders and receivers. */
bool np_venue_ok(np_venue_field_t field, const char *s, size_t len);

/** BCP 47 tag for an ISO 639-3 code from a small table (ell->el, eng->en ...); NULL if unknown. */
const char *np_lang_bcp47(const char *iso639_3);

/** Write the SDP (CRLF line ends, NUL-terminated). Returns length or NP_ERR_*. */
int np_sdp_build(const np_sdp_params_t *p, char *out, size_t cap);

/* SDP reading (added 2026-09-28): the fields a receiver needs, rules in docs/multicast.md. */

#define NP_SDP_TEXT_MAX 128 /* s= / i= bytes incl. NUL, cut at a UTF-8 character boundary */
#define NP_SDP_LANG_MAX 16
#define NP_SDP_ENC_MAX  16

typedef struct {
    uint64_t session_id;         /* o= sess-id */
    uint64_t session_version;    /* o= sess-version */
    uint32_t origin_ip;          /* o= address (IPv4) */
    char name[NP_SDP_TEXT_MAX];  /* session s=, "" if none */
    char info[NP_SDP_TEXT_MAX];  /* session i=, else the audio section's, "" if none */
    char lang[NP_SDP_LANG_MAX];  /* a=lang (audio section over session), "" if none */
    uint32_t group;              /* c= address (audio section over session) */
    uint8_t ttl;                 /* c= /ttl, 0 if absent */
    uint16_t port;               /* first m=audio ... RTP/AVP: port */
    uint8_t payload_type;        /* ... and its first format */
    char encoding[NP_SDP_ENC_MAX]; /* a=rtpmap for payload_type: "opus", "" if none */
    uint32_t clock_hz;           /* a=rtpmap clock, 0 if none */
    uint8_t channels;            /* a=rtpmap channels (1 if not given), 0 if no rtpmap */
    uint16_t ptime_ms;           /* a=ptime (audio section over session), 0 if none */
    /* --- additions (2026-09-29, ADR-0012): session level only; "" = absent or not valid (np_venue_ok) --- */
    char venue_wifi[NP_VENUE_WIFI_MAX + 1]; /* a=x-venue-wifi: */
    char venue_name[NP_VENUE_NAME_MAX + 1]; /* a=x-venue-name: */
    char venue_url[NP_VENUE_URL_MAX + 1];   /* a=x-venue-url: */
    /* --- addition (2026-09-29, ADR-0014): session level only; 0 = absent or not valid --- */
    uint16_t direct_port;                   /* a=x-direct:<port> */
    /* --- addition (2026-09-30, ADR-0015): session level only; 0 = absent or not valid --- */
    uint16_t presentation_ms;               /* a=x-presentation:<ms>, 1..NP_PRESENTATION_MAX_MS */
    /* --- addition (2026-10-02): session level only, cleaned (np_title_clean); "" = no title --- */
    char title[NP_TITLE_MAX + 1];           /* a=x-title:<title> */
    /* --- addition (2026-10-05, ADR-0019): session level only; false = absent --- */
    bool phone_only;                        /* a=x-phone-only (or a=x-phone-only:<reserved>) */
    /* --- addition (2026-10-18, ADR-0034): session level only; 0 = absent or not valid --- */
    uint16_t report_port;                   /* a=x-report:<port> */
    /* --- addition (2026-10-28, ADR-0036): the audio section only --- */
    bool sprop_stereo;                      /* a=fmtp:<payload_type> ... sprop-stereo=1 (RFC 7587): the sender sends
                                               stereo; false = absent, 0 or not valid. A hint only: each packet's TOC
                                               says mono or stereo (np_opus_channels) */
    /* --- additions (2026-10-29, "The version's role"): session level only --- */
    uint8_t role;                           /* a=x-role:<name>: np_role_t; 0 = absent or a name not known */
    char orig_lang[4];                      /* a=x-orig-lang:<lang3>, ISO 639-3; "" = absent or not valid */
} np_sdp_desc_t;

/** Read an SDP of at most len bytes (no NUL needed). Returns 0, or NP_ERR_MALFORMED (then *out is
 *  zeroed) when v=0 is not first or o=, c=, or an m=audio RTP/AVP section is missing or bad. */
int np_sdp_parse(const char *sdp, size_t len, np_sdp_desc_t *out);

/* ---------------- SAP (RFC 2974) ---------------- */

#define NP_SAP_HEADER_LEN   8
#define NP_SAP_MIME_SDP     "application/sdp"
#define NP_SAP_MAX_LEN      1024 /* RFC 2974 section 6: a SAP packet should not exceed 1 KB (added 2026-09-29) */

typedef struct {
    bool is_delete;            /* T bit: deletion instead of announcement */
    uint16_t msg_id_hash;
    uint32_t origin_ip;
} np_sap_header_t;

/** Message-id hash of an SDP body (never 0, changes whenever the text changes). */
uint16_t np_sap_msg_id_hash(const char *sdp, size_t len);

/** Build a SAP packet: v1, IPv4 origin, no auth/encryption/compression, payload type
 *  "application/sdp\0", then the SDP. Returns bytes written or NP_ERR_*. */
int np_sap_build(const np_sap_header_t *h, const char *sdp, size_t sdp_len, uint8_t *out, size_t cap);

/** Parse a SAP packet (accepts a missing payload-type field). *sdp points into in.
 *  Returns 0 or NP_ERR_MALFORMED (also for IPv6, encrypted or compressed packets). */
int np_sap_parse(const uint8_t *in, size_t len, np_sap_header_t *h, const char **sdp, size_t *sdp_len);

/* ---------------- Multicast plan (study p.25) ---------------- */

#define NP_SAP_GROUP  NP_IPV4(239, 255, 255, 255)
#define NP_SAP_PORT   9875u
#define NP_DEFAULT_STREAM_COUNT 4

typedef struct {
    const char *tag;           /* "INT", "EL", "AD", "KIDS" */
    uint32_t group;
    uint16_t port;
} np_mcast_stream_t;

/** INT 239.255.10.1:5004, EL .2:5006, AD .3:5008, KIDS .4:5010. */
extern const np_mcast_stream_t np_default_streams[NP_DEFAULT_STREAM_COUNT];

/* Phone-only streams 5..8 (added 2026-10-05, ADR-0019; docs/multicast.md "Phone-only streams"): the profile's
 * [phone.1..4] with a zero-filled group.pN. Together with np_default_streams a valid plan of eight. */
#define NP_DEFAULT_PHONE_STREAM_COUNT 4

/** P1 239.255.10.5:5012, P2 .6:5014, P3 .7:5016, P4 .8:5018. */
extern const np_mcast_stream_t np_default_phone_streams[NP_DEFAULT_PHONE_STREAM_COUNT];

typedef enum {
    NP_MCAST_OK = 0,
    NP_MCAST_NOT_MULTICAST,    /* outside 224.0.0.0/4 */
    NP_MCAST_MAC_COLLISION,    /* x.0.0.y / x.128.0.y share the 224.0.0.y MAC (flooded by switches) */
    NP_MCAST_NOT_LOCAL_SCOPE,  /* outside 239.255.0.0/16 (RFC 2365 local scope) */
    NP_MCAST_RESERVED_SAP,     /* 239.255.255.255 is the SAP group */
    NP_MCAST_ODD_PORT,         /* RTP uses even ports */
    NP_MCAST_DUPLICATE,        /* two streams share a group/MAC or a port */
} np_mcast_status_t;

/** Group check: multicast, no 224.0.0.x MAC collision, local scope. */
np_mcast_status_t np_mcast_check_group(uint32_t group);

/** Stream check: np_mcast_check_group + not the SAP group + even port != 0. */
np_mcast_status_t np_mcast_check_stream(uint32_t group, uint16_t port);

/** Whole plan: every stream valid, no shared group MAC, no shared port. */
np_mcast_status_t np_mcast_check_plan(const np_mcast_stream_t *streams, size_t n);

/** Ethernet MAC of a multicast group (01:00:5E + low 23 bits). */
void np_mcast_mac(uint32_t group, uint8_t mac[6]);

const char *np_mcast_status_str(np_mcast_status_t st);

/* ---------------- Direct copies to each phone (added 2026-09-29, ADR-0014) ---------------- */
/* Rules: docs/multicast.md "Direct copies to each phone". */

#define NP_DIRECT_VERSION      1
#define NP_DIRECT_PORT_DEFAULT 5000u
#define NP_DIRECT_PHONE_LEN    48      /* REQUEST / RENEW / STOP: at least this long (padding: no amplification) */
#define NP_DIRECT_HUB_LEN      36      /* COOKIE / ACCEPTED / REFUSED / STOPPED */
#define NP_DIRECT_RENEW_MS     2000u
#define NP_DIRECT_EXPIRY_MS    8000u
#define NP_DIRECT_RETRY_FULL_MS 15000u
#define NP_DIRECT_EPOCH_MS     16000u  /* cookie epoch: valid in its epoch and the next one */
#define NP_DIRECT_MAX_FRAMES   3       /* 20 ms Opus frames per packet */
#define NP_DIRECT_RATE_ALL     500u    /* messages/s from all phones (bucket of 500) */
#define NP_DIRECT_BURST_ALL    500u
#define NP_DIRECT_RATE_SOURCE  5u      /* messages/s from one address (bucket of 10) */
#define NP_DIRECT_BURST_SOURCE 10u
#define NP_DIRECT_BUCKETS      256     /* per-address buckets, by a hash of the address */
#define NP_DIRECT_MAX_STREAMS  16      /* the hub's stream list (8 until 2026-10-07; a table size, not on the wire) */
#define NP_DIRECT_FLAG_ANNOUNCE 0x01u  /* flags bit 0 (added 2026-10-02): phone: send me my stream's SAP
                                          announcements; ACCEPTED: this copy gets them ("Film title") */
/* Caption push (added 2026-10-07, ADR-0026; docs/multicast.md "On direct copies: the caption push"): phone: asked
 * with byte 34 (cc) = the caption session; ACCEPTED: the bits granted, byte 34 the session granted. */
#define NP_DIRECT_FLAG_CC        0x02u /* send me caption session cc's timelines and live cues */
#define NP_DIRECT_FLAG_CC_PIECES 0x04u /* ... and its pieces (until the phone has the list); only with FLAG_CC */
#define NP_DIRECT_FLAG_NO_AUDIO  0x08u /* no RTP on this copy: captions only; only with FLAG_CC */

typedef enum {
    NP_DIRECT_REQUEST = 1,   /* phone -> hub */
    NP_DIRECT_RENEW = 2,
    NP_DIRECT_STOP = 3,
    NP_DIRECT_REPORT = 4,    /* (added 2026-10-18, ADR-0034) phone -> hub, never answered: np_direct_report_* */
    NP_DIRECT_COOKIE = 16,   /* hub -> phone */
    NP_DIRECT_ACCEPTED = 17,
    NP_DIRECT_REFUSED = 18,
    NP_DIRECT_STOPPED = 19,
} np_direct_type_t;

typedef enum {
    NP_DIRECT_CODE_NONE = 0,
    NP_DIRECT_FULL = 1,           /* REFUSED: the cap is reached */
    NP_DIRECT_NOT_LOCAL = 2,      /* REFUSED: not on the hub's own network */
    NP_DIRECT_UNKNOWN_STREAM = 3, /* REFUSED / STOPPED: no such stream (any more) */
    NP_DIRECT_OFF = 4,            /* REFUSED / STOPPED: direct copies are off */
    NP_DIRECT_BAD_VERSION = 5,    /* REFUSED: version not 1 */
    NP_DIRECT_ON_REQUEST = 6,     /* STOPPED: the answer to STOP */
    NP_DIRECT_EXPIRED = 7,        /* STOPPED: no renew for expiry_ms */
    NP_DIRECT_REPLACED = 8,       /* STOPPED: another port of the same address took the copy */
} np_direct_code_t;

typedef struct {
    uint8_t version;     /* NP_DIRECT_VERSION when built; as received when parsed */
    uint8_t type;        /* np_direct_type_t */
    uint8_t code;        /* np_direct_code_t: REFUSED / STOPPED, else 0 */
    uint16_t tag;        /* chosen by the phone, echoed by the hub */
    uint32_t group;      /* the stream: multicast group ... */
    uint16_t port;       /* ... and RTP port */
    uint8_t frames;      /* phone: most frames per packet it takes; ACCEPTED: frames per packet of the copies */
    uint64_t cookie;     /* 0 = none */
    uint32_t ssrc;       /* ACCEPTED */
    uint16_t renew_ms;   /* ACCEPTED */
    uint16_t expiry_ms;  /* ACCEPTED */
    uint16_t retry_ms;   /* REFUSED full */
    /* --- addition (2026-10-02): byte 15, 0 = as before --- */
    uint8_t flags;       /* NP_DIRECT_FLAG_ANNOUNCE, (2026-10-07) _CC, _CC_PIECES, _NO_AUDIO; other bits reserved (0) */
    /* --- addition (2026-10-07, ADR-0026): byte 34, 0 = as before --- */
    uint8_t cc;          /* phone: the caption session asked (1..NP_CAPTION_MAX_SESSIONS); ACCEPTED: granted; 0 = none */
} np_direct_msg_t;

/** Write a message: phone types NP_DIRECT_PHONE_LEN bytes, hub types NP_DIRECT_HUB_LEN, reserved bytes 0.
 *  Returns the length, NP_ERR_INVALID (unknown type) or NP_ERR_NOSPACE. */
int np_direct_build(const np_direct_msg_t *m, uint8_t *out, size_t cap);

/** Read a message (bytes beyond the minimum length are ignored). Returns 0, or NP_ERR_MALFORMED (then *m is
 *  zeroed) for another magic, an unknown type, or fewer bytes than its type needs. Any version is read with
 *  the version-1 layout; the caller checks m->version. */
int np_direct_parse(const uint8_t *in, size_t len, np_direct_msg_t *m);

/** "request", "renew", "stop", "cookie", "accepted", "refused", "stopped"; NULL if unknown. */
const char *np_direct_type_name(uint8_t type);

/** "none", "full", "not_local", "unknown_stream", "off", "version", "on_request", "expired", "replaced";
 *  NULL if unknown. */
const char *np_direct_code_name(uint8_t code);

/** SipHash-2-4 (Aumasson & Bernstein) of n bytes with a 16-byte key, as the 64-bit number of the reference. */
uint64_t np_siphash24(const uint8_t key[16], const uint8_t *m, size_t n);

/** The cookie for a phone address and port in an epoch (hub time in ms / NP_DIRECT_EPOCH_MS): SipHash-2-4 of
 *  ip(4) port(2) epoch(4), big-endian; never 0. */
uint64_t np_direct_cookie(const uint8_t key[16], uint32_t ip, uint16_t port, uint32_t epoch);

/** May a message from src_ip:src_port start a copy? In the hub's subnet (hub_ip/netmask), not the subnet's own
 *  or broadcast address (masks up to /30), not the hub, not 0.0.0.0, 127/8 or multicast, port not 0. */
bool np_direct_source_ok(uint32_t src_ip, uint16_t src_port, uint32_t hub_ip, uint32_t netmask);

/** Combine n (1..NP_DIRECT_MAX_FRAMES) single-frame Opus packets (TOC code 0, the same configuration and
 *  stereo bit, each 1..1276 bytes, at most 120 ms in all) into one packet without re-encoding (RFC 6716 3.2):
 *  n 1 = a copy, 2 equal lengths = code 1, else code 3 (CBR when all equal, else VBR). Returns the length,
 *  NP_ERR_INVALID (the frames cannot be combined: send them one by one) or NP_ERR_NOSPACE. */
int np_opus_combine(const uint8_t *const frames[], const uint16_t lens[], size_t n, uint8_t *out, size_t cap);

/* Reports from the phones (added 2026-10-18, ADR-0034; docs/multicast.md "Reports from the phones"): every playing
 * phone sends a REPORT (type 4) to the hub's a=x-report port every 10 s and once when it stops; the hub never
 * answers one. Anonymous: a random id per show, no device id, nothing about the person. */

#define NP_DIRECT_REPORT_LEN        64      /* a REPORT: at least this long (later versions add at the end) */
#define NP_DIRECT_REPORT_VERSION    1       /* byte 16 */
#define NP_DIRECT_REPORT_MS         10000u  /* one REPORT per this while playing */
#define NP_DIRECT_REPORT_GAP_MS     2000u   /* an extra REPORT (path change, stop) never sooner after the last one */
#define NP_DIRECT_REPORT_SILENT_MS  25000u  /* the hub: no REPORT for this long = the phone stopped reporting */
#define NP_DIRECT_REPORT_FORGET_MS  600000u /* the hub: a phone's entry leaves RAM this long after its last REPORT */
#define NP_DIRECT_REPORT_ID_IDLE_MS 1200000u /* the app: a new show id after this long without playing */
#define NP_DIRECT_REPORT_APP_MAX    15      /* bytes of the app version (printable ASCII) */

/* REPORT flags (byte 21) */
#define NP_DIRECT_REPORT_F_CAPTIONS   0x01u /* captions shown */
#define NP_DIRECT_REPORT_F_READ_ALOUD 0x02u /* captions read aloud (the phone's voice) */
#define NP_DIRECT_REPORT_F_LAST       0x04u /* the phone stopped playing: its last REPORT of this stream */
#define NP_DIRECT_REPORT_F_SCREEN_OFF 0x08u /* the screen is off (locked) */
#define NP_DIRECT_REPORT_F_MONO       0x10u /* (added 2026-10-28, ADR-0036) the app's Mono switch is on: it plays L + R
                                               at -6 dB on both sides */

/* Report version 2 (added 2026-10-28, ADR-0036 and the need to report the Wi-Fi band): two bytes at the end, after the 64. */
#define NP_DIRECT_REPORT_VERSION_2  2       /* byte 16 of a version-2 REPORT */
#define NP_DIRECT_REPORT_LEN_V2     66      /* a version-2 REPORT: the 64 bytes, channels (64), wifi_band (65) */

typedef enum { /* byte 65 (version 2): the band of the phone's Wi-Fi connection */
    NP_WIFI_BAND_UNKNOWN = 0,          /* not said (version 1), not on Wi-Fi, or the phone cannot tell */
    NP_WIFI_BAND_2G4 = 1,              /* 2.4 GHz */
    NP_WIFI_BAND_5G = 2,               /* 5 GHz */
    NP_WIFI_BAND_6G = 3,               /* 6 GHz */
} np_wifi_band_t;

typedef enum { /* byte 17, the same numbers as the listener core's lsn_path_t */
    NP_DIRECT_PATH_NONE = 0,
    NP_DIRECT_PATH_MULTICAST = 1,
    NP_DIRECT_PATH_DIRECT = 2,
} np_direct_path_t;

/* Byte 18, why the phone plays what it plays: 0 = none (it plays the direct copy), 1..8 = the hub's last REFUSED /
 * STOPPED code (np_direct_code_t), 16.. = the phone's own reasons below. */
typedef enum {
    NP_DIRECT_REASON_NO_OFFER = 16,    /* the stream's SDP has no a=x-direct (an older hub, or copies off) */
    NP_DIRECT_REASON_APP_OFF = 17,     /* the app does not ask (its switch, e.g. a bench build) */
    NP_DIRECT_REASON_ASKING = 18,      /* REQUEST sent, no ACCEPTED yet */
    NP_DIRECT_REASON_NOT_ARRIVING = 19, /* ACCEPTED, but no copy in the last second: the multicast plays */
    NP_DIRECT_REASON_NO_ANSWER = 20,   /* the hub does not answer: multicast, asking again every 5 s */
} np_direct_reason_t;

typedef enum { /* byte 19, the same numbers as lsn_pres_state_t */
    NP_DIRECT_TIMING_OFF = 0,          /* no presentation time */
    NP_DIRECT_TIMING_ON_TIME = 1,
    NP_DIRECT_TIMING_LATE_WIFI = 2,
    NP_DIRECT_TIMING_LATE_OUTPUT = 3,
    NP_DIRECT_TIMING_MEASURING = 4,    /* the output latency is not measured yet */
    NP_DIRECT_TIMING_EARLY = 5,        /* P beyond what the phone holds: plays early */
} np_direct_timing_t;

typedef enum { /* byte 20 */
    NP_DIRECT_CLOCK_UNKNOWN = 0,       /* not measured yet (the first 10 s of a stream) */
    NP_DIRECT_CLOCK_OK = 1,            /* the hub's clock is followed */
    NP_DIRECT_CLOCK_OFF = 2,           /* beyond what the phone follows (lsn sender_clock_bad) */
} np_direct_clock_t;

#define NP_DIRECT_REPORT_PPM_UNKNOWN INT16_MIN /* clock_ppm10 not measured */

typedef struct np_direct_report_s {
    uint8_t version;        /* byte 3: NP_DIRECT_VERSION when built; as received when parsed */
    uint16_t tag;           /* the REPORT's number for this show id: 1, 2, ... (wraps, never 0) */
    uint32_t group;         /* the stream: its multicast group ... */
    uint16_t port;          /* ... and RTP port, as a REQUEST names it */
    uint8_t frames;         /* the copy's frames per packet as ACCEPTED; 0 on the multicast */
    uint8_t report_version; /* NP_DIRECT_REPORT_VERSION when built; as received (1 or more) when parsed */
    uint8_t path;           /* np_direct_path_t */
    uint8_t reason;         /* np_direct_code_t 1..8, np_direct_reason_t, or 0 */
    uint8_t timing;         /* np_direct_timing_t */
    uint8_t clock;          /* np_direct_clock_t */
    uint8_t flags;          /* NP_DIRECT_REPORT_F_* */
    uint16_t window_ms;     /* the counts below are for this long, up to now (since the previous REPORT) */
    uint32_t show_id;       /* random per show, never 0 (not a device id) */
    uint32_t sdp_id;        /* the stream's SDP o= session id (its low 32 bits) */
    uint16_t received;      /* in the window: distinct packets that arrived, late ones included */
    uint16_t lost;          /* ... never arrived (by sequence number) */
    uint16_t concealed;     /* ... 20 ms frames played by loss concealment */
    uint16_t late;          /* ... arrived after their playout time (dropped) */
    int16_t behind_ms;      /* now: how much later than the presentation time it plays; - = earlier; 0 = on time
                               or no presentation time */
    int16_t output_ms;      /* now: the audio output latency the phone corrects for; -1 = not measured */
    uint16_t delay_ms;      /* now: the playout delay in use */
    int16_t clock_ppm10;    /* now: the hub's clock against the phone's, 0.1 ppm; NP_DIRECT_REPORT_PPM_UNKNOWN */
    char app[NP_DIRECT_REPORT_APP_MAX + 1]; /* the app's version, e.g. "1.14.0+52"; NUL-terminated */
    /* --- additions (2026-10-28, ADR-0036): version 2 only (built with report_version 2; parsed as 0 from a version-1
     * REPORT or one shorter than NP_DIRECT_REPORT_LEN_V2) --- */
    uint8_t channels;       /* byte 64: what the packets it decodes now carry: 1 mono, 2 stereo (their TOC); 0 = not
                               known yet. The Mono switch is flag NP_DIRECT_REPORT_F_MONO */
    uint8_t wifi_band;      /* byte 65: np_wifi_band_t (np_wifi_band_of_mhz of the phone's Wi-Fi frequency) */
} np_direct_report_t;

/** Write a REPORT (NP_DIRECT_REPORT_LEN bytes, version and report_version set, reserved bytes 0). Returns the length,
 *  NP_ERR_INVALID (show_id 0, path above 2, app not 0..NP_DIRECT_REPORT_APP_MAX bytes of printable ASCII) or
 *  NP_ERR_NOSPACE. (Added 2026-10-28) r->report_version 0 or 1 writes version 1 as before (channels and wifi_band not
 *  sent); NP_DIRECT_REPORT_VERSION_2 writes NP_DIRECT_REPORT_LEN_V2 bytes with them (NP_ERR_INVALID for channels above
 *  2 or wifi_band above NP_WIFI_BAND_6G); above 2 is NP_ERR_INVALID. */
int np_direct_report_build(const np_direct_report_t *r, uint8_t *out, size_t cap);

/** Read a REPORT (bytes beyond NP_DIRECT_REPORT_LEN are ignored). Returns 0, or NP_ERR_MALFORMED (then *r is zeroed)
 *  for another magic, a type other than 4, fewer than NP_DIRECT_REPORT_LEN bytes, report_version 0 or show_id 0.
 *  The app version ends at its first NUL (at most NP_DIRECT_REPORT_APP_MAX bytes); a byte outside 0x20..0x7E reads
 *  as '?'. Any version is read with the version-1 layout; the caller checks r->version. (Added 2026-10-28) With
 *  report_version 2 or more and at least NP_DIRECT_REPORT_LEN_V2 bytes, channels and wifi_band are read too (as they
 *  are: unknown values stay); bytes beyond those are ignored. */
int np_direct_report_parse(const uint8_t *in, size_t len, np_direct_report_t *r);

/** "none", the np_direct_code_name() names for 1..8, "no_offer", "app_off", "asking", "not_arriving",
 *  "no_answer"; NULL if unknown. */
const char *np_direct_reason_name(uint8_t reason);

/** "none", "multicast", "direct"; NULL if unknown. */
const char *np_direct_path_name(uint8_t path);

/** "off", "on_time", "late_wifi", "late_output", "measuring", "early"; NULL if unknown. */
const char *np_direct_timing_name(uint8_t timing);

/** "unknown", "ok", "off"; NULL if unknown. */
const char *np_direct_clock_name(uint8_t clock);

/** A REPORT that passed the hub's checks (np_direct_hub_rx): stream = its index in the hub's stream list, -1 for a
 *  group and port the hub does not send; has_copy = the sender's address and port have a direct copy. The source
 *  address is not passed on: the hub keeps no address with a report. */
typedef void (*np_direct_report_fn)(void *ctx, const np_direct_report_t *r, int stream, bool has_copy, uint32_t now_ms);

/* The hub's side (np_direct_hub_*): the checks in docs/multicast.md "What the hub checks". Single-threaded:
 * the caller serialises every call. Times are the hub's ms clock (may wrap). */

typedef struct {
    uint32_t ip;         /* host order; 0 = a free slot */
    uint16_t port;
    uint8_t stream;      /* index into the hub's stream list */
    uint8_t frames;      /* frames per packet of this copy (1..NP_DIRECT_MAX_FRAMES) */
    uint16_t tag;        /* of the last message */
    uint64_t cookie;     /* the cookie this copy was accepted with */
    uint32_t start_ms;
    uint32_t last_ms;    /* last REQUEST / RENEW */
    /* --- addition (2026-10-02) --- */
    uint8_t flags;       /* the phone's NP_DIRECT_FLAG_ANNOUNCE as in its last REQUEST / RENEW */
    /* --- addition (2026-10-07, ADR-0026) --- */
    uint8_t cc_flags;    /* the phone's NP_DIRECT_FLAG_CC, _CC_PIECES, _NO_AUDIO as in its last REQUEST / RENEW */
    uint8_t cc;          /* the caption session asked with NP_DIRECT_FLAG_CC, else 0 */
} np_direct_sub_t;

typedef struct {
    uint32_t group;
    uint16_t port;
    uint32_t ssrc[NP_DIRECT_MAX_FRAMES]; /* SSRC of the copies per frames per packet ([0]: the multicast's) */
} np_direct_stream_t;

typedef struct {
    uint32_t rx;               /* messages received */
    uint32_t rate_limited;
    uint32_t malformed;
    uint32_t refused_version;
    uint32_t refused_off;
    uint32_t refused_not_local;
    uint32_t refused_unknown;
    uint32_t refused_full;
    uint32_t bad_cookie;       /* STOP with a cookie that is not valid */
    uint32_t cookies;
    uint32_t accepted;         /* new copies */
    uint32_t renewed;
    uint32_t switched;         /* a copy moved to another stream or frames */
    uint32_t replaced;
    uint32_t stopped;          /* on STOP */
    uint32_t expired;
    uint32_t stream_gone;
    uint32_t turned_off;
    uint16_t copies;           /* now */
    uint16_t peak;             /* most at once since start */
    uint16_t per_stream[NP_DIRECT_MAX_STREAMS];
    /* --- addition (2026-10-18, ADR-0034): REPORTs, only with np_direct_hub_t.report set --- */
    uint32_t reports;          /* REPORTs handed to the report callback */
    uint32_t reports_dropped;  /* REPORTs not handed on: version not 1, or the source not on the hub's network */
} np_direct_counters_t;

/** Sends one hub message to ip:port (the caller's socket). */
typedef void (*np_direct_send_fn)(void *ctx, uint32_t ip, uint16_t port, const uint8_t *msg, size_t len);

typedef struct {
    np_direct_sub_t *subs;     /* the table, cap slots */
    uint16_t cap;
    uint16_t max_copies;       /* the cap setting (<= cap) */
    uint8_t per_address;       /* copies per phone address (1) */
    uint8_t frames_max;        /* 1..NP_DIRECT_MAX_FRAMES */
    bool on;
    uint8_t key[16];
    uint32_t hub_ip, netmask;
    np_direct_stream_t streams[NP_DIRECT_MAX_STREAMS];
    uint8_t n_streams;
    uint32_t all_tokens;       /* rate limits in milli-messages */
    uint32_t all_ms;
    struct {
        uint32_t tokens;
        uint32_t ms;
    } bucket[NP_DIRECT_BUCKETS];
    bool clock_started;
    np_direct_counters_t cnt;
    np_direct_send_fn send;
    void *send_ctx;
    /* --- addition (2026-09-30): the per-address rate limit as a setting; 0 = NP_DIRECT_RATE_SOURCE /
     * NP_DIRECT_BURST_SOURCE (shows). Only a bench build with many copies per address raises them. --- */
    uint16_t rate_source;      /* messages/s from one address */
    uint16_t burst_source;     /* ... and its bucket (messages) */
    /* --- addition (2026-10-02, "Film title"): false (np_direct_hub_init) = NP_DIRECT_FLAG_ANNOUNCE is never
     * echoed in ACCEPTED and np_direct_hub_announce does nothing: the hub as before. --- */
    bool announce;             /* the hub sends the copies that ask their stream's SAP announcements */
    /* --- addition (2026-10-07, ADR-0026, "the caption push"): 0 (np_direct_hub_init) = no caption bit is ever
     * granted and np_direct_hub_captions does nothing: the hub as before. --- */
    uint8_t cc_mask;           /* bit c-1: caption session c exists and is pushed to the copies that ask */
    /* --- addition (2026-10-18, ADR-0034, "Reports from the phones"): NULL (np_direct_hub_init) = a REPORT counts as
     * malformed and gets no answer: the hub as before. --- */
    np_direct_report_fn report; /* each REPORT that passes the checks */
    void *report_ctx;
} np_direct_hub_t;

/** Set up with a caller-owned table of cap slots and a random key; on, max_copies = cap, per_address 1,
 *  frames_max 1, rate_source / burst_source 0 (5 messages/s per address, bursts of 10), no streams, no address
 *  (every source refused as not local until np_direct_hub_set_net). */
void np_direct_hub_init(np_direct_hub_t *h, np_direct_sub_t *subs, uint16_t cap, const uint8_t key[16],
                        np_direct_send_fn send, void *ctx);

/** The hub's address and netmask (host order). Copies already running stay. */
void np_direct_hub_set_net(np_direct_hub_t *h, uint32_t hub_ip, uint32_t netmask);

/** The streams the hub sends (n <= NP_DIRECT_MAX_STREAMS). Copies of a stream that is gone (group and port)
 *  stop with STOPPED unknown_stream; the others follow their stream's new index. */
void np_direct_hub_set_streams(np_direct_hub_t *h, const np_direct_stream_t *streams, uint8_t n);

/** Off: every copy stops (STOPPED off) and every message gets REFUSED off. */
void np_direct_hub_set_on(np_direct_hub_t *h, bool on);

/** One message from src_ip:src_port at now_ms; answers through the send callback. */
void np_direct_hub_rx(np_direct_hub_t *h, const uint8_t *in, size_t len, uint32_t src_ip, uint16_t src_port,
                      uint32_t now_ms);

/** Stop the copies without a REQUEST / RENEW for NP_DIRECT_EXPIRY_MS (STOPPED expired). */
void np_direct_hub_tick(np_direct_hub_t *h, uint32_t now_ms);

/** One announcement due: send stream's SAP packet to ip:port from the direct port (added 2026-10-02). */
typedef void (*np_direct_announce_fn)(void *ctx, uint32_t ip, uint16_t port, uint8_t stream);

/** The copies whose turn it is in this cycle (table slots cycle mod period, + period, ...) and that asked for
 *  announcements (NP_DIRECT_FLAG_ANNOUNCE): fn for each; only while on and announce. Called once per cycle with
 *  period cycles per SAP period, every copy gets one announcement per SAP period. Returns how many. */
unsigned np_direct_hub_announce(const np_direct_hub_t *h, uint32_t cycle, uint32_t period, np_direct_announce_fn fn,
                                void *ctx);

/** One caption push due to the copy in table slot `slot` at ip:port (added 2026-10-07, ADR-0026). */
typedef void (*np_direct_cc_fn)(void *ctx, uint32_t ip, uint16_t port, uint16_t slot);

/** The copies granted caption session `session` (asked with NP_DIRECT_FLAG_CC and cc, the session in cc_mask) whose
 *  asked flags hold every bit of `need` (NP_DIRECT_FLAG_CC: timelines and live cues; | NP_DIRECT_FLAG_CC_PIECES:
 *  pieces): fn for each, in table order; only while on. Returns how many. */
unsigned np_direct_hub_captions(const np_direct_hub_t *h, uint8_t session, uint8_t need, np_direct_cc_fn fn,
                                void *ctx);

/** Does the hub send RTP to this copy? False only for a copy granted NP_DIRECT_FLAG_NO_AUDIO (captions only). */
bool np_direct_hub_copy_audio(const np_direct_hub_t *h, const np_direct_sub_t *sub);

/* ---------------- Laptop-encoded streams (added 2026-10-06, ADR-0023) ---------------- */
/* The show laptop sends already-encoded Opus frames of the phone streams to the hub over Ethernet (one unicast UDP
 * port on the hub); the hub wraps them in its own RTP streams and sends them like its own (SAP, P, double send,
 * direct copies, live renames). Rules: docs/multicast.md "Laptop-encoded streams". */

#define NP_ERR_TAG (-4)                 /* np_laptop_parse: the tag does not match the key (added 2026-10-06) */

#define NP_LAPTOP_VERSION        1
#define NP_LAPTOP_PORT_DEFAULT   5100u  /* the hub's laptop input port (UDP) */
#define NP_LAPTOP_MAX_STREAMS    16     /* stream numbers 1..16 on the wire (the hub has 8 today) */
#define NP_LAPTOP_TAG_LEN        8      /* SipHash-2-4 of the message before it, big-endian */
#define NP_LAPTOP_AUDIO_HDR      32     /* AUDIO: header, then the Opus packet, then the tag */
#define NP_LAPTOP_AUDIO_MIN      (NP_LAPTOP_AUDIO_HDR + 1 + NP_LAPTOP_TAG_LEN)
#define NP_LAPTOP_PAYLOAD_MAX    1275   /* one Opus frame (RFC 6716 3.2.1) */
#define NP_LAPTOP_MSG_LEN        68     /* HELLO, BYE and STATUS: all the same length (no amplification) */
#define NP_LAPTOP_NAME_MAX       32     /* HELLO / BYE: the sender's name, UTF-8, NUL-padded */
#define NP_LAPTOP_FRAME          960    /* samples of one 20 ms frame at 48 kHz */
#define NP_LAPTOP_LOOKAHEAD_MAX  960    /* encoder lookahead in samples */
#define NP_LAPTOP_HELLO_MS       1000u  /* the laptop sends HELLO this often */
#define NP_LAPTOP_GONE_MS        3000u  /* the hub forgets a laptop after this long without a valid message */
#define NP_LAPTOP_TIMEOUT_MS     200u   /* default: a stream without on-time packets for this long is missing */
#define NP_LAPTOP_CODEC_OPUS     1      /* one Opus frame of 20 ms, mono, 48 kHz RTP clock (RFC 7587) */
#define NP_LAPTOP_CODEC_OPUS_STEREO 2   /* (added 2026-10-28, ADR-0036) AUDIO: one Opus frame of 20 ms, stereo (TOC s bit
                                           1); HELLO: the laptop sends its stereo streams as codec 2 (a hub that does
                                           not take them answers bad_codec: the laptop then says codec 1, all mono) */
#define NP_LAPTOP_FLAG_STANDBY   0x01u  /* HELLO: the laptop can also send streams the hub encodes (overload
                                           hand-off); STATUS: the hub takes them when its encoder is overloaded */

typedef enum {
    NP_LAPTOP_AUDIO = 1,     /* laptop -> hub: one encoded frame of one stream */
    NP_LAPTOP_HELLO = 2,     /* laptop -> hub: every NP_LAPTOP_HELLO_MS; the hub answers STATUS */
    NP_LAPTOP_BYE = 3,       /* laptop -> hub: it stops on purpose; the hub answers STATUS */
    NP_LAPTOP_STATUS = 16,   /* hub -> laptop: the capability and every stream's source and health */
} np_laptop_type_t;

typedef enum {
    NP_LAPTOP_CODE_OK = 0,
    NP_LAPTOP_CODE_OFF = 1,         /* the hub's laptop input is off: it encodes every stream itself */
    NP_LAPTOP_CODE_BAD_KEY = 2,     /* the HELLO's tag did not match: fetch the key again (sent without a tag) */
    NP_LAPTOP_CODE_BAD_CODEC = 3,   /* codec or lookahead not taken */
    NP_LAPTOP_CODE_BAD_VERSION = 4, /* the HELLO's version is not 1 (sent with the version-1 layout) */
} np_laptop_code_t;

typedef enum {                      /* STATUS: where each stream's packets come from */
    NP_LAPTOP_SRC_OFF = 0,          /* not sent (no such stream, disabled, paused) */
    NP_LAPTOP_SRC_HUB = 1,          /* the hub encodes it */
    NP_LAPTOP_SRC_LAPTOP = 2,       /* the laptop's packets are sent */
    NP_LAPTOP_SRC_NONE = 3,         /* announced, but quiet: it should come from the laptop and nothing usable came */
    NP_LAPTOP_SRC_ENCODER = 4,      /* (added 2026-10-25, ADR-0035) the encoder card's frames are sent. Status only
                                       (net_mcast stats, control API): a STATUS to the laptop says NP_LAPTOP_SRC_HUB for
                                       it (the hub sends it without the laptop), so the laptop wire keeps values 0..3 */
} np_laptop_source_t;

typedef enum {                      /* STATUS: how a stream is doing */
    NP_LAPTOP_HEALTH_OK = 0,
    NP_LAPTOP_HEALTH_WAITING = 1,   /* no laptop packets yet (or the laptop said BYE) */
    NP_LAPTOP_HEALTH_LATE = 2,      /* laptop packets arrived after their send time in the last second */
    NP_LAPTOP_HEALTH_MISSING = 3,   /* no usable laptop packet for the timeout */
    NP_LAPTOP_HEALTH_UNMAPPED = 4,  /* the hub cannot place the laptop's positions (no USB stream for its epoch) */
    NP_LAPTOP_HEALTH_OVERLOAD = 5,  /* the hub's encoder missed its deadline (alarm; or handed to the laptop) */
} np_laptop_health_t;

typedef struct {
    uint8_t version;        /* NP_LAPTOP_VERSION when built; as received when parsed */
    uint8_t type;           /* np_laptop_type_t */
    /* AUDIO */
    uint8_t stream;         /* 1..NP_LAPTOP_MAX_STREAMS: the hub's stream number */
    uint8_t codec;          /* NP_LAPTOP_CODEC_OPUS (AUDIO, HELLO, BYE) */
    uint32_t epoch;         /* the laptop's card stream (not 0); STATUS: the HELLO's, echoed */
    uint64_t position;      /* AUDIO: the frame's first input sample, frames since the card stream started;
                               HELLO / BYE: the next position the laptop writes */
    uint32_t seq;           /* AUDIO: frames of this stream, +1 per frame */
    uint16_t lookahead;     /* AUDIO, HELLO: the encoder's lookahead in samples (OPUS_GET_LOOKAHEAD) */
    const uint8_t *payload; /* AUDIO: one Opus frame of 20 ms, mono, code 0 (parse: points into the input) */
    uint16_t payload_len;   /* 1..NP_LAPTOP_PAYLOAD_MAX */
    /* HELLO / BYE */
    uint8_t flags;          /* NP_LAPTOP_FLAG_STANDBY; STATUS: the same bit as the hub takes it */
    uint32_t streams;       /* HELLO: bit s-1 = the laptop sends stream s */
    char name[NP_LAPTOP_NAME_MAX + 1]; /* HELLO / BYE: the sender, e.g. "Inclusia Player 0.29.0" */
    /* STATUS */
    uint8_t code;           /* np_laptop_code_t */
    uint8_t hub_encode_max; /* K: the hub encodes the first K streams itself */
    uint32_t offset_us;     /* the hub's send offset O: laptop packets leave so that theirs is this (P = T - O) */
    uint32_t want;          /* bit s-1: the hub sends stream s from the laptop's packets (it needs them) */
    uint32_t standby;       /* bit s-1: the hub encodes s and takes the laptop's packets on overload */
    uint16_t timeout_ms;    /* the hub's timeout for a missing stream */
    uint8_t streams_max;    /* streams the hub can send (8 today) */
    uint8_t capacity;       /* streams the hub could encode itself now with margin (its live measure; 0 = not
                               measured): the laptop may offer to take the streams above it (standby) */
    uint8_t source[NP_LAPTOP_MAX_STREAMS]; /* np_laptop_source_t per stream 1..16 */
    uint8_t health[NP_LAPTOP_MAX_STREAMS]; /* np_laptop_health_t per stream 1..16 */
    /* parse only */
    bool authentic;         /* the tag matched the key (always true for a parse that returns 0, except the untagged
                               STATUS of code bad_key) */
} np_laptop_msg_t;

/** Write a message with its tag (key: 16 bytes). AUDIO is NP_LAPTOP_AUDIO_HDR + payload_len + NP_LAPTOP_TAG_LEN bytes,
 *  the others NP_LAPTOP_MSG_LEN; reserved bytes 0. A STATUS of code bad_key is written without a tag (8 zero bytes;
 *  key may be NULL). Returns the length, NP_ERR_INVALID (unknown type, stream 0 or above 16, epoch 0 in AUDIO /
 *  HELLO / BYE, payload length 0 or above 1275, lookahead above 960, a name over 32 bytes) or NP_ERR_NOSPACE. */
int np_laptop_build(const np_laptop_msg_t *m, const uint8_t key[16], uint8_t *out, size_t cap);

/** Read a message and check its tag with key. Returns 0; NP_ERR_MALFORMED (*m zeroed) for another magic, an unknown
 *  type, a wrong length (AUDIO: exactly NP_LAPTOP_AUDIO_HDR + payload_len + NP_LAPTOP_TAG_LEN; the others at least
 *  NP_LAPTOP_MSG_LEN), stream 0 or above 16, epoch 0, a payload that is not one 20 ms mono Opus frame (TOC code 0);
 *  or NP_ERR_TAG (*m zeroed) when the tag does not match. A STATUS of code bad_key is read without its tag
 *  (authentic false). Any version is read with the version-1 layout; the caller checks m->version. */
int np_laptop_parse(const uint8_t *in, size_t len, const uint8_t key[16], np_laptop_msg_t *m);

/** Samples at 48 kHz of an Opus packet's frames from its TOC byte (RFC 6716 3.1) when it is one mono frame (code 0, s
 *  bit 0): 120..2880; 0 for anything else. */
uint32_t np_opus_frame_samples(const uint8_t *pkt, size_t len);

/** "audio", "hello", "bye", "status"; NULL if unknown. */
const char *np_laptop_type_name(uint8_t type);
/** "ok", "off", "bad_key", "bad_codec", "version"; NULL if unknown. */
const char *np_laptop_code_name(uint8_t code);
/** "off", "hub", "laptop", "none", "encoder" (added 2026-10-25); NULL if unknown. */
const char *np_laptop_source_name(uint8_t source);
/** "ok", "waiting", "late", "missing", "unmapped", "overload"; NULL if unknown. */
const char *np_laptop_health_name(uint8_t health);

/* ---------------- Film audio plan (added 2026-10-07, ADR-0025) ---------------- */
/* Sixteen streams, the quality steps and the airtime guard. Rules: docs/multicast.md "Film audio plan: sixteen streams,
 * quality steps, airtime guard". */

#define NP_MAX_STREAMS       16      /* stream numbers 1..16: broadcasts 1..4, phone-only 5..16 (= NP_LAPTOP_MAX_STREAMS) */
#define NP_SESSION_ID_BASE   1000u   /* stream s announces o= session id NP_SESSION_ID_BASE + s (1001..1016) */

/* Phone-only streams 5..16 = the profile's [phone.1..12] with a zero-filled group.pN. The first four are
 * np_default_phone_streams; with np_default_streams a valid plan of sixteen. */
#define NP_DEFAULT_PHONE_STREAM_COUNT_ALL 12

/** P1 239.255.10.5:5012 .. P4 .8:5018 (as np_default_phone_streams), P5 .9:5020 .. P12 .16:5034. */
extern const np_mcast_stream_t np_default_phone_streams_all[NP_DEFAULT_PHONE_STREAM_COUNT_ALL];

/* The quality steps: Opus CBR kbit/s of the phone streams, complexity and frame size unchanged. */
#define NP_QUALITY_AUTO        0     /* [multicast] quality = auto: the table by the streams the hub encodes */
#define NP_QUALITY_KBPS_HIGH   128   /* 0..NP_QUALITY_HIGH_MAX streams encoded by the hub */
#define NP_QUALITY_KBPS_MID    96    /* up to NP_QUALITY_MID_MAX */
#define NP_QUALITY_KBPS_LOW    64    /* more (the lowest step) */
#define NP_QUALITY_HIGH_MAX    4
#define NP_QUALITY_MID_MAX     6
#define NP_QUALITY_LAPTOP_KBPS 128   /* auto: the laptop's streams */

/* status.plan.reason: why the hub's encoders run their bitrate (the same numbers as hub_api_plan_reason_t). */
typedef enum {
    NP_QUALITY_REASON_BUILD = 0,     /* a build without the steps: the fixed build bitrate */
    NP_QUALITY_REASON_CPU = 1,       /* the table's step for the streams the hub encodes (or the overload guard's) */
    NP_QUALITY_REASON_AIRTIME = 2,   /* the airtime guard lowered it */
    NP_QUALITY_REASON_FORCED = 3,    /* [multicast] quality is a number */
} np_quality_reason_t;

/** The table: 128 for 0..4 streams encoded by the hub, 96 for 5..6, 64 above. */
uint16_t np_quality_auto_kbps(unsigned hub_encoded);

/** True for a step: 64, 96, 128. */
bool np_quality_kbps_ok(unsigned kbps);

/** The next step down: 128 -> 96 -> 64; 64 and below stay; between steps -> the step below it. */
uint16_t np_quality_step_down(unsigned kbps);

/* The airtime model: multicast at the 6 Mbit/s basic rate, without retries. */
#define NP_AIRTIME_CYCLE_US      20000u  /* one 20 ms packet per stream and send */
#define NP_AIRTIME_LIMIT_DEFAULT 300u    /* per mille of the channel (30 %) */
#define NP_AIRTIME_KBPS_MAX      510u    /* 1275 bytes: one Opus frame of 20 ms at most */

/** Air time of one 20 ms Opus CBR packet of kbps (payload kbps x 2.5 bytes rounded up, + 76 bytes of RTP, UDP, IPv4,
 *  LLC/SNAP, 802.11 header and FCS) at 6 Mbit/s OFDM, + DIFS 34 us + the mean backoff 68 us, in us. 0 for kbps 0 or
 *  above NP_AIRTIME_KBPS_MAX. 64 -> 442, 96 -> 550, 128 -> 654. */
uint32_t np_airtime_packet_us(unsigned kbps);

/** The multicast airtime of a plan in per mille of the channel, rounded: (hub streams at hub_kbps + laptop streams
 *  at laptop_kbps) x sends x the packet's us over 20 ms. */
uint16_t np_airtime_permille(unsigned hub_streams, unsigned hub_kbps, unsigned laptop_streams, unsigned laptop_kbps,
                             unsigned sends);

/* The access points' multicast rate (added 2026-10-25; docs/multicast.md "The access points' multicast rate"): a venue
 * whose access points send multicast faster than the 6 Mbit/s basic rate gets the guard's estimate at its rate. Only
 * the 802.11a/g OFDM rates (the model's preamble, symbols and DIFS are OFDM's). */
#define NP_AIR_RATE_DEFAULT_MBPS 6u      /* the basic rate: the model above */

/** True for an OFDM rate in Mbit/s: 6, 9, 12, 18, 24, 36, 48, 54. */
bool np_air_rate_ok(unsigned mbps);

/** np_airtime_packet_us() at rate_mbps (0 = NP_AIR_RATE_DEFAULT_MBPS): the same frame, the rate's data bits per 4 us
 *  symbol (4 x mbps). 0 for kbps 0, above NP_AIRTIME_KBPS_MAX, or a rate np_air_rate_ok refuses. At 6 it is
 *  np_airtime_packet_us(kbps); 128 kbit/s: 654 us at 6, 390 at 12, 258 at 24. */
uint32_t np_airtime_packet_us_at(unsigned kbps, unsigned rate_mbps);

/** np_airtime_permille() at rate_mbps (0 = NP_AIR_RATE_DEFAULT_MBPS; 0 for a rate np_air_rate_ok refuses). */
uint16_t np_airtime_permille_at(unsigned hub_streams, unsigned hub_kbps, unsigned laptop_streams, unsigned laptop_kbps,
                                unsigned sends, unsigned rate_mbps);

typedef struct {
    uint8_t hub_streams;      /* phone streams sent that the hub encodes */
    uint8_t laptop_streams;   /* phone streams sent from the laptop's frames (quiet ones included); an encoder card's
                                 streams (ADR-0035) count here too: the same step, the same airtime */
    bool double_send;         /* [multicast] double_send */
    uint16_t quality_kbps;    /* [multicast] quality: NP_QUALITY_AUTO, or 64 / 96 / 128 */
    uint16_t limit_permille;  /* the guard's limit: 0 = NP_AIRTIME_LIMIT_DEFAULT; 1000 or more = no guard */
    uint8_t air_rate_mbps;    /* (added 2026-10-25) the access points' multicast rate: 0 = NP_AIR_RATE_DEFAULT_MBPS,
                                 else np_air_rate_ok; the estimate and the guard at this rate */
    /* --- additions (2026-10-28, ADR-0036): stereo streams; 0 = every stream mono (as before) --- */
    uint8_t hub_stereo;       /* of hub_streams, the stereo ones: each counts as stereo_cost_x10 / 10 mono encodes in
                                 the table's step (the airtime is the same: a CBR packet's size does not change) */
    uint8_t stereo_cost_x10;  /* one stereo encode in mono encodes x 10: 0 = NP_STEREO_COST_X10_DEFAULT, else
                                 NP_STEREO_COST_X10_MIN..MAX (M1 measures it) */
} np_quality_in_t;

typedef struct {
    uint16_t hub_kbps;              /* the hub's encoders, after the guard */
    uint16_t laptop_kbps;           /* the laptop's streams, after the guard (0 without laptop streams) */
    uint16_t hub_step_kbps;         /* before the guard: the table's step, or forced */
    uint16_t laptop_step_kbps;      /* before the guard (0 without laptop streams) */
    bool single_send;               /* the guard sends each packet once although double_send */
    bool over;                      /* still above the limit at 64 kbit/s and single send */
    uint8_t reason;                 /* np_quality_reason_t of hub_kbps: cpu, airtime or forced */
    uint16_t limit_permille;        /* the limit used */
    uint16_t airtime_step_permille; /* the estimate before the guard */
    uint16_t airtime_permille;      /* ... after it */
    /* --- additions (2026-10-28, ADR-0036) --- */
    uint16_t hub_units_x10;         /* the hub's encode load the step is taken for: np_encode_units_x10(its mono, its
                                       stereo, the cost); hub_streams x 10 without stereo */
    uint8_t stereo_cost_x10;        /* the cost used */
} np_quality_t;

/** The plan's quality: the step (table or forced), then the airtime guard (single send first, then the higher bitrate
 *  one step down, equal ones together, until at or below the limit, or over at 64), every estimate at
 *  in->air_rate_mbps. Returns 0, or NP_ERR_INVALID (out zeroed) for more than NP_MAX_STREAMS streams, a quality other
 *  than 0 / 64 / 96 / 128, or a rate other than 0 and np_air_rate_ok's. (Added 2026-10-28) The table's step is taken
 *  for the encode units rounded up to whole encodes, np_quality_auto_kbps((hub_units_x10 + 9) / 10); NP_ERR_INVALID
 *  also for hub_stereo above hub_streams or a stereo_cost_x10 other than 0 and MIN..MAX. */
int np_quality_plan(const np_quality_in_t *in, np_quality_t *out);

/** "build", "cpu", "airtime", "forced"; NULL if unknown. */
const char *np_quality_reason_name(uint8_t reason);

/* ---------------- Captions (added 2026-10-07, ADR-0026) ---------------- */
/* The cue list a player uploads (ACU), the caption sessions announced by SAP (a=x-cc, m=text UDP/ACC), and the
 * messages on a caption group (ACC): PIECE (the carousel), TIMELINE (the film clock on RTP timestamps), LIVE. Rules:
 * docs/multicast.md "Captions on phones". */

#define NP_CAPTION_VERSION          1
#define NP_CAPTION_MAX_SESSIONS     8       /* caption sessions 1..8 */
#define NP_CAPTION_SESSION_ID_BASE  1100u   /* session c announces o= session id 1100 + c (1101..1108) */
#define NP_CAPTION_LIST_MAX         204800u /* bytes of a cue list (200 KB) */
#define NP_CAPTION_LIST_HDR         16      /* "ACU", version, lang, kind, film, count */
#define NP_CAPTION_CUE_HDR          12      /* start, end, kind, three lengths; then the text */
#define NP_CAPTION_SPEAKER_MAX      32      /* bytes of UTF-8 */
#define NP_CAPTION_LINE_MAX         200     /* bytes of UTF-8 per line */
#define NP_CAPTION_LABEL_MAX        64      /* bytes of the SDP's s= */
#define NP_CAPTION_CHECK_LEN        4       /* the CRC-32 at the end of every message */
#define NP_CAPTION_PIECE_HDR        24
#define NP_CAPTION_PIECE_DATA       992     /* list bytes per piece (the last has the rest) */
#define NP_CAPTION_PIECE_MAX_LEN    (NP_CAPTION_PIECE_HDR + NP_CAPTION_PIECE_DATA + NP_CAPTION_CHECK_LEN) /* 1020 */
#define NP_CAPTION_PIECES_MAX       ((NP_CAPTION_LIST_MAX + NP_CAPTION_PIECE_DATA - 1) / NP_CAPTION_PIECE_DATA) /* 207 */
#define NP_CAPTION_TIMELINE_HDR     32
#define NP_CAPTION_TIMELINE_ENTRY   8       /* stream, 3 reserved, rtp_ts */
#define NP_CAPTION_TIMELINE_MAX_LEN (NP_CAPTION_TIMELINE_HDR + NP_MAX_STREAMS * NP_CAPTION_TIMELINE_ENTRY + \
                                     NP_CAPTION_CHECK_LEN) /* 164 */
#define NP_CAPTION_LIVE_HDR         20
#define NP_CAPTION_LIVE_MAX_LEN     (NP_CAPTION_LIVE_HDR + NP_CAPTION_SPEAKER_MAX + 2 * NP_CAPTION_LINE_MAX + \
                                     NP_CAPTION_CHECK_LEN) /* 456 */
#define NP_CAPTION_LIVE_SHOW_MAX_MS 600000u /* show_ms of a live cue (10 min) */
#define NP_CAPTION_RATE_ONE         65536u  /* TIMELINE rate: 16.16 fixed point, 1.0 */
#define NP_CAPTION_RATE_MAX         (8u * NP_CAPTION_RATE_ONE)
#define NP_CAPTION_TIMELINE_MS      1000u   /* the hub sends the timeline this often */
#define NP_CAPTION_REPEAT_MS        100u    /* event timelines and live cues: sent NP_CAPTION_SENDS times this far apart */
#define NP_CAPTION_SENDS            3
#define NP_CAPTION_STALE_MS         5000u   /* no report this long: TIMELINE flag stale; a phone takes any seq */
#define NP_CAPTION_PIECES_PER_S     25u     /* the carousel: pieces per second for all sessions together */
#define NP_CAPTION_PUSH_PER_S       10u     /* pieces per second per direct copy */
#define NP_CAPTION_PUSH_ALL_PER_S   200u    /* ... for all copies together */
#define NP_CAPTION_FLAG_APPROX      0x01u   /* TIMELINE: placed by arrival, not by USB position */
#define NP_CAPTION_FLAG_STALE       0x02u   /* TIMELINE: no report from the player for NP_CAPTION_STALE_MS */
#define NP_CAPTION_FLAG_CLEAR       0x01u   /* LIVE: remove the live cue now (no text) */
#define NP_CAPTION_HAS_AD           1       /* (added 2026-10-29) NP_CAPTION_KIND_AD and NP_CAPTION_CUE_DESCRIPTION exist */

typedef enum {                      /* the list's kind (header byte 7) and the session's (a=x-cc) */
    NP_CAPTION_KIND_SUBTITLES = 1,
    NP_CAPTION_KIND_SDH = 2,        /* for the deaf and hard of hearing: sounds, music, speakers */
    NP_CAPTION_KIND_LIVE = 3,       /* a session without a list: live cues only (never in a list) */
    NP_CAPTION_KIND_AD = 4,         /* (added 2026-10-29) audio description: read aloud by the phone's voice in the
                                       gaps of the dialogue, or shown to screen-reader and braille users */
} np_caption_kind_t;

typedef enum {                      /* a cue's kind */
    NP_CAPTION_CUE_DIALOGUE = 0,
    NP_CAPTION_CUE_SOUND = 1,
    NP_CAPTION_CUE_MUSIC = 2,
    NP_CAPTION_CUE_DESCRIPTION = 3, /* (added 2026-10-29) an audio description; only in an NP_CAPTION_KIND_AD list */
} np_caption_cue_kind_t;

typedef enum {
    NP_CAPTION_PIECE = 1,
    NP_CAPTION_TIMELINE = 2,
    NP_CAPTION_LIVE = 3,
} np_caption_type_t;

typedef enum {
    NP_CAPTION_STOPPED = 0,         /* no film: show nothing */
    NP_CAPTION_PLAYING = 1,
    NP_CAPTION_PAUSED = 2,
} np_caption_state_t;

typedef enum {                      /* TIMELINE: why it was sent */
    NP_CAPTION_REASON_TICK = 0,
    NP_CAPTION_REASON_SEEK = 1,
    NP_CAPTION_REASON_PAUSE = 2,
    NP_CAPTION_REASON_PLAY = 3,
    NP_CAPTION_REASON_FILM = 4,
    NP_CAPTION_REASON_PLAY_NOW = 5,
    NP_CAPTION_REASON_STOP = 6,
} np_caption_reason_t;

typedef enum {                      /* np_caption_list_check: the first rule a list breaks */
    NP_CAPTION_LIST_OK = 0,
    NP_CAPTION_LIST_SIZE = 1,       /* shorter than the header or above NP_CAPTION_LIST_MAX */
    NP_CAPTION_LIST_HEADER = 2,     /* magic, version, lang, kind or film */
    NP_CAPTION_LIST_TRUNCATED = 3,  /* a cue goes past the end */
    NP_CAPTION_LIST_TIMES = 4,      /* end_ms not after start_ms */
    NP_CAPTION_LIST_ORDER = 5,      /* start_ms before the cue before */
    NP_CAPTION_LIST_KIND = 6,       /* a cue kind the list does not take: above 2, or above 3 in an ad list */
    NP_CAPTION_LIST_TEXT = 7,       /* a length out of its limits, line 1 empty, or text not allowed */
    NP_CAPTION_LIST_TRAILING = 8,   /* bytes after the last cue */
} np_caption_list_error_t;

typedef struct {
    uint32_t start_ms, end_ms;
    uint8_t kind;               /* np_caption_cue_kind_t */
    const char *speaker;        /* speaker_len bytes, UTF-8, no NUL (read: points into the list) */
    const char *line1;
    const char *line2;
    uint8_t speaker_len, line1_len, line2_len;
} np_caption_cue_t;

typedef struct {
    char lang[4];               /* ISO 639-3, NUL-terminated */
    uint8_t kind;               /* NP_CAPTION_KIND_SUBTITLES, _SDH or _AD */
    uint32_t film;              /* not 0 */
    /* np_caption_list_check only */
    uint32_t count;             /* cues */
    uint32_t size;              /* bytes */
    uint64_t hash;              /* np_caption_list_hash */
    uint16_t pieces;            /* np_caption_pieces(size) */
    uint32_t first_ms;          /* the first cue's start (0 without cues) */
    uint32_t last_ms;           /* the latest end of any cue (0 without cues) */
    uint8_t error;              /* np_caption_list_error_t */
    uint32_t bad_offset;        /* the byte where the error was found */
} np_caption_list_t;

/** CRC-32 of zlib / IEEE 802.3 (reflected 0xEDB88320, init and final XOR 0xFFFFFFFF): "123456789" -> 0xCBF43926. */
uint32_t np_crc32(const uint8_t *p, size_t n);

/** SipHash-2-4 with 16 zero bytes as the key over the list, 0 written as 1. */
uint64_t np_caption_list_hash(const uint8_t *list, size_t len);

/** Pieces of a list of size bytes: ceil(size / NP_CAPTION_PIECE_DATA). */
uint16_t np_caption_pieces(uint32_t size);

/** Write a cue list from hdr (lang, kind, film) and n cues. Returns its length, NP_ERR_INVALID (a field or cue the
 *  rules refuse, cues out of order, above NP_CAPTION_LIST_MAX) or NP_ERR_NOSPACE. */
int np_caption_list_build(const np_caption_list_t *hdr, const np_caption_cue_t *cues, size_t n, uint8_t *out,
                          size_t cap);

/** Check a whole list. Returns 0 with every field of *info, or NP_ERR_MALFORMED with info->error and
 *  info->bad_offset (and the header fields when the header was read). info may not be NULL. */
int np_caption_list_check(const uint8_t *list, size_t len, np_caption_list_t *info);

/** The cue at *off of a list (start with *off = NP_CAPTION_LIST_HDR): 1 and *off past it, 0 at the end of len,
 *  NP_ERR_MALFORMED when it breaks a cue rule (the order is np_caption_list_check's). */
int np_caption_cue_next(const uint8_t *list, size_t len, size_t *off, np_caption_cue_t *cue);

typedef struct {
    uint8_t version;            /* NP_CAPTION_VERSION when built; as received when parsed */
    uint8_t type;               /* np_caption_type_t */
    uint8_t session;            /* 1..NP_CAPTION_MAX_SESSIONS */
    /* PIECE */
    uint64_t hash;
    uint32_t size;
    uint16_t index, count;
    const uint8_t *data;        /* parse: points into the input */
    uint16_t data_len;
    /* TIMELINE */
    uint8_t state;              /* np_caption_state_t */
    uint8_t flags;              /* TIMELINE: NP_CAPTION_FLAG_APPROX / _STALE; LIVE: NP_CAPTION_FLAG_CLEAR */
    uint8_t reason;             /* np_caption_reason_t */
    uint8_t n;                  /* stream entries, 0..NP_MAX_STREAMS */
    uint32_t film;
    uint32_t seq;
    uint32_t position_ms;
    uint32_t rate;              /* 16.16, at most NP_CAPTION_RATE_MAX */
    uint8_t stream[NP_MAX_STREAMS]; /* ascending, 1..NP_MAX_STREAMS */
    uint32_t rtp_ts[NP_MAX_STREAMS];
    /* LIVE */
    np_caption_cue_t cue;       /* kind and text (start_ms / end_ms unused) */
    uint32_t id;                /* not 0 */
    uint32_t show_ms;           /* 0 = until the next live cue or a clear; at most NP_CAPTION_LIVE_SHOW_MAX_MS */
} np_caption_msg_t;

/** Write a PIECE, TIMELINE or LIVE with its check. Returns the length, NP_ERR_INVALID (unknown type, session not
 *  1..8, a field outside its rules) or NP_ERR_NOSPACE. */
int np_caption_msg_build(const np_caption_msg_t *m, uint8_t *out, size_t cap);

/** Read a message. Returns 0, or NP_ERR_MALFORMED (*m zeroed): short, another magic, unknown type, session not 1..8,
 *  a length that does not match, a bad check, a field outside its rules. Any version is read with the version-1
 *  layout; the caller checks m->version. */
int np_caption_msg_parse(const uint8_t *in, size_t len, np_caption_msg_t *m);

/** The film position (ms) of the sound at RTP timestamp ts of stream: playing X + floor((ts - R) * rate / 3145728)
 *  ((ts - R) signed 32-bit), paused X. False when the timeline is stopped or has no entry for stream. */
bool np_caption_film_ms(const np_caption_msg_t *timeline, uint8_t stream, uint32_t ts, int64_t *film_ms);

/* A phone's assembler: the pieces of one list into the caller's buffer (cap >= the list's size). */
typedef enum {
    NP_CAPTION_ASM_ADDED = 0,       /* a new piece kept */
    NP_CAPTION_ASM_STARTED = 1,     /* the first piece of a list (another hash than before): started with it */
    NP_CAPTION_ASM_DUPLICATE = 2,   /* had it (or the list is complete) */
    NP_CAPTION_ASM_COMPLETE = 3,    /* the last piece: the list is whole and its hash and rules check */
    NP_CAPTION_ASM_BAD = 4,         /* whole, but the hash or a rule fails: emptied, it starts again */
    NP_CAPTION_ASM_TOO_BIG = 5,     /* the list does not fit the buffer: not kept */
    NP_CAPTION_ASM_IGNORED = 6,     /* not a PIECE */
} np_caption_asm_result_t;

typedef struct {
    uint8_t *buf;
    size_t cap;
    uint64_t hash;              /* the list being assembled (0 = none) */
    uint32_t size;
    uint16_t count, have;
    bool complete;
    uint8_t got[(NP_CAPTION_PIECES_MAX + 7) / 8];
} np_caption_asm_t;

void np_caption_asm_init(np_caption_asm_t *a, uint8_t *buf, size_t cap);

/** One parsed PIECE (np_caption_msg_parse). A complete list is in a->buf, a->size bytes, until a piece of another
 *  list comes. */
np_caption_asm_result_t np_caption_asm_piece(np_caption_asm_t *a, const np_caption_msg_t *piece);

/** Caption sessions 1..8 by default: C1 239.255.10.17:5036 .. C8 239.255.10.24:5050. */
extern const np_mcast_stream_t np_default_caption_sessions[NP_CAPTION_MAX_SESSIONS];

typedef struct {
    uint8_t session;            /* 1..NP_CAPTION_MAX_SESSIONS: o= session id NP_CAPTION_SESSION_ID_BASE + session */
    uint32_t session_version;
    uint32_t origin_ip;
    const char *label;          /* s=: 1..NP_CAPTION_LABEL_MAX bytes, np_title_ok */
    uint32_t group;
    uint8_t ttl;
    uint16_t port;              /* m=text <port>, not 0 */
    uint16_t direct_port;       /* a=x-direct, 0 = omit */
    uint8_t kind;               /* np_caption_kind_t */
    const char *lang;           /* ISO 639-3, 3 letters a-z */
    uint32_t film;              /* subtitles / sdh / ad: the list's (not 0); live: 0 */
    uint64_t hash;              /* subtitles / sdh / ad: not 0; live: 0 */
    uint32_t size;              /* subtitles / sdh / ad: NP_CAPTION_LIST_HDR..NP_CAPTION_LIST_MAX; live: 0 */
} np_caption_sdp_params_t;

/** Write a caption session's SDP. Returns its length, NP_ERR_INVALID or NP_ERR_NOSPACE. */
int np_caption_sdp_build(const np_caption_sdp_params_t *p, char *out, size_t cap);

typedef struct {
    uint64_t session_id;        /* o= */
    uint64_t session_version;
    uint32_t origin_ip;
    char label[NP_SDP_TEXT_MAX];    /* s=, as np_sdp_parse reads a name */
    char lang_tag[NP_SDP_LANG_MAX]; /* a=lang (BCP 47), "" if none */
    uint32_t group;
    uint8_t ttl;
    uint16_t port;
    uint16_t direct_port;       /* 0 = absent or not valid */
    uint8_t kind;               /* a=x-cc */
    char lang[4];
    uint32_t film;
    uint64_t hash;
    uint32_t size;
    uint16_t pieces;
} np_caption_desc_t;

/** Read a caption session's SDP. Returns 0, or NP_ERR_MALFORMED (*out zeroed) without v=0, o=, c=, a valid
 *  session-level a=x-cc or m=text <port> UDP/ACC (an audio SDP is never a caption SDP, nor the reverse). */
int np_caption_sdp_parse(const char *sdp, size_t len, np_caption_desc_t *out);

/** "piece", "timeline", "live"; NULL if unknown. */
const char *np_caption_type_name(uint8_t type);
/** "subtitles", "sdh", "live", "ad"; NULL if unknown. */
const char *np_caption_kind_name(uint8_t kind);
/** "dialogue", "sound", "music", "description"; NULL if unknown. */
const char *np_caption_cue_kind_name(uint8_t kind);
/** "stopped", "playing", "paused"; NULL if unknown. */
const char *np_caption_state_name(uint8_t state);
/** "tick", "seek", "pause", "play", "film", "play_now", "stop"; NULL if unknown. */
const char *np_caption_reason_name(uint8_t reason);
/** "ok", "size", "header", "truncated", "times", "order", "kind", "text", "trailing"; NULL if unknown. */
const char *np_caption_error_name(uint8_t error);

/* ---------------- Encoder-card streams (added 2026-10-25, ADR-0035) ---------------- */
/* A second P4, the encoder card (the bench kit over SPI, contract p4-enc-link; later the motherboard's encoder card),
 * encodes the phone streams and hands their Opus frames back to the hub, which sends them like its own. Which stream
 * comes from where is one pure rule, so the hub, mcastsim and the control API's fakes agree (vectors key `encoder`).
 * Rules: docs/multicast.md "Encoder-card streams". */

typedef enum {
    NP_ENCSRC_PLAN = 0,     /* a plan: the start, or a profile given between films (net_mcast_apply_profile) */
    NP_ENCSRC_LOST = 1,     /* the card went during a film (link down, unregistered, or no frames for the timeout) */
    NP_ENCSRC_BACK = 2,     /* the card came (back) during a film: idle roles only */
} np_encsrc_moment_t;

typedef struct {
    uint16_t sent;          /* bit i: stream i+1 is in the plan (set up, enabled, not paused) */
    uint16_t hub_feeds;     /* bit i: the hub's own encoders have sound for stream i+1 (0x00FF: streams 1..8) */
    uint16_t enc_feeds;     /* bit i: the card gets sound for stream i+1 (0xFFFF wide tap, 0x00FF the 8-wide one) */
    uint8_t k;              /* hub_encode_max: the hub encodes the first k streams sent it has a feed for; 0 = all */
    bool laptop_on;         /* the laptop input is on (ADR-0023) */
    bool laptop_present;    /* an authentic laptop message within NP_LAPTOP_GONE_MS */
    bool encoder;           /* the card is adopted now (registered, its link up) */
    uint8_t moment;         /* np_encsrc_moment_t */
    uint8_t now[NP_MAX_STREAMS]; /* LOST, BACK: each stream's source before the moment (np_laptop_source_t; a quiet
                                    laptop stream is NONE, a stream in the plan but not sent OFF); PLAN: not read */
    /* --- additions (2026-10-28, ADR-0036); 0 / false = every stream mono (as before). They change no source --- */
    uint16_t stereo;        /* bit i: stream i+1 is stereo in the plan (its SDP says sprop-stereo=1) */
    uint16_t enc_stereo;    /* bit i: the card encodes stream i+1 in stereo (it gets both channels of the pair) */
    bool laptop_stereo;     /* the laptop sends its stereo streams in stereo (its HELLO said codec 2, the hub took it) */
} np_encsrc_in_t;

typedef struct {
    uint8_t source[NP_MAX_STREAMS]; /* np_laptop_source_t per stream 1..16: OFF, HUB, LAPTOP (its packets, or quiet
                                       while none come) or ENCODER; never NONE (that is the laptop's health) */
    uint16_t encoder;       /* bit i: stream i+1 from the card */
    uint16_t hub;           /* ... from the hub's own encoders */
    uint16_t laptop;        /* ... from the laptop (sent, or quiet without its packets) */
    uint16_t ended;         /* ... in the plan but not sent: no source can fill it (not announced, or its
                               announcement ends with three SAP deletions) */
    uint16_t changed;       /* bit i: source differs from in->now (PLAN: from in->now too, for the log) */
    /* --- additions (2026-10-28, ADR-0036); 0 without stereo streams --- */
    uint16_t stereo_sent;   /* bit i: stream i+1 is stereo in the plan and its packets are stereo: from the card that
                               encodes it in stereo, or from the laptop that sends codec 2 */
    uint16_t as_mono;       /* bit i: stream i+1 is stereo in the plan but sent mono (L + R at -6 dB): by the hub's own
                               encoder (the fallback, ADR-0036 point 4), or a card / laptop without stereo; its SDP
                               stays stereo */
} np_encsrc_t;

/** Which source sends each stream at a moment:
 *  - PLAN with the card adopted: every stream sent that the card has a feed for comes from the card (the hub's own
 *    encoders stop, K is not used); the others as without the card.
 *  - PLAN without the card: the rule of "Laptop-encoded streams" and "Sixteen streams" unchanged: of the streams sent,
 *    in stream order, the first k with a hub feed are the hub's; the others the laptop's when its input is on; with
 *    the input off every stream with a hub feed is the hub's and the rest end.
 *  - LOST: each stream from the card gets its source of a PLAN without the card, except that a laptop stream needs
 *    the laptop present: without it the hub takes it when it has a feed for it (K is no cap then), else it ends.
 *    Every other stream keeps its source.
 *  - BACK: idle roles only: a stream sent that the card has a feed for and that is not on air (now OFF: ended, or
 *    NONE: quiet) comes from the card; every other stream keeps its source until the next PLAN.
 *  A stream not sent is OFF. Returns 0, or NP_ERR_INVALID (*out zeroed) for an unknown moment, k above 16 or a now[]
 *  value above NP_LAPTOP_SRC_ENCODER in LOST / BACK. */
int np_encsrc_rule(const np_encsrc_in_t *in, np_encsrc_t *out);

/** "plan", "lost", "back"; NULL if unknown. */
const char *np_encsrc_moment_name(uint8_t moment);

/* ---------------- The hub's address (added 2026-10-26; docs/multicast.md "The hub's address") ---------------- */
/* The rule of a fixed hub address chosen at run time (control.ini [venue] hub_address, hub_netmask, hub_gateway:
 * docs/storage.md "The hub's address"; the admin app's settings). The same rule as hub_storage_hub_addr_ok(); the
 * apps check against the vectors (key "hub_address"). Addresses here are in net_proto's host order (NP_IPV4,
 * np_ipv4_parse), NOT the network byte order of hub_storage and esp_ip4_addr_t.addr: convert with ntohl(). */

typedef enum {
    NP_HUB_ADDR_OK = 0,
    NP_HUB_ADDR_BAD_IP,      /* 0.x.x.x, 127.x.x.x, 169.254.x.x, 224.0.0.0 and above, or the subnet's network or
                                broadcast address */
    NP_HUB_ADDR_BAD_NETMASK, /* not contiguous, or outside 255.0.0.0 .. 255.255.255.252 (/8 .. /30) */
    NP_HUB_ADDR_BAD_GATEWAY, /* not 0 and: a refused range, outside the subnet, its network or broadcast address, or
                                the hub's own address */
} np_hub_addr_fault_t;

/** The first rule a fixed hub address breaks, checked in this order: the address's range, the mask, the address
 *  against the mask (network or broadcast address: BAD_IP), the gateway (0 = none: fine). NP_HUB_ADDR_OK when every
 *  rule holds. ip 0 is BAD_IP (0 means "not set" to the callers, which do not call this then). */
np_hub_addr_fault_t np_hub_addr_fault(uint32_t ip, uint32_t netmask, uint32_t gw);

/** np_hub_addr_fault() == NP_HUB_ADDR_OK. */
bool np_hub_addr_ok(uint32_t ip, uint32_t netmask, uint32_t gw);

/** "ok", "ip", "netmask", "gateway"; NULL if unknown. */
const char *np_hub_addr_fault_name(uint8_t fault);

/* ---------------- Stereo (added 2026-10-28, ADR-0036; docs/multicast.md "Stereo streams") ---------------- */
/* A version whose film track is stereo may go to the phones as one Opus stereo stream, chosen per film between films.
 * The RTP format is unchanged (opus/48000/2, RFC 7587: every Opus decoder decodes both); the SDP's sprop-stereo says
 * what the sender sends, each packet's TOC what it carries. Mono everywhere by default; vectors key `stereo`. */

#define NP_OPUS_TOC_STEREO          0x04u /* the TOC's s bit (RFC 6716 3.1): the frame is stereo */
#define NP_OPUS_TOC_SILENCE_MONO    0xf8u /* the silence frame's TOC: CELT full band 20 ms (config 31), mono, code 0 */
#define NP_OPUS_TOC_SILENCE_STEREO  0xfcu /* ... stereo: the same with the s bit */
#define NP_STEREO_COST_X10_DEFAULT  20    /* one stereo encode = 2.0 mono encodes until M1 measures it (estimate 1.5-2) */
#define NP_STEREO_COST_X10_MIN      10
#define NP_STEREO_COST_X10_MAX      40

/** 1 (mono) or 2 (stereo) from an Opus packet's TOC s bit; 0 for NULL or an empty packet. */
uint8_t np_opus_channels(const uint8_t *pkt, size_t len);

/** np_opus_frame_samples() for a frame with that many channels: 120..2880 when pkt is one frame (TOC code 0) whose s
 *  bit says `channels` (1 or 2); 0 for anything else. np_opus_frame_samples(p, n) == np_opus_frame_samples_ch(p, n, 1). */
uint32_t np_opus_frame_samples_ch(const uint8_t *pkt, size_t len, uint8_t channels);

/** Bytes of one 20 ms Opus CBR frame at kbps (kbps x 20 / 8 rounded up, the airtime model's payload): 160 / 240 / 320
 *  at 64 / 96 / 128, mono or stereo alike; 0 for kbps 0 or above NP_AIRTIME_KBPS_MAX. */
uint16_t np_opus_cbr_bytes(unsigned kbps);

/** Is pkt shaped as a sleeping stream's silence frame (ADR-0028) at kbps with `channels` (1 or 2): exactly
 *  np_opus_cbr_bytes(kbps) bytes with the TOC NP_OPUS_TOC_SILENCE_MONO / _STEREO? (Its other bytes are the sender's own
 *  encoder's output for digital zero, made once at the start.) */
bool np_opus_silence_ok(const uint8_t *pkt, size_t len, unsigned kbps, uint8_t channels);

/** The encode load of mono + stereo encodes, in mono encodes x 10: mono x 10 + stereo x cost_x10 (0 =
 *  NP_STEREO_COST_X10_DEFAULT). The plan's table and the load governor count a stereo stream so. */
unsigned np_encode_units_x10(unsigned mono, unsigned stereo, unsigned cost_x10);

/** The band of a Wi-Fi channel's centre frequency in MHz (Android WifiInfo.getFrequency()): 2401..2495 2.4 GHz,
 *  4900..5900 5 GHz, 5925..7125 6 GHz; anything else (0 = not known) NP_WIFI_BAND_UNKNOWN. */
uint8_t np_wifi_band_of_mhz(unsigned mhz);

/** "unknown", "2.4ghz", "5ghz", "6ghz"; NULL if unknown. */
const char *np_wifi_band_name(uint8_t band);

#ifdef __cplusplus
}
#endif
