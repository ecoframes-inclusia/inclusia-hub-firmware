/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * enc_wire — the wire test of the hub <-> encoder SPI link (docs/p4-enc.md section 8), and the slave end's
 * pin guard and SPI set-up that fw-p4-enc's encoder uses too. ESP-IDF only.
 *
 * The master (the hub, or fw-p4-enc's wiremaster variant on the hub kit) sends a PATTERN block every
 * 5 ms through the enc_link trackers and checks every reply; the slave (fw-p4-enc) checks every block
 * and answers PATTERN replies, driving B_READY. Both print one ENC_LINK_WIRE line every report_s
 * seconds with cumulative counters; the master's line also carries the slave's own counters from the
 * replies, so one console shows both ends. The lines are printed by a low-priority reporter task, never
 * by the timing task (2026-10-25: a console line blocked the timing task for 10-20 ms, the periodic event
 * of the 26.67 / 30 MHz runs). The slave keeps two transactions queued (queue_depth 2), so B_READY is low
 * again right after a transaction ends.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int sclk_gpio;
    int mosi_gpio;
    int miso_gpio;
    int cs_gpio;
    int ready_gpio;           /* B_READY, active low */
    uint32_t clock_hz;        /* master only */
    uint8_t channels;         /* master only: 1..16 */
    uint32_t input_delay_ns;  /* master only: MISO input delay (0 = none) */
    uint32_t report_s;        /* seconds between ENC_LINK_WIRE lines (0 = 10) */
    int core;                 /* task core (0 or 1) */
    uint32_t priority;        /* task priority */
} enc_wire_cfg_t;

/** Start the master's task (SPI2 master). Returns at once. */
esp_err_t enc_wire_master_start(const enc_wire_cfg_t *cfg);

/** Start the slave's task (SPI2 slave, B_READY output). Returns at once. */
esp_err_t enc_wire_slave_start(const enc_wire_cfg_t *cfg);

/* ---- the slave end's building blocks (the wire test's slave and fw-p4-enc's encoder) ------------------------ */

/** Least time between the end of a transaction and the master's next B_READY read (the slave's ISR must have
 *  loaded the next transaction and pulled B_READY low again; docs/p4-enc.md section 3). */
#define ENC_WIRE_READY_SETTLE_US 100

/** Queue depth the slave end keeps (the reply's queue_depth). */
#define ENC_WIRE_SLAVE_DEPTH 2

/** A DMA buffer of ENC_LINK_MAX_XFER bytes (internal RAM, cache-line aligned, zeroed), NULL if none. */
uint8_t *enc_wire_dma_buf(void);

/** All five link pins inputs (pull-ups; SCLK pull-down): nothing driven, B_READY reads "not ready". */
void enc_wire_slave_pins_input(const enc_wire_cfg_t *cfg);

/** Wait (pins inputs) until CS has stayed high and SCLK low for 100 ms; a warning every report_s while not. */
void enc_wire_slave_wait_quiet(const enc_wire_cfg_t *cfg, const char *who);

/**
 * Set up the SPI2 slave (DMA, mode 0, queue 3) with B_READY driven by the slave ISR: low when a queued transaction
 * is loaded, high when it ends. B_READY starts high. Call after enc_wire_slave_wait_quiet().
 */
esp_err_t enc_wire_slave_arm(const enc_wire_cfg_t *cfg);

/** True when SCLK moves while CS is high (sampled for about 0.2 ms): another image drives the link pins. */
bool enc_wire_slave_foreign(const enc_wire_cfg_t *cfg);

/** Free the SPI slave (queued transactions are dropped) and make the pins inputs again. */
void enc_wire_slave_release(const enc_wire_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
