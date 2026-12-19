/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_screens - starts the hub UI (study pp.22-24, docs/ui.md "Themes"):
 *   ui_model    everything the screen can show, as LVGL subjects, refreshed at 5 Hz (a running
 *               film's timecode at 25 Hz);
 *   ui_actions  what the operator can do, and when (show mode, 2 s holds);
 *   ui_theme    the layout and look, one exchangeable theme at a time (themes/<id>/);
 *   ui_lang     every text the screen writes itself, from the language pack in use (lang/<code>.json).
 */
#include "ui_screens.h"

#include "ui_actions.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_theme.h"
#include "sdkconfig.h"

#define POLL_MS    200 /* 5 Hz */
#ifdef CONFIG_HUB_UI_NP_POLL_MS
#define NP_POLL_MS CONFIG_HUB_UI_NP_POLL_MS
#else
#define NP_POLL_MS 40  /* 25 Hz: a running film's timecode counts its frames (nothing while none runs) */
#endif

static lv_timer_t *s_refresh, *s_np_refresh;

static void refresh(lv_timer_t *timer)
{
    ui_model_refresh();
}

static void refresh_now_playing(lv_timer_t *timer)
{
    ui_model_refresh_now_playing();
}

/* The language the screen should use (UI_LANG: the profile's ui_lang, else the one at start) changed. */
static void lang_observer(lv_observer_t *o, lv_subject_t *s)
{
    ui_theme_set_language((int)lv_subject_get_int(s));
}

void ui_screens_create(lv_display_t *disp, const hub_ui_ops_t *ops)
{
    ui_fonts_init();
    ui_lang_set(ui_lang_start_index());
    ui_model_init(ops);
    ui_actions_init(ops);
    ui_ov_init(ops);
    ui_theme_build(disp, ui_theme_start_index());
    lv_subject_add_observer(ui_subject(UI_LANG, 0), lang_observer, NULL);
    s_refresh = lv_timer_create(refresh, POLL_MS, NULL);
    s_np_refresh = lv_timer_create(refresh_now_playing, NP_POLL_MS, NULL);
    ui_model_refresh();
}

static bool s_held;

bool ui_screens_refresh_held(void)
{
    return s_held;
}

void ui_screens_hold_refresh(bool hold)
{
    s_held = hold;
    lv_timer_t *timers[] = {s_refresh, s_np_refresh};
    for (size_t i = 0; i < sizeof timers / sizeof timers[0]; i++) {
        if (timers[i] && hold) {
            lv_timer_pause(timers[i]);
        } else if (timers[i]) {
            lv_timer_resume(timers[i]);
        }
    }
}

/* While the screen is dark (ui_display: audio playing), the model is read once a second instead of 5 + 25 times:
 * nothing is shown, and the getters it calls (hub_ctl, audio_hub, net_mcast, hub_link) share locks with the hub's
 * audio and network tasks. Once a second keeps the fields the screen-off decision reads (show mode, now playing, USB,
 * the meters) fresh enough. */
void ui_screens_set_dark(bool dark)
{
    if (s_refresh) {
        lv_timer_set_period(s_refresh, dark ? 1000 : POLL_MS);
    }
    if (s_np_refresh && dark) {
        lv_timer_pause(s_np_refresh);
    } else if (s_np_refresh) {
        lv_timer_resume(s_np_refresh);
    }
    ui_theme_set_dark(dark);
}
