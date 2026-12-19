/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub's audio_hub as hub_ui reads it, from the local copy: the real header, no audio on this board. */
#include "audio_hub.h"
#include "panel_store.h"

void audio_hub_get_stats(audio_hub_stats_t *out)
{
    *out = panel_store_lock()->s.audio;
    panel_store_unlock();
}

void audio_hub_get_line_out(audio_hub_line_out_t *out)
{
    panel_model_line_out(panel_store_lock(), out);
    panel_store_unlock();
}
