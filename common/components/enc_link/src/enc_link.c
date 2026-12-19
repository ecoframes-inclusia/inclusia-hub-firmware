/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* enc_link: frames, CRC, PCM, pattern and session trackers of the hub <-> encoder link (docs/p4-enc.md). */
#include "enc_link.h"

#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_rom_crc.h"
#endif

/* ---- little-endian helpers -------------------------------------------------------------- */

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

/* ---- sizes, names, CRC -------------------------------------------------------------------- */

size_t enc_link_xfer_len(unsigned channels)
{
    if (channels > ENC_LINK_MAX_CHANNELS) {
        return 0;
    }
    size_t n = ENC_LINK_HDR_LEN + (size_t)channels * ENC_LINK_CHANNEL_BYTES + ENC_LINK_CRC_LEN;
    n = (n + 3u) & ~(size_t)3u;
    return n < ENC_LINK_MIN_XFER ? ENC_LINK_MIN_XFER : n;
}

size_t enc_link_wire_len(unsigned channels)
{
    const size_t n = enc_link_xfer_len(channels);
    return (n + ENC_LINK_WIRE_ALIGN - 1u) & ~(size_t)(ENC_LINK_WIRE_ALIGN - 1u);
}

const char *enc_link_err_name(enc_link_err_t e)
{
    static const char *const names[ENC_LINK_E_COUNT] = {"ok", "short", "magic", "version", "hdr", "length", "crc",
                                                        "format"};
    return (unsigned)e < ENC_LINK_E_COUNT ? names[e] : "?";
}

#if defined(ESP_PLATFORM)
uint32_t enc_link_crc32_update(uint32_t crc, const void *data, size_t len)
{
    /* The ROM's crc32_le is zlib-style (inverts in and out): the same CRC-32/ISO-HDLC, much faster. */
    return esp_rom_crc32_le(crc, (const uint8_t *)data, (uint32_t)len);
}
#else
static uint32_t s_crc_table[256];
static bool s_crc_ready;

static void crc_table_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        }
        s_crc_table[i] = c;
    }
    s_crc_ready = true;
}

uint32_t enc_link_crc32_update(uint32_t crc, const void *data, size_t len)
{
    if (!s_crc_ready) {
        crc_table_init();
    }
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc = s_crc_table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}
#endif

uint32_t enc_link_crc32(const void *data, size_t len)
{
    return enc_link_crc32_update(0, data, len);
}

bool enc_link_crc32_selftest(void)
{
    static const char check[] = "123456789";
    return enc_link_crc32(check, 9) == 0xCBF43926u && enc_link_crc32_update(enc_link_crc32(check, 4), check + 4, 5) ==
                                                           0xCBF43926u;
}

/* ---- frames ------------------------------------------------------------------------------- */

/* Common checks of a received frame; on success *hdr_len and *payload_len are the frame's. */
static enc_link_err_t parse_common(const uint8_t *f, size_t len, uint16_t magic, uint8_t *hdr_len,
                                   uint16_t *payload_len, size_t payload_len_off)
{
    if (len < ENC_LINK_HDR_LEN + ENC_LINK_CRC_LEN) {
        return ENC_LINK_E_SHORT;
    }
    if (get16(f) != magic) {
        return ENC_LINK_E_MAGIC;
    }
    if (f[2] != ENC_LINK_VERSION) {
        return ENC_LINK_E_VERSION;
    }
    if (f[3] < ENC_LINK_HDR_LEN) {
        return ENC_LINK_E_HDR;
    }
    const size_t pl = get16(f + payload_len_off);
    const size_t body = (size_t)f[3] + pl;
    if (body + ENC_LINK_CRC_LEN > len) {
        return ENC_LINK_E_LENGTH;
    }
    if (enc_link_crc32(f, body) != get32(f + body)) {
        return ENC_LINK_E_CRC;
    }
    *hdr_len = f[3];
    *payload_len = (uint16_t)pl;
    return ENC_LINK_OK;
}

static size_t seal_common(uint8_t *f, uint16_t payload_len)
{
    const size_t body = ENC_LINK_HDR_LEN + (size_t)payload_len;
    put32(f + body, enc_link_crc32(f, body));
    return body + ENC_LINK_CRC_LEN;
}

size_t enc_link_a2b_seal(uint8_t *f, size_t cap, const enc_link_a2b_hdr_t *h)
{
    if (ENC_LINK_HDR_LEN + (size_t)h->payload_len + ENC_LINK_CRC_LEN > cap) {
        return 0;
    }
    put16(f + 0, ENC_LINK_MAGIC_A2B);
    f[2] = ENC_LINK_VERSION;
    f[3] = ENC_LINK_HDR_LEN;
    f[4] = h->type;
    f[5] = h->channels;
    put16(f + 6, h->frames);
    put32(f + 8, h->seq);
    put16(f + 12, h->session);
    put16(f + 14, h->flags);
    put16(f + 16, h->payload_len);
    put16(f + 18, h->active_mask);
    put16(f + 20, h->bitrate_kbps);
    f[22] = h->complexity;
    f[23] = h->frame_blocks;
    put64(f + 24, h->pos);
    put64(f + 32, h->pts_us);
    put32(f + 40, h->ack_b_seq);
    put16(f + 44, h->stereo_mask);
    f[46] = h->right_base;
    f[47] = h->stereo_flags;
    return seal_common(f, h->payload_len);
}

enc_link_err_t enc_link_a2b_parse(const uint8_t *f, size_t len, enc_link_a2b_hdr_t *h, const uint8_t **payload)
{
    uint8_t hl;
    uint16_t pl;
    enc_link_err_t e = parse_common(f, len, ENC_LINK_MAGIC_A2B, &hl, &pl, 16);
    if (e != ENC_LINK_OK) {
        return e;
    }
    enc_link_a2b_hdr_t x = {
        .version = f[2],
        .hdr_len = hl,
        .type = f[4],
        .channels = f[5],
        .frames = get16(f + 6),
        .seq = get32(f + 8),
        .session = get16(f + 12),
        .flags = get16(f + 14),
        .payload_len = pl,
        .active_mask = get16(f + 18),
        .bitrate_kbps = get16(f + 20),
        .complexity = f[22],
        .frame_blocks = f[23],
        .pos = get64(f + 24),
        .pts_us = get64(f + 32),
        .ack_b_seq = get32(f + 40),
        .stereo_mask = get16(f + 44),
        .right_base = f[46],
        .stereo_flags = f[47],
    };
    if (x.channels == 0 || x.channels > ENC_LINK_MAX_CHANNELS || x.session == 0 || !enc_link_stereo_ok(&x)) {
        return ENC_LINK_E_FORMAT;
    }
    switch (x.type) {
    case ENC_A2B_IDLE:
        if (x.payload_len != 0) {
            return ENC_LINK_E_FORMAT;
        }
        break;
    case ENC_A2B_PCM:
    case ENC_A2B_PATTERN:
        if (x.frames != ENC_LINK_BLOCK_FRAMES ||
            x.payload_len != (uint32_t)x.channels * ENC_LINK_CHANNEL_BYTES) {
            return ENC_LINK_E_FORMAT;
        }
        break;
    default:
        return ENC_LINK_E_FORMAT;
    }
    *h = x;
    if (payload) {
        *payload = f + hl;
    }
    return ENC_LINK_OK;
}

size_t enc_link_b2a_seal(uint8_t *f, size_t cap, const enc_link_b2a_hdr_t *h)
{
    if (ENC_LINK_HDR_LEN + (size_t)h->payload_len + ENC_LINK_CRC_LEN > cap) {
        return 0;
    }
    put16(f + 0, ENC_LINK_MAGIC_B2A);
    f[2] = ENC_LINK_VERSION;
    f[3] = ENC_LINK_HDR_LEN;
    f[4] = h->type;
    f[5] = h->state;
    put16(f + 6, h->boot_id);
    put32(f + 8, h->seq);
    put16(f + 12, h->session);
    put16(f + 14, h->flags);
    put16(f + 16, h->payload_len);
    put16(f + 18, h->n_records);
    put32(f + 20, h->ack_a_seq);
    put32(f + 24, h->rx_bad);
    put32(f + 28, h->rx_gaps);
    put32(f + 32, h->enc_dropped);
    put16(f + 36, h->load_permille);
    f[38] = h->queue_depth;
    f[39] = h->stereo_max;
    f[40] = h->stereo_cost_x10;
    f[41] = h->stereo_room_x10;
    f[42] = h->stereo_caps;
    memset(f + 43, 0, ENC_LINK_HDR_LEN - 43);
    return seal_common(f, h->payload_len);
}

static bool rec_read(const uint8_t *p, size_t left, enc_link_rec_t *r)
{
    if (left < ENC_LINK_REC_HDR_LEN) {
        return false;
    }
    r->channel = p[0];
    r->flags = p[1];
    r->len = get16(p + 2);
    r->first_seq = get32(p + 4);
    r->pos = get64(p + 8);
    r->data = p + ENC_LINK_REC_HDR_LEN;
    return r->channel < ENC_LINK_MAX_CHANNELS && r->len >= 1 && r->len <= ENC_LINK_OPUS_MAX &&
           enc_link_rec_size(r->len) <= left;
}

enc_link_err_t enc_link_b2a_parse(const uint8_t *f, size_t len, enc_link_b2a_hdr_t *h, const uint8_t **payload)
{
    uint8_t hl;
    uint16_t pl;
    enc_link_err_t e = parse_common(f, len, ENC_LINK_MAGIC_B2A, &hl, &pl, 16);
    if (e != ENC_LINK_OK) {
        return e;
    }
    enc_link_b2a_hdr_t x = {
        .version = f[2],
        .hdr_len = hl,
        .type = f[4],
        .state = f[5],
        .boot_id = get16(f + 6),
        .seq = get32(f + 8),
        .session = get16(f + 12),
        .flags = get16(f + 14),
        .payload_len = pl,
        .n_records = get16(f + 18),
        .ack_a_seq = get32(f + 20),
        .rx_bad = get32(f + 24),
        .rx_gaps = get32(f + 28),
        .enc_dropped = get32(f + 32),
        .load_permille = get16(f + 36),
        .queue_depth = f[38],
        .stereo_max = f[39],
        .stereo_cost_x10 = f[40],
        .stereo_room_x10 = f[41],
        .stereo_caps = f[42],
    };
    if (x.boot_id == 0) {
        return ENC_LINK_E_FORMAT;
    }
    const uint8_t *p = f + hl;
    switch (x.type) {
    case ENC_B2A_IDLE:
        if (x.payload_len != 0 || x.n_records != 0) {
            return ENC_LINK_E_FORMAT;
        }
        break;
    case ENC_B2A_PATTERN:
        if (x.n_records != 0) {
            return ENC_LINK_E_FORMAT;
        }
        break;
    case ENC_B2A_OPUS: {
        size_t left = x.payload_len;
        for (uint16_t i = 0; i < x.n_records; i++) {
            enc_link_rec_t r;
            if (!rec_read(p, left, &r)) {
                return ENC_LINK_E_FORMAT;
            }
            p += enc_link_rec_size(r.len);
            left -= enc_link_rec_size(r.len);
        }
        if (left != 0) {
            return ENC_LINK_E_FORMAT;
        }
        break;
    }
    default:
        return ENC_LINK_E_FORMAT;
    }
    *h = x;
    if (payload) {
        *payload = f + hl;
    }
    return ENC_LINK_OK;
}

bool enc_link_rec_put(uint8_t *payload, size_t cap, size_t *used, const enc_link_rec_t *r)
{
    if (r->channel >= ENC_LINK_MAX_CHANNELS || r->len == 0 || r->len > ENC_LINK_OPUS_MAX || *used > cap ||
        enc_link_rec_size(r->len) > cap - *used) {
        return false;
    }
    uint8_t *p = payload + *used;
    p[0] = r->channel;
    p[1] = r->flags;
    put16(p + 2, r->len);
    put32(p + 4, r->first_seq);
    put64(p + 8, r->pos);
    memcpy(p + ENC_LINK_REC_HDR_LEN, r->data, r->len);
    *used += enc_link_rec_size(r->len);
    return true;
}

void enc_link_rec_iter_init(enc_link_rec_iter_t *it, const uint8_t *payload, const enc_link_b2a_hdr_t *h)
{
    it->p = payload;
    it->left = h->type == ENC_B2A_OPUS ? h->payload_len : 0;
    it->remaining = h->type == ENC_B2A_OPUS ? h->n_records : 0;
}

bool enc_link_rec_next(enc_link_rec_iter_t *it, enc_link_rec_t *r)
{
    if (it->remaining == 0 || !rec_read(it->p, it->left, r)) {
        return false;
    }
    it->p += enc_link_rec_size(r->len);
    it->left -= enc_link_rec_size(r->len);
    it->remaining--;
    return true;
}

/* ---- PCM ---------------------------------------------------------------------------------- */

void enc_link_pcm_put(uint8_t *payload, unsigned ch, unsigned frames, const int32_t *src, size_t stride)
{
    uint8_t *p = payload + (size_t)ch * ENC_LINK_CHANNEL_BYTES;
    for (unsigned i = 0; i < frames; i++) {
        const uint32_t v = (uint32_t)src[(size_t)i * stride];
        p[0] = (uint8_t)(v >> 8);
        p[1] = (uint8_t)(v >> 16);
        p[2] = (uint8_t)(v >> 24);
        p += 3;
    }
}

void enc_link_pcm_get(const uint8_t *payload, unsigned ch, unsigned frames, int32_t *dst)
{
    const uint8_t *p = payload + (size_t)ch * ENC_LINK_CHANNEL_BYTES;
    for (unsigned i = 0; i < frames; i++) {
        dst[i] = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
        p += 3;
    }
}

void enc_link_pcm_get_float(const uint8_t *payload, unsigned ch, unsigned frames, float *dst)
{
    const uint8_t *p = payload + (size_t)ch * ENC_LINK_CHANNEL_BYTES;
    for (unsigned i = 0; i < frames; i++) {
        const int32_t v = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
        dst[i] = (float)(v >> 8) * (1.0f / 8388608.0f);
        p += 3;
    }
}

/* ---- stereo ------------------------------------------------------------------------------- */

static unsigned popcount16(uint16_t v)
{
    unsigned n = 0;
    while (v) {
        v &= (uint16_t)(v - 1u);
        n++;
    }
    return n;
}

/* Bits base .. base + k - 1 (k + base <= 16). */
static uint16_t run_mask(unsigned base, unsigned k)
{
    return (uint16_t)((((uint32_t)1u << k) - 1u) << base);
}

/* With RIGHT_FREE: the first k link channels from base up, below channels, outside used; 0 when fewer are there. */
static uint16_t free_rights(unsigned base, unsigned k, unsigned channels, uint16_t used)
{
    uint16_t right = 0;
    for (unsigned c = base; c < channels && k > 0; c++) {
        if (!(used & (1u << c))) {
            right |= (uint16_t)(1u << c);
            k--;
        }
    }
    return k == 0 ? right : 0;
}

/* The block's right channels (0 when the layout cannot hold them). */
static uint16_t rights_of(const enc_link_a2b_hdr_t *h, unsigned k)
{
    if (h->stereo_flags & ENC_A2B_ST_RIGHT_FREE) {
        return free_rights(h->right_base, k, h->channels, (uint16_t)(h->active_mask | h->stereo_mask));
    }
    return (unsigned)h->right_base + k <= h->channels ? run_mask(h->right_base, k) : 0;
}

bool enc_link_stereo_ok(const enc_link_a2b_hdr_t *h)
{
    if (h->stereo_flags & (uint8_t)~ENC_A2B_ST_RIGHT_FREE) {
        return false;
    }
    const unsigned k = popcount16(h->stereo_mask);
    if (k == 0) {
        return true;
    }
    if (h->channels > ENC_LINK_MAX_CHANNELS) {
        return false;
    }
    const uint16_t inside = run_mask(0, h->channels);
    const uint16_t right = rights_of(h, k);
    return right != 0 && (h->stereo_mask & ~inside) == 0 && (h->stereo_mask & right) == 0 &&
           (h->active_mask & right) == 0;
}

int enc_link_stereo_right(const enc_link_a2b_hdr_t *h, unsigned ch)
{
    if (ch >= ENC_LINK_MAX_CHANNELS || !(h->stereo_mask & (1u << ch))) {
        return ENC_LINK_STEREO_NONE;
    }
    /* The j-th stereo channel (lowest first) has the j-th right channel: right_base + j, or with RIGHT_FREE the j-th
     * free one from right_base up. */
    const unsigned j = popcount16((uint16_t)(h->stereo_mask & run_mask(0, ch)));
    if (!(h->stereo_flags & ENC_A2B_ST_RIGHT_FREE)) {
        return (int)h->right_base + (int)j;
    }
    uint16_t right = rights_of(h, j + 1u);
    if (right == 0) {
        return ENC_LINK_STEREO_NONE; /* (not with a valid layout) */
    }
    return 31 - __builtin_clz((unsigned)right);
}

bool enc_link_stereo_place(uint8_t channels, uint16_t streams_mask, uint16_t stereo_mask, uint8_t *right_base)
{
    const unsigned k = popcount16(stereo_mask);
    if (k == 0) {
        *right_base = 0;
        return true;
    }
    if (channels > ENC_LINK_MAX_CHANNELS || k > channels) {
        return false;
    }
    const uint16_t used = (uint16_t)(streams_mask | stereo_mask);
    if (used & ~run_mask(0, channels)) {
        return false;
    }
    for (int base = (int)(channels - k); base >= 0; base--) {
        if (!(used & run_mask((unsigned)base, k))) {
            *right_base = (uint8_t)base;
            return true;
        }
    }
    return false;
}

uint16_t enc_link_stereo_capped(uint16_t stereo_mask, unsigned stereo_max)
{
    uint16_t out = 0;
    for (unsigned c = 0; c < ENC_LINK_MAX_CHANNELS && stereo_max > 0; c++) {
        if (stereo_mask & (1u << c)) {
            out |= (uint16_t)(1u << c);
            stereo_max--;
        }
    }
    return out;
}

bool enc_link_stereo_place_free(uint8_t channels, uint16_t streams_mask, uint16_t stereo_mask, bool free_ok,
                                uint8_t *right_base, uint8_t *flags)
{
    if (enc_link_stereo_place(channels, streams_mask, stereo_mask, right_base)) {
        *flags = 0;
        return true;
    }
    if (!free_ok || channels > ENC_LINK_MAX_CHANNELS) {
        return false;
    }
    const uint16_t used = (uint16_t)(streams_mask | stereo_mask);
    if (used & ~run_mask(0, channels)) {
        return false;
    }
    /* The highest k free channels: right_base = the k-th free one from the top. */
    unsigned k = popcount16(stereo_mask);
    for (int c = (int)channels - 1; c >= 0; c--) {
        if (!(used & (1u << c)) && --k == 0) {
            *right_base = (uint8_t)c;
            *flags = ENC_A2B_ST_RIGHT_FREE;
            return true;
        }
    }
    return false;
}

static unsigned cost_of(unsigned cost_x10)
{
    return cost_x10 < ENC_LINK_STEREO_COST_X10_MIN || cost_x10 > ENC_LINK_STEREO_COST_X10_MAX
               ? ENC_LINK_STEREO_COST_X10_DEFAULT
               : cost_x10;
}

void enc_link_stereo_split(unsigned n_mono, unsigned n_stereo, unsigned cost_x10, unsigned units_x10[2])
{
    const unsigned k = cost_of(cost_x10);
    unsigned u[2] = {0, 0};
    for (unsigned i = 0; i < n_stereo; i++) {
        u[u[1] < u[0] ? 1 : 0] += k;
    }
    for (unsigned i = 0; i < n_mono; i++) {
        u[u[1] < u[0] ? 1 : 0] += 10u;
    }
    units_x10[0] = u[0] >= u[1] ? u[0] : u[1];
    units_x10[1] = u[0] >= u[1] ? u[1] : u[0];
}

unsigned enc_link_stereo_fit(unsigned n_streams, unsigned cost_x10, unsigned room_x10, unsigned channels)
{
    if (room_x10 == 0 || channels > ENC_LINK_MAX_CHANNELS || n_streams > channels) {
        return 0;
    }
    unsigned best = 0;
    for (unsigned k = 1; k <= n_streams && k <= ENC_LINK_STEREO_MAX && n_streams + k <= channels; k++) {
        unsigned u[2];
        enc_link_stereo_split(n_streams - k, k, cost_x10, u);
        if (u[0] > room_x10) {
            break; /* one more stereo stream never costs less */
        }
        best = k;
    }
    return best;
}

uint16_t enc_link_stereo_cores(uint16_t active, uint16_t stereo, unsigned cost_x10)
{
    stereo &= active;
    if (stereo == 0) {
        return (uint16_t)(active & 0xAAAAu); /* c % 2 */
    }
    const unsigned k = cost_of(cost_x10);
    unsigned u[2] = {0, 0};
    uint16_t core1 = 0;
    for (int pass = 0; pass < 2; pass++) {
        const uint16_t set = pass == 0 ? stereo : (uint16_t)(active & ~stereo);
        for (unsigned c = 0; c < ENC_LINK_MAX_CHANNELS; c++) {
            if (!(set & (1u << c))) {
                continue;
            }
            const unsigned core = u[0] == u[1] ? (c & 1u) : (u[1] < u[0] ? 1u : 0u);
            u[core] += pass == 0 ? k : 10u;
            core1 |= (uint16_t)(core << c);
        }
    }
    return core1;
}

/* ---- pattern ------------------------------------------------------------------------------ */

static uint32_t pattern_state(uint32_t seed, uint32_t seq)
{
    uint32_t s = seed ^ (seq * 0x9E3779B9u);
    s ^= s >> 16;
    s *= 0x85EBCA6Bu;
    s ^= s >> 13;
    return s ? s : 1u;
}

static uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

void enc_link_pattern_fill(uint8_t *dst, size_t len, uint32_t seed, uint32_t seq)
{
    uint32_t s = pattern_state(seed, seq);
    size_t i = 0;
    while (i < len) {
        uint32_t w = xorshift32(&s);
        for (int k = 0; k < 4 && i < len; k++, i++) {
            dst[i] = (uint8_t)(w >> (8 * k));
        }
    }
}

static unsigned popcount8(uint8_t v)
{
    unsigned n = 0;
    while (v) {
        v &= (uint8_t)(v - 1u);
        n++;
    }
    return n;
}

uint32_t enc_link_pattern_check(const uint8_t *src, size_t len, uint32_t seed, uint32_t seq,
                                enc_link_pattern_check_t *out)
{
    enc_link_pattern_check_t r = {0, 0, -1};
    uint32_t s = pattern_state(seed, seq);
    size_t i = 0;
    while (i < len) {
        uint32_t w = xorshift32(&s);
        for (int k = 0; k < 4 && i < len; k++, i++) {
            const uint8_t d = (uint8_t)(src[i] ^ (uint8_t)(w >> (8 * k)));
            if (d) {
                if (r.first_bad < 0) {
                    r.first_bad = (int32_t)i;
                }
                r.bad_bytes++;
                r.bad_bits += popcount8(d);
            }
        }
    }
    if (out) {
        *out = r;
    }
    return r.bad_bytes;
}

/* ---- hub side: sessions ------------------------------------------------------------------- */

void enc_link_a_init(enc_link_a_t *a, uint8_t channels, uint16_t session_seed)
{
    memset(a, 0, sizeof(*a));
    a->state = ENC_A_ABSENT;
    a->channels = channels;
    /* The first session is session_seed (0 -> 1): enc_link_a_next() adds 1 to this. */
    a->session = (uint16_t)((session_seed ? session_seed : 1u) - 1u);
    a->new_session = true;
}

void enc_link_a_set_channels(enc_link_a_t *a, uint8_t channels)
{
    if (channels != a->channels) {
        a->channels = channels;
        if (!a->new_session) {
            a->new_session = true;
            a->numbered_start = false;
        }
    }
}

void enc_link_a_next(enc_link_a_t *a, enc_link_a2b_hdr_t *h)
{
    uint16_t flags = 0;
    if (a->new_session) {
        /* The first clocked block of a session is seq 0: it is numbered again until it is clocked. */
        if (!a->numbered_start) {
            a->session = (uint16_t)(a->session + 1u);
            if (a->session == 0) {
                a->session = 1;
            }
            a->numbered_start = true;
            a->sent_any = false;
            a->st.sessions++;
        }
        a->next_seq = 0;
        flags |= ENC_A2B_F_SESSION_START;
    }
    h->seq = a->next_seq++;
    h->session = a->session;
    h->channels = a->channels;
    if (a->have_ack) {
        flags |= ENC_A2B_F_ACK_VALID;
        h->ack_b_seq = a->ack_b_seq;
    } else {
        h->ack_b_seq = 0;
    }
    h->flags = flags;
    a->numbered_seq = h->seq;
}

static bool a_miss(enc_link_a_t *a)
{
    a->miss_run++;
    if (a->state == ENC_A_PRESENT && a->miss_run >= ENC_LINK_ABSENT_BLOCKS) {
        a->state = ENC_A_ABSENT;
        a->st.absent_events++;
        return true;
    }
    return false;
}

void enc_link_a_not_ready(enc_link_a_t *a)
{
    a->st.not_ready++;
    (void)a_miss(a);
}

bool enc_link_a_sent(enc_link_a_t *a, enc_link_err_t err, const enc_link_b2a_hdr_t *h)
{
    a->st.blocks++;
    if (a->new_session) {
        a->new_session = false;
        a->numbered_start = false;
        a->sent_n = 0;
    }
    /* The clocked blocks of this session before this one: [0] the latest. */
    const uint8_t hist_n = a->sent_n;
    const uint32_t hist[2] = {a->sent_hist[0], a->sent_hist[1]};
    a->sent_hist[1] = a->sent_hist[0];
    a->sent_hist[0] = a->numbered_seq;
    if (a->sent_n < ENC_LINK_MAX_QUEUE_DEPTH) {
        a->sent_n++;
    }
    a->sent_any = true;
    a->last_sent_seq = a->numbered_seq;

    if (err != ENC_LINK_OK) {
        if ((unsigned)err < ENC_LINK_E_COUNT) {
            a->st.replies_bad[err]++;
        }
        return a_miss(a);
    }
    a->st.replies_ok++;
    bool changed = false;
    if (a->have_boot && h->boot_id != a->boot_id) {
        /* The encoder restarted: start a new session (seq 0, SESSION_START) at the next block. */
        a->st.b_restarts++;
        a->have_reply = false;
        a->new_session = true;
        changed = true;
    } else {
        if (a->have_reply && h->seq != a->last_reply_seq + 1u) {
            a->st.reply_gaps += h->seq - a->last_reply_seq - 1u;
        }
        /* The reply was built after the block clocked queue_depth blocks before this one (1: the block before; 2:
         * an encoder that keeps two transactions queued): it acks that block. */
        const unsigned depth = h->queue_depth ? h->queue_depth : 1u;
        if (depth <= ENC_LINK_MAX_QUEUE_DEPTH && hist_n >= depth &&
            (!(h->flags & ENC_B2A_F_ACK_VALID) || h->ack_a_seq != hist[depth - 1u])) {
            a->st.ack_miss++;
        }
    }
    a->have_boot = true;
    a->boot_id = h->boot_id;
    a->have_reply = true;
    a->last_reply_seq = h->seq;
    a->have_ack = true;
    a->ack_b_seq = h->seq;
    a->miss_run = 0;
    if (a->state == ENC_A_ABSENT) {
        a->state = ENC_A_PRESENT;
        if (a->was_present) {
            a->new_session = true; /* back after being absent: start clean */
        }
        changed = true;
    }
    a->was_present = true;
    return changed;
}

/* ---- encoder side: sessions --------------------------------------------------------------- */

void enc_link_b_init(enc_link_b_t *b)
{
    memset(b, 0, sizeof(*b));
}

enc_link_b_action_t enc_link_b_rx(enc_link_b_t *b, enc_link_err_t err, const enc_link_a2b_hdr_t *h)
{
    b->idle_blocks = 0;
    b->gap = 0;
    if (err != ENC_LINK_OK) {
        if ((unsigned)err < ENC_LINK_E_COUNT) {
            b->st.rx_bad[err]++;
        }
        b->st.rx_bad_total++;
        return ENC_B_BAD;
    }
    b->st.blocks_ok++;
    b->have_ack = true;
    b->ack_a_seq = h->seq;
    if ((h->flags & ENC_A2B_F_SESSION_START) || !b->in_session || h->session != b->session ||
        h->channels != b->channels) {
        b->in_session = true;
        b->session = h->session;
        b->channels = h->channels;
        b->last_seq = h->seq;
        b->st.sessions++;
        return ENC_B_NEW_SESSION;
    }
    const uint32_t d = h->seq - b->last_seq;
    if (d == 0 || d > 0x80000000u) {
        b->st.repeats++;
        return ENC_B_REPEAT;
    }
    b->last_seq = h->seq;
    b->gap = d - 1u;
    b->st.rx_gaps += b->gap;
    if ((h->flags & ENC_A2B_F_DISCONT) || b->gap > ENC_LINK_MAX_GAP_BLOCKS) {
        b->st.restarts++;
        return ENC_B_RESTART;
    }
    return b->gap ? ENC_B_GAP : ENC_B_NEXT;
}

bool enc_link_b_tick_idle(enc_link_b_t *b)
{
    if (!b->in_session) {
        return false;
    }
    if (++b->idle_blocks >= ENC_LINK_ABSENT_BLOCKS) {
        b->in_session = false;
        return true;
    }
    return false;
}

void enc_link_b_fill_reply(const enc_link_b_t *b, enc_link_b2a_hdr_t *h)
{
    h->session = b->in_session ? b->session : 0;
    h->ack_a_seq = b->have_ack ? b->ack_a_seq : 0;
    if (b->have_ack) {
        h->flags |= ENC_B2A_F_ACK_VALID;
    }
    h->rx_bad = b->st.rx_bad_total;
    h->rx_gaps = b->st.rx_gaps;
}
