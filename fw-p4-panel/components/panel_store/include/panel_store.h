/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_store - the two local copies of the hub (panel_model) and the swap between them. One task writes (the link, or the
 * demo mode), the LVGL task reads. A writer parses into the back copy with no lock and publishes it by swapping a pointer;
 * a reader holds the lock only to copy a struct out, so LVGL never waits for the link or for a parse. In PSRAM.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "panel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Both copies at panel_model_init(). Once, before any reader or writer. ESP_ERR_NO_MEM without PSRAM. */
esp_err_t panel_store_init(void);

/** The copy on show, for as long as the lock is held: copy out what you need, then unlock. Never NULL after init. */
const panel_copy_t *panel_store_lock(void);
void panel_store_unlock(void);

/** The writer: the back copy, holding what is on show now. Only one task may write. */
panel_copy_t *panel_store_back(void);

/** The writer: the back copy goes on show. `last` (may be NULL) runs on it just before, under the lock: what a reader put
 *  on the copy on show since panel_store_back() is carried over there, so nothing falls between the two. */
typedef void (*panel_store_last_fn)(panel_copy_t *back);
void panel_store_publish(panel_store_last_fn last);

/** The local clock (ms since boot), the one the model's now_ms means. */
uint64_t panel_store_now_ms(void);

#ifdef __cplusplus
}
#endif
