/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_cache - the answer cache of the polled reads (hub_api.h "The answer cache"; control-api.md "How fresh
 * the answers are"). Pure C: the lock is the caller's, the buffer too.
 */
#include <string.h>

#include "hub_api.h"

uint32_t hub_api_cache_max_age_ms(hub_api_cache_id_t id)
{
    switch (id) {
        case HUB_API_CACHE_STATUS:
            return HUB_API_CACHE_STATUS_MS;
        case HUB_API_CACHE_INFO:
            return HUB_API_CACHE_INFO_MS;
        default:
            return 0;
    }
}

bool hub_api_cache_fresh(uint32_t built_ms, uint32_t built_gen, uint32_t now_ms, uint32_t gen, uint32_t max_age_ms)
{
    return max_age_ms != 0 && built_gen == gen && (uint32_t)(now_ms - built_ms) < max_age_ms;
}

static void lock(const hub_api_cache_t *c)
{
    if (c->lk.lock != NULL) {
        c->lk.lock(c->lk.arg);
    }
}

static void unlock(const hub_api_cache_t *c)
{
    if (c->lk.unlock != NULL) {
        c->lk.unlock(c->lk.arg);
    }
}

void hub_api_cache_init(hub_api_cache_t *c, char *buf, size_t cap, const hub_api_cache_lock_t *lk)
{
    memset(c, 0, sizeof *c);
    if (buf != NULL && cap > 0) {
        c->buf = buf;
        c->cap = cap;
        buf[0] = '\0';
    }
    if (lk != NULL) {
        c->lk = *lk;
    }
}

size_t hub_api_cache_answer(hub_api_cache_t *c, uint32_t now_ms, uint32_t gen, uint32_t max_age_ms,
                            hub_api_cache_build_fn build, void *ctx, char *out, size_t cap, int *status, bool *hit)
{
    bool scratch;
    if (hit == NULL) {
        hit = &scratch;
    }
    *hit = false;
    lock(c);
    if (c->valid && c->len < cap && hub_api_cache_fresh(c->built_ms, c->gen, now_ms, gen, max_age_ms)) {
        memcpy(out, c->buf, c->len + 1); /* with its NUL */
        *status = c->status;
        const size_t len = c->len;
        c->hits++;
        unlock(c);
        *hit = true;
        return len;
    }
    c->builds++;
    unlock(c);

    const size_t len = build(ctx, out, cap, status); /* no lock held: the build asks the hub's modules */

    lock(c);
    /* Keep it unless a build that started later was kept meanwhile (its moment is newer). */
    const bool newer_kept = c->valid && (int32_t)(c->built_ms - now_ms) > 0;
    if (*status == 200 && len < cap && c->buf != NULL && len < c->cap && !newer_kept) {
        memcpy(c->buf, out, len);
        c->buf[len] = '\0';
        c->len = len;
        c->status = *status;
        c->built_ms = now_ms;
        c->gen = gen;
        c->valid = true;
    } else {
        c->not_kept++;
    }
    unlock(c);
    return len;
}

void hub_api_cache_drop(hub_api_cache_t *c)
{
    lock(c);
    c->valid = false;
    unlock(c);
}
