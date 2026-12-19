/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_plan - the film audio plan's texts (ui_plan.h).
 */
#include "ui_plan.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ui_lang.h"

/* Append to buf (cut at its end, always terminated). */
static void put(char *buf, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void put(char *buf, size_t len, const char *fmt, ...)
{
    size_t n = strlen(buf);
    if (n + 1 >= len) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + n, len - n, fmt, ap);
    va_end(ap);
}

static const char *reason_text(unsigned reason)
{
    switch (reason) {
        case HUB_API_PLAN_BUILD:
            return TR(PLAN_WHY_BUILD);
        case HUB_API_PLAN_CPU:
            return TR(PLAN_WHY_CPU);
        case HUB_API_PLAN_AIRTIME:
            return TR(PLAN_WHY_AIRTIME);
        case HUB_API_PLAN_FORCED:
            return TR(PLAN_WHY_FORCED);
    }
    return "?";
}

const char *ui_plan_text(const hub_api_plan_t *plan, char *buf, size_t len)
{
    if (len == 0) {
        return buf;
    }
    buf[0] = '\0';
    if (plan->streams == 0) {
        put(buf, len, "%s", TR(PLAN_NONE));
        return buf;
    }
    put(buf, len, plan->streams == 1 ? TR(PLAN_HEAD_ONE) : TR(PLAN_HEAD_OTHER), (unsigned)plan->streams,
        (unsigned)plan->bitrate_kbps, reason_text(plan->reason));
    if (plan->laptop_encoded != 0 || plan->quiet != 0) {
        put(buf, len, TR(PLAN_BY_HUB), (unsigned)plan->hub_encoded);
        if (plan->laptop_encoded != 0) {
            put(buf, len, TR(PLAN_BY_LAPTOP), (unsigned)plan->laptop_encoded);
        }
        if (plan->quiet != 0) {
            put(buf, len, TR(PLAN_QUIET), (unsigned)plan->quiet);
        }
    }
    put(buf, len, "%s", TR(PLAN_END));
    return buf;
}

ui_plan_level_t ui_plan_level(const hub_api_plan_t *plan, const hub_api_laptop_t *laptop)
{
    if (laptop->hub_overload) {
        return UI_PLAN_ERROR;
    }
    if (plan->quiet != 0) {
        return UI_PLAN_WARN;
    }
    return plan->streams == 0 ? UI_PLAN_NEUTRAL : UI_PLAN_OK;
}

const char *ui_plan_note(const hub_api_plan_t *plan, const hub_api_laptop_t *laptop, const char *quiet_names,
                         char *buf, size_t len)
{
    if (len == 0) {
        return buf;
    }
    buf[0] = '\0';
    if (laptop->hub_overload) {
        put(buf, len, "%s", TR(PLAN_NOTE_OVERLOAD));
        return buf;
    }
    if (plan->laptop == HUB_API_LAPTOP_UNMAPPED) {
        put(buf, len, "%s", TR(PLAN_NOTE_UNMAPPED));
    }
    if (plan->quiet != 0) {
        if (buf[0]) {
            put(buf, len, " ");
        }
        if (quiet_names && quiet_names[0]) {
            put(buf, len, TR(PLAN_NOTE_QUIET_NAMED), quiet_names);
        } else {
            put(buf, len, TR(PLAN_NOTE_QUIET), (unsigned)plan->quiet);
        }
        if (plan->laptop == HUB_API_LAPTOP_WAITING) {
            put(buf, len, " %s", TR(PLAN_NOTE_NOT_HEARD));
        }
    }
    return buf;
}

const char *ui_plan_setting(unsigned hub_encode_max, unsigned quality_kbps, char *buf, size_t len)
{
    char k[96], q[96];
    if (hub_encode_max) {
        snprintf(k, sizeof k, "%u", hub_encode_max);
    } else {
        snprintf(k, sizeof k, "%s", TR(PLAN_K_BUILD));
    }
    if (quality_kbps) {
        snprintf(q, sizeof q, TR(PLAN_QUALITY_KBPS), quality_kbps);
    } else {
        snprintf(q, sizeof q, "%s", TR(PLAN_QUALITY_AUTO));
    }
    snprintf(buf, len, TR(PLAN_SETTING), k, q);
    return buf;
}

const char *ui_plan_health_text(unsigned health)
{
    switch (health) {
        case HUB_API_HEALTH_WAITING:
            return TR(SRC_WAITING);
        case HUB_API_HEALTH_LATE:
            return TR(SRC_LATE);
        case HUB_API_HEALTH_MISSING:
            return TR(SRC_MISSING);
        case HUB_API_HEALTH_UNMAPPED:
            return TR(SRC_UNMAPPED);
        case HUB_API_HEALTH_OVERLOAD:
            return TR(SRC_OVERLOAD);
    }
    return "";
}

const char *ui_plan_source_text(const hub_api_stream_src_t *src, char *buf, size_t len)
{
    const char *s = src->source == HUB_API_SOURCE_HUB      ? TR(SRC_HUB)
                    : src->source == HUB_API_SOURCE_LAPTOP ? TR(SRC_LAPTOP)
                    : src->source == HUB_API_SOURCE_NONE   ? TR(SRC_QUIET)
                                                           : "";
    const char *h = s[0] ? ui_plan_health_text(src->health) : "";
    if (h[0]) {
        snprintf(buf, len, TR(SRC_WITH_HEALTH), s, h);
    } else {
        snprintf(buf, len, "%s", s);
    }
    return buf;
}

ui_plan_level_t ui_plan_source_level(const hub_api_stream_src_t *src)
{
    if (src->source == HUB_API_SOURCE_OFF || src->source > HUB_API_SOURCE_NONE) {
        return UI_PLAN_NEUTRAL;
    }
    if (src->health == HUB_API_HEALTH_OVERLOAD) {
        return UI_PLAN_ERROR;
    }
    return src->source == HUB_API_SOURCE_NONE || src->health != HUB_API_HEALTH_OK ? UI_PLAN_WARN : UI_PLAN_OK;
}
