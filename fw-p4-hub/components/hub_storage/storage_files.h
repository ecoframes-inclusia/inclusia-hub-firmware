/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_storage's pure file logic (docs/storage.md): library names, list, read, the atomic replace and
 * its recovery at mount, control.ini, the journal line, the log writer's files and the gate every
 * write passes. stdio and dirent only, no FreeRTOS: the callers in hub_storage.c hold the card lock.
 * Host-tested with real files and a fake card that fails writes (test/test_hub_storage.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "hub_storage_types.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SF_PATH_MAX          128
#define SF_CONTROL_MAX_BYTES 4096 /* larger control.ini files are refused (HUB_STORAGE_PIN_INVALID) */

/**
 * Library files in dir (hub_storage_profile_name_ok() names, regular files), sorted with strcmp.
 * *total = how many there are; the first min(total, max) go to out (out may be NULL when max is 0).
 * A missing dir is an empty library.
 */
hub_storage_err_t sf_list(const char *dir, hub_storage_profile_info_t *out, int max, int *total);

/**
 * Read a whole file into buf (NUL-terminated) and set *len. TOO_LARGE when it has more than
 * cap - 1 or HUB_STORAGE_PROFILE_MAX_BYTES bytes (buf is then ""), NOT_FOUND, IO.
 */
hub_storage_err_t sf_read(const char *path, char *buf, size_t cap, size_t *len);

/**
 * show_profile_parse() the text into out: INVALID with show_profile's line (0 = not one line) and
 * message, TOO_LARGE over HUB_STORAGE_PROFILE_MAX_BYTES. line, msg and warnings may be NULL.
 */
hub_storage_err_t sf_check_profile(const char *text, size_t len, show_profile_t *out, int *line, char *msg,
                                   size_t msg_len, unsigned *warnings);

/**
 * Replace dir/name (name ends in ".ini") with data: <stem>.tmp, fsync, rename to <stem>.new, remove
 * name, rename <stem>.new to name (docs/storage.md "Atomic writes"). BAD_NAME, IO.
 */
hub_storage_err_t sf_replace(const char *dir, const char *name, const char *data, size_t len);

/**
 * The text of profile.example.ini: show_profile_default(p, venue) for the 4-channel card plus the
 * default routes for the 8-channel card (section [routes.8ch]), so the file works on either card of
 * the usbauto build (ADR-0011). p is the caller's scratch profile. Returns the length written to buf
 * (NUL-terminated), or 0 if it does not fit in cap or HUB_STORAGE_PROFILE_MAX_BYTES.
 */
size_t sf_example_profile(show_profile_t *p, const char *venue, char *buf, size_t cap);

/**
 * kit.ini (docs/storage.md "kit.ini"): read dir/kit.ini whole, NUL-terminated, at most
 * HUB_STORAGE_KIT_MAX_BYTES and cap - 1 bytes (TOO_LARGE: buf is ""), NOT_FOUND, IO. Added 2026-10-25.
 */
hub_storage_err_t sf_kit_read(const char *dir, char *buf, size_t cap, size_t *len);

/**
 * Replace dir/kit.ini with text as sf_replace() does; TOO_LARGE over HUB_STORAGE_KIT_MAX_BYTES without
 * touching the card, IO. Added 2026-10-25.
 */
hub_storage_err_t sf_kit_write(const char *dir, const char *text, size_t len);

/** Remove a file: OK, NOT_FOUND, IO. */
hub_storage_err_t sf_remove(const char *path);

/**
 * Finish or undo interrupted replaces in dir: <stem>.tmp is removed, <stem>.new becomes <stem>.ini.
 * Only the stem only_stem, or (NULL) every stem a library name may have. Returns the files handled.
 */
int sf_recover(const char *dir, const char *only_stem);

/**
 * The PIN in control.ini text: section [control], key pin, 6..12 digits. SET copies the digits to pin
 * (cap >= HUB_STORAGE_PIN_MAX + 1, else NONE); INVALID sets *line (0 = the whole file). pin is ""
 * unless SET.
 */
hub_storage_pin_t sf_parse_pin(const char *text, size_t len, char *pin, size_t cap, int *line);

/** The three defaults, sources HUB_STORAGE_VENUE_DEFAULT, lines 0. */
void sf_venue_defaults(hub_storage_venue_t *out);

/**
 * The venue details in control.ini text: section [venue], keys wifi_name, name, url, with the file
 * rules of sf_parse_pin(). A missing key or an empty value keeps the default; a value that fails
 * hub_storage_venue_ok() or a key's second line gives the default with INVALID and that line. Over
 * SF_CONTROL_MAX_BYTES: all three INVALID, line 0. Also multicast_rate (2026-10-25) and the five hub_*
 * keys of the hub's address (2026-10-26: all five or none, hub_addr_src / hub_addr_line / hub_addr_key).
 */
void sf_parse_venue(const char *text, size_t len, hub_storage_venue_t *out);

/** Name of a venue key in control.ini ("wifi_name", "name", "url"); "?" for another value. */
const char *sf_venue_key(hub_storage_venue_field_t field);

/** No key set: on false, max_copies 0, frames 0, sources HUB_STORAGE_VENUE_DEFAULT, lines 0. */
void sf_direct_defaults(hub_storage_direct_t *out);

/**
 * The direct-copies setting in control.ini text: section [direct], keys on (true/yes/on/1,
 * false/no/off/0), max_copies (1..copies_cap) and frames (1..HUB_STORAGE_DIRECT_FRAMES_MAX), with the
 * file rules of sf_parse_venue(). A missing key or an empty value stays not set; another value or a
 * key's second line gives INVALID with that line (and the not-set value). copies_cap is the build's
 * cap, at most HUB_STORAGE_DIRECT_COPIES_MAX. Over SF_CONTROL_MAX_BYTES: all three INVALID, line 0.
 */
void sf_parse_direct(const char *text, size_t len, uint16_t copies_cap, hub_storage_direct_t *out);

/** Name of a [direct] key in control.ini ("on", "max_copies", "frames"); "?" for another value. */
const char *sf_direct_key(hub_storage_direct_key_t key);

/* ---- control.ini: the hub's address (docs/storage.md "The hub's address"), added 2026-10-26 ---- */

/**
 * dir/control.ini whole, NUL-terminated (at most SF_CONTROL_MAX_BYTES and cap - 1 bytes: TOO_LARGE, buf
 * ""); when it is missing, dir/control.new (a replace cut between its steps 3 and 4: the complete new
 * text, read before the recovery at mount puts it in place). NOT_FOUND, IO.
 */
hub_storage_err_t sf_control_read(const char *dir, char *buf, size_t cap, size_t *len);

/** a.b.c.d of an address in network byte order, NUL-terminated (cap >= 16 holds any). Returns strlen(out). */
size_t sf_ipv4_text(uint32_t net, char *out, size_t cap);

/** The rule of one key for the hub's log ("must be off or first, set once", ...); "?" for another value. */
const char *sf_hub_key_rule(hub_storage_hub_key_t key);

/**
 * The text of control.ini with the five hub_* lines of [venue] replaced by addr's (addr NULL or ip 0:
 * removed). Every other byte stays; the new lines use the file's line end (CRLF when its first line has
 * one). false when the result does not fit in cap (no NUL is added: *out_len is the length). addr is not
 * checked here.
 */
bool sf_hub_addr_edit(const char *text, size_t len, const hub_storage_hub_addr_t *addr, char *out, size_t cap,
                      size_t *out_len);

/**
 * hub_storage_set_hub_address()'s work on dir/control.ini, without the card lock and the NO_CARD and BUSY
 * cases (the caller's): ON_AIR, INVALID (*bad_key, may be NULL), READ_ONLY, TOO_LARGE, IO, OK.
 */
hub_storage_hub_addr_err_t sf_hub_addr_write(const char *dir, const hub_storage_hub_addr_t *addr,
                                             bool no_film_playing, hub_storage_hub_key_t *bad_key);

/**
 * The hub's log line (without a newline) for a card that answers but has no file system the hub can
 * mount: exFAT, NTFS, not formatted, or not readable (docs/storage.md "The card: FAT32 only").
 */
#define SF_NO_FAT32_TEXT                                                                                          \
    "microSD card found, but no FAT32 file system on it (exFAT, or a faulty card? the hub reads FAT32 only: "  \
    "docs/storage.md): built-in profile, no PIN, no black-box log, no journal"

/* ---- writes (docs/storage.md "A card that cannot be written") ----
 * Every write to the card in this file goes through one gate. The first write that fails with an
 * error of the card itself (sf_card_error()) makes the card read-only until sf_writes_reset(): every
 * later write fails at once with errno EROFS, without touching the card. Reads are not affected.
 * Safe from several tasks (the first failure wins). */

#define SF_READ_ONLY_TEXT_MAX 224 /* holds sf_read_only_text() */

/** errno values that mean the card or its driver failed: EIO, ENODEV, ENXIO, EROFS. */
bool sf_card_error(int err);

/** A write failed with sf_card_error() since sf_writes_reset(): nothing more is written. */
bool sf_read_only(void);

/**
 * The hub's log line for a read-only card, without a newline: "microSD card cannot be written (faulty
 * card?): mkdir /sdcard/logs failed (errno 5); nothing more is written this boot: ...". "" and 0 when
 * the card is not read-only. Returns strlen(out).
 */
size_t sf_read_only_text(char *out, size_t cap);

/** Forget a failure (a new mount, the tests). */
void sf_writes_reset(void);

/**
 * The fake card of the host tests: called before each write with its kind ("mkdir", "open", "write",
 * "sync", "rename", "remove") and path; a return other than 0 is the errno that write fails with,
 * without being done. NULL (the hub): no hook.
 */
typedef int (*sf_write_hook_t)(const char *op, const char *path);
void sf_set_write_hook(sf_write_hook_t hook);

/** Create a folder. true when it exists afterwards (created, or it was there). */
bool sf_make_dir(const char *path);

/** Write a whole file (created or cut first), flushed to the card. OK or IO. */
hub_storage_err_t sf_write_file(const char *path, const char *data, size_t len);

/** The number in logs/boot.cnt (decimal text); 0 when the file is missing or holds no number. */
uint32_t sf_boot_counter_read(const char *path);

/* One of the log writer's files (the CSV, the journal): appended line by line, flushed by the caller. */
typedef struct {
    const char *path;        /* the caller's, valid while the file is open */
    FILE *f;                 /* NULL: not open (never opened, or closed after a failed write) */
    unsigned pending;        /* lines since the last sf_out_sync() */
    uint32_t reported_drops; /* the dropped count the file's last "# N line(s) dropped" covers */
} sf_out_t;

/** Open path for appending; a new or empty file gets first_line. false: not opened (errno). */
bool sf_out_open(sf_out_t *o, const char *path, const char *first_line);

/**
 * Append line and a newline; before it "# N line(s) dropped" when dropped grew since the last line.
 * false: the write failed or the card is read-only; the file is closed (errno).
 */
bool sf_out_line(sf_out_t *o, const char *line, uint32_t dropped);

/** Flush pending lines to the card (fflush + fsync). false: it failed; the file is closed (errno). */
bool sf_out_sync(sf_out_t *o);

/** Close the file if it is open (the tests). */
void sf_out_close(sf_out_t *o);

/** First line of a journal file: "# auracast-cinema journal v1, boot 00042: ..." (no newline). */
void sf_journal_header(char *out, size_t cap, uint32_t boot);

/**
 * One journal line without the newline: "<ms> <text>", text cut at HUB_STORAGE_JOURNAL_TEXT_MAX bytes
 * (and at cap) on a UTF-8 boundary, control characters as spaces. Returns strlen(out).
 */
size_t sf_journal_format(char *out, size_t cap, uint32_t ms, const char *text);

#ifdef __cplusplus
}
#endif
