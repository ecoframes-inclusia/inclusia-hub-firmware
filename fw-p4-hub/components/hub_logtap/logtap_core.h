/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_logtap internals shared by the ESP-IDF glue (hub_logtap_esp.c) and the host tests: the tap's
 * memory, the clock and the entry point of the log hook. Not for other components.
 */
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LOGTAP_FMT_BUFS  4   /* tasks that can log at the same moment; a fifth one's line is dropped */
#define LOGTAP_FMT_LEN   320 /* bytes of one log output (one ESP_LOGx call) the tap looks at */
#define LOGTAP_RING_MIN  1024

/* Bytes of memory for a ring of ring_bytes and a head of head_bytes (both rounded down to 4). */
size_t logtap_mem_size(uint32_t ring_bytes, uint32_t head_bytes);

/* Use mem (logtap_mem_size() bytes, 8-byte aligned) and start taking lines. The ring needs at least
 * LOGTAP_RING_MIN bytes; head_bytes may be 0. Returns false (and takes nothing) otherwise. */
bool logtap_init(void *mem, uint32_t ring_bytes, uint32_t head_bytes);

/* Forget the memory and every line (host tests; the firmware never stops the tap). */
void logtap_reset(void);

/* ms since boot for lines without a number in "(...)". Default: 0. */
void logtap_set_clock(uint32_t (*now_ms)(void));

/* The log hook's work: format one log output (as vprintf would print it) and take its lines. Never
 * blocks; drops the output when LOGTAP_FMT_BUFS other calls are formatting at the same moment. */
void logtap_vwrite(const char *fmt, va_list ap);

/* The format buffers, for the host test of a fifth task (claim returns -1 when all are taken). */
int logtap_fmt_claim(void);
void logtap_fmt_release(int buf);

#ifdef __cplusplus
}
#endif
