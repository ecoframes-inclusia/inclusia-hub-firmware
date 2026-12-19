/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_storage — microSD: screening profiles (INI, docs/show-profile.md) and their library, the PIN in
 * control.ini, the per-minute metrics "black box" (study p.37) and the journal. Never touches the
 * internal flash while on air: the boot counter and the logs live on the card. See docs/storage.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "hub_storage_types.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Mount the card if present. Returns ESP_ERR_NOT_FOUND when no card (not an error for the show), also
 * for a card that is not FAT32 (exFAT cannot be read: docs/storage.md "The card: FAT32 only").
 */
esp_err_t hub_storage_start(void);

bool hub_storage_ready(void);

/** Load /sdcard/profile.ini (or the given file name). false + err when missing or invalid. */
bool hub_storage_load_profile(const char *name, show_profile_t *out, char *err, size_t err_len);

/** Append one line to this boot's metrics log (CSV). Non-blocking: queued to a low-priority writer. */
void hub_storage_log_line(const char *line);

/* ---- additive API ---- */

/** Header written as the first line of a new log file (call before hub_storage_start()). */
void hub_storage_set_log_header(const char *header);

typedef struct {
    bool mounted;
    uint32_t boot_counter;     /* number of this boot, also the log file name (logs/NNNNN.csv) */
    uint32_t lines_written;
    uint32_t lines_dropped;    /* queue full or card write error */
    bool log_failed;           /* logging stopped after a write error (card removed / read-only) */
    uint64_t card_bytes;       /* card capacity, 0 if unknown */
    /* Added 2026-09-27 (journal): */
    uint32_t journal_written;  /* journal lines written this boot */
    uint32_t journal_dropped;  /* journal queue full or card write error */
    bool journal_failed;       /* the journal stopped after a write error */
    /* Added 2026-09-30 (docs/storage.md "A card that cannot be written"): */
    bool card_read_only;       /* the card failed a write this boot: the hub writes nothing more to it */
} hub_storage_stats_t;

void hub_storage_get_stats(hub_storage_stats_t *out);

/* ---- additions 2026-09-27: profile library, control.ini, journal (docs/storage.md) ----
 * The profile functions may wait for the card (tens of ms): call them from a control task, never from
 * the audio path. They share one lock: HUB_STORAGE_ERR_BUSY after 2 s. The others never block.
 * Names: hub_storage_profile_name_ok() (hub_storage_types.h); "profile.ini" = the live file where noted.
 */

/**
 * The library /sdcard/profiles, sorted by name (strcmp). *total = files with a valid name; the first
 * min(total, max) go to out. NO_CARD, IO.
 */
hub_storage_err_t hub_storage_profile_list(hub_storage_profile_info_t *out, int max, int *total);

/**
 * A library file's text, or the live /sdcard/profile.ini for name "profile.ini", NUL-terminated in buf
 * (cap >= HUB_STORAGE_PROFILE_MAX_BYTES + 1 holds any accepted file). NO_CARD, BAD_NAME, NOT_FOUND,
 * TOO_LARGE, IO, BUSY.
 */
hub_storage_err_t hub_storage_profile_read(const char *name, char *buf, size_t cap, size_t *len);

/**
 * Read and parse a file as hub_storage_profile_read() names it. INVALID: *line (0 = not one line) and
 * msg = show_profile's message (without the file name). Does not check the USB card
 * (the caller's: show_profile_for_card() at boot, show_profile_check_card() in hub_ctl). line and msg
 * may be NULL.
 */
hub_storage_err_t hub_storage_profile_load(const char *name, show_profile_t *out, int *line, char *msg,
                                           size_t msg_len);

/**
 * Parse text (INVALID / TOO_LARGE with *line and msg as in hub_storage_profile_load), then write it to
 * /sdcard/profiles/<name> atomically, replacing a file of that name. NO_CARD, BAD_NAME, IO, BUSY.
 */
hub_storage_err_t hub_storage_profile_save(const char *name, const char *text, size_t len, int *line, char *msg,
                                           size_t msg_len);

/** Remove /sdcard/profiles/<name>. NO_CARD, BAD_NAME, NOT_FOUND, IO, BUSY. */
hub_storage_err_t hub_storage_profile_delete(const char *name);

/**
 * Copy /sdcard/profiles/<name> to /sdcard/profile.ini atomically, byte for byte. Does not parse: load
 * and check the file first (hub_storage_profile_load), then copy, then make it live.
 * NO_CARD, BAD_NAME, NOT_FOUND, TOO_LARGE, IO, BUSY.
 */
hub_storage_err_t hub_storage_profile_select(const char *name);

/**
 * The PIN read from /sdcard/control.ini at mount ([control] pin, 6..12 digits). SET copies the digits
 * to out (cap >= HUB_STORAGE_PIN_MAX + 1, else NONE); out is "" otherwise. INVALID = a pin line the
 * hub refused: treat it as no PIN. Never log the digits.
 */
hub_storage_pin_t hub_storage_get_pin(char *out, size_t cap);

/**
 * Append one entry to this boot's journal (/sdcard/journal/NNNNN.txt) with the time since boot
 * (esp_log_timestamp()). Never blocks: queued to the log writer. false = not queued (no card, the
 * journal failed, queue full): keep the line in the hub's log instead.
 */
bool hub_storage_journal_line(const char *text);

/* ---- addition 2026-09-29: the venue details (ADR-0012, docs/storage.md "control.ini: the venue details") ---- */

/**
 * The venue details read from /sdcard/control.ini [venue] at mount (wifi_name, name, url), each the
 * default where the file does not set a valid value, with its source and line. From memory: never
 * blocks, any task. Call after hub_storage_start() has returned (defaults without a card, and before).
 */
void hub_storage_get_venue(hub_storage_venue_t *out);

/* addition 2026-10-25: [venue] multicast_rate is read (hub_storage_venue_t.multicast_rate, docs/storage.md
 * "The access points' multicast rate"); defined where the key is read, so a consumer can test it. */
#define HUB_STORAGE_VENUE_MCAST_RATE 1

/* ---- addition 2026-10-26: the hub's address (docs/storage.md "The hub's address") ----
 * [venue] hub_address, hub_netmask, hub_gateway, hub_dhcp, hub_dhcp_wait are read at mount
 * (hub_storage_venue_t.hub_ip ... hub_addr_key) and hub_storage_set_hub_address() writes them; defined
 * where both are implemented, so a consumer can test it. */
#define HUB_STORAGE_VENUE_HUB_ADDRESS 1

/**
 * Rewrite only the five hub_* lines of control.ini's [venue] section (added where the first one was, or
 * at the end of the first [venue], or in a new [venue] at the end of the file), every other byte kept;
 * addr NULL or addr->ip 0 removes them (the build's way again). Crash-safe (control.tmp -> control.new ->
 * control.ini, as the profiles); nothing is written when the file already says so. The values count at
 * the NEXT start: hub_storage_get_venue() keeps answering what was read at mount.
 *
 * no_film_playing: the caller's word that no film plays (no storage writes on air); false
 * = HUB_STORAGE_HUB_ADDR_ON_AIR without touching the card. Never called by hub_storage itself.
 * Results: OK, ON_AIR, INVALID (*bad_key = the refused key, else HUB_STORAGE_HUB_KEYS; bad_key may be
 * NULL), NO_CARD, READ_ONLY, TOO_LARGE (control.ini over 4 KB, before or after), IO, BUSY. Blocks for
 * tens of milliseconds: a control task, never the audio path.
 */
hub_storage_hub_addr_err_t hub_storage_set_hub_address(const hub_storage_hub_addr_t *addr, bool no_film_playing,
                                                       hub_storage_hub_key_t *bad_key);

/* ---- addition 2026-09-30: direct copies (ADR-0014, docs/storage.md "control.ini: direct copies") ---- */

/**
 * The direct-copies setting read from /sdcard/control.ini [direct] at mount (on, max_copies, frames),
 * each with its source and line. A key that is not SET means the build's default (max_copies 0 and
 * frames 0 as net_mcast_set_direct() takes them; for on, the caller's CONFIG_HUB_MCAST_DIRECT). From
 * memory: never blocks, any task. Nothing set without a card and before hub_storage_start().
 */
void hub_storage_get_direct(hub_storage_direct_t *out);

/* ---- addition 2026-10-25: kit.ini, the settings the hub writes (docs/storage.md "kit.ini") ----
 * HUB_STORAGE_KIT_INI is defined where the functions are implemented: a consumer that tests it never
 * calls a function that is not linked (hub_ctl does, p4-ctl 2026-10-24). */
#define HUB_STORAGE_KIT_INI 1

/**
 * The text of /sdcard/kit.ini, NUL-terminated in buf, *len = its length. NOT_FOUND (no file: nothing
 * stored), NO_CARD, TOO_LARGE (over HUB_STORAGE_KIT_MAX_BYTES or over cap - 1: buf is ""), IO, BUSY.
 * The text is not parsed here (hub_api_kit_parse() does). buf must not be NULL, len may be.
 */
hub_storage_err_t hub_storage_kit_read(char *buf, size_t cap, size_t *len);

/**
 * Replace /sdcard/kit.ini with text, atomically (kit.tmp -> kit.new -> kit.ini; the recovery at mount
 * finishes an interrupted write). len 0 writes an empty file. TOO_LARGE over HUB_STORAGE_KIT_MAX_BYTES
 * (nothing written), NO_CARD, IO (the card failed a write, or failed one earlier this boot: then at once,
 * without touching the card), BUSY. The card, never the P4's flash: allowed on air; may block for tens of
 * milliseconds, so call it from a control task.
 */
hub_storage_err_t hub_storage_kit_write(const char *text, size_t len);

#ifdef __cplusplus
}
#endif
