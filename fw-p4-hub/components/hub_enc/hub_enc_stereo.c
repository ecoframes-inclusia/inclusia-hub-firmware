/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* hub_enc_stereo: the encoder card's stereo streams on the hub end (hub_enc_stereo.h). Pure C. */
#include "hub_enc_stereo.h"

#include <string.h>

#include "net_proto.h"
#include "router.h"

#define NCH HUB_ENC_STEREO_NCH

static unsigned popcount16(uint16_t v)
{
    return (unsigned)__builtin_popcount(v);
}

/* The link header of a layout (only what enc_link_stereo_right() reads). */
static enc_link_a2b_hdr_t hdr_of(uint16_t active, uint16_t stereo_mask, uint8_t right_base, uint8_t flags)
{
    return (enc_link_a2b_hdr_t){.channels = NCH, .active_mask = active, .stereo_mask = stereo_mask,
                                .right_base = right_base, .stereo_flags = flags};
}

/* The right channels of a block (a run from right_base, or with RIGHT_FREE the free ones from right_base up). */
static uint16_t rights_of(uint16_t active, uint16_t stereo_mask, uint8_t right_base, uint8_t flags)
{
    if (stereo_mask == 0) {
        return 0;
    }
    const enc_link_a2b_hdr_t h = hdr_of(active, stereo_mask, right_base, flags);
    uint16_t r = 0;
    for (unsigned c = 0; c < NCH; c++) {
        const int rc = enc_link_stereo_right(&h, c);
        if (rc >= 0) {
            r |= (uint16_t)(1u << rc);
        }
    }
    return r;
}

void hub_enc_stereo_init(hub_enc_stereo_t *s)
{
    memset(s, 0, sizeof *s);
}

/* The frame's cap: the room rule for its streams, or the encoder's stereo_max. */
static unsigned cap_of(uint16_t active, const hub_enc_card_t *card)
{
    if (card->room_x10 == 0) {
        return card->stereo_max;
    }
    return enc_link_stereo_fit((unsigned)popcount16(active), card->cost_x10, card->room_x10, NCH);
}

/* The frame's stereo set: the lowest `cap` of want, less the highest until the right channels fit. */
static void latch(hub_enc_stereo_t *s, uint16_t active, uint16_t want, const hub_enc_card_t *card)
{
    want &= active;
    const unsigned cap = cap_of(active, card);
    uint16_t st = enc_link_stereo_capped(want, cap);
    if (st != want) {
        s->over_max++;
    }
    const uint16_t capped = st;
    const bool free_ok = (card->caps & ENC_B2A_CAP_RIGHT_FREE) != 0;
    uint8_t rb = 0, fl = 0;
    bool dropped = false;
    while (st != 0 && !enc_link_stereo_place_free(NCH, active, st, free_ok, &rb, &fl)) {
        st &= (uint16_t)~(1u << (31 - __builtin_clz((unsigned)st))); /* the highest stereo stream goes mono */
        dropped = true;
    }
    if (dropped) {
        s->no_room++;
    }
    if (st != 0) {
        s->frames_stereo++;
        s->frames_free += fl ? 1u : 0u;
    }
    s->have = true;
    s->active = active;
    s->stereo = st;
    s->right_base = st ? rb : 0;
    s->flags = st ? fl : 0;
    s->cap = (uint8_t)cap;
    s->mono_cap = (uint16_t)(want & ~capped);
    s->mono_room = (uint16_t)(capped & ~st);
}

unsigned hub_enc_stereo_told_max(const hub_enc_stereo_t *s, const hub_enc_card_t *card)
{
    if (card->room_x10 == 0) {
        return card->stereo_max;
    }
    return s->have && s->active != 0 ? s->cap : ENC_LINK_STEREO_MAX;
}

void hub_enc_stereo_block(hub_enc_stereo_t *s, uint64_t pos, uint8_t fb, uint16_t active, uint16_t want,
                          unsigned stereo_max, hub_enc_layout_t *out)
{
    const hub_enc_card_t card = {.stereo_max = (uint8_t)(stereo_max > 255u ? 255u : stereo_max)};
    hub_enc_stereo_block_card(s, pos, fb, active, want, &card, out);
}

void hub_enc_stereo_block_card(hub_enc_stereo_t *s, uint64_t pos, uint8_t fb, uint16_t active, uint16_t want,
                               const hub_enc_card_t *card, hub_enc_layout_t *out)
{
    const uint64_t frame = (uint64_t)(fb ? fb : 4u) * ENC_LINK_BLOCK_FRAMES;
    const bool start = pos % frame == 0;
    if (start) {
        latch(s, active, want, card);
    }
    *out = (hub_enc_layout_t){.frame_start = start};
    if (!s->have) {
        /* Before the first frame start (no session can start before one): mono, the wanted ones mixed. */
        out->active = active;
        out->mix = want & active;
        out->wire = active;
        return;
    }
    out->active = s->active;
    out->stereo_mask = s->stereo & want; /* net_mcast took a stream out: mono for this block (left on both sides) */
    out->right_base = out->stereo_mask ? s->right_base : 0;
    out->stereo_flags = out->stereo_mask ? s->flags : 0;
    out->mix = (uint16_t)(want & s->active & ~out->stereo_mask);
    out->wire = (uint16_t)(s->active |
                           rights_of(s->active, out->stereo_mask, out->right_base, out->stereo_flags));
}

void hub_enc_stereo_pack(uint8_t *pcm, const int32_t *src, unsigned src_channels, unsigned n_frames,
                         const uint8_t chan[HUB_ENC_STEREO_NCH], const uint8_t chan_r[HUB_ENC_STEREO_NCH],
                         const hub_enc_layout_t *lay)
{
    /* the right channel of each stereo channel, as the encoder reads it (enc_link_stereo_right) */
    const enc_link_a2b_hdr_t h = hdr_of(lay->active, lay->stereo_mask, lay->right_base, lay->stereo_flags);
    for (unsigned c = 0; c < NCH; c++) {
        const uint16_t bit = (uint16_t)(1u << c);
        if (!(lay->active & bit)) {
            continue;
        }
        const bool left_ok = chan[c] < src_channels;
        const bool right_ok = chan_r[c] < src_channels;
        if (lay->stereo_mask & bit) {
            const int r = enc_link_stereo_right(&h, c);
            if (r < 0) { /* (never with a layout of hub_enc_stereo_block) */
                continue;
            }
            const unsigned rc = (unsigned)r;
            if (left_ok) {
                enc_link_pcm_put(pcm, c, n_frames, src + chan[c], src_channels);
            } else {
                memset(pcm + (size_t)c * ENC_LINK_CHANNEL_BYTES, 0, ENC_LINK_CHANNEL_BYTES);
            }
            if (right_ok) {
                enc_link_pcm_put(pcm, rc, n_frames, src + chan_r[c], src_channels);
            } else {
                memset(pcm + (size_t)rc * ENC_LINK_CHANNEL_BYTES, 0, ENC_LINK_CHANNEL_BYTES);
            }
        } else if ((lay->mix & bit) && left_ok && right_ok) {
            /* Rule 3 (ADR-0036 point 3), the router's own function: (L + R) at -6 dB, then 24 bit as
             * enc_link_pcm_put (no buffer: this may run in the audio task). */
            const int32_t *l = src + chan[c], *r = src + chan_r[c];
            uint8_t *p = pcm + (size_t)c * ENC_LINK_CHANNEL_BYTES;
            for (unsigned i = 0; i < n_frames; i++) {
                const uint32_t v = (uint32_t)router_mono_s32(l[(size_t)i * src_channels], r[(size_t)i * src_channels]);
                p[0] = (uint8_t)(v >> 8);
                p[1] = (uint8_t)(v >> 16);
                p[2] = (uint8_t)(v >> 24);
                p += 3;
            }
        } else if (left_ok) {
            enc_link_pcm_put(pcm, c, n_frames, src + chan[c], src_channels);
        } else {
            memset(pcm + (size_t)c * ENC_LINK_CHANNEL_BYTES, 0, ENC_LINK_CHANNEL_BYTES);
        }
    }
}

void hub_enc_stereo_hist_init(hub_enc_stereo_hist_t *h)
{
    memset(h, 0, sizeof *h);
}

void hub_enc_stereo_hist_put(hub_enc_stereo_hist_t *h, uint64_t pos, uint16_t stereo_mask)
{
    /* The same frame again (a session restarted on it): replace. */
    for (unsigned i = 0; i < HUB_ENC_STEREO_HIST; i++) {
        if (h->used[i] && h->pos[i] == pos) {
            h->mask[i] = stereo_mask;
            return;
        }
    }
    h->pos[h->next] = pos;
    h->mask[h->next] = stereo_mask;
    h->used[h->next] = true;
    h->next = (h->next + 1u) % HUB_ENC_STEREO_HIST;
}

hub_enc_rec_check_t hub_enc_stereo_rec_check(const hub_enc_stereo_hist_t *h, const enc_link_rec_t *r)
{
    const uint8_t ch = np_opus_channels(r->data, r->len);
    if (!(r->flags & ENC_REC_F_STEREO)) {
        return ch == 1 ? HUB_ENC_REC_OK : HUB_ENC_REC_TOC; /* a mono record is a mono packet */
    }
    if (ch != 2) {
        return HUB_ENC_REC_TOC;
    }
    for (unsigned i = 0; i < HUB_ENC_STEREO_HIST; i++) {
        if (h->used[i] && h->pos[i] == r->pos) {
            return (r->channel < NCH && (h->mask[i] & (1u << r->channel))) ? HUB_ENC_REC_OK : HUB_ENC_REC_NOT_ASKED;
        }
    }
    return HUB_ENC_REC_NOT_ASKED;
}
