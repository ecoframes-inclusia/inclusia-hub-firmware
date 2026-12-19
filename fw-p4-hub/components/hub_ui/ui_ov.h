/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_ov - what the "inclusia" theme's OVERVIEW shows (plan S2), as one plain snapshot rather than model subjects: up to 16
 * columns of levels would be hundreds of subjects on the LVGL heap, and the meters redraw only what moved anyway (R7).
 * Read in the LVGL task by the theme's own timers, which stop while the screen is dark (R12): levels every
 * UI_OV_METER_MS (10 times a second unless CONFIG_HUB_UI_METER_MS is lower), everything else once a second. Reads only
 * hub_ui_ops_t and the snapshots a remote screen can get too (plan 4.4). Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hub_link.h"
#include "hub_ui.h"
#include "net_mcast.h"
#include "sdkconfig.h"
#include "ui_meter.h"
#include "ui_verdict.h"
#include "ui_versions.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The hub's levels come every 100 ms (PANEL_LEVELS on the panel P4, the same rhythm on the hub). The theme's numbers, lamps
 * and other pages keep that rhythm; OVERVIEW's bars are drawn every UI_OV_METER_MS (Kconfig HUB_UI_METER_MS: 100 = with
 * each new reading, as before; the panel P4 sets 20). Below 100 the bars follow their readings (ui_meter_follow()): up at
 * once, down at most 20 dB/s. The preview: .\tools\ui_sim.ps1 -MeterMs 20. */
#define UI_OV_LEVELS_MS 100
#ifndef CONFIG_HUB_UI_METER_MS
#define CONFIG_HUB_UI_METER_MS 100 /* builds without hub_ui's Kconfig: as before */
#endif
#define UI_OV_METER_MS  (CONFIG_HUB_UI_METER_MS < UI_OV_LEVELS_MS ? CONFIG_HUB_UI_METER_MS : UI_OV_LEVELS_MS)
#define UI_OV_FOLLOW    (UI_OV_METER_MS < UI_OV_LEVELS_MS)

#define UI_OV_CELLS      4
#define UI_OV_CELL_TEXT  224 /* a film's title alone can take 131 bytes */
#define UI_OV_SHOWN      6 /* the alarms the sheet lists */

/* The headphones chip of a column. */
typedef enum { UI_OV_AIR_NONE = 0, UI_OV_AIR_ON, UI_OV_AIR_WAITING, UI_OV_AIR_NO_LINK } ui_ov_air_t;

typedef struct {
    float rms_db[2];
    ui_meter_state_t meter[2]; /* [0] the left or only bar, [1] the right */
    ui_meter_hold_t hold[2];
    ui_meter_follow_t rms_bar[2], peak_bar[2]; /* only while UI_OV_FOLLOW */
    bool clip, silent, route;  /* the warning line over the column */
    int64_t quiet_since_ms;    /* since when it has been silent; 0 = not silent */
    uint8_t air;               /* ui_ov_air_t */
    bool phones_known;
    uint16_t phones;
    bool speaker, line;
} ui_ov_col_t;

typedef struct {
    ui_versions_t vers;
    uint32_t vers_gen;          /* changes when the columns do (once per film, or a language or profile change) */
    ui_ov_col_t col[UI_VERS_MAX];

    bool running;               /* sound comes in (the levels mean something) */
    int languages;              /* the Show Player's count: distinct names on the air */
    int phones;                 /* phones listening, -1 = not known */

    char air_top[32];           /* "ON AIR 4/4" */
    char air_line[48];          /* "4 of 4 on air" */
    char usb[24];               /* "USB 16 ch" */
    char phones_top[24];        /* "105 phones" */
    uint8_t usb_level, phones_level; /* ui_level_t */
    char cell[UI_OV_CELLS][UI_OV_CELL_TEXT];
    uint8_t cell_level[UI_OV_CELLS]; /* ui_level_t */
    /* The film cell's shorter forms, for the theme to fall back on: a title that long does not leave room for all of it
     * (R13: never dots). Without the state; the title alone. */
    char film_short[2][UI_OV_CELL_TEXT];

    /* The summary line. */
    char headline[UI_TROUBLE_TEXT];
    char todo[UI_TROUBLE_TEXT + 40]; /* "What to do: ..."; "" when all is well */
    char alarms[32];            /* "No alarms" */
    uint8_t level;              /* ui_level_t: OK, WARN, ERROR */
    int shown_n;                /* the problems shown now (they lasted 3 s) */
    ui_trouble_t shown[UI_OV_SHOWN];
    uint32_t shown_gen;         /* changes with the list */
    ui_calm_t calm;
} ui_ov_t;

void ui_ov_init(const hub_ui_ops_t *ops);
const ui_ov_t *ui_ov_get(void);

/* The last slow tick's reads, for the theme's other pages: read once, whoever shows them. */
const hub_ui_ops_t *ui_ov_ops(void);
const show_profile_t *ui_ov_profile(void);
const net_mcast_stats_t *ui_ov_net(void);
const hub_ui_plan_t *ui_ov_plan(void);
/** The listeners per hub stream: stream[k + 1] is stream k; NULL while the hub takes no reports. */
const hub_api_lsn_view_t *ui_ov_listeners(void);
const hub_api_lsn_summary_t *ui_ov_summary(void);
const hub_api_presentation_t *ui_ov_presentation(void);
const hub_ui_captions_t *ui_ov_captions(void);
const hub_api_net_t *ui_ov_network(void);
const hub_ui_monitor_t *ui_ov_monitor(void);
const hub_s31_info_t *ui_ov_board(int board);
/** Phone-only stream i's state on the hub (0..11), NULL when the hub does not report it. */
const hub_api_phone_live_t *ui_ov_phone_live(int i);
const char *ui_ov_querier(void);
const char *ui_ov_hub_id(void);
const char *ui_ov_profile_source(void);
/** The hub's firmware version. */
const char *ui_ov_firmware(void);

/** The levels, the warning line (every UI_OV_METER_MS while OVERVIEW shows). now_ms: the hub's uptime. */
void ui_ov_tick_levels(int64_t now_ms);
/** The columns, the chips, the status cells, the summary and the alarms (1 Hz). */
void ui_ov_tick_slow(int64_t now_ms);

#ifdef __cplusplus
}
#endif
