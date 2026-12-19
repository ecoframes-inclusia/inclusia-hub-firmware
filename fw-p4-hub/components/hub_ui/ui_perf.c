/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_perf - how fast the screen draws (ui_perf.h, docs/ui.md "Measuring the screen").
 *
 * One LVGL refresh, on the display's own events:
 *   REFR_START -> layout pass -> RENDER_START -> (vsync wait) -> drawing, FLUSH_START .. FLUSH_FINISH per area
 *   -> RENDER_READY.
 * "Render" is LVGL's own time, as in the older log line: drawing + flush, without the vsync wait and the layout.
 */
#include "ui_perf.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "src/display/lv_display_private.h" /* inv_areas: what a render redrew */

#if CONFIG_HUB_UI_PERF_DRIVER
#include "ui_display.h"
#include "ui_model.h"
#include "ui_perf_calc.h"
#include "ui_theme.h"
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#endif

#if CONFIG_HUB_UI_PERF_STALL_PROBE
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define SLOW_RENDER_MS 20      /* one log line per refresh from here on */
#define TAP_TIMEOUT_US 1000000 /* a tap whose result does not show within 1 s of the release has none */

__attribute__((unused)) static const char *TAG = "ui";

typedef struct {
    int64_t refr_start, render_start, flush_start; /* us */
    int64_t layout_us, flush_us, wait_us, own_us;  /* own: drawing + flush */
    uint32_t areas, px;
    lv_area_t big;
} render_t;

static render_t s_r;

static struct {
    int64_t press, release, first, done; /* us */
    uint32_t px;
} s_tap;

#if CONFIG_HUB_UI_PERF_DRIVER
static inline bool driver_keeps_logs_off(void);
static void driver_on_render(int64_t now);
static void driver_on_build(uint32_t objects, uint32_t pool_kb, int64_t build_us, int64_t overhead_us);
static bool driver_wants_build(void);
#else
static inline bool driver_keeps_logs_off(void)
{
    return false;
}

static inline void driver_on_render(int64_t now)
{
    (void)now;
}
#endif

/* ------------------------------------------------------------------------- */
/* Tap to done                                                                */
/* ------------------------------------------------------------------------- */

void ui_perf_tap_press(void)
{
    memset(&s_tap, 0, sizeof s_tap);
    s_tap.press = esp_timer_get_time();
}

void ui_perf_tap_release(void)
{
    if (s_tap.press && !s_tap.release) {
        s_tap.release = esp_timer_get_time();
    }
}

void ui_perf_tap_acted(void)
{
    ui_perf_tap_release();
}

/* Press to the end of the flush that shows the result. Most things act at the finger's release (LVGL's click); the Inclusia
 * theme's tabs at the press, and they say so (ui_perf_tap_acted). A slide or a style transition goes on after it: done = the
 * first refresh after the action with no animation left. */
static void tap_on_render(int64_t now)
{
    if (!s_tap.press) {
        return;
    }
    if (!s_tap.first) {
        s_tap.first = now;
    }
    if (!s_tap.release) {
        return;
    }
    if (!s_tap.done && now - s_tap.release >= TAP_TIMEOUT_US) {
        memset(&s_tap, 0, sizeof s_tap); /* no visible result */
        return;
    }
    s_tap.done = now;
    s_tap.px += s_r.px;
    if (lv_anim_count_running() == 0 || now - s_tap.release >= TAP_TIMEOUT_US) {
#if CONFIG_HUB_UI_TIMING_LOG
        ESP_LOGI(TAG, "tap to done %ld ms (press to action %ld ms, action to done %ld ms, first refresh %ld ms, %lu px)",
                 (long)((s_tap.done - s_tap.press) / 1000), (long)((s_tap.release - s_tap.press) / 1000),
                 (long)((s_tap.done - s_tap.release) / 1000), (long)((s_tap.first - s_tap.press) / 1000),
                 (unsigned long)s_tap.px);
#endif
        memset(&s_tap, 0, sizeof s_tap);
    }
}

/* ------------------------------------------------------------------------- */
/* One refresh                                                                */
/* ------------------------------------------------------------------------- */

void ui_perf_wait_add(int64_t us)
{
    s_r.wait_us += us;
}

static void render_begin(lv_display_t *disp, int64_t now)
{
    s_r.render_start = now;
    s_r.layout_us = s_r.refr_start ? now - s_r.refr_start : 0;
    s_r.flush_us = 0;
    s_r.wait_us = 0;
    s_r.areas = 0;
    s_r.px = 0;
    lv_area_set(&s_r.big, 0, 0, -1, -1);
    for (uint32_t i = 0; i < disp->inv_p; i++) {
        if (disp->inv_area_joined[i]) {
            continue;
        }
        const uint32_t n = lv_area_get_size(&disp->inv_areas[i]);
        s_r.areas++;
        s_r.px += n;
        if (n > lv_area_get_size(&s_r.big)) {
            s_r.big = disp->inv_areas[i];
        }
    }
}

#if CONFIG_HUB_UI_TIMING_LOG && defined(CONFIG_HUB_UI_METER_MS) && CONFIG_HUB_UI_METER_MS < 100
/* With the fast meters (Kconfig HUB_UI_METER_MS below 100: the panel P4) most renders are small and never reach
 * SLOW_RENDER_MS. One line every 10 s while renders come says how many, how long and how big: the bench's measure of
 * their cost. Renders only: the LVGL task's timers (the model, the meters' reads) are not in it. */
#define SUMMARY_US     10000000
#define SUMMARY_GAP_US 2000000 /* no render for this long (dark, or nothing moved): a fresh window */

static struct {
    int64_t start, last;
    uint32_t n, max_us;
    uint64_t busy_us, wait_us, px;
} s_sum;

static void summary_on_render(int64_t now)
{
    if (s_sum.n == 0 || now - s_sum.last > SUMMARY_GAP_US) {
        memset(&s_sum, 0, sizeof s_sum);
        s_sum.start = now;
    }
    const int64_t busy = s_r.own_us + s_r.layout_us;
    s_sum.n++;
    s_sum.last = now;
    s_sum.busy_us += (uint64_t)busy;
    s_sum.wait_us += (uint64_t)s_r.wait_us;
    s_sum.px += s_r.px;
    if (busy > (int64_t)s_sum.max_us) {
        s_sum.max_us = (uint32_t)busy;
    }
    const int64_t span = now - s_sum.start;
    if (span >= SUMMARY_US) {
        if (!driver_keeps_logs_off()) {
            ESP_LOGI(TAG, "renders in %.1f s: %lu (%.1f a second), %.2f ms each (max %.1f), %lu px each; layout+draw+flush "
                          "%.1f %% of the time, vsync wait %.1f %%",
                     (double)span / 1e6, (unsigned long)s_sum.n, (double)s_sum.n * 1e6 / (double)span,
                     (double)s_sum.busy_us / 1000.0 / (double)s_sum.n, (double)s_sum.max_us / 1000.0,
                     (unsigned long)(s_sum.px / s_sum.n), (double)s_sum.busy_us * 100.0 / (double)span,
                     (double)s_sum.wait_us * 100.0 / (double)span);
        }
        s_sum.n = 0;
    }
}
#else
static inline void summary_on_render(int64_t now)
{
    (void)now;
}
#endif

static void render_end(int64_t now)
{
    s_r.own_us = now - s_r.render_start - s_r.wait_us;
#if CONFIG_HUB_UI_TIMING_LOG
    if (!driver_keeps_logs_off() && (s_r.own_us + s_r.layout_us) / 1000 >= SLOW_RENDER_MS) {
        ESP_LOGI(TAG, "render took %ld ms: %lu areas, %lu px, biggest %ldx%ld at %ld,%ld; layout %.1f ms, draw %.1f ms, "
                      "flush %.1f ms, vsync wait %.1f ms",
                 (long)(s_r.own_us / 1000), (unsigned long)s_r.areas, (unsigned long)s_r.px,
                 (long)lv_area_get_width(&s_r.big), (long)lv_area_get_height(&s_r.big), (long)s_r.big.x1,
                 (long)s_r.big.y1, (double)s_r.layout_us / 1000.0, (double)(s_r.own_us - s_r.flush_us) / 1000.0,
                 (double)s_r.flush_us / 1000.0, (double)s_r.wait_us / 1000.0);
    }
#endif
    summary_on_render(now);
    tap_on_render(now);
    driver_on_render(now);
}

/* ---- bench: who stalls a core during a page jump? (the encoder card's link dropped in the jump windows, 2026-11-02) ---- */

#if CONFIG_HUB_UI_PERF_STALL_PROBE
#define STALL_PERIOD_TICKS pdMS_TO_TICKS(2)
#define STALL_MIN_US       10000
#define STALLS_KEPT        6
#define PRIO_ROWS          25   /* configMAX_PRIORITIES */
#define WHO_N              3    /* who ran instead of the copier: the top three */
#define WHO_TASKS_MAX      80   /* rows of the task table */
#define WHO_READS          8    /* the table is read for the first few starved runs only: it costs a critical section */
#define WHO_AFTER_US       10000 /* the first read, this long into a run */
#define WHO_SPAN_US        16000 /* the second read, this long after the first */

enum { STEP_NONE = 0, STEP_LAYOUT, STEP_DRAW, STEP_FLUSH, STEPS };

typedef struct {
    uint32_t us, at_ms;
    uint8_t prio, step; /* prio: the LVGL task's highest in the run */
    int8_t page;
    uint16_t who_span_ms, who_ms[WHO_N];
    char who[WHO_N][configMAX_TASK_NAME_LEN];
} run_t;

typedef struct {
    bool on;
    int64_t start;
    run_t r;
} run_now_t;

/* In PSRAM (only the probe's stacks are internal, see stall_probe_start). */
typedef struct {
    run_t stalls[2][STALLS_KEPT], boosts[STALLS_KEPT], starved[STALLS_KEPT];
    run_now_t boost, cp;
    uint32_t prio_samples[PRIO_ROWS];
    int who_left;
    int64_t who_a_at; /* 0: not read in this run */
    bool who_done;
    UBaseType_t n_a;
    TaskStatus_t a[WHO_TASKS_MAX], b[WHO_TASKS_MAX];
} probe_t;

static probe_t *s_p;
static TaskHandle_t s_copier;
static volatile TaskHandle_t s_lvgl;
static volatile uint8_t s_step;
static volatile int8_t s_stall_page = -1;

static void run_keep(run_t *list, const run_t *r)
{
    int low = 0;
    for (int i = 1; i < STALLS_KEPT; i++) {
        low = list[i].us < list[low].us ? i : low;
    }
    if (r->us > list[low].us) {
        list[low] = *r;
    }
}

static run_t run_begin(unsigned prio)
{
    return (run_t){.prio = (uint8_t)prio, .step = s_step, .page = s_stall_page};
}

/* The second read of the task table: the three tasks of core 1 (or of no core) that ran most between the two. */
static void who_rank(run_t *r, int64_t now)
{
    probe_t *p = s_p;
    const UBaseType_t n = uxTaskGetSystemState(p->b, WHO_TASKS_MAX, NULL);
    r->who_span_ms = (uint16_t)((now - p->who_a_at) / 1000);
    for (UBaseType_t i = 0; i < n; i++) {
        if (xTaskGetCoreID(p->b[i].xHandle) == 0) { /* (not TaskStatus_t.xCoreID: only variant taskload compiles it in) */
            continue;
        }
        for (UBaseType_t j = 0; j < p->n_a; j++) {
            if (p->a[j].xHandle != p->b[i].xHandle) {
                continue;
            }
            const uint32_t ms = (uint32_t)((p->b[i].ulRunTimeCounter - p->a[j].ulRunTimeCounter) / 1000);
            for (int w = 0; w < WHO_N; w++) {
                if (ms > r->who_ms[w]) {
                    for (int k = WHO_N - 1; k > w; k--) {
                        r->who_ms[k] = r->who_ms[k - 1];
                        memcpy(r->who[k], r->who[k - 1], sizeof r->who[k]);
                    }
                    r->who_ms[w] = (uint16_t)ms;
                    strncpy(r->who[w], p->b[i].pcTaskName, sizeof r->who[w] - 1);
                    r->who[w][sizeof r->who[w] - 1] = '\0';
                    break;
                }
            }
            break;
        }
    }
    p->who_done = true;
}

/* Core 1, every 2 ms: the LVGL task's priority, and is the encoder copier (the highest of the link's tasks) kept waiting? */
static void core1_sample(int64_t now)
{
    probe_t *p = s_p;
    const TaskHandle_t lv = s_lvgl;
    const unsigned prio = lv ? (unsigned)uxTaskPriorityGet(lv) : 0u;
    p->prio_samples[prio < PRIO_ROWS ? prio : PRIO_ROWS - 1u]++;
    if (prio > CONFIG_HUB_UI_TASK_PRIORITY) {
        if (!p->boost.on) {
            p->boost.on = true;
            p->boost.start = now;
            p->boost.r = run_begin(prio);
        }
        p->boost.r.prio = prio > p->boost.r.prio ? (uint8_t)prio : p->boost.r.prio;
    } else if (p->boost.on) {
        p->boost.on = false;
        p->boost.r.us = (uint32_t)(now - p->boost.start);
        p->boost.r.at_ms = (uint32_t)(now / 1000);
        run_keep(p->boosts, &p->boost.r);
    }
    if (s_copier == NULL) {
        return;
    }
    if (eTaskGetState(s_copier) == eReady) {
        if (!p->cp.on) {
            p->cp.on = true;
            p->cp.start = now;
            p->cp.r = run_begin(prio);
            p->who_a_at = 0;
            p->who_done = false;
        }
        p->cp.r.prio = prio > p->cp.r.prio ? (uint8_t)prio : p->cp.r.prio;
        if (p->who_a_at == 0 && p->who_left > 0 && now - p->cp.start >= WHO_AFTER_US) {
            p->who_left--;
            p->n_a = uxTaskGetSystemState(p->a, WHO_TASKS_MAX, NULL);
            p->who_a_at = esp_timer_get_time();
        } else if (p->who_a_at != 0 && !p->who_done && now - p->who_a_at >= WHO_SPAN_US) {
            who_rank(&p->cp.r, now);
        }
    } else if (p->cp.on) {
        p->cp.on = false;
        if (p->who_a_at != 0 && !p->who_done) {
            who_rank(&p->cp.r, now);
        }
        p->cp.r.us = (uint32_t)(now - p->cp.start);
        p->cp.r.at_ms = (uint32_t)(now / 1000);
        if (p->cp.r.us >= STALL_MIN_US) {
            run_keep(p->starved, &p->cp.r);
        }
    }
}

static void stall_task(void *arg)
{
    const int core = (int)(intptr_t)arg;
    run_t *kept = s_p->stalls[core];
    int64_t last = esp_timer_get_time();
    for (;;) {
        vTaskDelay(STALL_PERIOD_TICKS);
        const int64_t now = esp_timer_get_time();
        const int64_t gap = now - last;
        last = now;
        if (gap >= STALL_MIN_US) {
            run_t r = run_begin(0);
            r.us = (uint32_t)gap;
            r.at_ms = (uint32_t)(now / 1000);
            run_keep(kept, &r);
        }
        if (core == 1) {
            core1_sample(now);
        }
    }
}

/* Internal stacks: a stack in PSRAM would count a stalled memory path as a stalled core. Above every task of the hub, so
 * that the LVGL task at an inherited priority cannot hold it up. */
static void stall_probe_start(void)
{
    s_p = heap_caps_calloc(1, sizeof *s_p, MALLOC_CAP_SPIRAM);
    if (s_p == NULL) {
        ESP_LOGW(TAG, "perf: no memory for the stall probe");
        return;
    }
    s_p->who_left = WHO_READS;
    s_copier = xTaskGetHandle("hub_enc_cp"); /* NULL without the encoder card */
    for (int core = 0; core < 2; core++) {
        char name[16];
        snprintf(name, sizeof name, "ui_stall%d", core);
        if (xTaskCreatePinnedToCore(stall_task, name, core == 1 ? 2048 : 1280, (void *)(intptr_t)core,
                                    configMAX_PRIORITIES - 1, NULL, core) != pdPASS) {
            ESP_LOGW(TAG, "perf: no stall probe on core %d", core);
        }
    }
}

static const char *stall_step_name(const run_t *r)
{
    static const char *const steps[STEPS] = {"between refreshes", "layout", "draw", "flush"};
    return steps[r->step < STEPS ? r->step : 0];
}

/* The longest first; each is cleared as it is printed. */
static run_t *run_take_top(run_t *list)
{
    run_t *top = &list[0];
    for (int i = 1; i < STALLS_KEPT; i++) {
        top = list[i].us > top->us ? &list[i] : top;
    }
    return top->us ? top : NULL;
}

static void stall_probe_print(void)
{
    probe_t *p = s_p;
    if (p == NULL) {
        return;
    }
    for (int core = 0; core < 2; core++) {
        run_t *top = run_take_top(p->stalls[core]);
        if (top == NULL) {
            ESP_LOGI(TAG, "perf stall core %d: none of %d ms or more", core, STALL_MIN_US / 1000);
        }
        for (; top != NULL; top = run_take_top(p->stalls[core])) {
            ESP_LOGI(TAG, "perf stall core %d: %.1f ms ending at %lu ms, LVGL %s, page %d", core, (double)top->us / 1000.0,
                     (unsigned long)top->at_ms, stall_step_name(top), (int)top->page);
            top->us = 0;
        }
    }
    char line[200];
    int len = 0;
    for (int i = 0; i < PRIO_ROWS && len >= 0 && (size_t)len < sizeof line; i++) {
        if (p->prio_samples[i]) {
            len += snprintf(line + len, sizeof line - (size_t)len, " | %d: %lu", i, (unsigned long)p->prio_samples[i]);
        }
    }
    ESP_LOGI(TAG, "perf LVGL task priority, samples every 2 ms (its own: %d):%s", CONFIG_HUB_UI_TASK_PRIORITY, line);
    for (run_t *top = run_take_top(p->boosts); top != NULL; top = run_take_top(p->boosts)) {
        ESP_LOGI(TAG, "perf boost: LVGL up to priority %u for %.1f ms ending at %lu ms, from %s, page %d",
                 (unsigned)top->prio, (double)top->us / 1000.0, (unsigned long)top->at_ms, stall_step_name(top),
                 (int)top->page);
        top->us = 0;
    }
    if (s_copier == NULL) {
        ESP_LOGI(TAG, "perf starved: no encoder copier in this image");
    }
    for (run_t *top = run_take_top(p->starved); top != NULL; top = run_take_top(p->starved)) {
        ESP_LOGI(TAG, "perf starved: copier ready %.1f ms ending at %lu ms, LVGL up to priority %u, from %s, page %d; "
                      "core 1 in %u ms ran %s %u ms, %s %u ms, %s %u ms",
                 (double)top->us / 1000.0, (unsigned long)top->at_ms, (unsigned)top->prio, stall_step_name(top),
                 (int)top->page, (unsigned)top->who_span_ms, top->who[0],
                 (unsigned)top->who_ms[0], top->who[1], (unsigned)top->who_ms[1], top->who[2], (unsigned)top->who_ms[2]);
        top->us = 0;
    }
}

#define STALL_STEP(s) (s_step = (s))
#else
#define STALL_STEP(s) ((void)0)
#endif

static void display_event(lv_event_t *e)
{
    const int64_t now = esp_timer_get_time();
    switch (lv_event_get_code(e)) {
        case LV_EVENT_REFR_START:
            s_r.refr_start = now;
            STALL_STEP(1);
#if CONFIG_HUB_UI_PERF_STALL_PROBE
            s_lvgl = xTaskGetCurrentTaskHandle();
#endif
            break;
        case LV_EVENT_RENDER_START:
            render_begin(lv_event_get_target(e), now);
            STALL_STEP(2);
            break;
        case LV_EVENT_FLUSH_START:
        case LV_EVENT_FLUSH_WAIT_START:
            s_r.flush_start = now;
            STALL_STEP(3);
            break;
        case LV_EVENT_FLUSH_FINISH:
        case LV_EVENT_FLUSH_WAIT_FINISH:
            s_r.flush_us += now - s_r.flush_start;
            STALL_STEP(2);
            break;
        case LV_EVENT_RENDER_READY:
            render_end(now);
            STALL_STEP(0);
            break;
        default:
            break;
    }
}

void ui_perf_attach(lv_display_t *disp)
{
    static const lv_event_code_t codes[] = {LV_EVENT_REFR_START,       LV_EVENT_RENDER_START,      LV_EVENT_FLUSH_START,
                                            LV_EVENT_FLUSH_FINISH,     LV_EVENT_FLUSH_WAIT_START,  LV_EVENT_FLUSH_WAIT_FINISH,
                                            LV_EVENT_RENDER_READY};
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        lv_display_add_event_cb(disp, display_event, codes[i], NULL);
    }
}

/* ------------------------------------------------------------------------- */
/* One page build                                                             */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_UI_TIMING_LOG || CONFIG_HUB_UI_PERF_DRIVER
static lv_obj_tree_walk_res_t count_object(lv_obj_t *obj, void *user)
{
    (void)obj;
    (*(uint32_t *)user)++;
    return LV_OBJ_TREE_WALK_NEXT;
}
#endif

void ui_perf_build_page(const char *id, ui_perf_build_fn build, lv_obj_t *page, const ui_tokens_t *tk)
{
    const int64_t t0 = esp_timer_get_time();
    build(page, tk);
#if CONFIG_HUB_UI_TIMING_LOG || CONFIG_HUB_UI_PERF_DRIVER
    bool want = false;
#if CONFIG_HUB_UI_TIMING_LOG
    want = !driver_keeps_logs_off();
#endif
#if CONFIG_HUB_UI_PERF_DRIVER
    want = want || driver_wants_build();
#endif
    if (!want) {
        return;
    }
    const int64_t t1 = esp_timer_get_time();
    uint32_t objects = 0;
    lv_obj_tree_walk(page, count_object, &objects);
    objects--; /* the page's own tile */
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    const uint32_t pool_kb = (uint32_t)((mon.total_size - mon.free_size + 512) / 1024);
#if CONFIG_HUB_UI_TIMING_LOG
    if (!driver_keeps_logs_off()) {
        ESP_LOGI(TAG, "page %s built in %ld ms, %lu objects, LVGL pool %lu KB used", id, (long)((t1 - t0) / 1000),
                 (unsigned long)objects, (unsigned long)pool_kb);
    }
#endif
#if CONFIG_HUB_UI_PERF_DRIVER
    driver_on_build(objects, pool_kb, t1 - t0, esp_timer_get_time() - t1);
#endif
#endif
    (void)id;
}

/* ------------------------------------------------------------------------- */
/* The bench driver (variants panel7hperf, panel7hperf20)                     */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_UI_PERF_DRIVER

#define ROUNDS            CONFIG_HUB_UI_PERF_ROUNDS
#define LIVE_S            CONFIG_HUB_UI_PERF_LIVE_S
#define PAGES_MAX         32
#define IDLE_MAX          300
#define LIVE_MAX          1500
#define START_WAIT_MS     20000 /* after the UI is up: the hub has settled (S31 links, the model's slow fields) */
#define IDLE_MS           10000
#define SETTLE_MS         300   /* a jump is over this long after its last whole-page render ... */
#define SETTLE_MAX_MS     4000  /* ... or this long after the jump */
#define RENDER_WAIT_MS    2000  /* a jump that redraws nothing */
#define TICK_MS           25    /* the driver's own timer */
#define METER_MS          100   /* 10 Hz */
#define GAP_MS            2000  /* the timer stood still this long: LVGL was stopped (a dark screen in show mode) */
#if CONFIG_HUB_UI_REFR_QUIET_MS
#define LIT_REFR_MS       CONFIG_HUB_UI_REFR_QUIET_MS
#else
#define LIT_REFR_MS       LV_DEF_REFR_PERIOD
#endif

/* One render's numbers (us, px). The first ones only for a page change, whose first render the others then describe:
 * LVGL can redraw the whole page again after it (2026-11-02: twice, in the preview and on the kit), so a jump also counts
 * its whole-page renders (half the first one's pixels or more), the time of all of them, and when the last one ended. */
enum {
    F_BUILD, F_SWITCH, F_FIRST, F_DONE, F_RENDERS, F_ALL,
    F_LAYOUT, F_DRAW, F_FLUSH, F_RENDER, F_WAIT, F_PX, F_AREAS, F_COUNT
};

typedef struct {
    uint32_t v[F_COUNT];
} sample_t;

typedef enum { PH_WAIT, PH_IDLE, PH_JUMPS, PH_LIVE, PH_DONE } phase_t;
enum { CPU_IDLE, CPU_JUMPS, CPU_LIVE, CPU_PHASES };

typedef struct {
    int64_t wall;
    uint64_t lvgl, idle1;
} cpu_t;

static sample_t s_pages[PAGES_MAX][ROUNDS];
static sample_t s_idle[IDLE_MAX];
static sample_t s_live[LIVE_MAX];
static uint32_t s_scratch[LIVE_MAX];

static struct {
    bool started;
    lv_timer_t *timer;
    phase_t phase;
    int64_t phase_start, last_tick;
    cpu_t cpu0;
    uint32_t lvgl_pm[CPU_PHASES], busy_pm[CPU_PHASES], cpu_s[CPU_PHASES];
    int page, round, pages;
    bool waiting;     /* a jump is under way */
    bool first_done;  /* its first render has ended */
    bool jumped;      /* a jump has been made in this phase */
    int64_t jump_at;  /* us */
    int64_t last_big; /* the end of its last whole-page render */
    int64_t overhead; /* us of the build's own counting, not part of the switch */
    sample_t cur;
    int page_n[PAGES_MAX];
    uint32_t objects[PAGES_MAX], pool_kb[PAGES_MAX];
    int idle_n, live_n;
    uint32_t idle_lost, live_lost, no_render;
    uint32_t overflows; /* whole-screen redraws inside a jump's window: LVGL's own, not the jump's (driver_on_render) */
    int64_t next_meter;
} s_d;

static inline bool driver_keeps_logs_off(void)
{
    return s_d.started && s_d.phase != PH_WAIT && s_d.phase != PH_DONE;
}

static bool driver_wants_build(void)
{
    return s_d.started && s_d.waiting;
}

static void driver_on_build(uint32_t objects, uint32_t pool_kb, int64_t build_us, int64_t overhead_us)
{
    if (s_d.waiting && s_d.page >= 0 && s_d.page < PAGES_MAX) {
        s_d.cur.v[F_BUILD] += (uint32_t)build_us;
        s_d.overhead += overhead_us;
        s_d.objects[s_d.page] = objects;
        s_d.pool_kb[s_d.page] = pool_kb;
    }
}

/* CPU: FreeRTOS's run-time counters (the panel7hperf variants turn them on; esp_timer's 1 MHz clock). */
static void cpu_read(cpu_t *c)
{
    c->wall = esp_timer_get_time();
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    TaskStatus_t st;
    vTaskGetInfo(xTaskGetCurrentTaskHandle(), &st, pdFALSE, eRunning); /* a timer callback: the LVGL task */
    c->lvgl = st.ulRunTimeCounter;
    vTaskGetInfo(xTaskGetIdleTaskHandleForCore(1), &st, pdFALSE, eRunning);
    c->idle1 = st.ulRunTimeCounter;
#else
    c->lvgl = 0;
    c->idle1 = 0;
#endif
}

static void cpu_keep(int which)
{
    cpu_t now;
    cpu_read(&now);
    const uint64_t wall = (uint64_t)(now.wall - s_d.cpu0.wall);
    const uint64_t idle = now.idle1 - s_d.cpu0.idle1;
    s_d.lvgl_pm[which] = ui_perf_permille(now.lvgl - s_d.cpu0.lvgl, wall);
    s_d.busy_pm[which] = idle > wall ? 0 : 1000 - ui_perf_permille(idle, wall);
    s_d.cpu_s[which] = (uint32_t)(wall / 1000000);
}

static void sample_of_render(sample_t *s)
{
    s->v[F_LAYOUT] = (uint32_t)s_r.layout_us;
    s->v[F_DRAW] = (uint32_t)(s_r.own_us - s_r.flush_us);
    s->v[F_FLUSH] = (uint32_t)s_r.flush_us;
    s->v[F_RENDER] = (uint32_t)s_r.own_us;
    s->v[F_WAIT] = (uint32_t)s_r.wait_us;
    s->v[F_PX] = s_r.px;
    s->v[F_AREAS] = s_r.areas;
}

static uint32_t full_screen_px(void)
{
    const lv_display_t *d = lv_display_get_default();
    return d ? (uint32_t)lv_display_get_horizontal_resolution(d) * (uint32_t)lv_display_get_vertical_resolution(d) : UINT32_MAX;
}

static void driver_on_render(int64_t now)
{
    if (!s_d.started) {
        return;
    }
    if (s_d.phase == PH_IDLE || s_d.phase == PH_LIVE) {
        const bool live = s_d.phase == PH_LIVE;
        int *n = live ? &s_d.live_n : &s_d.idle_n;
        if (*n < (live ? LIVE_MAX : IDLE_MAX)) {
            sample_t *s = live ? &s_live[*n] : &s_idle[*n];
            memset(s, 0, sizeof *s);
            sample_of_render(s);
            (*n)++;
        } else if (live) {
            s_d.live_lost++;
        } else {
            s_d.idle_lost++;
        }
    } else if (s_d.phase == PH_JUMPS && s_d.waiting) {
        if (!s_d.first_done) {
            s_d.first_done = true;
            sample_of_render(&s_d.cur);
            s_d.cur.v[F_FIRST] = (uint32_t)(now - s_d.jump_at);
        } else if (s_r.px * 2 < s_d.cur.v[F_PX]) {
            return; /* a live value */
        } else if (s_r.areas == 1 && s_r.px >= full_screen_px()) {
            /* LVGL redraws the whole screen when one refresh invalidates more than LV_INV_BUF_SIZE areas (docs/ui.md
             * "Measuring the screen"). A jump draws only its page area, so this one came from something else that
             * changed meanwhile: the preview's 1 Hz label width changes do it, having no HUB_UI_LABEL_GROW_ONLY
             * (gate 2026-11-03, theme hifi-blue with -Film play). Counted apart, not as the jump drawing twice. */
            s_d.overflows++;
            return;
        }
        s_d.cur.v[F_RENDERS]++;
        s_d.cur.v[F_ALL] += (uint32_t)s_r.own_us;
        s_d.cur.v[F_DONE] = (uint32_t)(now - s_d.jump_at);
        s_d.last_big = now;
    }
}

/* ---- the table ---- */

static ui_perf_summary_t field_summary(const sample_t *s, int n, int f)
{
    for (int i = 0; i < n; i++) {
        s_scratch[i] = s[i].v[f];
    }
    return ui_perf_summarize(s_scratch, (size_t)n);
}

static void ms3(char *out, size_t size, const ui_perf_summary_t *s)
{
    snprintf(out, size, "%.1f/%.1f/%.1f", (double)s->min / 1000.0, (double)s->median / 1000.0, (double)s->max / 1000.0);
}

static double median_ms(const sample_t *s, int n, int f)
{
    return (double)field_summary(s, n, f).median / 1000.0;
}

/* One row: min/median/max of the render, its pixels and areas (of a page also its build), and the medians of its parts.
 * page: the page's index, -1 for a phase. */
static void print_row(const char *label, const sample_t *s, int n, int page)
{
    char build[48] = "", extra[140] = "", render[40];
    if (page >= 0) {
        const ui_perf_summary_t b = field_summary(s, n, F_BUILD);
        char t[32];
        ms3(t, sizeof t, &b);
        snprintf(build, sizeof build, " build %s", t);
        snprintf(extra, sizeof extra, " switch %.1f first %.1f done %.1f full renders %lu all renders %.1f objects %lu "
                                      "pool %lu KB",
                 median_ms(s, n, F_SWITCH), median_ms(s, n, F_FIRST), median_ms(s, n, F_DONE),
                 (unsigned long)field_summary(s, n, F_RENDERS).median, median_ms(s, n, F_ALL),
                 (unsigned long)s_d.objects[page], (unsigned long)s_d.pool_kb[page]);
    }
    const ui_perf_summary_t r = field_summary(s, n, F_RENDER);
    ms3(render, sizeof render, &r);
    const ui_perf_summary_t px = field_summary(s, n, F_PX);
    const ui_perf_summary_t ar = field_summary(s, n, F_AREAS);
    ESP_LOGI(TAG, "perf %-12s n=%-4d%s render %s px %lu/%lu/%lu areas %lu/%lu/%lu | median layout %.1f draw %.1f flush "
                  "%.1f vsync %.1f%s",
             label, n, build, render, (unsigned long)px.min, (unsigned long)px.median, (unsigned long)px.max,
             (unsigned long)ar.min, (unsigned long)ar.median, (unsigned long)ar.max, median_ms(s, n, F_LAYOUT),
             median_ms(s, n, F_DRAW), median_ms(s, n, F_FLUSH), median_ms(s, n, F_WAIT), extra);
}

static void print_cpu(const char *label, int which)
{
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    ESP_LOGI(TAG, "perf cpu %-6s LVGL task %lu.%lu %%, core 1 busy %lu.%lu %% over %lu s", label,
             (unsigned long)(s_d.lvgl_pm[which] / 10), (unsigned long)(s_d.lvgl_pm[which] % 10),
             (unsigned long)(s_d.busy_pm[which] / 10), (unsigned long)(s_d.busy_pm[which] % 10),
             (unsigned long)s_d.cpu_s[which]);
#else
    ESP_LOGI(TAG, "perf cpu %-6s not measured (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS off)", label);
#endif
}

static void print_table(void)
{
    const ui_theme_t *th = ui_theme_get(ui_theme_active());
    ESP_LOGI(TAG, "perf table: theme %s, refresh every %d ms, %d rounds, live %d s. Times in ms, min/median/max. render "
                  "= the first render's draw + flush (no vsync wait, no layout); switch = dropping the old page + "
                  "building the new one + its tile; first, done = from the jump to the end of the first and the last "
                  "whole-page render; full renders = how many; all renders = their draw + flush together",
             th ? th->id : "?", LIT_REFR_MS, ROUNDS, LIVE_S);
    for (int p = 0; p < s_d.pages; p++) {
        if (s_d.page_n[p] > 0) {
            print_row(ui_theme_page_id(p), s_pages[p], s_d.page_n[p], p);
        }
    }
    print_row("idle", s_idle, s_d.idle_n, -1);
    print_row("live", s_live, s_d.live_n, -1);
    if (s_d.idle_lost || s_d.live_lost || s_d.no_render) {
        ESP_LOGW(TAG, "perf: %lu idle and %lu live refreshes not kept (table full), %lu jumps without a render",
                 (unsigned long)s_d.idle_lost, (unsigned long)s_d.live_lost, (unsigned long)s_d.no_render);
    }
    if (s_d.overflows) {
        ESP_LOGW(TAG, "perf: %lu whole-screen redraws during jumps, not counted as the jump's: more than %d areas changed "
                      "in one refresh",
                 (unsigned long)s_d.overflows, LV_INV_BUF_SIZE);
    }
    print_cpu("idle", CPU_IDLE);
    print_cpu("jumps", CPU_JUMPS);
    print_cpu("live", CPU_LIVE);
#if CONFIG_HUB_UI_PERF_STALL_PROBE
    stall_probe_print();
#endif
    ESP_LOGI(TAG, "perf done: the driver has ended and the screen is the operator's: ten tab changes by hand now (log "
                  "lines 'ui: tap to done')");
}

/* ---- the phases ---- */

static void phase_enter(phase_t ph, int64_t now)
{
    s_d.phase = ph;
    switch (ph) {
        case PH_WAIT:
            ESP_LOGW(TAG, "perf: BENCH IMAGE. The driver starts in %d s if no audio plays and the screen is lit",
                     START_WAIT_MS / 1000);
            break;
        case PH_IDLE:
            ESP_LOGI(TAG, "perf: idle %d s on the first page, then %d rounds of jumps, then %d s of live meters; the "
                          "timing lines stay off until the table",
                     IDLE_MS / 1000, ROUNDS, LIVE_S);
            ui_theme_show_page(0);
            break;
        case PH_JUMPS:
            s_d.page = 0; /* on show: the first jump goes to the next one, a round ends back on it */
            s_d.round = 0;
            s_d.jumped = false;
            break;
        case PH_LIVE:
            ui_theme_show_page(0);
            ui_model_perf_meters(true);
            s_d.next_meter = now;
            break;
        case PH_DONE:
            ui_model_perf_meters(false);
            break;
    }
    s_d.phase_start = esp_timer_get_time();
    cpu_read(&s_d.cpu0);
}

static void driver_reset(int64_t now)
{
    ui_model_perf_meters(false);
    s_d.waiting = false;
    s_d.idle_n = s_d.live_n = 0;
    s_d.idle_lost = s_d.live_lost = s_d.no_render = 0;
    s_d.overflows = 0;
    memset(s_d.page_n, 0, sizeof s_d.page_n);
    phase_enter(PH_WAIT, now);
}

/* The next jump, once the last one has settled: its whole-page renders are over and no animation runs. */
static void jumps_tick(int64_t now)
{
    if (s_d.waiting) {
        if (!s_d.first_done) {
            if (now - s_d.jump_at >= RENDER_WAIT_MS * 1000) { /* nothing to redraw */
                s_d.waiting = false;
                s_d.no_render++;
            }
            return;
        }
        if (now - s_d.jump_at < SETTLE_MAX_MS * 1000 &&
            (now - s_d.last_big < SETTLE_MS * 1000 || lv_anim_count_running() > 0)) {
            return;
        }
        s_d.waiting = false;
        if (s_d.page_n[s_d.page] < ROUNDS) {
            s_pages[s_d.page][s_d.page_n[s_d.page]++] = s_d.cur;
        }
    }
    if (s_d.page == 0 && s_d.jumped && ++s_d.round >= ROUNDS) {
        cpu_keep(CPU_JUMPS);
        phase_enter(PH_LIVE, now);
        return;
    }
    do {
        s_d.page = (s_d.page + 1) % s_d.pages;
    } while (s_d.page != 0 && !ui_theme_page_shown(s_d.page));
    s_d.jumped = true;
    memset(&s_d.cur, 0, sizeof s_d.cur);
    s_d.overhead = 0;
    s_d.waiting = true;
    s_d.first_done = false;
    s_d.jump_at = esp_timer_get_time();
#if CONFIG_HUB_UI_PERF_STALL_PROBE
    s_stall_page = (int8_t)s_d.page;
#endif
    ui_theme_show_page(s_d.page);
    s_d.cur.v[F_SWITCH] = (uint32_t)(esp_timer_get_time() - s_d.jump_at - s_d.overhead);
}

static void driver_tick(lv_timer_t *t)
{
    (void)t;
    const int64_t now = esp_timer_get_time();
    if (s_d.phase != PH_WAIT && (!ui_display_quiet() || now - s_d.last_tick >= GAP_MS * 1000)) {
        ESP_LOGW(TAG, "perf: audio or a dark screen: the numbers so far are dropped, starting again");
        driver_reset(now);
    }
    s_d.last_tick = now;
    switch (s_d.phase) {
        case PH_WAIT:
            if (!ui_display_quiet()) {
                s_d.phase_start = now; /* the wait starts when it is quiet */
            } else if (now - s_d.phase_start >= START_WAIT_MS * 1000) {
                phase_enter(PH_IDLE, now);
            }
            break;
        case PH_IDLE:
            if (now - s_d.phase_start >= IDLE_MS * 1000) {
                cpu_keep(CPU_IDLE);
                phase_enter(PH_JUMPS, now);
            }
            break;
        case PH_JUMPS:
            jumps_tick(now);
            break;
        case PH_LIVE:
            if (now >= s_d.next_meter) {
                ui_model_perf_tick();
                s_d.next_meter += METER_MS * 1000;
            }
            if (now - s_d.phase_start >= (int64_t)LIVE_S * 1000000) {
                cpu_keep(CPU_LIVE);
                phase_enter(PH_DONE, now);
                print_table();
                lv_timer_delete(s_d.timer);
                s_d.timer = NULL;
            }
            break;
        case PH_DONE:
            break;
    }
}

void ui_perf_driver_start(void)
{
    if (s_d.started) {
        return;
    }
    memset(&s_d, 0, sizeof s_d);
    const int count = ui_theme_page_count();
    s_d.pages = count < PAGES_MAX ? count : PAGES_MAX;
    s_d.started = true;
    s_d.last_tick = esp_timer_get_time();
    driver_reset(s_d.last_tick);
    s_d.timer = lv_timer_create(driver_tick, TICK_MS, NULL);
#if CONFIG_HUB_UI_PERF_STALL_PROBE
    stall_probe_start();
#endif
}

bool ui_perf_driver_done(void)
{
    return s_d.started && s_d.phase == PH_DONE;
}

int ui_perf_driver_page_samples(int page)
{
    return page >= 0 && page < PAGES_MAX ? s_d.page_n[page] : 0;
}

int ui_perf_driver_live_samples(void)
{
    return s_d.live_n;
}

int ui_perf_driver_overflows(void)
{
    return (int)s_d.overflows;
}

int ui_perf_driver_page_full_renders(int page)
{
    if (page < 0 || page >= PAGES_MAX) {
        return 0;
    }
    uint32_t most = 0;
    for (int i = 0; i < s_d.page_n[page]; i++) {
        most = s_pages[page][i].v[F_RENDERS] > most ? s_pages[page][i].v[F_RENDERS] : most;
    }
    return (int)most;
}

#endif /* CONFIG_HUB_UI_PERF_DRIVER */
