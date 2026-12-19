/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_actions - operator actions with the show-mode rules (ui_actions.h).
 */
#include "ui_actions.h"

#include <stdbool.h>
#include <string.h>

#include "ui_display.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_route.h"
#include "ui_theme.h"

typedef enum { LOCK_NEVER, LOCK_IN_SHOW, LOCK_OUTSIDE_SHOW } lock_t;

static const struct {
    lv_event_code_t event; /* LV_EVENT_LONG_PRESSED = the 2 s hold (long-press time of the touch input) */
    lock_t lock;
    ui_field_t value; /* shown by the widget; UI_FIELDS = none */
} k_act[UI_ACTS] = {
    [UI_ACT_START] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    [UI_ACT_STOP] = {LV_EVENT_LONG_PRESSED, LOCK_NEVER, UI_FIELDS},
    [UI_ACT_SHOW_ENTER] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    [UI_ACT_SHOW_LEAVE] = {LV_EVENT_LONG_PRESSED, LOCK_OUTSIDE_SHOW, UI_FIELDS},
    /* in show mode the hub judges it (U16, control-api.md "Names between films in show mode"): it takes a
     * file that changes only names, languages and program info while no film plays, else it says why */
    [UI_ACT_RELOAD] = {LV_EVENT_CLICKED, LOCK_NEVER, UI_FIELDS},
    [UI_ACT_ROUTING_TEST] = {LV_EVENT_VALUE_CHANGED, LOCK_IN_SHOW, UI_ROUTING_TEST},
    [UI_ACT_MONITOR] = {LV_EVENT_VALUE_CHANGED, LOCK_IN_SHOW, UI_MONITOR},
    [UI_ACT_BRIGHTNESS] = {LV_EVENT_VALUE_CHANGED, LOCK_NEVER, UI_BRIGHTNESS},
    [UI_ACT_THEME] = {LV_EVENT_VALUE_CHANGED, LOCK_IN_SHOW, UI_THEME},
    [UI_ACT_ROUTE_PICK] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    [UI_ACT_ROUTE] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    [UI_ACT_ROUTE_DISMISS] = {LV_EVENT_CLICKED, LOCK_NEVER, UI_FIELDS},
    [UI_ACT_ROUTE_RESET] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    [UI_ACT_MONITOR_BC] = {LV_EVENT_CLICKED, LOCK_IN_SHOW, UI_FIELDS},
    /* when the finger lifts: one hub_ctl call (and journal line) per gesture, not one per step */
    [UI_ACT_MONITOR_VOLUME] = {LV_EVENT_RELEASED, LOCK_NEVER, UI_MONITOR_VOLUME},
    /* leaving show mode is what waits: a tap here answers someone who already asked elsewhere */
    [UI_ACT_PENDING_CONFIRM] = {LV_EVENT_CLICKED, LOCK_NEVER, UI_FIELDS},
    [UI_ACT_PENDING_DECLINE] = {LV_EVENT_CLICKED, LOCK_NEVER, UI_FIELDS},
};

/* Event user data of a wired widget: the action, and 1 + the item of ui_connect_index(). */
#define UD(a, index)   ((uintptr_t)(a) | (uintptr_t)((index) + 1) << 8)
#define UD_ACTION(u)   ((ui_action_t)((u) & 0xFFU))
#define UD_INDEX(u)    ((int)((u) >> 8) - 1)

static const hub_ui_ops_t *s_ops;

void ui_actions_init(const hub_ui_ops_t *ops)
{
    s_ops = ops;
}

/* The hub offers what the action needs (the channel router needs hub_ctl's route command, local
 * listening to a broadcast needs monitor_select_broadcast, its volume monitor_set_volume). */
static bool available(ui_action_t a)
{
    switch (a) {
        case UI_ACT_ROUTE_PICK:
        case UI_ACT_ROUTE:
            return s_ops && s_ops->set_route;
        case UI_ACT_ROUTE_DISMISS:
            return s_ops && s_ops->dismiss_finding;
        case UI_ACT_ROUTE_RESET:
            return s_ops && s_ops->reset_routes;
        case UI_ACT_MONITOR_BC:
            return s_ops && s_ops->monitor_select_broadcast;
        case UI_ACT_MONITOR_VOLUME:
            return s_ops && s_ops->monitor_set_volume;
        case UI_ACT_PENDING_CONFIRM:
        case UI_ACT_PENDING_DECLINE:
            return s_ops && s_ops->get_pending && s_ops->answer_pending;
        default:
            return true;
    }
}

bool ui_action_available(ui_action_t a)
{
    return (unsigned)a < UI_ACTS && available(a);
}

static bool allowed(ui_action_t a)
{
    bool show = ui_get_int(UI_SHOW_MODE, 0) != 0;
    return available(a) && !(k_act[a].lock == LOCK_IN_SHOW && show) && !(k_act[a].lock == LOCK_OUTSIDE_SHOW && !show);
}

/* The last reload's outcome, kept so that its line follows a change of language. */
static struct {
    enum { RELOAD_NONE, RELOAD_OK, RELOAD_OK_NAMES, RELOAD_OK_PLAN, RELOAD_FAILED, RELOAD_REFUSED, RELOAD_HUB_TEXT } kind;
    hub_api_show_names_t rule; /* RELOAD_REFUSED */
    char err[128];             /* RELOAD_HUB_TEXT: the hub's own sentence (a profile error), as it came */
} s_reload;

/* The hub's show-mode refusal of a reload (U16: names only, no film, no sound; hub_api_show_names_text()):
 * not a fault of the file, only "not now", so a warning rather than an error. HUB_API_SHOW_NAMES_OK if not. */
static hub_api_show_names_t show_rule_refusal(const char *err)
{
    for (int r = HUB_API_SHOW_NAMES_NOT_ONLY; r <= HUB_API_SHOW_NAMES_SOUND; r++) {
        if (strcmp(err, hub_api_show_names_text((hub_api_show_names_t)r)) == 0) {
            return (hub_api_show_names_t)r;
        }
    }
    return HUB_API_SHOW_NAMES_OK;
}

/* RELOAD_TEXT / RELOAD_LEVEL for s_reload, in the screen's language (the hub's own sentences as they are). */
static void show_reload(void)
{
    switch (s_reload.kind) {
        case RELOAD_OK:
            ui_set_str(UI_RELOAD_TEXT, 0, TR(RELOAD_OK));
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_OK);
            break;
        case RELOAD_OK_NAMES: /* taken in show mode, between films (U16) */
            ui_set_str(UI_RELOAD_TEXT, 0, TR(RELOAD_OK_NAMES));
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_OK);
            break;
        case RELOAD_OK_PLAN: /* ... with the film's audio plan (ADR-0025) */
            ui_set_str(UI_RELOAD_TEXT, 0, TR(RELOAD_OK_PLAN));
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_OK);
            break;
        case RELOAD_FAILED:
            ui_set_str(UI_RELOAD_TEXT, 0, TR(RELOAD_FAILED));
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_ERROR);
            break;
        case RELOAD_REFUSED:
            ui_set_str(UI_RELOAD_TEXT, 0,
                       s_reload.rule == HUB_API_SHOW_NAMES_NOT_ONLY ? TR(RELOAD_NAMES_NOT_ONLY)
                       : s_reload.rule == HUB_API_SHOW_NAMES_FILM   ? TR(RELOAD_NAMES_FILM)
                                                                    : TR(RELOAD_NAMES_SOUND));
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_WARN);
            break;
        case RELOAD_HUB_TEXT:
            ui_set_str(UI_RELOAD_TEXT, 0, s_reload.err);
            ui_set_int(UI_RELOAD_LEVEL, 0, UI_LEVEL_ERROR);
            break;
        default:
            break;
    }
}

static void reload(void)
{
    if (s_ops->reload_profile == NULL) {
        return;
    }
    char err[128] = "";
    bool show = ui_get_int(UI_SHOW_MODE, 0) != 0;
    if (s_ops->reload_profile(err, sizeof err)) {
        s_reload.kind = RELOAD_OK;
        if (show && s_ops->get_profile) {
            /* Taken in show mode, between films: the rule that let it through (control-api.md "Names between
             * films"): names and languages only, or the film's audio plan too (ADR-0025). The profile before
             * is the model's last reading (once a second). */
            static show_profile_t after; /* about 3 KB: off the LVGL task's stack */
            s_ops->get_profile(&after);
            const char *rule = hub_api_show_taken_rule(ui_model_profile(), &after,
                                                       (uint8_t)ui_get_int(UI_USB_CHANNELS, 0));
            s_reload.kind = strcmp(rule, "plan") == 0 ? RELOAD_OK_PLAN : RELOAD_OK_NAMES;
        }
    } else if (err[0] == 0) {
        s_reload.kind = RELOAD_FAILED;
    } else if ((s_reload.rule = show_rule_refusal(err)) != HUB_API_SHOW_NAMES_OK) {
        s_reload.kind = RELOAD_REFUSED;
    } else {
        s_reload.kind = RELOAD_HUB_TEXT;
        memcpy(s_reload.err, err, sizeof s_reload.err);
    }
    show_reload();
}

void ui_actions_relabel(void)
{
    show_reload();
}

bool ui_action(ui_action_t a, int32_t value)
{
    if ((unsigned)a >= UI_ACTS || !allowed(a)) {
        return false;
    }
    switch (a) {
        case UI_ACT_START:
        case UI_ACT_STOP:
            if (s_ops->set_on_air) {
                s_ops->set_on_air(a == UI_ACT_START);
            }
            break;
        case UI_ACT_SHOW_ENTER:
        case UI_ACT_SHOW_LEAVE:
            if (s_ops->set_show_mode) {
                s_ops->set_show_mode(a == UI_ACT_SHOW_ENTER);
            }
            break;
        case UI_ACT_RELOAD:
            reload();
            break;
        case UI_ACT_ROUTING_TEST:
            ui_set_int(UI_ROUTING_TEST, 0, value != 0);
            if (s_ops->routing_test) {
                s_ops->routing_test(value != 0);
            }
            break;
        case UI_ACT_MONITOR:
            ui_model_set_monitor(value); /* one source at a time */
            if (s_ops->monitor_select) {
                s_ops->monitor_select((int)value - 1); /* 0 = off -> -1; it replaces a broadcast */
            }
            break;
        case UI_ACT_MONITOR_BC:
            if (value < 0 || value >= UI_NB) {
                return false;
            }
            ui_model_set_monitor(UI_MONITOR_BROADCAST + value);
            s_ops->monitor_select_broadcast((int)value);
            break;
        case UI_ACT_MONITOR_VOLUME:
            ui_set_int(UI_MONITOR_VOLUME, 0, value);
            s_ops->monitor_set_volume((int)value);
            break;
        case UI_ACT_BRIGHTNESS:
            ui_set_int(UI_BRIGHTNESS, 0, value);
            ui_display_set_brightness((int)value);
            break;
        case UI_ACT_THEME:
            ui_theme_select((int)value);
            break;
        case UI_ACT_ROUTE_PICK:
            ui_route_pick((int)value);
            break;
        case UI_ACT_ROUTE: {
            int index, ch, ch2;
            ui_route_unpack(value, &index, &ch, &ch2);
            bool suggested = s_ops->apply_suggestion && ch >= 0 && ui_get_int(UI_BC_FINDING, index) &&
                             ui_get_int(UI_BC_FINDING_SUG_CH, index) == ch &&
                             ui_get_int(UI_BC_FINDING_SUG_CH2, index) == ch2;
            if (!(suggested ? s_ops->apply_suggestion(index) : s_ops->set_route(index, ch, ch2))) {
                return false;
            }
            ui_model_update_route(index); /* the page shows it at once, not at the next poll */
            break;
        }
        case UI_ACT_ROUTE_DISMISS:
            s_ops->dismiss_finding((int)value);
            ui_model_update_route((int)value);
            break;
        case UI_ACT_ROUTE_RESET:
            if (!s_ops->reset_routes()) {
                return false;
            }
            for (int i = 0; i < UI_NB; i++) {
                ui_model_update_route(i);
            }
            break;
        case UI_ACT_PENDING_CONFIRM:
        case UI_ACT_PENDING_DECLINE: {
            uint32_t id = (uint32_t)ui_get_int(UI_PENDING_ID, 0); /* the request the dialog shows */
            if (id == 0) {
                return false;
            }
            bool answered = s_ops->answer_pending(id, a == UI_ACT_PENDING_CONFIRM);
            ui_model_pending_answered(); /* the dialog closes either way: false = it no longer waited */
            return answered;
        }
        default:
            break;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Widgets                                                                    */
/* ------------------------------------------------------------------------- */

static int32_t widget_value(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_dropdown_class)) {
        return (int32_t)lv_dropdown_get_selected(obj);
    }
    if (lv_obj_check_type(obj, &lv_buttonmatrix_class)) { /* a row of big buttons, one checked */
        return (int32_t)lv_buttonmatrix_get_selected_button(obj);
    }
#if LV_USE_ROLLER
    if (lv_obj_check_type(obj, &lv_roller_class)) {
        return (int32_t)lv_roller_get_selected(obj);
    }
#endif
    if (lv_obj_check_type(obj, &lv_slider_class)) {
        return lv_slider_get_value(obj);
    }
    return lv_obj_has_state(obj, LV_STATE_CHECKED);
}

static void show_value(lv_obj_t *obj, int32_t v)
{
    if (lv_obj_check_type(obj, &lv_dropdown_class)) {
        lv_dropdown_set_selected(obj, (uint32_t)v);
    } else if (lv_obj_check_type(obj, &lv_buttonmatrix_class)) {
        lv_buttonmatrix_set_one_checked(obj, true);
        lv_buttonmatrix_set_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_CHECKABLE);
        lv_buttonmatrix_clear_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_CHECKED); /* a value past the buttons */
        lv_buttonmatrix_set_button_ctrl(obj, (uint32_t)v, LV_BUTTONMATRIX_CTRL_CHECKED); /* (a broadcast): none */
#if LV_USE_ROLLER
    } else if (lv_obj_check_type(obj, &lv_roller_class)) {
        lv_roller_set_selected(obj, (uint32_t)v, LV_ANIM_OFF);
#endif
    } else if (lv_obj_check_type(obj, &lv_slider_class)) {
        lv_slider_set_value(obj, v, LV_ANIM_OFF);
    } else if (v) {
        lv_obj_add_state(obj, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(obj, LV_STATE_CHECKED);
    }
}

static void on_event(lv_event_t *e)
{
    uintptr_t u = (uintptr_t)lv_event_get_user_data(e);
    ui_action_t a = UD_ACTION(u);
    lv_obj_t *obj = lv_event_get_current_target_obj(e);
    ui_action(a, a == UI_ACT_ROUTE_PICK || a == UI_ACT_MONITOR_BC ? UD_INDEX(u) : widget_value(obj));
    if (k_act[a].value != UI_FIELDS) {
        show_value(obj, ui_get_int(k_act[a].value, 0)); /* undo the change if the action refused it */
    }
}

static void value_observer(lv_observer_t *o, lv_subject_t *s)
{
    show_value(lv_observer_get_target_obj(o), lv_subject_get_int(s));
}

static void lock_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *obj = lv_observer_get_target_obj(o);
    ui_action_t a = (ui_action_t)(uintptr_t)lv_observer_get_user_data(o);
    lock_t lock = k_act[a].lock;
    bool show = lv_subject_get_int(s) != 0;
    bool locked = (lock == LOCK_IN_SHOW && show) || (lock == LOCK_OUTSIDE_SHOW && !show) || !available(a);
    lv_obj_set_state(obj, LV_STATE_DISABLED, locked);
    /* A button matrix draws each button in the button's own state, so a locked row would still
     * look active: lock its buttons too (themes style LV_PART_ITEMS | LV_STATE_DISABLED). */
    if (lv_obj_check_type(obj, &lv_buttonmatrix_class)) {
        if (locked) {
            lv_buttonmatrix_set_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_DISABLED);
        } else {
            lv_buttonmatrix_clear_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_DISABLED);
        }
    }
}

/* index < -1: any item */
static lv_obj_t *find(lv_obj_t *root, ui_action_t a, int index)
{
    if (root == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < lv_obj_get_event_count(root); i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(root, i);
        uintptr_t u = (uintptr_t)lv_event_dsc_get_user_data(d);
        if (lv_event_dsc_get_cb(d) == on_event && UD_ACTION(u) == a && (index < -1 || UD_INDEX(u) == index)) {
            return root;
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); i++) {
        lv_obj_t *found = find(lv_obj_get_child(root, (int32_t)i), a, index);
        if (found) {
            return found;
        }
    }
    return NULL;
}

lv_obj_t *ui_actions_find(lv_obj_t *root, ui_action_t a)
{
    return find(root, a, -2);
}

lv_obj_t *ui_actions_find_index(lv_obj_t *root, ui_action_t a, int index)
{
    return find(root, a, index);
}

void ui_connect_index(lv_obj_t *obj, ui_action_t a, int index)
{
    if (obj == NULL || (unsigned)a >= UI_ACTS) {
        return;
    }
    if (k_act[a].value != UI_FIELDS) {
        lv_subject_add_observer_obj(ui_subject(k_act[a].value, 0), value_observer, obj, NULL);
    }
    lv_obj_add_event_cb(obj, on_event, k_act[a].event, (void *)UD(a, index));
    if (k_act[a].lock != LOCK_NEVER || !available(a)) {
        lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), lock_observer, obj, (void *)(uintptr_t)a);
    }
}

void ui_connect(lv_obj_t *obj, ui_action_t a)
{
    ui_connect_index(obj, a, -1);
}
