/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub's net_mcast as hub_ui reads it, from the local copy: the real header, no network on this board. */
#include "net_mcast.h"
#include "panel_store.h"

void net_mcast_get_stats(net_mcast_stats_t *out)
{
    *out = panel_store_lock()->s.net;
    panel_store_unlock();
}
