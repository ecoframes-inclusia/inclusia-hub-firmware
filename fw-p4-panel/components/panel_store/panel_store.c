/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_store: see panel_store.h. On the PC (fw-p4-panel/preview) there is one thread and no lock. */
#include "panel_store.h"

#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_lock;
#define COPY_ALLOC()  heap_caps_malloc(sizeof(panel_copy_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define LOCK_CREATE() ((s_lock = xSemaphoreCreateMutex()) != NULL)
#define LOCK()        xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK()      xSemaphoreGive(s_lock)
#else
#define COPY_ALLOC()  malloc(sizeof(panel_copy_t))
#define LOCK_CREATE() true
#define LOCK()        ((void)0)
#define UNLOCK()      ((void)0)
#endif

static panel_copy_t *s_front, *s_back;

esp_err_t panel_store_init(void)
{
    s_front = COPY_ALLOC();
    s_back = COPY_ALLOC();
    if (s_front == NULL || s_back == NULL || !LOCK_CREATE()) {
        return ESP_ERR_NO_MEM;
    }
    panel_model_init(s_front);
    panel_model_init(s_back);
    return ESP_OK;
}

const panel_copy_t *panel_store_lock(void)
{
    LOCK();
    return s_front;
}

void panel_store_unlock(void)
{
    UNLOCK();
}

panel_copy_t *panel_store_back(void)
{
    LOCK();
    memcpy(s_back, s_front, sizeof *s_back);
    UNLOCK();
    return s_back;
}

void panel_store_publish(panel_store_last_fn last)
{
    LOCK();
    if (last != NULL) {
        last(s_back);
    }
    panel_copy_t *const t = s_front;
    s_front = s_back;
    s_back = t;
    UNLOCK();
}

uint64_t panel_store_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}
