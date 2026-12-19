/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The film title of net_mcast (docs/multicast.md "Film title"): the pure part of net_mcast_set_title() and of the
 * sender task's step, host-tested (test/test_mcast_title.c). net_mcast.c keeps the lock and the SDPs.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "net_proto.h"

#define MCAST_TITLE_READ_MAX 4096 /* bytes read of a caller's title (it is cut to NP_TITLE_MAX anyway) */
#define MCAST_TITLE_LOG_CAP  (NP_TITLE_MAX + 64)

typedef struct {
    char text[NP_TITLE_MAX + 1]; /* as announced (np_title_clean), "" = no film */
    size_t given;                /* bytes the caller gave (NULL: 0) */
    bool cleaned;                /* text differs from what the caller gave (cleaned or cut) */
} mcast_title_t;

/** What net_mcast_set_title() stores: title (NULL or "" = no film) cleaned with np_title_clean(). */
void mcast_title_prepare(mcast_title_t *t, const char *title);

/** The sender task's step: the announced title *cur follows *next. True when the announced text changed (the SDPs
 *  then get version + 1 and are announced at once), with the log line in log (cap bytes, MCAST_TITLE_LOG_CAP). */
bool mcast_title_follow(mcast_title_t *cur, const mcast_title_t *next, char *log, size_t cap);
