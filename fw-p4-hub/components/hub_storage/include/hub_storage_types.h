/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_storage public types (docs/storage.md "C API"). Plain C with no ESP-IDF headers, so the host
 * tests (tests/host, suite hub_storage) build the pure file logic against the same types.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_STORAGE_PROFILE_MAX_BYTES 8192 /* larger profile files are refused */
#define HUB_STORAGE_KIT_MAX_BYTES     1024 /* kit.ini (docs/storage.md "kit.ini"): same as HUB_API_KIT_MAX_BYTES */
#define HUB_STORAGE_PROFILE_NAME_MAX  36   /* "<1..32 of A-Z a-z 0-9 _ ->.ini" */
#define HUB_STORAGE_PIN_MIN           6
#define HUB_STORAGE_PIN_MAX           12   /* digits; buffers need HUB_STORAGE_PIN_MAX + 1 */
#define HUB_STORAGE_JOURNAL_TEXT_MAX  240  /* bytes of one journal entry; longer ones are cut */

/* Results of the profile library functions; storage.md maps them to control-api.md's errors. */
typedef enum {
    HUB_STORAGE_OK = 0,
    HUB_STORAGE_ERR_NO_CARD,   /* no card mounted */
    HUB_STORAGE_ERR_BAD_NAME,  /* the name breaks the rule, or profile.ini where a library name is needed */
    HUB_STORAGE_ERR_NOT_FOUND, /* no such file */
    HUB_STORAGE_ERR_TOO_LARGE, /* over HUB_STORAGE_PROFILE_MAX_BYTES, or over the caller's buffer */
    HUB_STORAGE_ERR_INVALID,   /* show_profile_parse() refused the text (message and line) */
    HUB_STORAGE_ERR_IO,        /* the card failed a read or write (full, read-only, removed) */
    HUB_STORAGE_ERR_BUSY,      /* another card operation held the lock for 2 s */
} hub_storage_err_t;

/* One file of the profile library (/sdcard/profiles). */
typedef struct {
    char name[HUB_STORAGE_PROFILE_NAME_MAX + 1];
    uint32_t bytes;
} hub_storage_profile_info_t;

/* The PIN in /sdcard/control.ini, section [control], key pin (read once at mount). */
typedef enum {
    HUB_STORAGE_PIN_NONE = 0, /* no card, no control.ini, or no pin in [control] */
    HUB_STORAGE_PIN_SET,      /* 6..12 digits */
    HUB_STORAGE_PIN_INVALID,  /* a pin that is not 6..12 digits, a second pin, or a file over 4 KB */
} hub_storage_pin_t;

/** "OK", "NO_CARD", "BAD_NAME", "NOT_FOUND", "TOO_LARGE", "INVALID", "IO", "BUSY" (logs). */
const char *hub_storage_err_name(hub_storage_err_t err);

/** Library file name: [A-Za-z0-9_-]{1,32}.ini and not profile.ini (the live file). */
bool hub_storage_profile_name_ok(const char *name);

/* ---- addition 2026-09-29: the venue details in control.ini, section [venue] (ADR-0012) ----
 * Limits in bytes and defaults as net_proto's NP_VENUE_* (docs/multicast.md "Venue details"). */

#define HUB_STORAGE_VENUE_WIFI_MAX     32 /* [venue] wifi_name: the audience Wi-Fi's name (SSID) */
#define HUB_STORAGE_VENUE_NAME_MAX     64 /* [venue] name: the venue name */
#define HUB_STORAGE_VENUE_URL_MAX      128 /* [venue] url: the venue's web page */
#define HUB_STORAGE_VENUE_WIFI_DEFAULT "Cinema Wi-Fi"
#define HUB_STORAGE_VENUE_NAME_DEFAULT "EcoFrames"
#define HUB_STORAGE_VENUE_URL_DEFAULT  "http://ecoframes.gr"

typedef enum {
    HUB_STORAGE_VENUE_WIFI_NAME = 0, /* [venue] wifi_name */
    HUB_STORAGE_VENUE_NAME,          /* [venue] name */
    HUB_STORAGE_VENUE_URL,           /* [venue] url */
    HUB_STORAGE_VENUE_FIELDS,
} hub_storage_venue_field_t;

typedef enum {
    HUB_STORAGE_VENUE_DEFAULT = 0, /* not set (no card, no file, no key, an empty value): the default */
    HUB_STORAGE_VENUE_SET,         /* the value from control.ini */
    HUB_STORAGE_VENUE_INVALID,     /* control.ini's value was refused (or the file is over 4 KB): the default */
} hub_storage_venue_src_t;

/* The venue details: always usable (the default where control.ini does not set a valid value). */
typedef struct {
    char wifi_name[HUB_STORAGE_VENUE_WIFI_MAX + 1];
    char name[HUB_STORAGE_VENUE_NAME_MAX + 1];
    char url[HUB_STORAGE_VENUE_URL_MAX + 1];
    hub_storage_venue_src_t src[HUB_STORAGE_VENUE_FIELDS]; /* by hub_storage_venue_field_t */
    int line[HUB_STORAGE_VENUE_FIELDS];                    /* control.ini line of a SET or INVALID value, else 0 */
    /* addition 2026-10-25: [venue] multicast_rate (docs/storage.md "The access points' multicast rate").
     * Not in hub_storage_venue_field_t: its own source and line, so every loop over the fields stays. */
    uint8_t multicast_rate;                /* Mbit/s, np_air_rate_ok: 6 when not set or refused */
    hub_storage_venue_src_t rate_src;      /* DEFAULT, SET or INVALID, as src[] */
    int rate_line;                         /* control.ini line of a SET or INVALID value, else 0 */
    /* addition 2026-10-26: the hub's own address, [venue] hub_address, hub_netmask, hub_gateway, hub_dhcp,
     * hub_dhcp_wait (docs/storage.md "The hub's address"). All five or none: anything refused = none. */
    uint32_t hub_ip;                       /* network byte order (esp_ip4_addr_t.addr); 0 = not set: the build's way */
    uint32_t hub_netmask;                  /* network byte order; 0 when hub_ip is 0 */
    uint32_t hub_gw;                       /* network byte order; 0 = no gateway (also when hub_ip is 0) */
    uint8_t hub_dhcp;                      /* HUB_STORAGE_HUB_DHCP_OFF or _FIRST (OFF when hub_ip is 0) */
    uint8_t hub_dhcp_wait_s;               /* with _FIRST: 2..120 s (8 when not set); 0 otherwise */
    hub_storage_venue_src_t hub_addr_src;  /* DEFAULT (not set), SET or INVALID (all five ignored) */
    int hub_addr_line;                     /* control.ini line of hub_address when SET, of the refused line when
                                            * INVALID (0 = the whole file), else 0 */
    uint8_t hub_addr_key;                  /* INVALID with a line: the refused key (hub_storage_hub_key_t), else 0 */
} hub_storage_venue_t;

#define HUB_STORAGE_VENUE_RATE_KEY     "multicast_rate" /* the key in [venue] */
#define HUB_STORAGE_VENUE_RATE_DEFAULT 6 /* [venue] multicast_rate when not set: NP_AIR_RATE_DEFAULT_MBPS */

/**
 * The value rule of [venue] multicast_rate: len bytes of s, plain decimal digits (no sign, no leading
 * zero, no unit) of 6, 9, 12, 18, 24, 36, 48 or 54 (np_air_rate_ok). false for s == NULL or len == 0.
 */
bool hub_storage_venue_rate_ok(const char *s, size_t len);

/* ---- addition 2026-10-26: the hub's address in control.ini [venue] (docs/storage.md "The hub's address") ----
 * Addresses are uint32_t in network byte order, as esp_ip4_addr_t.addr: the first byte in memory is the
 * first number of the dotted quad. */

#define HUB_STORAGE_HUB_DHCP_OFF          0   /* hub_dhcp = off: the set address at once, no DHCP */
#define HUB_STORAGE_HUB_DHCP_FIRST        1   /* hub_dhcp = first: DHCP first, the set address after the wait */
#define HUB_STORAGE_HUB_DHCP_WAIT_DEFAULT 8   /* hub_dhcp_wait when not set (seconds after link up) */
#define HUB_STORAGE_HUB_DHCP_WAIT_MIN     2
#define HUB_STORAGE_HUB_DHCP_WAIT_MAX     120

/* The five keys, in the order the hub writes them. */
typedef enum {
    HUB_STORAGE_HUB_KEY_ADDRESS = 0, /* hub_address */
    HUB_STORAGE_HUB_KEY_NETMASK,     /* hub_netmask */
    HUB_STORAGE_HUB_KEY_GATEWAY,     /* hub_gateway */
    HUB_STORAGE_HUB_KEY_DHCP,        /* hub_dhcp */
    HUB_STORAGE_HUB_KEY_DHCP_WAIT,   /* hub_dhcp_wait */
    HUB_STORAGE_HUB_KEYS,            /* also "none": every value is valid */
} hub_storage_hub_key_t;

/* What hub_storage_set_hub_address() writes (and the values hub_storage_venue_t carries). */
typedef struct {
    uint32_t ip;         /* network byte order; 0 = clear: the five lines are removed */
    uint32_t netmask;    /* network byte order, contiguous, 255.0.0.0 .. 255.255.255.252 */
    uint32_t gw;         /* network byte order; 0 = no gateway */
    uint8_t dhcp;        /* HUB_STORAGE_HUB_DHCP_OFF or _FIRST */
    uint8_t dhcp_wait_s; /* with _FIRST: 2..120; ignored (and not written) with _OFF */
} hub_storage_hub_addr_t;

/* Results of hub_storage_set_hub_address() (its own codes: hub_storage_err_t stays as it is). */
typedef enum {
    HUB_STORAGE_HUB_ADDR_OK = 0,    /* written (or the file already said so: nothing written) */
    HUB_STORAGE_HUB_ADDR_ON_AIR,    /* the caller did not confirm that no film plays: nothing read or written */
    HUB_STORAGE_HUB_ADDR_INVALID,   /* a value breaks the rules (the key in *bad_key): nothing written */
    HUB_STORAGE_HUB_ADDR_NO_CARD,   /* no card mounted */
    HUB_STORAGE_HUB_ADDR_READ_ONLY, /* the card failed a write this boot (this one or earlier): nothing more is written */
    HUB_STORAGE_HUB_ADDR_TOO_LARGE, /* control.ini is over 4 KB, or would be with the new lines: nothing written */
    HUB_STORAGE_HUB_ADDR_IO,        /* a read or write failed otherwise (full card, removed): the old file stays */
    HUB_STORAGE_HUB_ADDR_BUSY,      /* another card operation held the lock for 2 s */
} hub_storage_hub_addr_err_t;

/** "OK", "ON_AIR", "INVALID", "NO_CARD", "READ_ONLY", "TOO_LARGE", "IO", "BUSY" (logs, API messages). */
const char *hub_storage_hub_addr_err_name(hub_storage_hub_addr_err_t err);

/** The key's name in control.ini ("hub_address", ...); "?" for another value. */
const char *hub_storage_hub_key_name(hub_storage_hub_key_t key);

/**
 * A dotted quad as control.ini writes it: len bytes of s, four plain decimal numbers 0..255 without
 * leading zeros, sign or spaces, joined by dots. true and *out (network byte order) when it is one;
 * no range rule here (0.0.0.0 parses). out may be NULL.
 */
bool hub_storage_ipv4_parse(const char *s, size_t len, uint32_t *out);

/**
 * The address rule (the same as p4-mcast's np_hub_addr_ok(), when it lands): ip not 0.x.x.x, 127.x.x.x,
 * 169.254.x.x or 224.0.0.0 and above, and not the subnet's network or broadcast address; netmask
 * contiguous, 255.0.0.0 .. 255.255.255.252; gw 0 (none) or, with the same range rule, an address of the
 * subnet that is not its network or broadcast address and not ip. All in network byte order.
 */
bool hub_storage_hub_addr_ok(uint32_t ip, uint32_t netmask, uint32_t gw);

/**
 * Every rule of a value to write: HUB_STORAGE_HUB_KEYS when it can be written (ip 0 = clear: always),
 * else the first refused key (address, netmask, gateway, dhcp, dhcp_wait; an ip that is the subnet's
 * network or broadcast address is the address's fault).
 */
hub_storage_hub_key_t hub_storage_hub_addr_check(const hub_storage_hub_addr_t *a);

/**
 * The value rule of one venue detail (docs/storage.md "control.ini: the venue details"; the same as
 * np_venue_ok()): len bytes of s (no NUL needed), 1 to the field's limit. Wi-Fi name and venue name:
 * well-formed UTF-8 without control characters (U+0000-U+001F, U+007F-U+009F). url: "http://" or
 * "https://", a host, only RFC 3986 URI characters. false for an unknown field or s == NULL.
 */
bool hub_storage_venue_ok(hub_storage_venue_field_t field, const char *s, size_t len);

/* ---- addition 2026-09-30: the direct-copies setting in control.ini, section [direct] (ADR-0014) ----
 * docs/storage.md "control.ini: direct copies"; the values go to net_mcast_set_direct(). */

#define HUB_STORAGE_DIRECT_COPIES_MAX 500 /* [direct] max_copies: no build allows more (a build's cap may be lower) */
#define HUB_STORAGE_DIRECT_FRAMES_MAX 3   /* [direct] frames: 20 ms Opus frames per packet */

typedef enum {
    HUB_STORAGE_DIRECT_KEY_ON = 0,     /* [direct] on */
    HUB_STORAGE_DIRECT_KEY_MAX_COPIES, /* [direct] max_copies */
    HUB_STORAGE_DIRECT_KEY_FRAMES,     /* [direct] frames */
    HUB_STORAGE_DIRECT_KEYS,
} hub_storage_direct_key_t;

/* The direct-copies setting. A key that control.ini does not set (or sets to a refused value) means
 * "the build's default": on false, max_copies 0, frames 0, and its src says which of the two it was. */
typedef struct {
    bool on;             /* true only when control.ini says so; when src is not SET the caller uses the build's default */
    uint16_t max_copies; /* 1..the build's cap, or 0 = the build's cap */
    uint8_t frames;      /* 1..HUB_STORAGE_DIRECT_FRAMES_MAX, or 0 = the build's default */
    hub_storage_venue_src_t src[HUB_STORAGE_DIRECT_KEYS]; /* by hub_storage_direct_key_t: DEFAULT, SET, INVALID */
    int line[HUB_STORAGE_DIRECT_KEYS];                    /* control.ini line of a SET or INVALID value, else 0 */
} hub_storage_direct_t;

#ifdef __cplusplus
}
#endif
