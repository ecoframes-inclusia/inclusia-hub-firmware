/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_display — MIPI-DSI panel + touch + backlight + esp_lvgl_port for the hub UI.
 *
 * The init sequence follows Waveshare's BSP (waveshare/esp32_p4_platform 2.0.1,
 * esp32_p4_platform.c: bsp_display_new_with_handles / bsp_touch_new / bsp_display_brightness_set)
 * but uses esp_lvgl_port directly, so we control the LVGL task core/priority, never abort on an
 * I2C hiccup and share the I2C bus with the ES8311 codec (see docs/ui.md "Why not the BSP").
 *
 * The 7inch DSI LCD (H) (CONFIG_HUB_UI_PANEL_7INCH_H) follows waveshare/esp_lcd_dsi 2.0.0
 * (esp_lcd_new_panel_dsi, DSI_PANEL_DPI_7_INCH_H_CONFIG, DSI_PANEL_BUS_DSI_2CH_CONFIG) without the
 * component: it opens a second I2C controller (I2C_NUM_1) on our shared GPIO7/8 for the panel MCU,
 * so its few steps are done here on the shared bus (docs/ui.md "The 7-inch (H) panel").
 *
 * The 7-DSI-TOUCH-A (CONFIG_HUB_UI_PANEL_7INCH, our kit panel: bench 2026-11-01) does the same with
 * waveshare/esp_lcd_ili9881c 2.0.0: esp_lcd_new_panel_ili9881c() also opens I2C_NUM_1 on GPIO7/8 (for the panel
 * MCU's power-up, never closed), which takes the shared bus from the touch, the ES8311, the DAC and the S31
 * expander. Its MCU steps, timing and init table are done here instead (docs/ui.md "The 7-inch panel").
 * The 10.1" JD9365 component does the same as well and is still used as is (no such panel on the bench).
 */
#include "ui_display.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_HUB_UI_7H_VSYNC || CONFIG_HUB_UI_7H_DOUBLE_FB || CONFIG_HUB_UI_FILM_SCREEN_OFF
#include "freertos/semphr.h"
#endif
#include "sdkconfig.h"
#include "src/display/lv_display_private.h" /* inv_p: drop what waits to be drawn when the screen goes dark */
#include "ui_perf.h"
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
#include "ui_model.h"
#include "ui_screens.h"
#endif
#if CONFIG_HUB_UI_FILM_SCREEN_OFF || CONFIG_HUB_UI_PERF_DRIVER
#include "usb_audio.h"
#endif
#if CONFIG_HUB_UI_DSI_FETCH_QOS > 0 || CONFIG_HUB_UI_DSI_FETCH_LIMIT
#include "hal/axi_icm_ll.h"
#endif
#if CONFIG_HUB_UI_SWAP_RB || CONFIG_HUB_UI_7H_DIRECT || CONFIG_HUB_UI_7H_DOUBLE_FB
#include "esp_cache.h"
#endif
#if CONFIG_HUB_UI_PANEL_PROBE
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#endif

#if CONFIG_HUB_UI_PANEL_10INCH
#include "esp_lcd_jd9365.h"
#define PANEL_H_RES          800
#define PANEL_V_RES          1280
#define PANEL_LANE_MBPS      1500
#define PANEL_NAME           "10.1-DSI-TOUCH-A (JD9365)"
#elif CONFIG_HUB_UI_PANEL_7INCH_H
#define PANEL_H_RES          1280
#define PANEL_V_RES          720
#define PANEL_LANE_MBPS      CONFIG_HUB_UI_7H_LANE_MBPS /* 1250: esp_lcd_dsi DSI_PANEL_BUS_DSI_2CH_CONFIG */
#define PANEL_NAME           "7inch DSI LCD (H)"
#define PANEL_LANDSCAPE      1     /* native landscape: no rotation */
#if CONFIG_HUB_UI_7H_RGB888
/* The frame buffer, LVGL's buffers and the DSI stream in RGB888, in = out (chips before v3 have one bridge format
 * field): the bench probe's P1, the only (H) setting seen working (2026-11-01 18:04). */
#define UI_LCD_FMT           LCD_COLOR_FMT_RGB888
#define UI_LV_FMT            LV_COLOR_FORMAT_RGB888
#define UI_BPP               3
#endif
#define PANEL_OTHER_HINT     "the 7-DSI-TOUCH-A (720x1280 portrait): build with variant panel7a, not panel7h"
#else
#define PANEL_H_RES          720
#define PANEL_V_RES          1280
#define PANEL_LANE_MBPS      1000  /* BSP display.h, BSP_LCD_TYPE_720_1280_7_INCH_A */
#define PANEL_NAME           "7-DSI-TOUCH-A (ILI9881C)"
#if CONFIG_HUB_UI_7A_KERNEL_TIMING
/* Raspberry Pi kernel panel-waveshare-dsi-v2.c, ws_panel_7_a_mode (83.333 MHz there; 80 here, the nearest the
 * 240 MHz DPI clock divides to): h front/sync/back 120/100/100, v 10/10/10. */
#define A_HFP 120
#define A_HSW 100
#define A_HBP 100
#define A_VFP 10
#define A_VSW 10
#define A_VBP 10
#else
/* waveshare/esp_lcd_ili9881c 2.0.0, ILI9881C_720_1280_PANEL_60HZ_DPI_CONFIG. */
#define A_HFP 33
#define A_HSW 50
#define A_HBP 239
#define A_VFP 2
#define A_VSW 30
#define A_VBP 20
#endif
#define PANEL_OTHER_HINT     "the 7inch DSI LCD (H) (1280x720 landscape): build with variant panel7h, not panel7a"
#endif

#ifndef UI_LCD_FMT
#define UI_LCD_FMT           LCD_COLOR_FMT_RGB565
#define UI_LV_FMT            LV_COLOR_FORMAT_RGB565
#define UI_BPP               2
#endif

/* The UI is always drawn in landscape; the portrait panels rotate it in the flush (esp_lvgl_port: the CPU, or the
 * PPA with CONFIG_LVGL_PORT_ENABLE_PPA). */
#ifdef PANEL_LANDSCAPE
#define UI_W                 PANEL_H_RES
#define UI_H                 PANEL_V_RES
#else
#define UI_W                 PANEL_V_RES
#define UI_H                 PANEL_H_RES
#if CONFIG_HUB_UI_ROTATION_270
#define UI_ROTATION_DEG      270
#else
#define UI_ROTATION_DEG      90
#endif
#endif

#define DSI_LANES            2
#define DSI_PHY_LDO_CHAN     3     /* LDO_VO3 feeds VDD_MIPI_DPHY (BSP display.h) */
#define DSI_PHY_LDO_MV       2500
#define BACKLIGHT_ADDR       0x45  /* backlight MCU on the panel */
#define BACKLIGHT_REG        0x96
#define I2C_SPEED_HZ         400000
#define DRAW_BUF_LINES       80    /* partial LVGL buffer: 80 landscape lines, PSRAM, double */
/* The port's esp_timer tick runs in the esp_timer task on core 0 (the audio core) and takes a mutex
 * the LVGL task holds while it reads the touch. LVGL reads the time from ui_tick_ms() instead, so
 * this tick only has to exist: once a second. */
#define PORT_TICK_MS         1000

static const char *TAG = "ui_display";

static struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t backlight;
    esp_ldo_channel_handle_t phy_ldo;
    esp_lcd_dsi_bus_handle_t dsi;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    esp_lcd_touch_handle_t touch;
    lv_display_t *disp;
    lv_indev_t *indev;
    uint16_t touch_w, touch_h; /* the touch controller's own resolution (GT911 config), 0 = the panel's */
    bool touch_armed;          /* a "no touch" report has been seen: the controller's first report is stale */
    bool touch_swap;           /* the touch's X/Y swapped (its long axis along the panel's), in touch_map() */
    bool touch_down;           /* a press is going on (one log line per press) */
    int64_t touch_logged_us;   /* the last press logged (rate limit) */
} d;

/* DMA-capable RAM by start step: one line for the bench (the hub's DMA rule allows the screen about 2 KB). */
#define STEP_MAX 14
static struct {
    const char *name[STEP_MAX];
    long bytes[STEP_MAX];
    size_t n;
    size_t free;
} s_step;

static void step_begin(void)
{
    s_step.n = 0;
    s_step.free = heap_caps_get_free_size(MALLOC_CAP_DMA);
}

static void step_end(const char *name)
{
    const size_t now = heap_caps_get_free_size(MALLOC_CAP_DMA);
    if (s_step.n < STEP_MAX) {
        s_step.name[s_step.n] = name;
        s_step.bytes[s_step.n] = (long)s_step.free - (long)now;
        s_step.n++;
    }
    s_step.free = now;
}

static void step_log(void)
{
    char line[384];
    int len = 0;
    for (size_t i = 0; i < s_step.n && len < (int)sizeof line; i++) {
        len += snprintf(line + len, sizeof line - (size_t)len, "%s%s %ld", i ? ", " : "", s_step.name[i],
                        s_step.bytes[i]);
    }
    ESP_LOGI(TAG, "screen DMA-capable RAM by step (B): %s", s_step.n ? line : "-");
}

/* ------------------------------------------------------------------------- */
/* Shared I2C bus                                                             */
/* ------------------------------------------------------------------------- */

esp_err_t ui_i2c_bus(i2c_master_bus_handle_t *out)
{
    if (d.bus) {
        *out = d.bus;
        return ESP_OK;
    }
    /* Another component (monitor_out: ES8311) may have created it already. The lookup logs an
     * error when the port is still free, which is the normal case here: silence it. */
    esp_log_level_t lvl = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    esp_err_t found = i2c_master_get_bus_handle((i2c_port_num_t)CONFIG_HUB_UI_I2C_PORT, &d.bus);
    esp_log_level_set("i2c.master", lvl);
    if (found == ESP_OK && d.bus) {
        *out = d.bus;
        return ESP_OK;
    }
    const i2c_master_bus_config_t cfg = {
        .i2c_port = CONFIG_HUB_UI_I2C_PORT,
        .sda_io_num = CONFIG_HUB_UI_I2C_SDA_GPIO,
        .scl_io_num = CONFIG_HUB_UI_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &d.bus);
    if (err == ESP_OK) {
        *out = d.bus;
    }
    return err;
}

/* Whether another component (monitor_out, the DAC) has created the shared bus already. */
static bool ui_i2c_bus_exists(void)
{
    i2c_master_bus_handle_t h = NULL;
    esp_log_level_t lvl = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    const bool found = i2c_master_get_bus_handle((i2c_port_num_t)CONFIG_HUB_UI_I2C_PORT, &h) == ESP_OK && h;
    esp_log_level_set("i2c.master", lvl);
    return found;
}

/* ------------------------------------------------------------------------- */
/* Backlight                                                                  */
/* ------------------------------------------------------------------------- */

static esp_err_t mcu_write(uint8_t reg, uint8_t val)
{
    const uint8_t cmd[2] = {reg, val};
    return i2c_master_transmit(d.backlight, cmd, sizeof cmd, 50);
}

#if CONFIG_HUB_UI_FILM_SCREEN_OFF
static struct {
    bool off;            /* the screen is off for the film */
    bool swallow;        /* the waking tap: no press for LVGL until the finger lifts */
    int64_t awake_until; /* a tap during the film keeps it on until then (us) */
    int64_t sound_at;    /* the last check that found the hub playing audio (us) */
    bool draw_off_due;   /* the watcher stopped the scan-out; LVGL's drawing stops before it draws again */
    bool lvgl_dark;      /* film_lvgl_dark(true) is in force: LVGL counts each enable and disable of its invalidation */
    bool suspended;      /* HUB_UI_DARK_SUSPEND: LVGL stopped while dark (the watcher brings it back) */
    bool wake_due;       /* HUB_UI_DARK_SUSPEND: the watcher resumed LVGL; the screen comes on at the next check */
    SemaphoreHandle_t lock; /* off/on from the watcher task and the LVGL task */
    int level;           /* the operator's brightness, restored on waking */
} s_film; /* zero-initialised (.bss, in PSRAM by linker.lf); level is set in ui_display_start */
#endif

static esp_err_t backlight_set(int percent);

esp_err_t ui_display_set_brightness(int percent)
{
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
    s_film.level = percent;
    if (s_film.off) {
        return ESP_OK; /* applied when the screen wakes */
    }
#endif
    return backlight_set(percent);
}

static esp_err_t backlight_set(int percent)
{
    if (d.backlight == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    const uint8_t level = (uint8_t)(percent * 255 / 100);
#if CONFIG_HUB_UI_PANEL_7INCH_H
    /* (H) MCU: 0xab = 255 - level, 0xaa = 1 applies it (Waveshare's Linux driver panel-waveshare-dsi.c;
     * esp_lcd_dsi writes 0xab = 0 at power-up = full). To confirm on the bench. */
    ESP_RETURN_ON_ERROR(mcu_write(0xab, (uint8_t)(255 - level)), TAG, "backlight");
    return mcu_write(0xaa, 0x01);
#else
    return mcu_write(BACKLIGHT_REG, level);
#endif
}

/* ------------------------------------------------------------------------- */
/* Panel                                                                      */
/* ------------------------------------------------------------------------- */

#if !CONFIG_HUB_UI_PANEL_10INCH
/* The panel MCU's power-up steps: {register, value}, then the wait before the DSI link starts. */
static esp_err_t mcu_sequence(const uint8_t (*seq)[2], size_t n, uint32_t wait_ms)
{
    for (size_t i = 0; i < n; i++) {
        ESP_RETURN_ON_ERROR(mcu_write(seq[i][0], seq[i][1]), TAG, "panel MCU 0x%02x", seq[i][0]);
    }
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
    return ESP_OK;
}

static esp_err_t panel_send(int cmd, const void *param, size_t len, uint32_t delay_ms)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(d.io, cmd, param, len), TAG, "DSI command 0x%02x", cmd);
    if (delay_ms) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    return ESP_OK;
}

/* The two 7-inch panels share the connector, the MCU address and the Goodix touch, but nothing else: the wrong
 * build shows a plain colour while every step "succeeds" (bench 2026-11-01: panel7h on a 7-DSI-TOUCH-A, plain blue).
 * The touch's configured resolution (0x8048: x max, 0x804a: y max, little-endian) tells them apart: portrait on the
 * 7-DSI-TOUCH-A (720x1280), landscape on the (H). ESP_OK when it matches this build or no touch answers (yet). */
static esp_err_t panel_check_touch(void)
{
    static const uint16_t addrs[] = {ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP};
    for (size_t i = 0; i < sizeof addrs / sizeof addrs[0]; i++) {
        if (i2c_master_probe(d.bus, addrs[i], 50) != ESP_OK) {
            continue;
        }
        const i2c_device_config_t cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addrs[i],
            .scl_speed_hz = I2C_SPEED_HZ,
        };
        i2c_master_dev_handle_t dev = NULL;
        if (i2c_master_bus_add_device(d.bus, &cfg, &dev) != ESP_OK) {
            return ESP_OK;
        }
        static const uint8_t reg[2] = {0x80, 0x48};
        uint8_t res[4] = {0};
        const esp_err_t err = i2c_master_transmit_receive(dev, reg, sizeof reg, res, sizeof res, 50);
        i2c_master_bus_rm_device(dev);
        const unsigned w = (unsigned)(res[0] | (res[1] << 8));
        const unsigned h = (unsigned)(res[2] | (res[3] << 8));
        if (err != ESP_OK || w == 0 || h == 0 || w == h || (w > h) == (PANEL_H_RES > PANEL_V_RES)) {
            return ESP_OK;
        }
        /* Only a hint: the 7inch DSI LCD (H)'s Goodix touch reports 720x1280 too (bench 2026-11-01, box "model H"). */
        ESP_LOGW(TAG, "the touch reports %ux%u (%s), this build drives the %s (%dx%d); if the picture stays wrong, "
                 "the panel may be %s",
                 w, h, w > h ? "landscape" : "portrait", PANEL_NAME, PANEL_H_RES, PANEL_V_RES, PANEL_OTHER_HINT);
        return ESP_OK;
    }
    return ESP_OK;
}
#endif

#if CONFIG_HUB_UI_PANEL_7INCH_H
/* The (H) panel's MCU powers the panel up (esp_lcd_new_panel_dsi: the same registers, values and order,
 * then 1 s before the DSI link starts). The frame buffer is black, so full backlight here shows nothing. */
static esp_err_t panel_power_on(void)
{
    static const uint8_t seq[][2] = {
        {0xc0, 0x01}, {0xc2, 0x01}, {0xac, 0x01}, {0xab, 0x00}, {0xaa, 0x01}, {0xad, 0x01},
    };
    return mcu_sequence(seq, sizeof seq / sizeof seq[0], 1000);
}
#elif !CONFIG_HUB_UI_PANEL_10INCH
/* The backlight level the power-up ends with: full as in Waveshare's sequence; the bench probe lowers it (less
 * current from a weak 5 V supply while the link comes up). */
static uint8_t s_power_backlight = 0xff;

/* The 7-DSI-TOUCH-A's MCU powers the panel up (esp_lcd_new_panel_ili9881c: 0x95 = 0x11, 0x17, backlight 0x96 off,
 * 100 ms, backlight full, then 1 s before the DSI link starts). The frame buffer is black. */
static esp_err_t panel_power_on(void)
{
    static const uint8_t seq1[][2] = {{0x95, 0x11}, {0x95, 0x17}, {BACKLIGHT_REG, 0x00}};
    const uint8_t seq2[][2] = {{BACKLIGHT_REG, s_power_backlight}};
    ESP_RETURN_ON_ERROR(mcu_sequence(seq1, sizeof seq1 / sizeof seq1[0], 100), TAG, "panel power");
    return mcu_sequence(seq2, 1, 1000);
}

/* One register of the panel MCU: write its number, wait, read one byte (Waveshare: 0x98 ID, 0x99 version, 0x97
 * size). -1 when it does not answer. */
static int mcu_read(uint8_t reg)
{
    uint8_t v = 0;
    if (i2c_master_transmit(d.backlight, &reg, 1, 50) != ESP_OK) {
        return -1;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    return i2c_master_receive(d.backlight, &v, 1, 50) == ESP_OK ? v : -1;
}

/* One line for the bench: which panel MCU answers at 0x45 (the 7-DSI-TOUCH-A family; the (H) uses 0xc0/0xc2/0xac). */
static void mcu_log_id(void)
{
    const int id = mcu_read(0x98), ver = mcu_read(0x99), size = mcu_read(0x97);
    ESP_LOGI(TAG, "panel MCU at 0x45: ID 0x%02x, version 0x%02x, size 0x%02x (-1 = no answer: %d/%d/%d)", id & 0xff,
             ver & 0xff, size & 0xff, id, ver, size);
}

#if CONFIG_HUB_UI_PANEL_PROBE
/* The Linux power-up (panel-waveshare-dsi-v2.c ws_panel_prepare) through the MCU's 0x95 bits, as Waveshare's Linux
 * MCU driver maps them: avdd bit 0, reset bit 1, backlight bit 2, iovcc bit 4. All off, iovcc, 20 ms, avdd, 20 ms,
 * reset low 60 ms, reset high 60 ms, then the backlight. */
static esp_err_t panel_power_linux(void)
{
    static const uint8_t off[][2] = {{BACKLIGHT_REG, 0x00}, {0x95, 0x00}};
    static const uint8_t iovcc[][2] = {{0x95, 0x10}};
    static const uint8_t avdd[][2] = {{0x95, 0x11}};       /* reset (bit 1) still low */
    static const uint8_t reset_high[][2] = {{0x95, 0x13}};
    const uint8_t backlight[][2] = {{0x95, 0x17}, {BACKLIGHT_REG, s_power_backlight}};
    ESP_RETURN_ON_ERROR(mcu_sequence(off, 2, 50), TAG, "power off");
    ESP_RETURN_ON_ERROR(mcu_sequence(iovcc, 1, 20), TAG, "iovcc");
    ESP_RETURN_ON_ERROR(mcu_sequence(avdd, 1, 20 + 60), TAG, "avdd, reset low");
    ESP_RETURN_ON_ERROR(mcu_sequence(reset_high, 1, 60), TAG, "reset high");
    return mcu_sequence(backlight, 2, 0);
}
#endif

/* waveshare/esp_lcd_ili9881c 2.0.0 (Apache-2.0, Espressif), vendor_specific_init_default[]: the same commands,
 * values, order and delays, sent after the component's own steps in panel_init(). */
typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t data[3];
    uint8_t delay_ms;
} ili_cmd_t;
#define ILI_PAGE(n)          {0xFF, 3, {0x98, 0x81, (n)}, 0}  /* CMD_Page n */

static const ili_cmd_t s_ili_init[] = {
    ILI_PAGE(3),
    {0x01, 1, {0x00}, 0}, {0x02, 1, {0x00}, 0}, {0x03, 1, {0x73}, 0}, {0x04, 1, {0x00}, 0},
    {0x05, 1, {0x00}, 0}, {0x06, 1, {0x0A}, 0}, {0x07, 1, {0x00}, 0}, {0x08, 1, {0x00}, 0},
    {0x09, 1, {0x61}, 0}, {0x0A, 1, {0x00}, 0}, {0x0B, 1, {0x00}, 0}, {0x0C, 1, {0x01}, 0},
    {0x0D, 1, {0x00}, 0}, {0x0E, 1, {0x00}, 0}, {0x0F, 1, {0x61}, 0}, {0x10, 1, {0x61}, 0},
    {0x11, 1, {0x00}, 0}, {0x12, 1, {0x00}, 0}, {0x13, 1, {0x00}, 0}, {0x14, 1, {0x00}, 0},
    {0x15, 1, {0x00}, 0}, {0x16, 1, {0x00}, 0}, {0x17, 1, {0x00}, 0}, {0x18, 1, {0x00}, 0},
    {0x19, 1, {0x00}, 0}, {0x1A, 1, {0x00}, 0}, {0x1B, 1, {0x00}, 0}, {0x1C, 1, {0x00}, 0},
    {0x1D, 1, {0x00}, 0}, {0x1E, 1, {0x40}, 0}, {0x1F, 1, {0x80}, 0}, {0x20, 1, {0x06}, 0},
    {0x21, 1, {0x01}, 0}, {0x22, 1, {0x00}, 0}, {0x23, 1, {0x00}, 0}, {0x24, 1, {0x00}, 0},
    {0x25, 1, {0x00}, 0}, {0x26, 1, {0x00}, 0}, {0x27, 1, {0x00}, 0}, {0x28, 1, {0x33}, 0},
    {0x29, 1, {0x03}, 0}, {0x2A, 1, {0x00}, 0}, {0x2B, 1, {0x00}, 0}, {0x2C, 1, {0x00}, 0},
    {0x2D, 1, {0x00}, 0}, {0x2E, 1, {0x00}, 0}, {0x2F, 1, {0x00}, 0}, {0x30, 1, {0x00}, 0},
    {0x31, 1, {0x00}, 0}, {0x32, 1, {0x00}, 0}, {0x33, 1, {0x00}, 0}, {0x34, 1, {0x04}, 0},
    {0x35, 1, {0x00}, 0}, {0x36, 1, {0x00}, 0}, {0x37, 1, {0x00}, 0}, {0x38, 1, {0x3C}, 0},
    {0x39, 1, {0x00}, 0}, {0x3A, 1, {0x00}, 0}, {0x3B, 1, {0x00}, 0}, {0x3C, 1, {0x00}, 0},
    {0x3D, 1, {0x00}, 0}, {0x3E, 1, {0x00}, 0}, {0x3F, 1, {0x00}, 0}, {0x40, 1, {0x00}, 0},
    {0x41, 1, {0x00}, 0}, {0x42, 1, {0x00}, 0}, {0x43, 1, {0x00}, 0}, {0x44, 1, {0x00}, 0},
    {0x50, 1, {0x10}, 0}, {0x51, 1, {0x32}, 0}, {0x52, 1, {0x54}, 0}, {0x53, 1, {0x76}, 0},
    {0x54, 1, {0x98}, 0}, {0x55, 1, {0xBA}, 0}, {0x56, 1, {0x10}, 0}, {0x57, 1, {0x32}, 0},
    {0x58, 1, {0x54}, 0}, {0x59, 1, {0x76}, 0}, {0x5A, 1, {0x98}, 0}, {0x5B, 1, {0xBA}, 0},
    {0x5C, 1, {0xDC}, 0}, {0x5D, 1, {0xFE}, 0}, {0x5E, 1, {0x00}, 0}, {0x5F, 1, {0x0E}, 0},
    {0x60, 1, {0x0F}, 0}, {0x61, 1, {0x0C}, 0}, {0x62, 1, {0x0D}, 0}, {0x63, 1, {0x06}, 0},
    {0x64, 1, {0x07}, 0}, {0x65, 1, {0x02}, 0}, {0x66, 1, {0x02}, 0}, {0x67, 1, {0x02}, 0},
    {0x68, 1, {0x02}, 0}, {0x69, 1, {0x01}, 0}, {0x6A, 1, {0x00}, 0}, {0x6B, 1, {0x02}, 0},
    {0x6C, 1, {0x15}, 0}, {0x6D, 1, {0x14}, 0}, {0x6E, 1, {0x02}, 0}, {0x6F, 1, {0x02}, 0},
    {0x70, 1, {0x02}, 0}, {0x71, 1, {0x02}, 0}, {0x72, 1, {0x02}, 0}, {0x73, 1, {0x02}, 0},
    {0x74, 1, {0x02}, 0}, {0x75, 1, {0x0E}, 0}, {0x76, 1, {0x0F}, 0}, {0x77, 1, {0x0C}, 0},
    {0x78, 1, {0x0D}, 0}, {0x79, 1, {0x06}, 0}, {0x7A, 1, {0x07}, 0}, {0x7B, 1, {0x02}, 0},
    {0x7C, 1, {0x02}, 0}, {0x7D, 1, {0x02}, 0}, {0x7E, 1, {0x02}, 0}, {0x7F, 1, {0x01}, 0},
    {0x80, 1, {0x00}, 0}, {0x81, 1, {0x02}, 0}, {0x82, 1, {0x14}, 0}, {0x83, 1, {0x15}, 0},
    {0x84, 1, {0x02}, 0}, {0x85, 1, {0x02}, 0}, {0x86, 1, {0x02}, 0}, {0x87, 1, {0x02}, 0},
    {0x88, 1, {0x02}, 0}, {0x89, 1, {0x02}, 0}, {0x8A, 1, {0x02}, 0},
    ILI_PAGE(4),
    {0x38, 1, {0x01}, 0}, {0x39, 1, {0x00}, 0}, {0x6C, 1, {0x15}, 0}, {0x6E, 1, {0x2A}, 0},
    {0x6F, 1, {0x33}, 0}, {0x3A, 1, {0x94}, 0}, {0x8D, 1, {0x14}, 0}, {0x87, 1, {0xBA}, 0},
    {0x26, 1, {0x76}, 0}, {0xB2, 1, {0xD1}, 0}, {0xB5, 1, {0x06}, 0}, {0x3B, 1, {0x98}, 0},
    ILI_PAGE(1),
    {0x22, 1, {0x0A}, 0}, {0x31, 1, {0x00}, 0}, {0x53, 1, {0x71}, 0}, {0x55, 1, {0x8F}, 0},
    {0x40, 1, {0x33}, 0}, {0x50, 1, {0x96}, 0}, {0x51, 1, {0x96}, 0}, {0x60, 1, {0x23}, 0},
    {0xA0, 1, {0x08}, 0}, {0xA1, 1, {0x1D}, 0}, {0xA2, 1, {0x2A}, 0}, {0xA3, 1, {0x10}, 0},
    {0xA4, 1, {0x15}, 0}, {0xA5, 1, {0x28}, 0}, {0xA6, 1, {0x1C}, 0}, {0xA7, 1, {0x1D}, 0},
    {0xA8, 1, {0x7E}, 0}, {0xA9, 1, {0x1D}, 0}, {0xAA, 1, {0x29}, 0}, {0xAB, 1, {0x6B}, 0},
    {0xAC, 1, {0x1A}, 0}, {0xAD, 1, {0x18}, 0}, {0xAE, 1, {0x4B}, 0}, {0xAF, 1, {0x20}, 0},
    {0xB0, 1, {0x27}, 0}, {0xB1, 1, {0x50}, 0}, {0xB2, 1, {0x64}, 0}, {0xB3, 1, {0x39}, 0},
    {0xC0, 1, {0x08}, 0}, {0xC1, 1, {0x1D}, 0}, {0xC2, 1, {0x2A}, 0}, {0xC3, 1, {0x10}, 0},
    {0xC4, 1, {0x15}, 0}, {0xC5, 1, {0x28}, 0}, {0xC6, 1, {0x1C}, 0}, {0xC7, 1, {0x1D}, 0},
    {0xC8, 1, {0x7E}, 0}, {0xC9, 1, {0x1D}, 0}, {0xCA, 1, {0x29}, 0}, {0xCB, 1, {0x6B}, 0},
    {0xCC, 1, {0x1A}, 0}, {0xCD, 1, {0x18}, 0}, {0xCE, 1, {0x4B}, 0}, {0xCF, 1, {0x20}, 0},
    {0xD0, 1, {0x27}, 0}, {0xD1, 1, {0x50}, 0}, {0xD2, 1, {0x64}, 0}, {0xD3, 1, {0x39}, 0},
    ILI_PAGE(0),
    {0x3A, 1, {0x77}, 0}, {0x36, 1, {0x00}, 0}, {0x35, 1, {0x00}, 0}, {0x35, 1, {0x00}, 0},
    {0x11, 0, {0}, 150},
    {0x29, 0, {0}, 20},
};
#endif

/* The DSI PHY, bus and command IO, before the panel MCU powers the panel up: the lanes then sit in LP-11 while the
 * controller comes out of reset, as in Waveshare's BSP (esp_lcd_new_dsi_bus, then esp_lcd_new_panel_ili9881c, whose
 * first step is the MCU power-up) and on Linux (the DSI host before the panel's prepare). Bench 2026-11-01: with the
 * power-up first, the 7-DSI-TOUCH-A flashed blue (RGB565) or blue stripes (RGB888). */
/* phy_src 0 = the default for the chip revision; clock_hs = the clock lane in HS all the time (bench probe). */
static esp_err_t dsi_bus_create_ex(uint32_t lane_mbps, mipi_dsi_phy_pllref_clock_source_t phy_src, bool clock_hs)
{
    esp_lcd_dsi_bus_config_t bus = {
        .bus_id = 0,
        .num_data_lanes = DSI_LANES,
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
        .phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT_LEGACY,
#else
        .phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT,
#endif
        .lane_bit_rate_mbps = lane_mbps,
        .flags.clock_lane_force_hs = clock_hs,
    };
    if (phy_src) {
        bus.phy_clk_src = phy_src;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus, &d.dsi), TAG, "DSI bus");
    step_end("DSI bus");

    const esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(d.dsi, &dbi, &d.io), TAG, "DBI panel IO");
    step_end("DBI IO");
    return ESP_OK;
}

static esp_err_t dsi_bus_create(uint32_t lane_mbps)
{
    return dsi_bus_create_ex(lane_mbps, 0, false);
}

static esp_err_t dsi_bus_init(void)
{
    const esp_ldo_channel_config_t ldo = {.chan_id = DSI_PHY_LDO_CHAN, .voltage_mv = DSI_PHY_LDO_MV};
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &d.phy_ldo), TAG, "DSI PHY LDO");
    return dsi_bus_create(PANEL_LANE_MBPS);
}

#if !CONFIG_HUB_UI_PANEL_10INCH && !CONFIG_HUB_UI_PANEL_7INCH_H
/* The component's panel_ili9881c_reset (no reset line: software reset, 20 ms) and panel_ili9881c_init, sent before
 * the DPI video starts. */
/* colmod: 0x55 for an RGB565 frame buffer, 0x77 for RGB888 (the component: from bits_per_pixel). */
static esp_err_t ili9881c_init_cmds(uint8_t colmod)
{
    ESP_RETURN_ON_ERROR(panel_send(0x01, NULL, 0, 20), TAG, "software reset");     /* SWRESET */
    static const uint8_t page1[3] = {0x98, 0x81, 0x01};
    static const uint8_t page0[3] = {0x98, 0x81, 0x00};
    /* The component reads the ID registers here (esp_lcd_panel_io_rx_param). No DSI read at all: on our
     * panel the generic read gets no answer and the HAL busy-waits on CPU 1 forever (bench 2026-11-01 15:56,
     * task_wdt in mipi_dsi_hal_host_gen_read_short_packet). The pad control below is a CMD_Page 1 register. */
    ESP_RETURN_ON_ERROR(panel_send(0xFF, page1, sizeof page1, 0), TAG, "CMD_Page 1");
    static const uint8_t two_lanes = 0x03, madctl = 0x00;
    ESP_RETURN_ON_ERROR(panel_send(0xB7, &two_lanes, 1, 0), TAG, "pad control"); /* 2 DSI lanes */
    ESP_RETURN_ON_ERROR(panel_send(0xFF, page0, sizeof page0, 0), TAG, "CMD_Page 0");
    ESP_RETURN_ON_ERROR(panel_send(0x11, NULL, 0, 120), TAG, "sleep out");
    ESP_RETURN_ON_ERROR(panel_send(0x36, &madctl, 1, 0), TAG, "MADCTL");
    ESP_RETURN_ON_ERROR(panel_send(0x3A, &colmod, 1, 0), TAG, "COLMOD");
    for (size_t i = 0; i < sizeof s_ili_init / sizeof s_ili_init[0]; i++) {
        const ili_cmd_t *c = &s_ili_init[i];
        ESP_RETURN_ON_ERROR(panel_send(c->cmd, c->len ? c->data : NULL, c->len, c->delay_ms), TAG, "init %u",
                            (unsigned)i);
    }
    return ESP_OK;
}
#endif

#if CONFIG_HUB_UI_SWAP_RB
/* The copy into the frame buffer with red and blue swapped (the DSI bridge has no colour-order setting, and a panel
 * in video mode may ignore MADCTL's BGR bit): RGB565 or RGB888, row by row on the CPU, then the cache written back.
 * Synchronous: on_hook_end() finishes the draw (and calls LVGL's flush-ready callback). */
static esp_err_t rb_swap_hook(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hd, void *ctx)
{
    const int bytes = hd->bits_per_pixel / 8;
    const int w = hd->dst_x_end - hd->dst_x_start;
    const int rows = hd->dst_y_end - hd->dst_y_start;
    uint8_t *dst = (uint8_t *)hd->dst_data;
    const uint8_t *src = (const uint8_t *)hd->src_data;
    for (int r = 0; r < rows; r++) {
        const uint8_t *s =
            src + ((size_t)(hd->src_y_start + r) * (size_t)hd->src_x_size + (size_t)hd->src_x_start) * bytes;
        uint8_t *o = dst + ((size_t)(hd->dst_y_start + r) * (size_t)hd->dst_x_size + (size_t)hd->dst_x_start) * bytes;
        if (bytes == 2) {
            const uint16_t *s16 = (const uint16_t *)s;
            uint16_t *o16 = (uint16_t *)o;
            for (int x = 0; x < w; x++) {
                const uint16_t c = s16[x];
                o16[x] = (uint16_t)((c >> 11) | (c & 0x07E0) | ((c & 0x1F) << 11));
            }
        } else {
            for (int x = 0; x < w; x++) {
                o[3 * x] = s[3 * x + 2];
                o[3 * x + 1] = s[3 * x + 1];
                o[3 * x + 2] = s[3 * x];
            }
        }
    }
    uint8_t *first = dst + (size_t)hd->dst_y_start * (size_t)hd->dst_x_size * bytes;
    esp_cache_msync(first, (size_t)rows * (size_t)hd->dst_x_size * bytes,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    hd->on_hook_end(panel);
    return ESP_OK;
}

static esp_err_t rb_swap_install(void)
{
    const esp_lcd_panel_hooks_t hooks = {.draw_bitmap_hook = rb_swap_hook};
    return esp_lcd_dpi_panel_register_hooks(d.panel, &hooks, NULL);
}
#endif

#if CONFIG_HUB_UI_PANEL_7INCH_H
/* The (H)'s DPI panel (the frame buffer and its scan-out): at the start, and again when the screen wakes after the
 * audio (HUB_UI_FILM_SCREEN_OFF), so the scan-out starts at a frame start. */
static esp_err_t h_dpi_create(void)
{
    /* DSI_PANEL_DPI_7_INCH_H_CONFIG: 1280x720, porches and pulses 64. The frame buffer stays RGB565 (half
     * the PSRAM of RGB888, the UI's own format); the DSI bridge sends RGB888, the format Waveshare tested. */
    const esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = CONFIG_HUB_UI_DPI_CLOCK_MHZ,
        .in_color_format = UI_LCD_FMT,
#if CONFIG_HUB_UI_7H_RGB888
        .out_color_format = UI_LCD_FMT,
#elif CONFIG_ESP32P4_SELECTS_REV_LESS_V3
        /* Chips before v3: one colour-format field for the bridge's input and output (mipi_dsi_brg_ll.h), so RGB565
         * goes out as RGB565. "RGB565 in, RGB888 out" left the (H) plain blue on the v1.3 kit (bench 2026-11-01). */
        .out_color_format = LCD_COLOR_FMT_RGB565,
#else
        .out_color_format = LCD_COLOR_FMT_RGB888,
#endif
#if CONFIG_HUB_UI_7H_DOUBLE_FB
        .num_fbs = 2, /* LVGL draws into the one not scanned; the driver flips at the next frame (PSRAM) */
#else
        .num_fbs = 1, /* partial rendering: one driver frame buffer (PSRAM) */
#endif
        .video_timing = {
            .h_size = PANEL_H_RES,
            .v_size = PANEL_V_RES,
            .hsync_back_porch = 64,
            .hsync_pulse_width = 64,
            .hsync_front_porch = 64,
            /* Kconfig (64 = esp_lcd_dsi): a longer vertical blanking lowers the frame rate, and with it the PSRAM
             * scan-out, at the proven pixel clock and line timing (variants panel7hvb20 / panel7hvb15). */
            .vsync_back_porch = CONFIG_HUB_UI_7H_VBP,
            .vsync_pulse_width = 64,
            .vsync_front_porch = CONFIG_HUB_UI_7H_VFP,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(d.dsi, &dpi, &d.panel), TAG, "DPI panel");
    step_end("DPI panel");
#if CONFIG_HUB_UI_SWAP_RB
    ESP_RETURN_ON_ERROR(rb_swap_install(), TAG, "red/blue swap");
#endif
#if CONFIG_HUB_UI_DPI_DMA2D
    /* LVGL's partial buffers are copied into the frame buffer by the 2D-DMA, not the CPU. */
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_enable_dma2d(d.panel), TAG, "DPI DMA2D");
    step_end("DMA2D");
#endif
    return ESP_OK;
}
#endif

static esp_err_t panel_init(void)
{

#if CONFIG_HUB_UI_PANEL_7INCH_H
    ESP_RETURN_ON_ERROR(h_dpi_create(), TAG, "DPI panel");
    static const uint8_t zero = 0x00;
    ESP_RETURN_ON_ERROR(panel_send(0x01, NULL, 0, 120), TAG, "software reset"); /* SWRESET */
    ESP_RETURN_ON_ERROR(panel_send(0x36, &zero, 1, 0), TAG, "MADCTL");
    ESP_RETURN_ON_ERROR(panel_send(0x11, &zero, 1, 120), TAG, "sleep out");
    ESP_RETURN_ON_ERROR(panel_send(0x29, &zero, 1, 20), TAG, "display on");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(d.panel), TAG, "DPI start");
    return panel_send(0x29, NULL, 0, 0);
#elif CONFIG_HUB_UI_PANEL_10INCH
    esp_lcd_dpi_panel_config_t dpi = JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    jd9365_vendor_config_t vendor = {
        .mipi_config = {.dsi_bus = d.dsi, .dpi_config = &dpi, .lane_num = DSI_LANES},
    };
    dpi.num_fbs = 1; /* partial rendering + rotation: one driver frame buffer (PSRAM) */

    const esp_lcd_panel_dev_config_t dev = {
        .bits_per_pixel = 16,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .reset_gpio_num = -1, /* no reset line on the DSI connector: software reset */
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9365(d.io, &dev, &d.panel), TAG, "JD9365 panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(d.panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(d.panel), TAG, "panel init");
    esp_err_t err = esp_lcd_panel_disp_on_off(d.panel, true);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        return err;
    }
    return ESP_OK;
#else
    /* ILI9881C_720_1280_PANEL_60HZ_DPI_CONFIG (or the kernel's porches, A_*) with one RGB565 frame buffer (partial
     * rendering + rotation). The DSI bridge sends RGB565 as in Waveshare's BSP default (BSP_LCD_COLOR_FORMAT_RGB565),
     * or RGB888 (CONFIG_HUB_UI_7A_RGB888) as Waveshare's Linux driver and the init table's COLMOD 0x77. */
    const esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 80,
        .in_color_format = LCD_COLOR_FMT_RGB565,
#if CONFIG_HUB_UI_7A_RGB888
        .out_color_format = LCD_COLOR_FMT_RGB888,
#endif
        .num_fbs = 1,
        .video_timing = {
            .h_size = PANEL_H_RES,
            .v_size = PANEL_V_RES,
            .hsync_back_porch = A_HBP,
            .hsync_pulse_width = A_HSW,
            .hsync_front_porch = A_HFP,
            .vsync_back_porch = A_VBP,
            .vsync_pulse_width = A_VSW,
            .vsync_front_porch = A_VFP,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(d.dsi, &dpi, &d.panel), TAG, "DPI panel");
    step_end("DPI panel");
#if CONFIG_HUB_UI_SWAP_RB
    ESP_RETURN_ON_ERROR(rb_swap_install(), TAG, "red/blue swap");
#endif
#if CONFIG_HUB_UI_DPI_DMA2D
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_enable_dma2d(d.panel), TAG, "DPI DMA2D");
    step_end("DMA2D");
#endif

    ESP_RETURN_ON_ERROR(ili9881c_init_cmds(0x55), TAG, "ILI9881C init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(d.panel), TAG, "DPI start");
    return panel_send(0x29, NULL, 0, 0); /* esp_lcd_panel_disp_on_off(true) of the component: display on */
#endif
}

#if CONFIG_HUB_UI_FILM_SCREEN_OFF
/* ------------------------------------------------------------------------- */
/* Screen off while a film plays (the show audio needs the PSRAM)             */
/* ------------------------------------------------------------------------- */
/* The panel's scan-out reads the whole frame buffer from PSRAM all the time (124 MB/s at 60 MHz in RGB888); under a
 * film that broke the show audio (bench 2026-11-01). While a film plays in show mode the screen goes dark: backlight
 * off, the DSI host sends its own pattern instead of the frame buffer (esp_lcd_dpi_panel_set_pattern: the bridge stops
 * asking, so the DW-GDMA stops reading PSRAM), and LVGL stops invalidating (no drawing into PSRAM). The panel stays in
 * sync, so waking needs no re-init: a tap wakes it for CONFIG_HUB_UI_FILM_WAKE_S; the film's end or leaving show
 * mode wakes it for good. Runs in the LVGL task (a timer and the touch read). */
/* Why the screen must be dark now, or NULL: the hub playing audio, in any mode (on this kit any scan-out during audio
 * breaks it; rehearsals and sound checks run in setup mode): a reported film, or any sound on the USB stream
 * (pre-show music, ads, announcements): a broadcast's or listed phone stream's held peak above the meters' floor
 * (UI_METER_FLOOR_DB, -60 dBFS) while the laptop streams. */
static const char *audio_reason(void)
{
    /* No open USB stream, no audio: a now-playing report that stays PLAYING after the stream closed (a stalled or
     * paused player, the bench's reporter) must not turn the screen off again (bench 2026-11-01 23:00: it flapped 8
     * times, on after the hold and off at once). */
    if (!usb_audio_streaming()) {
        return NULL;
    }
    if (ui_get_int(UI_NP_SHOWN, 0) && !ui_get_int(UI_NP_STALE, 0) && ui_get_int(UI_NP_STATE_LEVEL, 0) == UI_LEVEL_OK) {
        return "now playing: PLAYING"; /* OK = playing (ui_model.h) */
    }
    if (ui_get_int(UI_USB_STATE, 0) == UI_USB_STREAMING) {
        for (int i = 0; i < UI_NB; i++) {
            if (ui_get_int(UI_BC_METER_PEAK, i) > 0) {
                return "sound on the USB stream";
            }
        }
        for (int i = 0; i < UI_NPS; i++) {
            if (ui_get_int(UI_PS_METER_PEAK, i) > 0) {
                return "sound on the USB stream (phone stream)";
            }
        }
    }
    return NULL;
}

/* The part that protects the audio, from any task: the scan-out stops (and the backlight goes off). Caller holds
 * s_film.lock. */
static void film_scan_stop(void)
{
    s_film.off = true;
    (void)esp_lcd_dpi_panel_set_pattern(d.panel, MIPI_DSI_PATTERN_BAR_VERTICAL);
    (void)backlight_set(0);
}

#if CONFIG_HUB_UI_DARK_SUSPEND
#define FILM_SUSPEND_ALL 1
#else
#define FILM_SUSPEND_ALL 0
#endif
#if CONFIG_HUB_UI_PANEL_7INCH_H && (CONFIG_HUB_UI_7H_DIRECT || CONFIG_HUB_UI_7H_DOUBLE_FB)
#define FILM_RECREATE 1
static esp_err_t film_dpi_recreate(void);
#endif

/* LVGL task. HUB_UI_REFR_QUIET_MS (bench, panel7hperf20): refresh and touch reads faster while the screen is lit and no
 * audio plays; the build's 50 ms during a setup-mode tap wake with audio, when the PSRAM and core 1 belong to the audio
 * (plan R10). Nothing without it. */
static void film_refresh_period(bool audio)
{
#if CONFIG_HUB_UI_REFR_QUIET_MS
    const uint32_t ms = audio ? CONFIG_LV_DEF_REFR_PERIOD : CONFIG_HUB_UI_REFR_QUIET_MS;
    lv_timer_t *refr = lv_display_get_refr_timer(d.disp);
    if (refr) {
        lv_timer_set_period(refr, ms);
    }
    lv_timer_t *read = d.indev ? lv_indev_get_read_timer(d.indev) : NULL;
    if (read) {
        lv_timer_set_period(read, ms);
    }
#else
    (void)audio;
#endif
}

/* LVGL task: everything of the screen that need not run while it is dark (bench 2026-11-01 22:20, show mode, film:
 * dark but still costing the audio). No drawing; the model once a second instead of 5 + 25 times (its getters share
 * locks with the audio and network tasks); no touch reads in show mode (each read is I2C transactions on the bus the
 * DAC and the S31 expander share, whose interrupt is on the core where audio_hub or monitor_out created it, core 0),
 * one every 250 ms in setup mode (the tap wake). HUB_UI_DARK_SUSPEND (bench): LVGL stopped altogether. */
static void film_lvgl_dark(bool dark)
{
    if (dark != s_film.lvgl_dark) {
        s_film.lvgl_dark = dark;
        lv_display_enable_invalidation(d.disp, !dark);
    }
    if (dark) {
        d.disp->inv_p = 0; /* what waits to be drawn too: the wake redraws everything */
    }
    ui_screens_set_dark(dark);
    if (d.indev) {
        lv_indev_enable(d.indev, !dark || !ui_get_int(UI_SHOW_MODE, 0));
        lv_timer_t *rt = lv_indev_get_read_timer(d.indev);
        if (rt) {
            lv_timer_set_period(rt, dark ? 250 : CONFIG_LV_DEF_REFR_PERIOD);
        }
    }
    /* Show mode (and every mode with HUB_UI_DARK_SUSPEND): LVGL stopped altogether while dark. The bench measured it
     * equal to the screenless hub (2026-11-01 23:13), the light path above still cost the audio. Setup mode keeps the
     * light path for the tap wake (a sound check). */
    if (dark && !s_film.suspended && (FILM_SUSPEND_ALL || ui_get_int(UI_SHOW_MODE, 0))) {
        s_film.suspended = true;
        (void)lvgl_port_stop(); /* LVGL's timers off; the watcher resumes it */
        ESP_LOGI(TAG, "LVGL suspended while dark (no model, no touch, no timers); back when the USB stream has been "
                      "closed for %d s", CONFIG_HUB_UI_FILM_HOLD_S);
    }
}

/* A refresh is about to draw. The watcher stops the scan-out from its own task, which must not touch LVGL, and the check
 * timer runs up to 200 ms later: without this LVGL drew on through the first moment of a film (bench 2026-11-02, image
 * fde3c087: two renders of 781430 px while dark, right after off, then 189 blocks behind). A render already under way
 * cannot be stopped. */
static void film_refr_start(lv_event_t *e)
{
    (void)e;
    if (!s_film.draw_off_due) {
        return;
    }
    if (xSemaphoreTake(s_film.lock, 0) == pdTRUE) {
        if (s_film.draw_off_due) {
            s_film.draw_off_due = false;
            film_lvgl_dark(true);
        }
        xSemaphoreGive(s_film.lock);
    } else {
        d.disp->inv_p = 0; /* the check timer stops the rest */
    }
}

/* LVGL task. */
static void film_screen_off(const char *why)
{
    film_scan_stop();
    film_lvgl_dark(true);
    s_film.draw_off_due = false;
    ESP_LOGI(TAG, "screen off while audio plays (%s; no frame-buffer scan-out; %s)", why,
             ui_get_int(UI_SHOW_MODE, 0) || CONFIG_HUB_UI_FILM_WAKE_S == 0 ? "no wake until the audio stops"
                                                                            : "setup mode: a tap wakes it");
}

static void film_screen_on(const char *why, int seconds)
{
    s_film.draw_off_due = false;
    if (s_film.off) {
#ifdef FILM_RECREATE
        /* A new DPI panel, so the scan-out starts at a frame start: resuming the old one (set_pattern NONE) came back
         * out of frame sync, the picture split in two with wrong colours (2026-11-01 23:14). */
        if (film_dpi_recreate() != ESP_OK) {
            ESP_LOGE(TAG, "screen wake: DPI panel not re-created");
        }
#else
        (void)esp_lcd_dpi_panel_set_pattern(d.panel, MIPI_DSI_PATTERN_NONE);
#endif
        film_lvgl_dark(false);
        film_refresh_period(seconds > 0); /* a tap wake: audio plays */
        lv_obj_invalidate(lv_screen_active()); /* the frame buffer is stale: redraw everything once */
        lv_obj_invalidate(lv_layer_top());
        lv_refr_now(d.disp);              /* draw first ... */
        (void)backlight_set(s_film.level); /* ... light after */
        s_film.off = false;
    }
    s_film.awake_until = seconds > 0 ? esp_timer_get_time() + (int64_t)seconds * 1000000 : 0;
    if (seconds > 0) {
        ESP_LOGI(TAG, "screen awake (%s), %d s", why, seconds);
    } else {
        ESP_LOGI(TAG, "screen on (%s)", why);
    }
}

/* Off as soon as the hub plays audio, in any mode; on again only after CONFIG_HUB_UI_FILM_HOLD_S without it (short
 * pauses between items do not flip it). A tap wake (setup mode only) ends early in show mode. */
static void film_check_locked(void);

static void film_check_cb(lv_timer_t *timer)
{
    if (xSemaphoreTake(s_film.lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }
    film_check_locked();
    xSemaphoreGive(s_film.lock);
}

/* The model changed the now-playing level or the USB state: check at once (a PLAYING report), not at the next tick. */
static void film_observer(lv_observer_t *o, lv_subject_t *s)
{
    film_check_cb(NULL);
}

/* Watches the USB stream every 20 ms on core 1 (the LVGL task can be busy drawing for 100 ms and more): the moment the
 * laptop opens the stream (the streaming alternate setting, before audio blocks flow) the scan-out stops, within
 * 20 ms (bench 2026-11-01 21:13: the first second of a film, before the 1 Hz check, fell behind real time). Only the
 * edge counts: a stream left open in silence does not keep the screen dark (the 5 s hold brings it back). */
static void film_watch_task(void *arg)
{
    bool was = usb_audio_streaming();
    int64_t closed_at = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(s_film.off ? 100 : 20)); /* dark: only the suspend-mode way back needs it */
        const bool now = usb_audio_streaming();
        /* LVGL is stopped: the only way back is the stream closed for the hold time. */
        if (s_film.suspended) {
            const int64_t t = esp_timer_get_time();
            closed_at = now ? 0 : (closed_at ? closed_at : t);
            if (closed_at && t - closed_at >= (int64_t)CONFIG_HUB_UI_FILM_HOLD_S * 1000000 &&
                xSemaphoreTake(s_film.lock, pdMS_TO_TICKS(20)) == pdTRUE) {
                s_film.suspended = false;
                s_film.wake_due = true;
                (void)lvgl_port_resume();
                xSemaphoreGive(s_film.lock);
                closed_at = 0;
            }
        }
        if (now && !was && xSemaphoreTake(s_film.lock, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (!s_film.off) {
                film_scan_stop();
                s_film.draw_off_due = true;
                s_film.awake_until = 0;
                ESP_LOGI(TAG, "screen off: the USB stream opened (before its audio)");
            }
            s_film.sound_at = esp_timer_get_time();
            xSemaphoreGive(s_film.lock);
        }
        was = now;
    }
}

static void film_check_locked(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_film.draw_off_due) { /* the watcher stopped the scan-out: stop the rest of the screen too */
        s_film.draw_off_due = false;
        film_lvgl_dark(true);
    }
    if (s_film.wake_due) { /* LVGL is back: read the model fresh, then decide */
        s_film.wake_due = false;
        ui_model_refresh();
        film_screen_on("the USB stream closed", 0);
        s_film.sound_at = now;
    }
    if (s_film.off && d.indev) {
        lv_indev_enable(d.indev, !ui_get_int(UI_SHOW_MODE, 0)); /* the mode may change while dark */
    }
    if (s_film.off && !s_film.suspended && ui_get_int(UI_SHOW_MODE, 0)) {
        film_lvgl_dark(true); /* show mode began while dark on the light path: suspend now */
    }
    const char *why = audio_reason();
    if (why) {
        s_film.sound_at = now;
        if (ui_get_int(UI_SHOW_MODE, 0)) {
            s_film.awake_until = 0; /* show mode: strict */
        }
        if (!s_film.off && now >= s_film.awake_until) {
            film_screen_off(why);
        }
        return;
    }
    if (s_film.off && now - s_film.sound_at >= (int64_t)CONFIG_HUB_UI_FILM_HOLD_S * 1000000) {
        film_screen_on("no audio for the hold time", 0);
    }
    if (!s_film.off && now - s_film.sound_at >= (int64_t)CONFIG_HUB_UI_FILM_HOLD_S * 1000000) {
        if (s_film.awake_until) {
            film_refresh_period(false); /* the tap wake outlived the audio */
        }
        s_film.awake_until = 0;
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* Touch                                                                      */
/* ------------------------------------------------------------------------- */

static esp_err_t touch_init(void)
{
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    if (i2c_master_probe(d.bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, 50) == ESP_OK) {
        io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
    } else if (i2c_master_probe(d.bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP, 50) == ESP_OK) {
        io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
    } else {
        return ESP_ERR_NOT_FOUND;
    }
    io_cfg.scl_speed_hz = I2C_SPEED_HZ;

    esp_lcd_panel_io_handle_t tp_io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(d.bus, &io_cfg, &tp_io), TAG, "touch IO");

    /* Native coordinates: on the portrait panels LVGL rotates pointer input together with the display. */
    esp_lcd_touch_config_t tp_cfg = {
        .x_max = PANEL_H_RES,
        .y_max = PANEL_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
    };
#if !CONFIG_HUB_UI_PANEL_10INCH
    /* Waveshare: some panels' touch resolution differs from the display's. Read the Goodix config
     * (0x8048: x max, 0x804a: y max, little-endian) and scale to the panel in touch_read_cb. */
    uint8_t res[4] = {0};
    if (esp_lcd_panel_io_rx_param(tp_io, 0x8048, res, sizeof res) == ESP_OK) {
        const uint16_t w = (uint16_t)(res[0] | (res[1] << 8));
        const uint16_t h = (uint16_t)(res[2] | (res[3] << 8));
        if (w > 0 && h > 0 && (w != PANEL_H_RES || h != PANEL_V_RES)) {
            d.touch_w = w;
            d.touch_h = h;
        }
        /* The touch's long axis lies along the panel's: a portrait touch on a landscape panel (the (H)'s GT911
         * reports 720x1280) is swapped; CONFIG_HUB_UI_TOUCH_SWAP_XY inverts this. */
        d.touch_swap = w > 0 && h > 0 && (w < h) != (PANEL_H_RES < PANEL_V_RES);
        ESP_LOGI(TAG, "touch at I2C 0x%02x reports %ux%u%s%s", (unsigned)io_cfg.dev_addr, (unsigned)w,
                 (unsigned)h, d.touch_w ? ": scaled to the panel" : "", d.touch_swap ? ", X/Y swapped" : "");
    }
    if (d.touch_w) {
        tp_cfg.x_max = d.touch_w;
        tp_cfg.y_max = d.touch_h;
    }
#if CONFIG_HUB_UI_TOUCH_SWAP_XY
    d.touch_swap = !d.touch_swap;
#endif
    /* The driver's own swap/mirror flags stay off: it mirrors against the touch's range before the swap, which is
     * wrong for a portrait touch on a landscape panel. touch_map() swaps, scales and mirrors in panel coordinates. */
#endif
    return esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, &d.touch);
}

/* The controller's point (its own axes and range) to panel coordinates: swap (d.touch_swap), scale to the panel,
 * then mirror in the panel's range (CONFIG_HUB_UI_TOUCH_MIRROR_X/Y, after the swap: left-right / top-bottom as
 * the panel is seen). */
static void touch_map(int32_t rx, int32_t ry, int32_t *ox, int32_t *oy)
{
    int32_t range_x = d.touch_w ? d.touch_w : PANEL_H_RES;
    int32_t range_y = d.touch_h ? d.touch_h : PANEL_V_RES;
    int32_t x = rx, y = ry;
    if (d.touch_swap) {
        x = ry;
        y = rx;
        const int32_t r = range_x;
        range_x = range_y;
        range_y = r;
    }
    x = x * PANEL_H_RES / range_x;
    y = y * PANEL_V_RES / range_y;
#if CONFIG_HUB_UI_TOUCH_MIRROR_X
    x = PANEL_H_RES - 1 - x;
#endif
#if CONFIG_HUB_UI_TOUCH_MIRROR_Y
    y = PANEL_V_RES - 1 - y;
#endif
    *ox = x < 0 ? 0 : (x >= PANEL_H_RES ? PANEL_H_RES - 1 : x);
    *oy = y < 0 ? 0 : (y >= PANEL_V_RES ? PANEL_V_RES - 1 : y);
}

#if CONFIG_HUB_UI_TOUCH_DEBUG
/* Bench: a red cross on LVGL's top layer where LVGL takes the finger to be (moved in the read callback, which runs
 * in the LVGL task). */
static lv_obj_t *s_cross_h, *s_cross_v;

static void touch_debug_cross(int32_t x, int32_t y)
{
    if (s_cross_h == NULL) {
        s_cross_h = lv_obj_create(lv_layer_top());
        s_cross_v = lv_obj_create(lv_layer_top());
        lv_obj_t *parts[2] = {s_cross_h, s_cross_v};
        for (int i = 0; i < 2; i++) {
            lv_obj_remove_style_all(parts[i]);
            lv_obj_set_style_bg_color(parts[i], lv_color_hex(0xFF0000), 0);
            lv_obj_set_style_bg_opa(parts[i], LV_OPA_COVER, 0);
            lv_obj_remove_flag(parts[i], LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_set_size(s_cross_h, 41, 3);
        lv_obj_set_size(s_cross_v, 3, 41);
    }
    lv_obj_set_pos(s_cross_h, x - 20, y - 1);
    lv_obj_set_pos(s_cross_v, x - 1, y - 20);
}
#endif

/* Our own read callback: esp_lvgl_port's version ESP_ERROR_CHECKs the I2C read, and a glitch on
 * the shared bus must never reset the hub (the audio path lives on the same chip). */
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_point_data_t pt[1] = {0};
    uint8_t cnt = 0;
    const bool pressed = esp_lcd_touch_read_data(d.touch) == ESP_OK &&
                         esp_lcd_touch_get_data(d.touch, pt, &cnt, 1) == ESP_OK && cnt > 0;
    if (!pressed) {
        d.touch_armed = true;
    }
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
    /* A tap on the dark screen only wakes it; nothing is pressed until the finger lifts. */
    if (pressed && d.touch_armed && s_film.off && !s_film.swallow) {
        /* Show mode: strict, no wake while audio plays. Setup mode (a sound check): a look for HUB_UI_FILM_WAKE_S. */
        if (!ui_get_int(UI_SHOW_MODE, 0) && CONFIG_HUB_UI_FILM_WAKE_S > 0 &&
            xSemaphoreTake(s_film.lock, pdMS_TO_TICKS(20)) == pdTRUE) {
            film_screen_on("tap in setup mode, audio playing", CONFIG_HUB_UI_FILM_WAKE_S);
            xSemaphoreGive(s_film.lock);
        } else {
            ESP_LOGI(TAG, "tap while audio plays: the screen stays off (%s)",
                     ui_get_int(UI_SHOW_MODE, 0) ? "show mode" : "HUB_UI_FILM_WAKE_S = 0");
        }
        s_film.swallow = true;
    }
    if (s_film.swallow) {
        s_film.swallow = pressed;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
#endif
    /* The controller's first report after start can be a stale point (bench 2026-11-01: "first touch" 0.5 s after
     * the UI started, untouched): nothing counts as a press before one "no touch" report. */
    if (pressed && d.touch_armed) {
        int32_t x, y;
        touch_map((int32_t)pt[0].x, (int32_t)pt[0].y, &x, &y);
        /* One line per press for the bench (its first report; at most 5 a second): a mirrored or swapped touch shows
         * here, Kconfig HUB_UI_TOUCH_* fixes it. */
        const int64_t now = esp_timer_get_time();
        if (!d.touch_down && now - d.touch_logged_us > 200000) {
            d.touch_logged_us = now;
            ESP_LOGI(TAG, "touch: raw %u,%u -> %ld,%ld%s", (unsigned)pt[0].x, (unsigned)pt[0].y, (long)x, (long)y,
                     d.touch_swap ? " (swapped)" : "");
        }
        if (!d.touch_down) {
            ui_perf_tap_press();
        }
        d.touch_down = true;
#if CONFIG_HUB_UI_TOUCH_DEBUG
        touch_debug_cross(x, y);
#endif
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        if (d.touch_down) {
            ui_perf_tap_release();
        }
        d.touch_down = false;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

#if CONFIG_HUB_UI_PANEL_PROBE
/* ------------------------------------------------------------------------- */
/* Bench probe (variant panel7aprobe): DSI settings switched at runtime       */
/* ------------------------------------------------------------------------- */
/* No LVGL and no UI: the probe tears down and re-creates the DSI bus, the DPI panel and the ILI9881C init with one
 * preset after the other and draws a test pattern into the frame buffer. It cycles by itself
 * (CONFIG_HUB_UI_PROBE_SECONDS each) until told otherwise: a tap on the screen holds or releases the current preset;
 * keys on the log console (UART0, the bench's serial monitor; hub_console uses the USB Serial/JTAG port):
 * a preset number and Enter = that preset (held), n = the next one (held), a = cycle again, r = re-apply,
 * l = list. */
typedef struct {
    const char *name;
    uint16_t lane_mbps;
    uint8_t dpi_mhz;
    bool rgb888;
    uint16_t hbp, hsw, hfp, vbp, vsw, vfp;
    mipi_dsi_video_burst_type_t mode;
    bool power_first; /* the order before 34c8f262: MCU power-up, then the DSI bus */
    /* Added 2026-11-01 17:20 (P10-P16; 0 = as before): */
    mipi_dsi_phy_pllref_clock_source_t phy_src; /* 0 = the chip revision's default (rev < 3: PLL_F20M) */
    bool clock_hs;                              /* clock lane in HS all the time (not auto/non-continuous) */
    bool no_lp;                                 /* DPI flags.disable_lp: no LP in the blanking, commands in HS */
    bool no_ack;                                /* DPI flags.disable_frame_ack */
    /* Added 2026-11-01 17:40 (P17-P20): */
    bool bars;        /* the DSI host's own colour bars (esp_lcd_dpi_panel_set_pattern): no frame buffer fetch */
    bool linux_power; /* the Linux power-up through the MCU's 0x95 bits instead of Waveshare's ESP sequence */
    /* Added 2026-11-01 18:10 (P21-P23): */
    bool h_panel;     /* the 7inch DSI LCD (H) steps of esp_lcd_dsi 2.0.0 (1280x720, its MCU registers, its commands) */
} probe_preset_t;

#define P_COMP 239, 50, 33, 20, 30, 2    /* esp_lcd_ili9881c 2.0.0 (= Waveshare's ESP32-P4 BSP for this panel) */
#define P_KERN 100, 100, 120, 10, 10, 10 /* Linux panel-waveshare-dsi-v2.c ws_panel_7_a_mode */
#define P_H    64, 64, 64, 64, 64, 64    /* esp_lcd_dsi 2.0.0 DSI_PANEL_DPI_7_INCH_H_CONFIG */
#if CONFIG_HUB_UI_PROBE_SET_H
/* panel7hprobe: only the (H) path (our box says model H). Chips before v3: RGB888 = an RGB888 frame buffer. */
#define H_BURST MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES
static const probe_preset_t s_presets[] = {
    {"(H) as Waveshare's esp_lcd_dsi test app: RGB888", 1250, 80, true, P_H, H_BURST, false, 0, false, false, false,
     false, false, true},
    {"(H), RGB565", 1250, 80, false, P_H, H_BURST, false, 0, false, false, false, false, false, true},
    {"(H) + DSI host colour bars, RGB565", 1250, 80, false, P_H, H_BURST, false, 0, false, false, false, true, false,
     true},
    {"(H) + DSI host colour bars, RGB888", 1250, 80, true, P_H, H_BURST, false, 0, false, false, false, true, false,
     true},
    {"(H), RGB565, 60 MHz (less PSRAM)", 1250, 60, false, P_H, H_BURST, false, 0, false, false, false, false, false,
     true},
    {"(H), RGB888, non-burst sync pulses", 1250, 80, true, P_H, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, false, 0,
     false, false, false, false, false, true},
    {"(H), RGB888, OLD order (power-up first, as panel7h before 34c8f262)", 1250, 80, true, P_H, H_BURST, true, 0,
     false, false, false, false, false, true},
    {"(H), RGB565, 1000 Mbps", 1000, 80, false, P_H, H_BURST, false, 0, false, false, false, false, false, true},
    {"(H) + DSI host colour bars, RGB565, 40 MHz", 1250, 40, false, P_H, H_BURST, false, 0, false, false, false, true,
     false, true},
};
#else
static const probe_preset_t s_presets[] = {
    {"component = Waveshare BSP: RGB565, burst", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false},
    {"component, RGB888, burst", 1000, 80, true, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false},
    {"kernel = Linux: RGB888, non-burst sync pulses", 1000, 80, true, P_KERN, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES,
     false},
    {"kernel, RGB888, non-burst sync events", 1000, 80, true, P_KERN, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_EVENTS, false},
    {"component, RGB565, non-burst sync pulses", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES,
     false},
    {"kernel porches, RGB888, burst", 1000, 80, true, P_KERN, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false},
    {"component, RGB565, burst, 60 MHz (less PSRAM)", 1000, 60, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
     false},
    {"component, RGB565, burst, 60 MHz, 700 Mbps", 700, 60, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false},
    {"component = Waveshare BSP, OLD order (power-up first)", 1000, 80, false, P_COMP,
     MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, true},
    /* P10-P16: what the stripes may point to (a marginal HS link, LP/HS transitions, the PHY PLL on rev < 3). */
    {"P1 at 500 Mbps, 40 MHz (half the link rate)", 500, 40, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
     false},
    {"P1 at 800 Mbps", 800, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false},
    {"P1 with the clock lane always HS", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0,
     true},
    {"P1 without LP in the blanking", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false,
     true},
    {"P1 without the frame ack", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false,
     false, true},
    {"P1 with the PHY PLL from PLL_F25M", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false,
     MIPI_DSI_PHY_PLLREF_CLK_SRC_PLL_F25M},
    {"Linux-like P3 + clock lane always HS + no LP, 500 Mbps 40 MHz RGB565", 500, 40, false, P_KERN,
     MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES, false, 0, true, true},
    /* P17-P20 (our research, esp-idf #19188: a uniform light blue = the frame buffer is not fetched, while the
     * host's own bars still show): bars = the link, power and init are fine and the frame buffer fetch is not. */
    {"KEY TEST: P1 + the DSI host's colour bars", 1000, 80, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
     false, 0, false, false, false, true},
    {"P1 with the Linux power-up (iovcc, avdd, reset 60/60 ms)", 1000, 80, false, P_COMP,
     MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false, false, false, false, true},
    {"P17 colour bars at 60 MHz", 1000, 60, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false,
     false, false, true},
    {"P17 colour bars at 40 MHz", 1000, 40, false, P_COMP, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false,
     false, false, true},
    /* P21-P23: the 7inch DSI LCD (H) as waveshare/esp_lcd_dsi 2.0.0 and its test app drive it (the seller's part
     * name; the panel MCU echoes register numbers instead of the A's ID): DSI bus 2 lanes 1250 Mbps, MCU 0xc0, 0xc2,
     * 0xac = 1, 0xab = 0, 0xaa = 1, 0xad = 1, 1 s, DPI 1280x720 at 80 MHz with every porch 64, SWRESET 120 ms,
     * MADCTL 0, 0x11 120 ms, 0x29 20 ms. The test app uses 24 bits a pixel. */
    {"(H) as Waveshare's esp_lcd_dsi test app: RGB888", 1250, 80, true, P_H, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
     false, 0, false, false, false, false, false, true},
    {"(H), RGB565", 1250, 80, false, P_H, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false, false, false, false,
     false, true},
    {"(H) + the DSI host's colour bars", 1250, 80, false, P_H, MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES, false, 0, false,
     false, false, true, false, true},
};
#endif
#define PROBE_N (sizeof s_presets / sizeof s_presets[0])

static const char *probe_mode_name(mipi_dsi_video_burst_type_t m)
{
    return m == MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES       ? "burst + sync pulses"
           : m == MIPI_DSI_VIDEO_NON_BURST_WITH_SYNC_PULSES ? "non-burst + sync pulses"
                                                            : "non-burst + sync events";
}

/* Colour bars, a white frame, a red square at the panel's own top-left and a black arrow pointing to its own top
 * (the 720-pixel edge), on a grey box: unmistakable, and its direction shows the mounting. RGB565. */
static uint16_t probe_pixel(int x, int y, int w, int h)
{
    static const uint16_t bars[8] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000};
    const int cx = w / 2;
    if (x < 8 || y < 8 || x >= w - 8 || y >= h - 8) {
        return 0xFFFF; /* white frame */
    }
    if (x >= 20 && x < 100 && y >= 20 && y < 100) {
        return 0xF800; /* red square: the panel's own top-left */
    }
    if (x >= cx - 220 && x < cx + 220 && y >= 160 && y < 860) {
        const int dx = x > cx ? x - cx : cx - x;
        if (y >= 200 && y < 420 && dx <= (y - 200) * 180 / 220) {
            return 0x0000; /* arrow head, apex at y = 200 */
        }
        if (y >= 420 && y < 820 && dx < 50) {
            return 0x0000; /* arrow shaft */
        }
        return 0x8410; /* grey box */
    }
    return bars[x * 8 / w];
}

/* Drawn in bands through esp_lcd_panel_draw_bitmap(), which keeps the frame buffer's cache in sync. RGB565, or
 * RGB888 (B, G, R in memory, as LVGL and the DSI bridge use it) for an RGB888 frame buffer. */
static void probe_pattern(bool rgb888, int w, int h)
{
    enum { BAND = 40 };
    const size_t bpp = rgb888 ? 3 : 2;
    uint8_t *buf = heap_caps_malloc((size_t)w * BAND * bpp, MALLOC_CAP_SPIRAM);
    if (buf == NULL) {
        ESP_LOGE(TAG, "PROBE: no memory for the pattern");
        return;
    }
    for (int y0 = 0; y0 < h; y0 += BAND) {
        for (int y = 0; y < BAND; y++) {
            for (int x = 0; x < w; x++) {
                const uint16_t c = probe_pixel(x, y0 + y, w, h);
                uint8_t *px = buf + ((size_t)y * (size_t)w + (size_t)x) * bpp;
                if (rgb888) {
                    /* B, G, R in memory, as LVGL: we saw the red square red with it on P1 (bench 18:04) */
                    px[0] = (uint8_t)((c & 0x1F) << 3);         /* B */
                    px[1] = (uint8_t)(((c >> 5) & 0x3F) << 2);  /* G */
                    px[2] = (uint8_t)(((c >> 11) & 0x1F) << 3); /* R */
                } else {
                    px[0] = (uint8_t)(c & 0xFF);
                    px[1] = (uint8_t)(c >> 8);
                }
            }
        }
        (void)esp_lcd_panel_draw_bitmap(d.panel, 0, y0, w, y0 + BAND, buf);
    }
    free(buf);
}

static void probe_teardown(void)
{
    if (d.panel) {
#if CONFIG_HUB_UI_DPI_DMA2D
        esp_lcd_dpi_panel_disable_dma2d(d.panel);
#endif
        esp_lcd_panel_del(d.panel);
        d.panel = NULL;
    }
    if (d.io) {
        esp_lcd_panel_io_del(d.io);
        d.io = NULL;
    }
    if (d.dsi) {
        esp_lcd_del_dsi_bus(d.dsi);
        d.dsi = NULL;
    }
}

/* The (H) panel MCU's power-up (esp_lcd_dsi 2.0.0 esp_lcd_new_panel_dsi): 0xc0, 0xc2, 0xac = 1, 0xab = 0 (full
 * backlight there; the probe's level instead), 0xaa = 1, 0xad = 1, then 1 s. */
static esp_err_t probe_power_h(void)
{
    const uint8_t seq[][2] = {{0xc0, 0x01}, {0xc2, 0x01}, {0xac, 0x01}, {0xab, (uint8_t)(255 - s_power_backlight)},
                              {0xaa, 0x01}, {0xad, 0x01}};
    return mcu_sequence(seq, sizeof seq / sizeof seq[0], 1000);
}

/* esp_lcd_dsi 2.0.0 panel_dsi_reset (no reset line: SWRESET, 120 ms) and panel_dsi_init with its default commands:
 * MADCTL 0, 0x11 + 120 ms, 0x29 + 20 ms (each with one 0 parameter, as its table). */
static esp_err_t probe_init_h(void)
{
    static const uint8_t zero = 0x00;
    ESP_RETURN_ON_ERROR(panel_send(0x01, NULL, 0, 120), TAG, "software reset");
    ESP_RETURN_ON_ERROR(panel_send(0x36, &zero, 1, 0), TAG, "MADCTL");
    ESP_RETURN_ON_ERROR(panel_send(0x11, &zero, 1, 120), TAG, "sleep out");
    return panel_send(0x29, &zero, 1, 20);
}

static esp_err_t probe_power(const probe_preset_t *p)
{
    if (p->h_panel) {
        return probe_power_h();
    }
    return p->linux_power ? panel_power_linux() : panel_power_on();
}

static esp_err_t probe_apply(size_t i)
{
    const probe_preset_t *p = &s_presets[i];
    const int w = p->h_panel ? 1280 : PANEL_H_RES;
    const int h = p->h_panel ? 720 : PANEL_V_RES;
    probe_teardown();
    (void)mcu_write(BACKLIGHT_REG, 0x00);
    if (p->power_first) {
        ESP_RETURN_ON_ERROR(probe_power(p), TAG, "panel power");
        ESP_RETURN_ON_ERROR(dsi_bus_create_ex(p->lane_mbps, p->phy_src, p->clock_hs), TAG, "DSI bus");
    } else {
        ESP_RETURN_ON_ERROR(dsi_bus_create_ex(p->lane_mbps, p->phy_src, p->clock_hs), TAG, "DSI bus");
        ESP_RETURN_ON_ERROR(probe_power(p), TAG, "panel power");
    }
    /* Chips before v3 have one colour-format field for the bridge's input and output (mipi_dsi_brg_ll.h): an
     * RGB888 preset uses an RGB888 frame buffer, in and out. */
    const lcd_color_format_t fmt = p->rgb888 ? LCD_COLOR_FMT_RGB888 : LCD_COLOR_FMT_RGB565;
    const esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = p->dpi_mhz,
        .in_color_format = fmt,
        .out_color_format = fmt,
        .num_fbs = 1,
        .video_burst_type = p->mode,
        .flags.disable_lp = p->no_lp,
        .flags.disable_frame_ack = p->no_ack,
        .video_timing = {
            .h_size = (uint32_t)w,
            .v_size = (uint32_t)h,
            .hsync_back_porch = p->hbp,
            .hsync_pulse_width = p->hsw,
            .hsync_front_porch = p->hfp,
            .vsync_back_porch = p->vbp,
            .vsync_pulse_width = p->vsw,
            .vsync_front_porch = p->vfp,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(d.dsi, &dpi, &d.panel), TAG, "DPI panel");
    if (p->h_panel) {
        ESP_RETURN_ON_ERROR(probe_init_h(), TAG, "(H) init");
    } else {
        ESP_RETURN_ON_ERROR(ili9881c_init_cmds(p->rgb888 ? 0x77 : 0x55), TAG, "ILI9881C init");
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(d.panel), TAG, "DPI start");
    ESP_RETURN_ON_ERROR(panel_send(0x29, NULL, 0, 0), TAG, "display on");
    if (p->bars) {
        ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_set_pattern(d.panel, MIPI_DSI_PATTERN_BAR_VERTICAL), TAG, "bars");
    } else {
        probe_pattern(p->rgb888, w, h);
    }
    if (p->h_panel) {
        (void)mcu_write(0xab, (uint8_t)(255 - s_power_backlight)); /* (H): 0xab = 255 - level, 0xaa = 1 applies */
        (void)mcu_write(0xaa, 0x01);
    } else {
        (void)mcu_write(BACKLIGHT_REG, s_power_backlight);
    }
    return ESP_OK;
}

/* The extra link settings of a preset, for the log. */
static const char *probe_extras(const probe_preset_t *p)
{
    static char s[160];
    snprintf(s, sizeof s, "PHY PLL %s, clock lane %s, LP in blanking %s, frame ack %s, power-up %s%s",
             p->phy_src == MIPI_DSI_PHY_PLLREF_CLK_SRC_PLL_F25M ? "PLL_F25M" : "default",
             p->clock_hs ? "always HS" : "auto", p->no_lp ? "off" : "on", p->no_ack ? "off" : "on",
             p->linux_power ? "Linux" : "Waveshare ESP", p->bars ? ", DSI HOST COLOUR BARS (no frame buffer)" : "");
    return s;
}

static void probe_list(void)
{
    for (size_t i = 0; i < PROBE_N; i++) {
        const probe_preset_t *p = &s_presets[i];
        ESP_LOGI(TAG, "PROBE P%u %s: 2 lanes x %u Mbps, %u MHz, %s, h back/sync/front %u/%u/%u v %u/%u/%u, %s, %s, %s",
                 (unsigned)(i + 1), p->name, p->lane_mbps, p->dpi_mhz, p->rgb888 ? "RGB888" : "RGB565", p->hbp,
                 p->hsw, p->hfp, p->vbp, p->vsw, p->vfp, probe_mode_name(p->mode),
                 p->power_first ? "power-up first" : "DSI bus first", probe_extras(p));
    }
    ESP_LOGI(TAG, "PROBE keys on this console: a preset number 1-%u then Enter (held), n next (held), a cycle, "
             "r re-apply, l list, b backlight 255/64/16/0 (now %u); a tap on the screen holds / releases",
             (unsigned)PROBE_N, (unsigned)s_power_backlight);
}

static void probe_show(size_t i, bool hold)
{
    const esp_err_t err = probe_apply(i);
    const probe_preset_t *p = &s_presets[i];
    ESP_LOGW(TAG, "PROBE NOW P%u %s: %u Mbps, %u MHz, %s, h %u/%u/%u v %u/%u/%u, %s, %s, %s -> %s%s",
             (unsigned)(i + 1), p->name, p->lane_mbps, p->dpi_mhz, p->rgb888 ? "RGB888" : "RGB565", p->hbp, p->hsw,
             p->hfp, p->vbp, p->vsw, p->vfp, probe_mode_name(p->mode), p->power_first ? "power-up first" : "DSI bus first",
             probe_extras(p), esp_err_to_name(err), hold ? " (held)" : "");
}

/* Never returns: the probe owns the start task. */
static void probe_run(void)
{
    const esp_ldo_channel_config_t ldo = {.chan_id = DSI_PHY_LDO_CHAN, .voltage_mv = DSI_PHY_LDO_MV};
    const esp_err_t lerr = esp_ldo_acquire_channel(&ldo, &d.phy_ldo);
    ESP_LOGI(TAG, "PROBE: DSI PHY LDO channel %d at %d mV: %s", DSI_PHY_LDO_CHAN, DSI_PHY_LDO_MV, esp_err_to_name(lerr));
    mcu_log_id();
    const int fl = fcntl(STDIN_FILENO, F_GETFL, 0);
    (void)fcntl(STDIN_FILENO, F_SETFL, fl | O_NONBLOCK);
    const bool touch_ok = touch_init() == ESP_OK;
    /* Backlight 64 of 255 by default: our panel takes its 5 V from the hub P4's header, the P4 from a laptop
     * USB port (bench 2026-11-01); key b cycles 255, 64, 16, 0. */
    static const uint8_t bl_levels[] = {255, 64, 16, 0};
    size_t bl = 1;
    s_power_backlight = bl_levels[bl];
    probe_list();
    size_t cur = 0;
    unsigned number = 0; /* digits typed before Enter */
    bool hold = false;
    bool was_pressed = true; /* the controller's first report can be stale (see touch_read_cb) */
    probe_show(cur, hold);
    int64_t next_us = esp_timer_get_time() + (int64_t)CONFIG_HUB_UI_PROBE_SECONDS * 1000000;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        char ch;
        while (read(STDIN_FILENO, &ch, 1) == 1) {
            if (ch >= '0' && ch <= '9') {
                number = number * 10 + (unsigned)(ch - '0');
                if (number > 99) {
                    number = 0;
                }
            } else if (ch == '\r' || ch == '\n') {
                if (number >= 1 && number <= PROBE_N) {
                    cur = number - 1;
                    hold = true;
                    probe_show(cur, hold);
                } else if (number != 0) {
                    ESP_LOGW(TAG, "PROBE: no preset %u (1-%u)", number, (unsigned)PROBE_N);
                }
                number = 0;
            } else if (ch == 'n') {
                cur = (cur + 1) % PROBE_N;
                hold = true;
                probe_show(cur, hold);
            } else if (ch == 'r') {
                probe_show(cur, hold);
            } else if (ch == 'a') {
                hold = false;
                next_us = 0;
                ESP_LOGW(TAG, "PROBE cycling again");
            } else if (ch == 'l') {
                probe_list();
            } else if (ch == 'b') {
                bl = (bl + 1) % (sizeof bl_levels / sizeof bl_levels[0]);
                s_power_backlight = bl_levels[bl];
                const esp_err_t berr = mcu_write(BACKLIGHT_REG, s_power_backlight);
                ESP_LOGW(TAG, "PROBE BACKLIGHT 0x96 = %u of 255 (%s); presets from now on use it too",
                         (unsigned)s_power_backlight, esp_err_to_name(berr));
            }
        }
        if (touch_ok) {
            esp_lcd_touch_point_data_t pt[1] = {0};
            uint8_t cnt = 0;
            const bool pressed = esp_lcd_touch_read_data(d.touch) == ESP_OK &&
                                 esp_lcd_touch_get_data(d.touch, pt, &cnt, 1) == ESP_OK && cnt > 0;
            if (pressed && !was_pressed) {
                hold = !hold;
                ESP_LOGW(TAG, "PROBE TAP at %u,%u: P%u %s", (unsigned)pt[0].x, (unsigned)pt[0].y, (unsigned)(cur + 1),
                         hold ? "HELD (tap again to cycle on)" : "released, cycling on");
                next_us = esp_timer_get_time() + (int64_t)CONFIG_HUB_UI_PROBE_SECONDS * 1000000;
            }
            was_pressed = pressed;
        }
        if (!hold && esp_timer_get_time() >= next_us) {
            if (next_us != 0) {
                cur = (cur + 1) % PROBE_N;
            }
            probe_show(cur, hold);
            next_us = esp_timer_get_time() + (int64_t)CONFIG_HUB_UI_PROBE_SECONDS * 1000000;
        }
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* Start                                                                      */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_UI_RENDER_UNLOCK
/* FreeRTOS gives an inherited priority back only when the holder has released ALL its mutexes (xTaskPriorityDisinherit),
 * and esp_lvgl_port holds its lock across lv_timer_handler(). A task that waits a moment for any other mutex the LVGL
 * task holds leaves LVGL at that task's priority until the handler ends: a whole page drawn above the encoder link, whose
 * card then dropped the session (bench 2026-11-02). Safe to let go: nothing outside hub_ui calls LVGL, the watcher task and
 * the panel's interrupts do not touch its objects, and only the screen's start takes the lock from another task, which
 * ui_display_started() comes after. */
static struct {
    TaskHandle_t task; /* the LVGL task: only its own refreshes let go */
    bool on, released;
} s_unlock;

static void render_unlock_arm(lv_timer_t *t)
{
    (void)t;
    s_unlock.task = xTaskGetCurrentTaskHandle();
    s_unlock.on = true;
}

void ui_display_started(void)
{
    lv_timer_t *t = lv_timer_create(render_unlock_arm, 1, NULL); /* runs in the LVGL task */
    if (t) {
        lv_timer_set_repeat_count(t, 1);
    }
}

static void render_unlock_cb(lv_event_t *e)
{
    (void)e;
    if (s_unlock.on && !s_unlock.released && xTaskGetCurrentTaskHandle() == s_unlock.task) {
        s_unlock.released = true;
        lvgl_port_unlock();
    }
}

static void render_relock_cb(lv_event_t *e)
{
    (void)e;
    if (s_unlock.released) {
        s_unlock.released = false;
        (void)lvgl_port_lock(0);
    }
}
#else
void ui_display_started(void)
{
}
#endif

#if CONFIG_HUB_UI_7H_DIRECT
/* Direct mode: LVGL has drawn into the frame buffer itself; write the area's rows back from the cache so the DSI
 * bridge (DMA) reads them. */
static void direct_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const size_t row = (size_t)UI_W * UI_BPP;
    uint8_t *first = px_map + (size_t)area->y1 * row;
    esp_cache_msync(first, (size_t)(area->y2 - area->y1 + 1) * row,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    lv_display_flush_ready(disp);
}

#if CONFIG_HUB_UI_7H_VSYNC
/* One frame buffer, scanned top to bottom: LVGL starts each render just after the panel's vsync, so small updates
 * land in the blanking or ahead of the scan line instead of crossing it (bench 18:45: "refreshing from top to bottom
 * like a moving line"). Full-screen redraws can still tear. */
static SemaphoreHandle_t s_vsync;

static bool vsync_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_vsync, &woken);
    return woken == pdTRUE;
}

static void render_start_cb(lv_event_t *e)
{
    const int64_t t0 = esp_timer_get_time();
    (void)xSemaphoreTake(s_vsync, 0);                   /* forget an old one */
    (void)xSemaphoreTake(s_vsync, pdMS_TO_TICKS(30));   /* the next vsync (a frame is 17-23 ms) */
    ui_perf_wait_add(esp_timer_get_time() - t0);
}
#endif
#endif

#if CONFIG_HUB_UI_7H_DOUBLE_FB
static SemaphoreHandle_t s_flip;

/* The DMA has finished a frame (the buffer scanned before the flip is free from now on). */
static bool frame_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flip, &woken);
    return woken == pdTRUE;
}

/* Each changed area: write its rows back from the cache. The last one: hand the buffer to the driver with a one-pixel
 * draw (its own frame buffer: no copy, it scans this one from the next frame) and wait until the frame being scanned
 * has ended, so LVGL never draws into the buffer on screen. */
static void flip_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const size_t row = (size_t)UI_W * UI_BPP;
    esp_cache_msync(px_map + (size_t)area->y1 * row, (size_t)(area->y2 - area->y1 + 1) * row,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (lv_display_flush_is_last(disp)) {
        (void)xSemaphoreTake(s_flip, 0);
        (void)esp_lcd_panel_draw_bitmap(d.panel, 0, 0, 1, 1, px_map);
        (void)xSemaphoreTake(s_flip, pdMS_TO_TICKS(50)); /* a frame is 17-23 ms */
    }
    lv_display_flush_ready(disp);
}
#endif

#ifdef FILM_RECREATE
/* LVGL task, the backlight still off: the old DPI panel goes (its pattern off first, unseen), a new one takes its place
 * and starts its scan-out at a frame start; LVGL draws into its new frame buffer(s) and the callbacks come back. The
 * (H) itself keeps running (no MCU power-up, no commands): it follows the new stream. */
static esp_err_t film_dpi_recreate(void)
{
    (void)esp_lcd_dpi_panel_set_pattern(d.panel, MIPI_DSI_PATTERN_NONE); /* the host's pattern register stays set */
#if CONFIG_HUB_UI_DPI_DMA2D
    (void)esp_lcd_dpi_panel_disable_dma2d(d.panel);
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_del(d.panel), TAG, "DPI panel delete");
    d.panel = NULL;
    ESP_RETURN_ON_ERROR(h_dpi_create(), TAG, "DPI panel again");
#if CONFIG_HUB_UI_7H_DOUBLE_FB
    void *fb0 = NULL, *fb1 = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(d.panel, 2, &fb0, &fb1), TAG, "frame buffers");
    lv_display_set_buffers(d.disp, fb0, fb1, (uint32_t)(UI_W * UI_H * UI_BPP), LV_DISPLAY_RENDER_MODE_DIRECT);
    const esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_frame_buf_complete = frame_done_cb};
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(d.panel, &cbs, NULL), TAG, "flip callback");
#else
    void *fb = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(d.panel, 1, &fb), TAG, "frame buffer");
    lv_display_set_buffers(d.disp, fb, NULL, (uint32_t)(UI_W * UI_H * UI_BPP), LV_DISPLAY_RENDER_MODE_DIRECT);
#if CONFIG_HUB_UI_7H_VSYNC
    if (s_vsync) {
        const esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_vsync = vsync_cb};
        ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(d.panel, &cbs, NULL), TAG, "vsync callback");
    }
#endif
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(d.panel), TAG, "DPI start"); /* the scan-out starts at a frame start */
    ESP_LOGI(TAG, "screen wake: DPI panel re-created (scan-out from a frame start)");
    return ESP_OK;
}
#endif

#if CONFIG_HUB_UI_PERF_DRIVER
bool ui_display_quiet(void)
{
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
    if (s_film.off) {
        return false;
    }
#endif
    return !usb_audio_streaming();
}
#endif

static uint32_t ui_tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

esp_err_t ui_display_start(lv_display_t **disp)
{
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
    s_film.level = CONFIG_HUB_UI_BRIGHTNESS;
#endif
    step_begin();
    const bool bus_existed = d.bus != NULL || ui_i2c_bus_exists();
    ESP_RETURN_ON_ERROR(ui_i2c_bus(&d.bus), TAG, "shared I2C bus");
    step_end(bus_existed ? "I2C bus (shared)" : "I2C bus (created here)");

    /* No backlight MCU on the bus = no panel on the DSI connector: run headless. */
    if (i2c_master_probe(d.bus, BACKLIGHT_ADDR, 50) != ESP_OK) {
        ESP_LOGW(TAG, "no display found (nothing at I2C 0x%02x)", BACKLIGHT_ADDR);
        return ESP_ERR_NOT_FOUND;
    }
    const i2c_device_config_t bl = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BACKLIGHT_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(d.bus, &bl, &d.backlight), TAG, "backlight device");
    step_end("MCU device");
#if !CONFIG_HUB_UI_PANEL_10INCH && !CONFIG_HUB_UI_PANEL_7INCH_H
    mcu_log_id();
#endif
#if CONFIG_HUB_UI_PANEL_10INCH
    ui_display_set_brightness(0); /* dark while the panel initialises */
    ESP_RETURN_ON_ERROR(dsi_bus_init(), TAG, "DSI bus");
#else
    /* Before the power-up (the other panel's MCU gets none of this build's steps) and after it (a touch that
     * only answers once the MCU has powered the panel). */
    ESP_RETURN_ON_ERROR(panel_check_touch(), TAG, "panel type");
#if CONFIG_HUB_UI_PANEL_PROBE
    probe_run(); /* bench probe: never returns, no UI */
#endif
    ESP_RETURN_ON_ERROR(dsi_bus_init(), TAG, "DSI bus"); /* lanes in LP-11 before the power-up (dsi_bus_init) */
    /* The power-up waits 1.1 s: what the rest of the hub allocates meanwhile lands in this step (the counter is
     * the chip's free DMA-capable RAM), not the screen's own cost. */
    ESP_RETURN_ON_ERROR(panel_power_on(), TAG, "panel power");
    step_end("power-up wait 1.1 s (others)");
    ESP_RETURN_ON_ERROR(panel_check_touch(), TAG, "panel type");
#endif
    step_end("touch check");
#if CONFIG_HUB_UI_DSI_FETCH_QOS > 0
    /* The DSI bridge's frame-buffer fetch runs on the DW-GDMA (esp_lcd_panel_dpi.c: dw_gdma channel, PSRAM -> DSI).
     * All AXI masters share read priority 0 by default; a higher read QoS lets the fetch win a collision on the PSRAM
     * port, the cause of "underrun happens" (bench 2026-11-01: page switches, the PPA, two frame buffers). The hub's
     * audio DMA does not use the DW-GDMA (I2S: AHB PDMA; SPI: GDMA). Write priorities stay 0. */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, CONFIG_HUB_UI_DSI_FETCH_QOS);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, CONFIG_HUB_UI_DSI_FETCH_QOS);
    ESP_LOGI(TAG, "DSI frame fetch: DW-GDMA read QoS %d (every other AXI master 0)", CONFIG_HUB_UI_DSI_FETCH_QOS);
#endif
#if CONFIG_HUB_UI_DSI_FETCH_LIMIT
    /* BENCH ONLY: the reverse of the QoS test. The DW-GDMA (the DSI frame fetch) stays at priority 0 while the CPU,
     * the cache, the AXI-GDMA and the 2D-DMA go to 1, and its reads are rate-limited (a token bucket of
     * HUB_UI_DSI_FETCH_BURSTINESS, one transaction every 2^(level+1) cycles), so under contention the screen loses
     * (an underrun, a blue flash) instead of the audio. */
    axi_icm_ll_set_cpu_qos_arbiter_prio(1, 1);
    axi_icm_ll_set_cache_qos_arbiter_prio(1, 1);
    axi_icm_ll_set_gdma_qos_arbiter_prio(1, 1);
    axi_icm_ll_set_dma2d_qos_arbiter_prio(1, 1);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 0);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 0);
    static const axi_icm_ll_sys_master_id_t dw[2] = {AXI_ICM_MASTER_DW_GDMA_M0, AXI_ICM_MASTER_DW_GDMA_M1};
    for (int i = 0; i < 2; i++) {
        axi_icm_ll_set_qos_burstiness(dw[i], CONFIG_HUB_UI_DSI_FETCH_BURSTINESS, AXI_ICM_ACCESS_READ);
        axi_icm_ll_set_qos_peak_transaction_rate(dw[i], CONFIG_HUB_UI_DSI_FETCH_RATE_LEVEL - 1,
                                                 CONFIG_HUB_UI_DSI_FETCH_RATE_LEVEL, AXI_ICM_ACCESS_READ);
    }
    ESP_LOGW(TAG, "BENCH: DSI frame fetch below every other AXI master, read rate level %d, burstiness %d",
             CONFIG_HUB_UI_DSI_FETCH_RATE_LEVEL, CONFIG_HUB_UI_DSI_FETCH_BURSTINESS);
#endif
    ESP_RETURN_ON_ERROR(panel_init(), TAG, "panel");
    step_end("panel start");

    lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    port.task_priority = CONFIG_HUB_UI_TASK_PRIORITY;
    port.task_affinity = CONFIG_HUB_UI_TASK_CORE;
    port.task_stack = 8192;
#if CONFIG_HUB_UI_TASK_STACK_PSRAM
    port.task_stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#else
    port.task_stack_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif
    port.task_max_sleep_ms = 500;
    port.timer_period_ms = PORT_TICK_MS;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port), TAG, "LVGL port");
    step_end("LVGL port");

    const lvgl_port_display_cfg_t dcfg = {
        .io_handle = d.io,
        .panel_handle = d.panel,
        .control_handle = NULL,
#if CONFIG_HUB_UI_7H_DOUBLE_FB || CONFIG_HUB_UI_7H_DIRECT
        .buffer_size = UI_W * 4, /* replaced below by the frame buffer(s) themselves (direct mode) */
#else
        .buffer_size = UI_W * DRAW_BUF_LINES, /* landscape width x lines */
#endif
        .double_buffer = true,
        .hres = PANEL_H_RES,
        .vres = PANEL_V_RES,
        .monochrome = false,
        .color_format = UI_LV_FMT,
        .flags = {
            .buff_dma = false,
            .buff_spiram = true, /* frame/draw buffers in PSRAM (audio keeps the internal RAM) */
#ifdef PANEL_LANDSCAPE
            .sw_rotate = false,
#else
            .sw_rotate = true,   /* rotated in the flush: CPU, or the PPA with LVGL_PORT_ENABLE_PPA */
#endif
            .swap_bytes = false,
        },
    };
    const lvgl_port_display_dsi_cfg_t dsi = {.flags = {.avoid_tearing = false}};
    d.disp = lvgl_port_add_disp_dsi(&dcfg, &dsi);
    if (d.disp == NULL) {
        ESP_LOGE(TAG, "LVGL display registration failed");
        return ESP_FAIL;
    }

    if (!lvgl_port_lock(1000)) {
        return ESP_ERR_TIMEOUT;
    }
    step_end("display");
    ui_perf_attach(d.disp); /* before the vsync wait's callback */
#if CONFIG_HUB_UI_RENDER_UNLOCK
    lv_display_add_event_cb(d.disp, render_unlock_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(d.disp, render_relock_cb, LV_EVENT_RENDER_READY, NULL);
#endif
#if CONFIG_HUB_UI_7H_DIRECT
    /* LVGL draws straight into the DPI frame buffer the panel scans: only the changed areas, once, no draw buffers
     * and no copy (the least PSRAM traffic; a changing meter may tear for one frame). */
    void *fb = NULL;
    if (esp_lcd_dpi_panel_get_frame_buffer(d.panel, 1, &fb) != ESP_OK || fb == NULL) {
        lvgl_port_unlock();
        ESP_LOGE(TAG, "no DPI frame buffer for direct mode");
        return ESP_FAIL;
    }
    lv_display_set_buffers(d.disp, fb, NULL, (uint32_t)(UI_W * UI_H * UI_BPP), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d.disp, direct_flush_cb);
#if CONFIG_HUB_UI_7H_VSYNC
    s_vsync = xSemaphoreCreateBinary();
    if (s_vsync) {
        /* Replaces esp_lvgl_port's on_color_trans_done, which direct mode never triggers (no draw_bitmap). */
        const esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_vsync = vsync_cb};
        if (esp_lcd_dpi_panel_register_event_callbacks(d.panel, &cbs, NULL) == ESP_OK) {
            lv_display_add_event_cb(d.disp, render_start_cb, LV_EVENT_RENDER_START, NULL);
        }
    }
#endif
#endif
#if CONFIG_HUB_UI_7H_DOUBLE_FB
    /* Two frame buffers, our own flush (not esp_lvgl_port's avoid_tearing, whose flush writes back the whole 2.7 MB
     * from the cache every frame): LVGL draws into the buffer not scanned and copies each changed area into the other
     * one after the flip (lv_refr.c refr_sync_areas); the flush writes back only the changed rows and flips. */
    void *fb0 = NULL, *fb1 = NULL;
    s_flip = xSemaphoreCreateBinary();
    if (s_flip == NULL || esp_lcd_dpi_panel_get_frame_buffer(d.panel, 2, &fb0, &fb1) != ESP_OK || !fb0 || !fb1) {
        lvgl_port_unlock();
        ESP_LOGE(TAG, "no DPI frame buffers for the double buffer");
        return ESP_FAIL;
    }
    lv_display_set_buffers(d.disp, fb0, fb1, (uint32_t)(UI_W * UI_H * UI_BPP), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d.disp, flip_flush_cb);
    /* Replaces esp_lvgl_port's on_color_trans_done (its flush is not used). */
    const esp_lcd_dpi_panel_event_callbacks_t flip_cbs = {.on_frame_buf_complete = frame_done_cb};
    if (esp_lcd_dpi_panel_register_event_callbacks(d.panel, &flip_cbs, NULL) != ESP_OK) {
        lvgl_port_unlock();
        ESP_LOGE(TAG, "flip callback");
        return ESP_FAIL;
    }
#endif
    lv_tick_set_cb(ui_tick_ms);
#if CONFIG_HUB_UI_FILM_SCREEN_OFF
    s_film.lock = xSemaphoreCreateMutex();
    if (s_film.lock) {
        (void)lv_timer_create(film_check_cb, 200, NULL);
        lv_display_add_event_cb(d.disp, film_refr_start, LV_EVENT_REFR_START, NULL);
        lv_subject_add_observer(ui_subject(UI_NP_STATE_LEVEL, 0), film_observer, NULL);
        lv_subject_add_observer(ui_subject(UI_USB_STATE, 0), film_observer, NULL);
        /* Core 1 at the LVGL task's priority, below every hub task; its stack in PSRAM like the LVGL task's. */
        if (xTaskCreatePinnedToCoreWithCaps(film_watch_task, "ui_film", 3072, NULL, CONFIG_HUB_UI_TASK_PRIORITY, NULL,
                                            CONFIG_HUB_UI_TASK_CORE,
#if CONFIG_HUB_UI_TASK_STACK_PSRAM
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
#else
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
#endif
                                            ) != pdPASS) {
            ESP_LOGW(TAG, "no USB stream watcher: the screen goes off at the 200 ms check instead");
        }
    }
#endif
#if CONFIG_HUB_UI_ROTATION_270
    lv_display_set_rotation(d.disp, LV_DISPLAY_ROTATION_270);
#elif !defined(PANEL_LANDSCAPE)
    lv_display_set_rotation(d.disp, LV_DISPLAY_ROTATION_90);
#endif
    lvgl_port_unlock();

    esp_err_t terr = touch_init();
    if (terr == ESP_OK) {
        if (lvgl_port_lock(1000)) {
            d.indev = lv_indev_create();
            lv_indev_set_type(d.indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(d.indev, touch_read_cb);
            lv_indev_set_display(d.indev, d.disp);
            lv_indev_set_long_press_time(d.indev, 2000); /* STOP / leave show mode: hold 2 s (p.37) */
            lvgl_port_unlock();
        }
    } else {
        ESP_LOGW(TAG, "touch not found (%s): display only", esp_err_to_name(terr));
    }

#if CONFIG_HUB_UI_REFR_QUIET_MS
    if (lvgl_port_lock(1000)) {
        film_refresh_period(usb_audio_streaming());
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "refresh and touch every %d ms while lit with no audio, %d ms during a tap wake with audio",
             CONFIG_HUB_UI_REFR_QUIET_MS, CONFIG_LV_DEF_REFR_PERIOD);
#endif
    step_end("touch");
    step_log();
    ui_display_set_brightness(CONFIG_HUB_UI_BRIGHTNESS);
#ifdef PANEL_LANDSCAPE
    const unsigned hz = CONFIG_HUB_UI_DPI_CLOCK_MHZ * 1000000u /
                        ((UI_W + 192u) * (UI_H + 64u + CONFIG_HUB_UI_7H_VBP + CONFIG_HUB_UI_7H_VFP));
#if CONFIG_HUB_UI_7H_RGB888 || CONFIG_ESP32P4_SELECTS_REV_LESS_V3
    const char *sent = UI_BPP == 3 ? "RGB888" : "RGB565"; /* in = out */
#else
    const char *sent = "RGB888";
#endif
    ESP_LOGI(TAG, "%s up (variant panel7h%s): %dx%d landscape, %d lanes x %d Mbps, %d MHz (%u Hz), h back/sync/front "
             "64/64/64 v %d/64/%d, burst + sync pulses, sent as %s, frame buffer %s %u KB PSRAM, scan-out %u MB/s of "
             "PSRAM, draw buffers 2 x %u KB PSRAM, %s copy; LVGL on core %d prio %d, refresh every %d ms",
             PANEL_NAME, UI_BPP == 3 ? "888" : "", UI_W, UI_H, DSI_LANES, PANEL_LANE_MBPS, CONFIG_HUB_UI_DPI_CLOCK_MHZ,
             hz, CONFIG_HUB_UI_7H_VBP, CONFIG_HUB_UI_7H_VFP, sent, UI_BPP == 3 ? "RGB888" : "RGB565",
             (unsigned)(UI_W * UI_H * UI_BPP / 1024), (unsigned)(UI_W * UI_H * UI_BPP / 1000u * hz / 1000u),
#if CONFIG_HUB_UI_7H_DOUBLE_FB
             0u, "no (two frame buffers, flip at the frame boundary; LVGL copies each changed area once more into "
                 "the other buffer)",
#elif CONFIG_HUB_UI_7H_DIRECT
#if CONFIG_HUB_UI_7H_VSYNC
             0u, "no (LVGL draws into the frame buffer, direct mode, from vsync)",
#else
             0u, "no (LVGL draws into the frame buffer, direct mode)",
#endif
#else
             (unsigned)(UI_W * DRAW_BUF_LINES * UI_BPP / 1024),
#if CONFIG_HUB_UI_DPI_DMA2D
             "2D-DMA",
#else
             "CPU",
#endif
#endif
             CONFIG_HUB_UI_TASK_CORE, CONFIG_HUB_UI_TASK_PRIORITY, CONFIG_LV_DEF_REFR_PERIOD);
#else
#if CONFIG_HUB_UI_PANEL_10INCH
    ESP_LOGI(TAG, "%s up, landscape %dx%d rotated %d, LVGL on core %d prio %d, refresh every %d ms", PANEL_NAME,
             UI_W, UI_H, UI_ROTATION_DEG, CONFIG_HUB_UI_TASK_CORE, CONFIG_HUB_UI_TASK_PRIORITY,
             CONFIG_LV_DEF_REFR_PERIOD);
#else
    /* One line for the bench naming the variant and its timings (panel7a / panel7a270: the guardrails are on). */
#if CONFIG_HUB_UI_7A_KERNEL_TIMING
    const char *build = "variant panel7ak: kernel timing";
#elif CONFIG_HUB_UI_7A_RGB888
    const char *build = "variant panel7a888";
#elif CONFIG_HUB_UI_LVGL_PSRAM
    const char *build = "variant panel7a";
#else
    const char *build = "default build";
#endif
    ESP_LOGI(TAG, "%s up (%s%s): %dx%d portrait, 2 lanes x %d Mbps, 80 MHz, h back/sync/front %d/%d/%d "
             "v %d/%d/%d, frame buffer RGB565 sent as %s, %s copy; UI landscape %dx%d rotated %d, LVGL on core %d "
             "prio %d, refresh every %d ms", PANEL_NAME, build, UI_ROTATION_DEG == 270 ? ", rotation 270" : "",
             PANEL_H_RES, PANEL_V_RES, PANEL_LANE_MBPS, A_HBP, A_HSW, A_HFP, A_VBP, A_VSW, A_VFP,
#if CONFIG_HUB_UI_7A_RGB888
             "RGB888",
#else
             "RGB565",
#endif
#if CONFIG_HUB_UI_DPI_DMA2D
             "2D-DMA",
#else
             "CPU",
#endif
             UI_W, UI_H, UI_ROTATION_DEG, CONFIG_HUB_UI_TASK_CORE, CONFIG_HUB_UI_TASK_PRIORITY,
             CONFIG_LV_DEF_REFR_PERIOD);
#endif
#endif
    *disp = d.disp;
    return ESP_OK;
}
