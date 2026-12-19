/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api's large scratch statics (a show_profile_t is 2112 bytes) go to PSRAM on the hub: EXT_RAM_BSS_ATTR keeps them
 * out of the internal RAM that the DMA-capable heap shares (2026-11-05: the line-out plan's one scratch profile
 * cost 2176 B of dram1.bss and about 2.1 KB of the DMA-capable low). Plain statics on the PC, and in a build without
 * CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY (esp_attr.h then defines the attribute empty).
 */
#pragma once

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define HUB_API_EXT_BSS EXT_RAM_BSS_ATTR
#else
#define HUB_API_EXT_BSS
#endif
