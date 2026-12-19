/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_logtap: a live copy of this boot's ESP-IDF log in RAM, for GET /api/v1/log and /api/v1/log.txt
 * (docs/control-api.md) on the web server and the laptop cable (docs/storage.md "Log tap").
 *
 * hub_logtap_start() puts a hook in front of the log output (esp_log_set_vprintf): every line still
 * goes to the serial console first, then a copy goes into the tap. The tap keeps the first
 * CONFIG_HUB_LOGTAP_HEAD_KB of the boot and the last CONFIG_HUB_LOGTAP_RING_KB (PSRAM); lines in
 * between are dropped, oldest first. Writing never blocks and is safe from every task; reading is
 * by line number (seq), so a reader can send a long answer in pieces while the hub keeps logging.
 *
 * Plain C with no ESP-IDF headers: the host tests (tests/host, suite hub_logtap) build the same code.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_LOGTAP_TAG_MAX   31   /* bytes of a tag; longer ones are cut */
#define HUB_LOGTAP_MSG_MAX   255  /* bytes of a message; longer ones are cut on a UTF-8 boundary */
#define HUB_LOGTAP_N_DEFAULT 200  /* GET /api/v1/log without n */
#define HUB_LOGTAP_N_MAX     1000 /* GET /api/v1/log: n is 1..HUB_LOGTAP_N_MAX */
/* One line as text: a "# N line(s) not kept ..." comment line, then "<L> (<ms>) <tag>: <msg>\n". */
#define HUB_LOGTAP_TEXT_MAX  (HUB_LOGTAP_TAG_MAX + HUB_LOGTAP_MSG_MAX + 160)

/* One log line, as GET /api/v1/log answers it: {"ms", "level", "tag", "msg"}. */
typedef struct {
    uint32_t seq;   /* line number in this boot, 0 = the first line after hub_logtap_start() */
    uint32_t lost;  /* lines before this one that the tap no longer holds (0 = none since the last read) */
    uint32_t ms;    /* ms since boot, the number in "I (1234) tag: ..." */
    char level;     /* 'E', 'W', 'I', 'D' or 'V' */
    char tag[HUB_LOGTAP_TAG_MAX + 1]; /* "" for a line that was not in ESP-IDF's format */
    char msg[HUB_LOGTAP_MSG_MAX + 1]; /* UTF-8, no control characters */
} hub_logtap_line_t;

typedef struct {
    bool started;        /* hub_logtap_start() ran and the tap has memory */
    uint32_t lines;      /* lines taken this boot (= hub_logtap_end_seq()) */
    uint32_t first_kept; /* seq of the oldest line in the ring */
    uint32_t head_lines; /* lines 0..head_lines-1 are kept for the whole boot */
    uint32_t dropped;    /* log output not taken: four tasks were logging at the same moment */
    uint32_t cut;        /* lines cut at HUB_LOGTAP_MSG_MAX (or an output over 320 bytes) */
    uint32_t ring_bytes; /* memory of the last lines */
    uint32_t head_bytes; /* memory of the first lines */
} hub_logtap_stats_t;

/* ESP-IDF only: allocate the tap (PSRAM when there is some) and hook the log. Call it first in
 * app_main(), before other components log. Returns true when the tap runs (also on a second call);
 * false without memory or with CONFIG_LOG_VERSION_2 (the tap needs log v1: one call per line). */
bool hub_logtap_start(void);

/* The tap runs: GET /log and /log.txt can answer (control-api.md info.features.log). */
bool hub_logtap_started(void);

/* The seq the next line will get: a reader stops there, so an answer ends while the hub logs on. */
uint32_t hub_logtap_end_seq(void);

/* Where to start reading for the last n lines: max(end - n, oldest line held). */
uint32_t hub_logtap_tail_seq(uint32_t n);

/* The line at *cursor, or the next one the tap still holds (out->lost counts the ones skipped).
 * Returns false when there is no line at or after *cursor yet; else fills *out and sets
 * *cursor = out->seq + 1. Start at 0 for the whole boot, at hub_logtap_tail_seq(n) for the last n. */
bool hub_logtap_read(uint32_t *cursor, hub_logtap_line_t *out);

/* The line as log.txt has it: "I (1234) hub_ctl: msg\n" (the message alone for a line with no tag),
 * after a "# N line(s) not kept (...)\n" comment when out->lost > 0. NUL-terminated; returns the
 * length (cut at cap - 1; HUB_LOGTAP_TEXT_MAX bytes always suffice). */
size_t hub_logtap_line_text(const hub_logtap_line_t *line, char *buf, size_t cap);

void hub_logtap_get_stats(hub_logtap_stats_t *out);

#ifdef __cplusplus
}
#endif
