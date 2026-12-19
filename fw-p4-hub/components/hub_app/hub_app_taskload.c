/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "hub_app_taskload.h"

#include "sdkconfig.h"

#if CONFIG_HUB_TASK_LOAD

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "task_load.h"

#define PERIOD_MS 10000
#define TOP_N     10
#define LINE_LEN  256

static const char *TAG = "task_load";

/* Copy the kernel's task table into out (at most cap rows; 0 when the table is bigger). *wall gets the
 * run-time counter, which counts once for the whole chip: one core's time. The kernel holds its lock only
 * while it fills tmp; the copying and the printing happen outside. */
static size_t take_sample(TaskStatus_t *tmp, size_t cap, task_load_sample_t *out, uint64_t *wall)
{
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t n = uxTaskGetSystemState(tmp, (UBaseType_t)cap, &total);
    *wall = total;
    for (UBaseType_t i = 0; i < n; i++) {
        out[i].id = (uint32_t)tmp[i].xTaskNumber;
        out[i].core = tmp[i].xCoreID == tskNO_AFFINITY ? TASK_LOAD_ANY_CORE : (int)tmp[i].xCoreID;
        out[i].run = tmp[i].ulRunTimeCounter;
        strncpy(out[i].name, tmp[i].pcTaskName, TASK_LOAD_NAME_LEN - 1);
        out[i].name[TASK_LOAD_NAME_LEN - 1] = '\0';
    }
    return n;
}

static void log_core(const task_load_sample_t *prev, size_t np, const task_load_sample_t *cur, size_t nc,
                     uint64_t wall, int core)
{
    task_load_entry_t rows[TOP_N];
    uint32_t idle;
    size_t n = task_load_rank(prev, np, cur, nc, wall, core, rows, TOP_N, &idle);
    if (core == TASK_LOAD_ANY_CORE && n == 0) {
        return;
    }
    char line[LINE_LEN];
    int len = snprintf(line, sizeof line, "%u.%us", (unsigned)(wall / 1000000), (unsigned)(wall / 100000 % 10));
    if (core == TASK_LOAD_ANY_CORE) {
        len += snprintf(line + len, sizeof line - (size_t)len, " unpinned:");
    } else {
        len += snprintf(line + len, sizeof line - (size_t)len, " core%d: idle %u.%u%%", core,
                        (unsigned)(idle / 10), (unsigned)(idle % 10));
    }
    for (size_t i = 0; i < n && len > 0 && (size_t)len < sizeof line; i++) {
        len += snprintf(line + len, sizeof line - (size_t)len, " | %s %u.%u%%", rows[i].name,
                        (unsigned)(rows[i].permille / 10), (unsigned)(rows[i].permille % 10));
    }
    ESP_LOGI(TAG, "task load %s", line);
}

static void taskload_task(void *arg)
{
    (void)arg;
    size_t cap = (size_t)uxTaskGetNumberOfTasks() + 16;
    TaskStatus_t *tmp = malloc(cap * sizeof *tmp);
    task_load_sample_t *a = malloc(cap * sizeof *a);
    task_load_sample_t *b = malloc(cap * sizeof *b);
    if (!tmp || !a || !b) {
        ESP_LOGW(TAG, "no memory - task load log off");
        free(tmp);
        free(a);
        free(b);
        vTaskDelete(NULL);
        return;
    }
    uint64_t wall0 = 0;
    size_t na = take_sample(tmp, cap, a, &wall0);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
        uint64_t wall1 = 0;
        size_t nb = take_sample(tmp, cap, b, &wall1);
        if (nb == 0) { /* the table is bigger than cap (tasks were created later): skip this interval */
            ESP_LOGW(TAG, "more than %u tasks - interval skipped", (unsigned)cap);
            continue;
        }
        if (na > 0) {
            for (int core = 0; core < 2; core++) {
                log_core(a, na, b, nb, wall1 - wall0, core);
            }
            log_core(a, na, b, nb, wall1 - wall0, TASK_LOAD_ANY_CORE);
        }
        task_load_sample_t *t = a;
        a = b;
        b = t;
        na = nb;
        wall0 = wall1;
    }
}

void hub_app_taskload_start(void)
{
    /* Priority 1 (the main task's), unpinned, 4 KB: it only reads the table and logs. */
    if (xTaskCreate(taskload_task, "task_load", 4096, NULL, 1, NULL) != pdPASS) {
        ESP_LOGW(TAG, "cannot start the task load log");
    }
}

#else

void hub_app_taskload_start(void) {}

#endif
