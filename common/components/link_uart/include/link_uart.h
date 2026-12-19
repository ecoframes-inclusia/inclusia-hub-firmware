/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * link_uart — runs a link_proto session over an ESP-IDF UART (used by fw-p4-hub twice, as master,
 * and by fw-s31-tx once, as slave). The hub's panel link does not use it: it must keep its TX pin
 * off until it hears the panel (docs/link-protocol.md, "The panel link"); the panel's side does.
 *
 * One task per link: reads the UART with a short timeout, feeds the COBS decoder, runs the session
 * housekeeping (heartbeat, link timeout, retransmission) and delivers application frames to
 * on_frame. Sending is thread-safe; on_frame may call link_uart_send*() (recursive mutex).
 * The caller owns the link_uart_t storage (static), nothing is allocated after start.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/uart.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "link_proto.h"
#include "link_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Application frame (LINK_ACT_DELIVER). payload is valid only during the call. */
typedef void (*link_uart_frame_cb_t)(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len);

/** Session events: LINK_ACT_LINK_UP / LINK_DOWN / ACK_DONE / ACK_FAILED / VERSION_MISMATCH bits. */
typedef void (*link_uart_event_cb_t)(void *ctx, uint32_t actions);

typedef struct {
    uart_port_t port;
    int tx_gpio;
    int rx_gpio;
    int baud;                    /* 921600 by default (docs/link-protocol.md) */
    link_session_role_t role;
    link_uart_frame_cb_t on_frame;
    link_uart_event_cb_t on_event;
    void *ctx;
    const char *task_name;
    int core;                    /* tskNO_AFFINITY allowed */
    UBaseType_t priority;
    /* Added 2026-11-03 (ADR-0041, for the panel; docs/link-protocol.md). 0 = what every link had before. */
    uint32_t stack_bytes;        /* link task stack; 0 = 4096 */
    bool stack_in_psram;         /* where the image allows it, else internal RAM; on_frame and on_event must then
                                    never touch flash (ESP-IDF asserts) */
    int rx_ring;                 /* driver RX ring, above 128 bytes; 0 = 1024. Internal RAM: the driver allows no other */
    int tx_ring;                 /* driver TX ring, above 128 bytes; 0 = 1024; LINK_UART_NO_TX_RING = none */
    int rx_full_thresh;          /* RX FIFO bytes for the interrupt, 1..127; 0 = the driver's 120 */
} link_uart_cfg_t;

#define LINK_UART_NO_TX_RING (-1) /* link_uart_cfg_t.tx_ring: no ring, each send waits for the FIFO */

typedef struct {
    link_uart_cfg_t cfg;
    link_rx_t rx;
    link_session_t sess;
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_buf;
    TaskHandle_t task;
    volatile bool running;
    bool stack_is_psram;         /* the task was made with its stack in PSRAM */
} link_uart_t;

/** Default 921600-baud configuration for a port/pins pair. */
#define LINK_UART_DEFAULT_BAUD 921600

esp_err_t link_uart_start(link_uart_t *lu, const link_uart_cfg_t *cfg);

int link_uart_send(link_uart_t *lu, uint8_t type, const uint8_t *payload, size_t len);
int link_uart_send_reliable(link_uart_t *lu, uint8_t type, const uint8_t *payload, size_t len);
int link_uart_send_ack(link_uart_t *lu, const link_header_t *req, uint8_t result);

bool link_uart_is_up(link_uart_t *lu);
bool link_uart_busy(link_uart_t *lu);

/** Copy of the decoder and session counters (for telemetry / UI). */
void link_uart_get_stats(link_uart_t *lu, link_rx_stats_t *rx, uint32_t *link_downs, uint32_t *retransmits);

#ifdef __cplusplus
}
#endif
