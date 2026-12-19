/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub's usb_audio as hub_ui reads it, from the local copy: the real header, no USB sound card on this board.
 * usb_audio_channels() answers status.usb.channels: 16 on the hub's wide path, where the hub's own call stays 8 (see
 * panel_model.h). The strings stay valid until the next call of the same function: only the LVGL task calls them. */
#include <stdio.h>
#include <string.h>

#include "panel_store.h"
#include "usb_audio.h"

uint8_t usb_audio_channels(void)
{
    const uint8_t n = panel_model_usb_channels(panel_store_lock());
    panel_store_unlock();
    return n;
}

const char *usb_audio_product(void)
{
    static char s[PANEL_TEXT_MAX];
    snprintf(s, sizeof s, "%s", panel_model_usb_card(panel_store_lock()));
    panel_store_unlock();
    return s;
}

const char *usb_audio_port(void)
{
    static char s[PANEL_TEXT_MAX];
    snprintf(s, sizeof s, "%s", panel_model_usb_port(panel_store_lock()));
    panel_store_unlock();
    return s;
}

bool usb_audio_card_decided(void)
{
    const bool decided = panel_model_usb_card_decided(panel_store_lock());
    panel_store_unlock();
    return decided;
}

bool usb_audio_streaming(void)
{
    const bool on = panel_store_lock()->s.usb.streaming;
    panel_store_unlock();
    return on;
}

void usb_audio_get_status(usb_audio_status_t *st)
{
    *st = panel_store_lock()->s.usb;
    panel_store_unlock();
}
