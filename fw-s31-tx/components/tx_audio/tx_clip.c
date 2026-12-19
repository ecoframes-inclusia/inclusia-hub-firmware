/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tx_clip.h"

#include <string.h>

static const char k_magic[8] = {'A', 'U', 'R', 'C', 'L', 'I', 'P', '1'};

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t s_crc_table[256];
static bool s_crc_ready;

uint32_t tx_crc32(uint32_t crc, const void *data, size_t len)
{
    if (!s_crc_ready) {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) {
                c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            s_crc_table[n] = c;
        }
        s_crc_ready = true;
    }
    const uint8_t *p = data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc = s_crc_table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

tx_clip_err_t tx_clip_parse(const uint8_t *buf, size_t avail, tx_clip_hdr_t *h)
{
    memset(h, 0, sizeof *h);
    if (buf == NULL || avail < TX_CLIP_HEADER_SIZE) {
        return TX_CLIP_ERR_SHORT;
    }
    if (memcmp(buf, k_magic, sizeof k_magic) != 0) {
        return TX_CLIP_ERR_MAGIC;
    }
    if (tx_crc32(0, buf, 60) != rd32(buf + 60)) {
        return TX_CLIP_ERR_HDR_CRC;
    }
    h->sample_rate = rd32(buf + 12);
    h->frame_us = rd16(buf + 16);
    h->octets = rd16(buf + 18);
    h->channels = buf[20];
    h->frames = rd32(buf + 24);
    h->payload_crc = rd32(buf + 28);
    for (int k = 0; k < TX_CLIP_MAX_CH; k++) {
        memcpy(h->lang[k], buf + 32 + 4 * k, 3);
        h->lang[k][3] = '\0';
    }
    h->start_ms = rd32(buf + 48);
    const bool rate_ok = h->sample_rate == 8000 || h->sample_rate == 16000 || h->sample_rate == 24000 ||
                         h->sample_rate == 32000 || h->sample_rate == 48000;
    if (rd32(buf + 8) != TX_CLIP_HEADER_SIZE || h->channels == 0 || h->channels > TX_CLIP_MAX_CH ||
        h->octets < 20 || h->octets > 400 || (h->frame_us != 10000 && h->frame_us != 7500) || !rate_ok ||
        h->frames == 0) {
        return TX_CLIP_ERR_FORMAT;
    }
    const uint64_t need = TX_CLIP_HEADER_SIZE + (uint64_t)h->frames * h->channels * h->octets;
    if (need > avail) {
        return TX_CLIP_ERR_SIZE;
    }
    return TX_CLIP_OK;
}

const char *tx_clip_err_name(tx_clip_err_t e)
{
    switch (e) {
        case TX_CLIP_OK:
            return "ok";
        case TX_CLIP_ERR_SHORT:
            return "shorter than a header";
        case TX_CLIP_ERR_MAGIC:
            return "no clip (magic AURCLIP1 missing: partition empty or not flashed?)";
        case TX_CLIP_ERR_HDR_CRC:
            return "header CRC wrong";
        case TX_CLIP_ERR_FORMAT:
            return "header values out of range";
        case TX_CLIP_ERR_SIZE:
            return "payload larger than the partition";
    }
    return "?";
}

size_t tx_clip_payload_bytes(const tx_clip_hdr_t *h)
{
    return (size_t)h->frames * h->channels * h->octets;
}

size_t tx_clip_frame_offset(const tx_clip_hdr_t *h, uint32_t i, uint8_t ch)
{
    const uint32_t f = h->frames ? i % h->frames : 0;
    return TX_CLIP_HEADER_SIZE + ((size_t)f * h->channels + ch) * h->octets;
}

bool tx_clip_payload_ok(const uint8_t *clip, const tx_clip_hdr_t *h)
{
    return tx_crc32(0, clip + TX_CLIP_HEADER_SIZE, tx_clip_payload_bytes(h)) == h->payload_crc;
}
