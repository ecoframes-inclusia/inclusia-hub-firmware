/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The film title of net_mcast: cleaning and the sender task's comparison (docs/multicast.md "Film title"). */
#include "mcast_title.h"

#include <stdio.h>
#include <string.h>

void mcast_title_prepare(mcast_title_t *t, const char *title)
{
    t->given = title != NULL ? strnlen(title, MCAST_TITLE_READ_MAX) : 0;
    int n = np_title_clean(title, t->given, t->text, sizeof t->text);
    if (n < 0) {
        t->text[0] = '\0', n = 0;
    }
    t->cleaned = (size_t)n != t->given || (n > 0 && memcmp(t->text, title, (size_t)n) != 0);
}

bool mcast_title_follow(mcast_title_t *cur, const mcast_title_t *next, char *log, size_t cap)
{
    if (strcmp(cur->text, next->text) == 0) {
        return false; /* the same title again: no new version, no extra announcement */
    }
    *cur = *next;
    size_t n = strlen(cur->text);
    if (n == 0) {
        snprintf(log, cap, "title: none (no a=x-title)");
    } else if (cur->cleaned) {
        snprintf(log, cap, "title: \"%s\" (a=x-title; cleaned from %u bytes)", cur->text, (unsigned)cur->given);
    } else {
        snprintf(log, cap, "title: \"%s\" (a=x-title)", cur->text);
    }
    return true;
}
