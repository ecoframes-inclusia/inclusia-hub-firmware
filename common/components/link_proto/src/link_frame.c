/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "link_proto.h"

#include <string.h>

uint16_t link_crc16_update(uint16_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t link_crc16(const uint8_t *data, size_t len)
{
    return link_crc16_update(0xFFFFu, data, len);
}

size_t link_cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t cap)
{
    if (cap < LINK_COBS_MAX(len)) {
        return 0;
    }
    size_t code_pos = 0; /* where the current block's code byte goes */
    size_t o = 1;
    uint8_t code = 1;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == 0) {
            out[code_pos] = code;
            code_pos = o++;
            code = 1;
        } else {
            out[o++] = in[i];
            if (++code == 0xFF) {
                out[code_pos] = code;
                code_pos = o++;
                code = 1;
            }
        }
    }
    out[code_pos] = code;
    return o;
}

bool link_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap, size_t *out_len)
{
    size_t i = 0, o = 0;
    while (i < len) {
        uint8_t code = in[i++];
        if (code == 0) {
            return false;
        }
        size_t run = (size_t)code - 1;
        if (run > len - i || run > cap - o) {
            return false;
        }
        for (size_t k = 0; k < run; k++) {
            if (in[i] == 0) {
                return false;
            }
            out[o++] = in[i++];
        }
        /* A code < 0xFF implies a zero, except at the very end of the frame. */
        if (code != 0xFF && i < len) {
            if (o >= cap) {
                return false;
            }
            out[o++] = 0;
        }
    }
    *out_len = o;
    return true;
}

size_t link_encode(uint8_t *out, size_t cap, uint8_t type, uint8_t seq, uint8_t flags, const uint8_t *payload,
                   size_t len)
{
    if (len > LINK_MAX_PAYLOAD || (len > 0 && payload == NULL)) {
        return 0;
    }
    uint8_t raw[LINK_MAX_RAW];
    raw[0] = LINK_PROTO_VERSION;
    raw[1] = type;
    raw[2] = seq;
    raw[3] = flags;
    raw[4] = (uint8_t)len;
    if (len > 0) {
        memcpy(raw + LINK_HEADER_LEN, payload, len);
    }
    size_t n = LINK_HEADER_LEN + len;
    uint16_t crc = link_crc16(raw, n);
    raw[n++] = (uint8_t)(crc & 0xFFu);
    raw[n++] = (uint8_t)(crc >> 8);

    if (cap < 1) {
        return 0;
    }
    size_t enc = link_cobs_encode(raw, n, out, cap - 1);
    if (enc == 0) {
        return 0;
    }
    out[enc++] = 0x00;
    return enc;
}

void link_rx_init(link_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
}

static void rx_process(link_rx_t *rx, link_frame_cb_t cb, void *ctx)
{
    size_t raw_len;
    if (!link_cobs_decode(rx->enc, rx->enc_len, rx->raw, sizeof rx->raw, &raw_len)) {
        rx->stats.err_cobs++;
        return;
    }
    if (raw_len < LINK_HEADER_LEN + LINK_CRC_LEN) {
        rx->stats.err_short++;
        return;
    }
    size_t body = raw_len - LINK_CRC_LEN;
    uint16_t want = (uint16_t)(rx->raw[body] | ((uint16_t)rx->raw[body + 1] << 8));
    if (link_crc16(rx->raw, body) != want) {
        rx->stats.err_crc++;
        return;
    }

    link_header_t hdr = {
        .proto_ver = rx->raw[0],
        .type = rx->raw[1],
        .seq = rx->raw[2],
        .flags = rx->raw[3],
        .payload_len = rx->raw[4],
    };
    if (hdr.payload_len > LINK_MAX_PAYLOAD || (size_t)hdr.payload_len != body - LINK_HEADER_LEN) {
        rx->stats.err_length++;
        return;
    }
    if (!link_header_version_ok(&hdr)) {
        rx->stats.err_version++;
        /* Still surface HELLO/HELLO_ACK so a version mismatch can be shown to the operator. */
        if (hdr.type != LINK_MSG_HELLO && hdr.type != LINK_MSG_HELLO_ACK) {
            return;
        }
    } else {
        rx->stats.frames_ok++;
    }
    if (cb != NULL) {
        cb(ctx, &hdr, rx->raw + LINK_HEADER_LEN, hdr.payload_len);
    }
}

void link_rx_feed(link_rx_t *rx, const uint8_t *data, size_t n, link_frame_cb_t cb, void *ctx)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = data[i];
        if (b == 0x00) {
            if (!rx->discarding && rx->enc_len > 0) {
                rx_process(rx, cb, ctx);
            }
            /* Empty frames (consecutive delimiters) are legal padding and are ignored. */
            rx->enc_len = 0;
            rx->discarding = false;
            continue;
        }
        if (rx->discarding) {
            continue;
        }
        if (rx->enc_len >= sizeof rx->enc) {
            rx->stats.err_overflow++;
            rx->discarding = true;
            rx->enc_len = 0;
            continue;
        }
        rx->enc[rx->enc_len++] = b;
    }
}
