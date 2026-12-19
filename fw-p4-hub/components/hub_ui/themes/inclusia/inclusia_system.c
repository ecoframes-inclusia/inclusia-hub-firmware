/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": SYSTEM (plan section 3.2): nine blocks, each a state and a few lines of plain facts. Refreshed once a second
 * while it shows, and each label only when its text changed.
 */
#include <stdio.h>
#include <string.h>

#include "audio_hub.h"
#include "hub_link.h"
#include "inclusia.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_theme.h"
#include "usb_audio.h"

#define BLOCKS   9
#define CELL_W   410
#define CELL_H   188
#define TOP_Y    8
#define PAD      16
#define TEXT_MAX 320
#define SEP      " \xC2\xB7 "

typedef enum { B_HUB, B_USB, B_BOARDS, B_CARD, B_SOUND, B_NET, B_SD, B_SCREEN, B_LATER } block_id_t;

static struct {
    lv_obj_t *dot[BLOCKS], *text[BLOCKS];
} y;

static void set_block(int b, int level, const char *text)
{
    inc_bg_color(y.dot[b], inc_level_color(level));
    inc_set_text(y.text[b], text);
}

static void fill_hub(char *s, size_t n)
{
    const uint32_t net_ip = ui_ov_network()->ip;
    char addr[64] = "";
    if (net_ip) {
        const uint8_t *ip = (const uint8_t *)&net_ip;
        snprintf(addr, sizeof addr, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    }
    snprintf(s, n, TR(OV_SY_HUB), addr[0] ? addr : TR(OV_SY_NO_ADDRESS), ui_ov_hub_id(), ui_ov_firmware());
    set_block(B_HUB, addr[0] ? UI_LEVEL_OK : UI_LEVEL_WARN, s);
}

static void fill_usb(char *s, size_t n)
{
    snprintf(s, n, "%s\n%s", ui_get_str(UI_USB_SHORT, 0), ui_get_str(UI_USB_DETAIL, 0));
    set_block(B_USB, (int)ui_get_int(UI_USB_LEVEL, 0), s);
}

static void fill_boards(char *s, size_t n)
{
    const hub_api_presentation_t *pr = ui_ov_presentation();
    size_t used = 0;
    int level = UI_LEVEL_OK;
    s[0] = '\0';
    for (int b = 0; b < UI_NL && used < n; b++) {
        const hub_s31_info_t si = *ui_ov_board(b);
        if (si.link_up && si.have_status) {
            used += (size_t)snprintf(s + used, n - used, TR(OV_SY_BOARD), 'A' + b, ui_get_str(UI_TX_BADGE, b), si.have_info ? si.info.fw_version : "-",
                                     si.status.cpu_enc_pct + si.status.cpu_other_pct);
        } else {
            used += (size_t)snprintf(s + used, n - used, TR(OV_SY_BOARD_OFF), 'A' + b, ui_get_str(UI_TX_BADGE, b));
            level = b == 0 ? UI_LEVEL_WARN : level;
        }
    }
    if (pr->presentation_ms && used < n) {
        snprintf(s + used, n - used, TR(OV_SY_T), (unsigned)pr->presentation_ms, (unsigned)(pr->auracast.latency_us / 1000));
    }
    set_block(B_BOARDS, level, s);
}

static void fill_card(char *s, size_t n)
{
    const net_mcast_stats_t *ns = ui_ov_net();
    if (!ns->encoder_registered) {
        set_block(B_CARD, UI_LEVEL_NEUTRAL, TR(OV_SY_CARD_NONE));
        return;
    }
    int streams = 0;
    unsigned long late = 0;
    for (int k = 0; k < HUB_UI_STREAMS; k++) {
        streams += ns->encoder_all >> k & 1U;
        late += ns->encoder_late[k];
    }
    snprintf(s, n, TR(OV_SY_CARD), ns->encoder_adopted ? TR(OV_PH_CARD_RUNNING) : TR(OV_PH_CARD_LOST), streams, (unsigned)ns->encoder_kbps,
             (unsigned)((ns->encoder_load_permille + 5) / 10), late, (unsigned long)ns->encoder_losses);
    set_block(B_CARD, ns->encoder_adopted ? UI_LEVEL_OK : UI_LEVEL_WARN, s);
}

static void fill_sound(char *s, size_t n)
{
    const ui_ov_t *ov = ui_ov_get();
    const hub_ui_monitor_t mon = *ui_ov_monitor();
    audio_hub_line_out_t line;
    audio_hub_get_line_out(&line);
    /* The status cell already says what plays where. */
    size_t used = (size_t)snprintf(s, n, "%s", ov->cell[2][0] ? ov->cell[2] : TR(OV_SY_SOUND_NONE));
    if (line.present && used < n) {
        used += (size_t)snprintf(s + used, n - used, TR(OV_SY_LINE_CHIP), line.chip);
    }
    if (mon.ready && used < n) {
        snprintf(s + used, n - used, TR(OV_SY_VOLUME), (unsigned)mon.volume);
    }
    set_block(B_SOUND, line.state == AUDIO_HUB_LINE_ERROR ? UI_LEVEL_WARN : line.present || mon.ready ? UI_LEVEL_OK : UI_LEVEL_NEUTRAL, s);
}

static void fill_net(char *s, size_t n)
{
    const hub_api_net_t *net = ui_ov_network();
    size_t used = (size_t)snprintf(s, n, "%s", !net->link_up                      ? TR(OV_SY_NET_DOWN)
                                               : net->from == HUB_API_NET_FROM_DHCP    ? TR(OV_SY_NET_DHCP)
                                               : net->from == HUB_API_NET_FROM_SETTING ? TR(OV_SY_NET_SETTING)
                                               : net->from == HUB_API_NET_FROM_BUILD   ? TR(OV_SY_NET_BUILD)
                                                                                       : TR(OV_SY_NET_NONE));
    if (used < n) {
        used += (size_t)snprintf(s + used, n - used, "%s%s", used ? "\n" : "", ui_get_str(UI_MCAST_STATE, 0));
    }
    if (ui_ov_querier()[0] && used < n) {
        used += (size_t)snprintf(s + used, n - used, "\n%s", ui_ov_querier());
    }
    if (used < n) {
        snprintf(s + used, n - used, "\n%s", ui_ov_listeners() ? TR(OV_SY_REPORTS_ON) : TR(OV_SY_REPORTS_OFF));
    }
    set_block(B_NET, (int)ui_get_int(UI_MCAST_LEVEL, 0), s);
}

static void fill_sd(char *s, size_t n)
{
    const bool note = ui_get_int(UI_CARD_NOTE_SHOWN, 0) != 0;
    snprintf(s, n, TR(OV_SY_SD), ui_get_str(UI_PROFILE_NAME, 0), ui_ov_profile_source()[0] ? ui_ov_profile_source() : "-",
             note ? ui_get_str(UI_CARD_NOTE, 0) : TR(OV_SY_SD_OK));
    set_block(B_SD, note ? UI_LEVEL_WARN : UI_LEVEL_OK, s);
}

static void fill_screen(char *s, size_t n)
{
    snprintf(s, n, TR(OV_SY_SCREEN), (int)ui_get_int(UI_BRIGHTNESS, 0), ui_theme_label(ui_theme_active()));
    set_block(B_SCREEN, UI_LEVEL_OK, s);
}

void inc_system_slow(void)
{
    static char s[TEXT_MAX];
    if (y.text[0] == NULL) {
        return;
    }
    fill_hub(s, sizeof s);
    fill_usb(s, sizeof s);
    fill_boards(s, sizeof s);
    fill_card(s, sizeof s);
    fill_sound(s, sizeof s);
    fill_net(s, sizeof s);
    fill_sd(s, sizeof s);
    fill_screen(s, sizeof s);
}

void inc_system_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&y, 0, sizeof y);
    static const ui_text_t titles[BLOCKS] = {UI_T_OV_SY_T_HUB, UI_T_OV_SY_T_USB, UI_T_OV_SY_T_BOARDS, UI_T_OV_SY_T_CARD, UI_T_OV_SY_T_SOUND,
                                             UI_T_OV_SY_T_NET, UI_T_OV_SY_T_SD,  UI_T_OV_SY_T_SCREEN, UI_T_OV_SY_T_LATER};
    for (int b = 0; b < BLOCKS; b++) {
        const int32_t x = INC_MARGIN + (b % 3) * CELL_W, top = TOP_Y + (b / 3) * CELL_H;
        const int32_t pad = b % 3 ? PAD : 0;
        if (b % 3) {
            inc_rule(page, INC_LINE, x, top, 1, CELL_H);
        }
        if (b % 3 == 0) {
            inc_rule(page, INC_LINE, INC_MARGIN, top + CELL_H, 3 * CELL_W + 2, 1);
        }
        y.dot[b] = inc_rule(page, INC_FAINT, x + pad, top + 22, 8, 8);
        lv_obj_set_style_radius(y.dot[b], LV_RADIUS_CIRCLE, 0);
        lv_obj_t *t = inc_label(page, &ui_font_inc_l, INC_TEXT, x + pad + 18, top + 15, CELL_W - pad - 22, 22, LV_TEXT_ALIGN_LEFT);
        lv_label_set_text(t, ui_text(titles[b]));
        y.text[b] = inc_wrap(page, &ui_font_inc_m, INC_DIM, x + pad, top + 44, CELL_W - pad - 12, CELL_H - 50);
    }
    lv_label_set_text(y.text[B_LATER], TR(OV_SY_LATER));
}
