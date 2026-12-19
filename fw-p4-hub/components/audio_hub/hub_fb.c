/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_fb.h"

void hub_fb_init(hub_fb_t *fb, float boost_hz)
{
    fb->boost_hz = boost_hz;
    hub_fb_reset(fb);
}

void hub_fb_reset(hub_fb_t *fb)
{
    fb->err_filt = 0;
    fb->integ = 0;
}

/* The P part: HUB_FB_KP within one block of the target, HUB_FB_KP_FAR for the error beyond it. */
static float p_part(float err)
{
    if (err > HUB_FB_NEAR_FRAMES) {
        return HUB_FB_KP * HUB_FB_NEAR_FRAMES + HUB_FB_KP_FAR * (err - HUB_FB_NEAR_FRAMES);
    }
    if (err < -HUB_FB_NEAR_FRAMES) {
        return -HUB_FB_KP * HUB_FB_NEAR_FRAMES + HUB_FB_KP_FAR * (err + HUB_FB_NEAR_FRAMES);
    }
    return HUB_FB_KP * err;
}

float hub_fb_update(hub_fb_t *fb, uint32_t level_frames, uint32_t target_frames)
{
    float err = (float)target_frames - (float)level_frames; /* positive: FIFO too low -> ask for more */
    fb->err_filt += HUB_FB_ALPHA * (err - fb->err_filt);
    float hi = HUB_FB_LIMIT_HZ;
    if (fb->boost_hz > HUB_FB_LIMIT_HZ && fb->err_filt > 0) {
        hi = fb->boost_hz;
    }
    const float p = p_part(fb->err_filt);
    /* The integrator holds the clock difference only: it integrates within HUB_FB_I_ZONE of the target and never
     * further into a limit, so a long deficit (a dry spell, the laptop's bad mode) does not wind it up. */
    const float step = HUB_FB_KI * fb->err_filt;
    if (fb->err_filt <= HUB_FB_I_ZONE && fb->err_filt >= -HUB_FB_I_ZONE &&
        !(step > 0 && p + fb->integ >= hi) && !(step < 0 && p + fb->integ <= -HUB_FB_LIMIT_HZ)) {
        fb->integ += step;
    }
    if (fb->integ > HUB_FB_LIMIT_HZ) {
        fb->integ = HUB_FB_LIMIT_HZ;
    } else if (fb->integ < -HUB_FB_LIMIT_HZ) {
        fb->integ = -HUB_FB_LIMIT_HZ;
    }
    float adj = p + fb->integ;
    if (adj > hi) {
        adj = hi;
    } else if (adj < -HUB_FB_LIMIT_HZ) {
        adj = -HUB_FB_LIMIT_HZ;
    }
    return adj;
}
