/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * auracast_meta — everything an Auracast broadcast announces about itself, as plain C:
 * BAP LC3 presets, the BIS airtime model, LTV codec configuration and metadata,
 * BASE build/parse, the PBP extended-advertising payload, a stable Broadcast_ID and
 * the Broadcast Audio URI for QR codes. No ESP-IDF dependency; see docs/auracast-metadata.md.
 */
#pragma once

#include "am_presets.h"
#include "am_airtime.h"
#include "am_ltv.h"
#include "am_base.h"
#include "am_adv.h"
#include "am_uri.h"
