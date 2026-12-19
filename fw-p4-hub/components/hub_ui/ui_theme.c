/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_theme - theme registry and switching (ui_theme.h).
 */
#include "ui_theme.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "ui_actions.h"
#include "ui_model.h"
#include "ui_route.h"

static const char *TAG = "ui_theme";

/* Every theme in the firmware, in picker order. */
extern const ui_theme_t ui_theme_hifi_blue, ui_theme_camera, ui_theme_inclusia;
static const ui_theme_t *const s_themes[] = {
    &ui_theme_hifi_blue,
    &ui_theme_camera,
    &ui_theme_inclusia, /* only by CONFIG_HUB_UI_THEME or the preview's -Theme until its pages are there (redesign S4) */
};
#define THEMES        ((int)(sizeof s_themes / sizeof s_themes[0]))

/* In the pickers. The Inclusia theme is laid out for 1280x720, with all its pages built at once (plan R3): only there, and
 * with an LVGL pool that holds them. */
static int themes_listed(void)
{
    const lv_display_t *d = lv_display_get_default();
    const bool fits = d && lv_display_get_horizontal_resolution(d) == 1280 && lv_display_get_vertical_resolution(d) == 720;
    return fits && LV_MEM_SIZE >= 200U * 1024U ? THEMES : THEMES - 1;
}

static lv_display_t *s_disp;
static int s_active = -1;
static int s_start = -1;
static bool s_switch_pending;
static int s_keep_page = -1; /* a rebuild for another language comes back to this page */

int ui_theme_count(void)
{
    return themes_listed();
}

const ui_theme_t *ui_theme_get(int index)
{
    return index >= 0 && index < THEMES ? s_themes[index] : NULL;
}

int ui_theme_find(const char *id)
{
    for (int i = 0; id && i < THEMES; i++) {
        if (strcmp(s_themes[i]->id, id) == 0) {
            return i;
        }
    }
    return -1;
}

int ui_theme_active(void)
{
    return s_active;
}

bool ui_theme_set_start(const char *id)
{
    s_start = ui_theme_find(id);
    return s_start >= 0;
}

int ui_theme_start_index(void)
{
    if (s_start >= 0) {
        return s_start;
    }
    int i = ui_theme_find(CONFIG_HUB_UI_THEME);
    if (i < 0) {
        ESP_LOGW(TAG, "no theme \"%s\" (CONFIG_HUB_UI_THEME): using \"%s\"", CONFIG_HUB_UI_THEME, s_themes[0]->id);
        i = 0;
    }
    return i;
}

void ui_theme_build(lv_display_t *disp, int index)
{
    if (index < 0 || index >= THEMES) {
        index = 0;
    }
    s_disp = disp;
    /* A new empty screen first, and the old one deleted before the theme builds: two complete
     * UIs never share the LVGL heap. Deleting the widgets also removes their bindings. */
    lv_obj_t *old = lv_display_get_screen_active(disp);
    lv_display_t *def = lv_display_get_default();
    lv_display_set_default(disp);
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_display_set_default(def);
    lv_screen_load(scr);
    if (old) {
        lv_obj_delete(old);
    }
    s_active = index;
    ui_set_int(UI_THEME, 0, index);
    ui_route_set_page(-1); /* the theme names its channel router page when it builds it */
    s_themes[index]->build(disp, scr);
    ESP_LOGI(TAG, "theme \"%s\"", s_themes[index]->id);
}

static void switch_cb(void *arg)
{
    s_switch_pending = false;
    ui_theme_build(s_disp, (int)(intptr_t)arg);
    if (s_keep_page >= 0) {
        ui_theme_show_page(s_keep_page);
        s_keep_page = -1;
    }
}

void ui_theme_select(int index)
{
    if (index < 0 || index >= THEMES || index == s_active || s_disp == NULL || s_switch_pending) {
        ui_set_int(UI_THEME, 0, s_active); /* the picker shows the active theme again */
        return;
    }
    s_switch_pending = lv_async_call(switch_cb, (void *)(intptr_t)index) == LV_RESULT_OK;
}

const char *ui_theme_options(void)
{
    static char buf[256];
    size_t n = 0;
    buf[0] = '\0';
    for (int i = 0; i < themes_listed() && n < sizeof buf; i++) {
        n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s", i ? "\n" : "", ui_text(s_themes[i]->label));
    }
    return buf;
}

const char *ui_theme_label(int index)
{
    return index >= 0 && index < THEMES ? ui_text(s_themes[index]->label) : "";
}

void ui_theme_set_language(int lang)
{
    if (!ui_lang_set(lang)) {
        return;
    }
    ESP_LOGI(TAG, "language \"%s\"", ui_lang_code(ui_lang_active()));
    ui_model_relabel();
    ui_actions_relabel();
    if (s_active < 0 || s_disp == NULL || s_switch_pending) {
        return; /* no theme yet: it is built in the new language; a switch under way builds in it too */
    }
    s_keep_page = ui_theme_page_now();
    s_switch_pending = lv_async_call(switch_cb, (void *)(intptr_t)s_active) == LV_RESULT_OK;
}

int ui_theme_page_count(void)
{
    return s_active >= 0 ? s_themes[s_active]->pages : 0;
}

const char *ui_theme_page_id(int page)
{
    return page >= 0 && page < ui_theme_page_count() ? s_themes[s_active]->page_ids[page] : "?";
}

unsigned ui_theme_page_role(int page)
{
    return page >= 0 && page < ui_theme_page_count() && s_themes[s_active]->page_roles
               ? s_themes[s_active]->page_roles[page]
               : 0;
}

bool ui_theme_page_shown(int page)
{
    return page >= 0 && page < ui_theme_page_count() &&
           (s_themes[s_active]->page_shown == NULL || s_themes[s_active]->page_shown(page));
}

int ui_theme_page_now(void)
{
    return s_active >= 0 && s_themes[s_active]->page_now ? s_themes[s_active]->page_now() : 0;
}

void ui_theme_set_dark(bool dark)
{
    if (s_active >= 0 && s_themes[s_active]->set_dark) {
        s_themes[s_active]->set_dark(dark);
    }
}

void ui_theme_show_page(int page)
{
    if (page >= 0 && page < ui_theme_page_count() && s_themes[s_active]->show_page) {
        s_themes[s_active]->show_page(page);
    }
}
