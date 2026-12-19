/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * line_dac: the PCM5122 of the line out over the shared I2C bus (line_dac.h; docs/runbooks/p4-audio-dac5122.md).
 *
 * I2C_NUM_0 (GPIO7/8) is shared with the ES8311, the touch controller and the backlight MCU. As monitor_out and
 * hub_ui: take the existing bus, create it only if nobody has. 100 kHz: the HAT hangs on jumper wires.
 */
#include "line_dac.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "line_out";

#define DAC_I2C_HZ       100000
#define DAC_I2C_TIMEOUT  20  /* ms a transfer */
#define DAC_RUN_WAIT_MS  300 /* boot: charge pump, calibration, ramp up */
#define DAC_FAILS_ERROR  3   /* failed checks in a row before "the board stopped answering" */
#if CONFIG_AUDIO_HUB_LINE_OUT
#define DAC_BCK_GPIO CONFIG_AUDIO_HUB_LINE_OUT_BCK_GPIO
#else
#define DAC_BCK_GPIO (-1)
#endif

static struct {
    StaticSemaphore_t mx_buf;
    SemaphoreHandle_t mx; /* the device and cfg (boot, monitor task, console) */
    i2c_master_dev_handle_t dev;
    pcm5122_cfg_t cfg;
    unsigned fails;
    char last[160];       /* the last status line logged */
    atomic_bool present;
    atomic_int state;     /* audio_hub_line_state_t */
} s_dac = {.state = AUDIO_HUB_LINE_ABSENT};

static void lock(void)
{
    xSemaphoreTake(s_dac.mx, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_dac.mx);
}

static esp_err_t get_bus(i2c_master_bus_handle_t *bus)
{
#if CONFIG_AUDIO_HUB_LINE_OUT
    /* The lookup logs an error while the port is still free: silence it, as monitor_out and hub_ui do. */
    esp_log_level_t lvl = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    esp_err_t found = i2c_master_get_bus_handle(CONFIG_AUDIO_HUB_LINE_OUT_I2C_PORT, bus);
    esp_log_level_set("i2c.master", lvl);
    if (found == ESP_OK && *bus != NULL) {
        return ESP_OK;
    }
    const i2c_master_bus_config_t cfg = {
        .i2c_port = CONFIG_AUDIO_HUB_LINE_OUT_I2C_PORT,
        .sda_io_num = CONFIG_AUDIO_HUB_LINE_OUT_I2C_SDA_GPIO,
        .scl_io_num = CONFIG_AUDIO_HUB_LINE_OUT_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, bus);
    if (err != ESP_OK && i2c_master_get_bus_handle(CONFIG_AUDIO_HUB_LINE_OUT_I2C_PORT, bus) == ESP_OK) {
        return ESP_OK; /* another user created it meanwhile */
    }
    return err;
#else
    (void)bus;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    const uint8_t b[2] = {reg, val};
    return i2c_master_transmit(s_dac.dev, b, sizeof b, DAC_I2C_TIMEOUT);
}

static esp_err_t rd(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dac.dev, &reg, 1, val, 1, DAC_I2C_TIMEOUT);
}

static esp_err_t read_regs(pcm5122_regs_t *r)
{
    esp_err_t err = wr(PCM5122_REG_PAGE, 0x00);
    const struct {
        uint8_t reg;
        uint8_t *val;
    } list[] = {
        {PCM5122_REG_PLL, &r->pll},       {PCM5122_REG_CLKDET, &r->clkdet}, {PCM5122_REG_CLKERR, &r->clkerr},
        {PCM5122_REG_AMUTE, &r->amute},   {PCM5122_REG_STATE, &r->state},   {PCM5122_REG_FORMAT, &r->format},
    };
    for (size_t i = 0; i < sizeof list / sizeof list[0] && err == ESP_OK; i++) {
        err = rd(list[i].reg, list[i].val);
    }
    return err;
}

/* The set-up (pcm5122_init_seq()), then the format and offset read back. Called with the lock held. */
static esp_err_t setup(void)
{
    pcm5122_wr_t seq[PCM5122_SEQ_MAX];
    const size_t n = pcm5122_init_seq(&s_dac.cfg, seq, PCM5122_SEQ_MAX);
    esp_err_t err = n ? ESP_OK : ESP_ERR_INVALID_SIZE;
    for (size_t i = 0; i < n && err == ESP_OK; i++) {
        err = wr(seq[i].reg, seq[i].val);
        if (err == ESP_OK && seq[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(seq[i].delay_ms) ? pdMS_TO_TICKS(seq[i].delay_ms) : 1);
        }
    }
    uint8_t fmt = 0, aofs = 0;
    if (err == ESP_OK) {
        err = rd(PCM5122_REG_FORMAT, &fmt);
    }
    if (err == ESP_OK) {
        err = rd(PCM5122_REG_AOFS, &aofs);
    }
    if (err == ESP_OK && (fmt != PCM5122_FORMAT_TDM32 || aofs != s_dac.cfg.aofs)) {
        ESP_LOGW(TAG, "PCM5122: read back format 0x%02x offset %u, wrote 0x%02x and %u", fmt, aofs,
                 PCM5122_FORMAT_TDM32, s_dac.cfg.aofs);
        err = ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

esp_err_t line_dac_start(const pcm5122_cfg_t *cfg, const char *where)
{
    if (s_dac.mx == NULL) {
        s_dac.mx = xSemaphoreCreateMutexStatic(&s_dac.mx_buf);
    }
    lock();
    s_dac.cfg = *cfg;
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = get_bus(&bus);
    const char *step = "I2C bus";
    if (err == ESP_OK) {
        step = "no answer at 0x4C";
        err = i2c_master_probe(bus, PCM5122_I2C_ADDR, DAC_I2C_TIMEOUT);
    }
    if (err == ESP_OK && s_dac.dev == NULL) {
        step = "I2C device";
        const i2c_device_config_t dc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = PCM5122_I2C_ADDR,
            .scl_speed_hz = DAC_I2C_HZ,
        };
        err = i2c_master_bus_add_device(bus, &dc, &s_dac.dev);
    }
    if (err == ESP_OK) {
        step = "set-up";
        err = setup();
    }
    if (err != ESP_OK) {
        unlock();
        ESP_LOGW(TAG, "line out: absent (%s: %s); the show runs on without it", step, esp_err_to_name(err));
        return err;
    }
    pcm5122_regs_t r = {0};
    esp_err_t rerr = ESP_OK;
    for (int waited = 0; waited <= DAC_RUN_WAIT_MS; waited += 20) {
        rerr = read_regs(&r);
        if (rerr != ESP_OK || pcm5122_running(&r)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    char st[128] = "registers not read";
    if (rerr == ESP_OK) {
        pcm5122_status_text(&r, st, sizeof st);
    }
    snprintf(s_dac.last, sizeof s_dac.last, "%s", st);
    s_dac.fails = 0;
    atomic_store(&s_dac.present, true);
    atomic_store(&s_dac.state, AUDIO_HUB_LINE_ON);
    unlock();
    ESP_LOGI(TAG, "line out: PCM5122 ACK at 0x%02x, set up (TDM/DSP 32-bit, offset %u, PLL from BCK, %d dB%s%s): %s; %s",
             PCM5122_I2C_ADDR, cfg->aofs, cfg->level_db, cfg->muted ? ", muted" : "", cfg->bckp ? ", BCK inverted" : "",
             st, where);
    if (rerr == ESP_OK && (!pcm5122_running(&r) || !pcm5122_pll_locked(&r))) {
        ESP_LOGW(TAG, "line out: the DAC does not play yet (%s): check the BCK (GPIO%d) and LRCK wires",
                 pcm5122_power_name(r.state), DAC_BCK_GPIO);
    }
    return ESP_OK;
}

void line_dac_poll(void)
{
    if (!atomic_load(&s_dac.present)) {
        return;
    }
    lock();
    pcm5122_regs_t r = {0};
    esp_err_t err = read_regs(&r);
    if (err != ESP_OK) {
        if (++s_dac.fails == DAC_FAILS_ERROR) {
            atomic_store(&s_dac.state, AUDIO_HUB_LINE_ERROR);
            snprintf(s_dac.last, sizeof s_dac.last, "no answer");
            unlock();
            ESP_LOGE(TAG, "line out: the board does not answer (%d checks: %s)", DAC_FAILS_ERROR, esp_err_to_name(err));
            return;
        }
        unlock();
        return;
    }
    const bool was_error = atomic_load(&s_dac.state) == AUDIO_HUB_LINE_ERROR;
    s_dac.fails = 0;
    if (was_error || pcm5122_lost_setup(&r)) {
        const esp_err_t serr = setup();
        if (serr == ESP_OK) {
            read_regs(&r);
        }
        atomic_store(&s_dac.state, serr == ESP_OK ? AUDIO_HUB_LINE_ON : AUDIO_HUB_LINE_ERROR);
        ESP_LOGW(TAG, "line out: the board %s: set up again (%s)", was_error ? "answers again" : "lost its set-up",
                 esp_err_to_name(serr));
    }
    char st[128];
    pcm5122_status_text(&r, st, sizeof st);
    const bool changed = strcmp(st, s_dac.last) != 0;
    if (changed) {
        snprintf(s_dac.last, sizeof s_dac.last, "%s", st);
    }
    unlock();
    if (changed) {
        ESP_LOGI(TAG, "line out: %s", st);
    }
}

bool line_dac_present(void)
{
    return atomic_load(&s_dac.present);
}

audio_hub_line_state_t line_dac_state(void)
{
    return (audio_hub_line_state_t)atomic_load(&s_dac.state);
}

void line_dac_cfg(pcm5122_cfg_t *out)
{
    if (s_dac.mx == NULL) {
        memset(out, 0, sizeof *out);
        return;
    }
    lock();
    *out = s_dac.cfg;
    unlock();
}

/* One register from the console; with the lock and a DAC. */
static esp_err_t set_reg(uint8_t reg, uint8_t val)
{
    if (!atomic_load(&s_dac.present)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = wr(PCM5122_REG_PAGE, 0x00);
    if (err == ESP_OK) {
        err = wr(reg, val);
    }
    return err;
}

esp_err_t line_dac_set_level(int level_db)
{
    if (s_dac.mx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    const uint8_t v = pcm5122_volume_reg(level_db);
    esp_err_t err = set_reg(PCM5122_REG_VOL_L, v);
    if (err == ESP_OK) {
        err = set_reg(PCM5122_REG_VOL_R, v);
    }
    if (err == ESP_OK) {
        s_dac.cfg.level_db = level_db < HUB_LINE_LEVEL_MIN_DB ? HUB_LINE_LEVEL_MIN_DB : level_db > 0 ? 0 : level_db;
    }
    unlock();
    return err;
}

esp_err_t line_dac_set_mute(bool muted)
{
    if (s_dac.mx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    esp_err_t err = set_reg(PCM5122_REG_MUTE, muted ? 0x11 : 0x00);
    if (err == ESP_OK) {
        s_dac.cfg.muted = muted;
    }
    unlock();
    return err;
}

esp_err_t line_dac_set_aofs(uint8_t aofs)
{
    if (s_dac.mx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    esp_err_t err = set_reg(PCM5122_REG_AOFS, aofs);
    if (err == ESP_OK) {
        s_dac.cfg.aofs = aofs;
    }
    unlock();
    return err;
}

esp_err_t line_dac_set_bckp(bool on)
{
    if (s_dac.mx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    /* the polarity is read in standby: standby, the bit, wake */
    esp_err_t err = set_reg(PCM5122_REG_POWER, 0x10);
    if (err == ESP_OK) {
        err = set_reg(PCM5122_REG_BCK_LRCK, on ? 0x20 : 0x00);
    }
    const esp_err_t wake = set_reg(PCM5122_REG_POWER, 0x00);
    if (err == ESP_OK) {
        err = wake;
        s_dac.cfg.bckp = on;
    }
    unlock();
    return err;
}

void line_dac_print(void)
{
    if (s_dac.mx == NULL || !atomic_load(&s_dac.present)) {
        printf("line out: absent\n");
        return;
    }
    lock();
    pcm5122_regs_t r = {0};
    const esp_err_t err = read_regs(&r);
    const pcm5122_cfg_t c = s_dac.cfg;
    unlock();
    if (err != ESP_OK) {
        printf("line out: PCM5122 does not answer (%s)\n", esp_err_to_name(err));
        return;
    }
    char st[128];
    pcm5122_status_text(&r, st, sizeof st);
    printf("line out: PCM5122 %s; level %d dB%s, offset %u BCK, BCK %s; registers 4=0x%02x 94=0x%02x 95=0x%02x "
           "108=0x%02x 118=0x%02x 40=0x%02x\n",
           st, c.level_db, c.muted ? " (muted)" : "", c.aofs, c.bckp ? "inverted" : "normal", r.pll, r.clkdet, r.clkerr,
           r.amute, r.state, r.format);
}
