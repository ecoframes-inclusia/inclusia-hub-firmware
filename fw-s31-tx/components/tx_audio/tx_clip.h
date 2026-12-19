/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_clip - pre-encoded LC3 clips for the S31 bench (CONFIG_AURACAST_TX_BENCH_CLIP, tx_bench.c): the file
 * format written by clip/make_clip.py and read from the "clip" data partition. Pure C, host-tested in
 * test/test_tx_clip.c.
 *
 * Little endian. A 64-byte header, then `frames` frames, each with one LC3 frame of `octets` bytes per
 * channel (channel 0 first): the frames of one 10 ms tick are next to each other.
 *   0  "AURCLIP1"          8  u32 header size (64)   12 u32 sample rate (Hz)
 *  16  u16 frame (us)     18  u16 octets per frame  20  u8 channels, 3 reserved (0)
 *  24  u32 frames         28  u32 CRC-32 (zlib) of the payload
 *  32  4 x 4 bytes language codes (ISO 639-2, NUL padded), channel order
 *  48  u32 start in the source (ms)   52, 56 reserved (0)   60 u32 CRC-32 of bytes 0..59
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TX_CLIP_HEADER_SIZE 64
#define TX_CLIP_MAX_CH      4

typedef struct {
    uint32_t sample_rate;
    uint16_t frame_us;
    uint16_t octets;
    uint8_t channels;
    uint32_t frames;
    uint32_t payload_crc;
    char lang[TX_CLIP_MAX_CH][4]; /* NUL-terminated (3 letters at most) */
    uint32_t start_ms;
} tx_clip_hdr_t;

typedef enum {
    TX_CLIP_OK = 0,
    TX_CLIP_ERR_SHORT,     /* fewer than 64 bytes */
    TX_CLIP_ERR_MAGIC,     /* not a clip (an empty partition reads 0xFF) */
    TX_CLIP_ERR_HDR_CRC,
    TX_CLIP_ERR_FORMAT,    /* header size, channels, octets, frame length or rate out of range */
    TX_CLIP_ERR_SIZE,      /* the payload does not fit in the partition */
} tx_clip_err_t;

/** Parses and checks the header at `buf` (`avail` bytes: the partition size). The payload CRC is not
 *  checked here (tx_clip_payload_ok). */
tx_clip_err_t tx_clip_parse(const uint8_t *buf, size_t avail, tx_clip_hdr_t *h);

/** Text of an error, for the log. */
const char *tx_clip_err_name(tx_clip_err_t e);

/** Bytes of the payload. */
size_t tx_clip_payload_bytes(const tx_clip_hdr_t *h);

/** Byte offset (from the start of the clip) of the frame of channel `ch` at frame index `i`
 *  (i taken modulo frames: the clip loops). */
size_t tx_clip_frame_offset(const tx_clip_hdr_t *h, uint32_t i, uint8_t ch);

/** CRC-32 as zlib.crc32 / IEEE 802.3 (reflected 0xEDB88320, init and final xor 0xFFFFFFFF); `crc` is the
 *  value so far (0 to start), so a long buffer can be fed in pieces. */
uint32_t tx_crc32(uint32_t crc, const void *data, size_t len);

/** The payload's CRC matches the header. */
bool tx_clip_payload_ok(const uint8_t *clip, const tx_clip_hdr_t *h);

#ifdef __cplusplus
}
#endif
