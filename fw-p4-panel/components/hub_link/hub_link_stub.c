/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub's hub_link as hub_ui reads it, from the local copy: the real header, no S31 on this board. */
#include <string.h>

#include "hub_link.h"
#include "panel_store.h"

void hub_link_get(int idx, hub_s31_info_t *out)
{
    if (idx < 0 || idx >= HUB_LINKS) {
        memset(out, 0, sizeof *out);
        return;
    }
    *out = panel_store_lock()->s.s31[idx];
    panel_store_unlock();
}

const char *hub_link_state_name(hub_s31_state_t s)
{
    switch (s) {
        case HUB_S31_OFFLINE:
            return "offline";
        case HUB_S31_HANDSHAKE:
            return "handshake";
        case HUB_S31_CONFIGURING:
            return "configuring";
        case HUB_S31_READY:
            return "ready";
    }
    return "?";
}
