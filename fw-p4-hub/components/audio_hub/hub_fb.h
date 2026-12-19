/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_fb - the USB feedback controller of audio_hub's audio task (pure C, host-tested in
 * test/test_hub_cushion.c and, with the whole USB input, test/test_hub_sample_true.c). Once per block that read a
 * whole block it gets the input level after the read and answers how many Hz above or below 48 kHz to ask the
 * laptop for, so the level stays at the target (CONFIG_HUB_USB_TARGET_MS).
 *
 * Calm (2026-10-09, p4-audio/sample-true; docs/runbooks/p4-audio-usb-input.md section 10): the controller used
 * since 2026-09 (P 0.5 Hz per frame on a 100 ms average of the level error, I 0.4 Hz per frame per second) is a
 * second-order loop with a damping of about 0.4 and a period of about 11 s: on the 16-channel kit every slow block,
 * catch-up and lost packet rang it, the feedback moved 47977..48141 Hz within seconds and the laptop's rate
 * -373..+478 ppm per 5 s, alternating window by window. Now:
 *   - the level error is averaged over 250 ms (HUB_FB_ALPHA): one block read late or early (the level 1-4 ms off
 *     for a block) moves the feedback by a fraction of a Hz;
 *   - P is 0.2 Hz per frame within one block of the target (HUB_FB_NEAR_FRAMES) and 0.5 Hz per frame (as before)
 *     for the error beyond it, so a large error (a refill, a laptop far off) is corrected as fast as before;
 *   - I gives the loop a damping of 0.7 against that P (an overshoot of about 5 %, no ringing, a time constant of
 *     about 10 s); it takes up the clock difference between the laptop and the hub (tens of ppm), the level
 *     meanwhile at most a quarter frame per ppm off the target (100 ppm: 24 frames, 0.5 ms). It integrates only
 *     within HUB_FB_I_ZONE of the target and never further into a limit: a long deficit (a dry spell, the
 *     laptop's bad mode without concealment) hardly winds it up, so the level is back soon after the deficit.
 * Both stay within +-HUB_FB_LIMIT_HZ (+-0.5 %), as Windows' range check needs.
 *
 * Boost (2026-10-02 night, bench round 3: the laptop under load left 1 ms slots empty and the feedback
 * sat at +0.5 %): with boost_hz above HUB_FB_LIMIT_HZ, while the filtered level is below the target the
 * upper limit is boost_hz instead, so the P part can ask for more the lower the level is (0.5 Hz per
 * frame short beyond the first block: +900 Hz is about 40 ms below the target). The integrator and the lower
 * limit stay at +-HUB_FB_LIMIT_HZ, so the boost ends by itself once the level is back. boost_hz 0 = no boost
 * (the show default).
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_FB_KP          0.2f      /* Hz per frame of level error within HUB_FB_NEAR_FRAMES */
#define HUB_FB_KP_FAR      0.5f      /* Hz per frame for the error beyond it (the gain used until 2026-10-09) */
#define HUB_FB_NEAR_FRAMES 240.0f    /* one block (5 ms) */
#define HUB_FB_KI          0.0001f   /* Hz per frame per block: damping 0.7 against HUB_FB_KP at 200 blocks a second */
#define HUB_FB_I_ZONE      120.0f    /* the integrator works within this many frames of the target (2.5 ms) */
#define HUB_FB_ALPHA       0.02f     /* EMA of the level error: 250 ms */
#define HUB_FB_LIMIT_HZ    240.0f    /* +-0.5 % */

typedef struct {
    float err_filt;     /* frames below the target, filtered (positive: too low) */
    float integ;        /* Hz */
    float boost_hz;     /* upper limit while below the target; <= HUB_FB_LIMIT_HZ: no boost */
} hub_fb_t;

void hub_fb_init(hub_fb_t *fb, float boost_hz);

/** A new stream: forget the error and the integrator (the boost setting stays). */
void hub_fb_reset(hub_fb_t *fb);

/** One block: the level after its read and the target, in frames. Returns the adjustment in Hz. */
float hub_fb_update(hub_fb_t *fb, uint32_t level_frames, uint32_t target_frames);

#ifdef __cplusplus
}
#endif
