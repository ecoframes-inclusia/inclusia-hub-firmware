/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_line: the PCM5122 line out's pure parts (hub_line.h; docs/runbooks/p4-audio-dac5122.md).
 */
#include "hub_line.h"

#include <stdio.h>

#include "router.h"

bool hub_line_fill(const hub_line_src_t *src, unsigned stream, int32_t *bus1, uint32_t n)
{
    int32_t *w = bus1;
    if (stream == 0 || stream > HUB_LINE_STREAMS) {
        for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS) {
            w[HUB_LINE_SLOT_L] = 0;
            w[HUB_LINE_SLOT_R] = 0;
        }
        return false;
    }
    const unsigned c = stream - 1u;
    if (src->stereo != NULL && src->stereo_left >= 0 && (uint32_t)src->stereo_left + 1u < src->stereo_ch) {
        const int32_t *s = src->stereo + src->stereo_left;
        for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS, s += src->stereo_ch) {
            w[HUB_LINE_SLOT_L] = s[0];
            w[HUB_LINE_SLOT_R] = s[1];
        }
        return true;
    }
    const int32_t *s = NULL;
    uint32_t stride = 0;
    if (c < HUB_LINE_FEED_CH) {
        s = (c < 2 ? src->bus0 : src->bus1) + (c & 1u);
        stride = 2;
    } else if (src->phone != NULL && c - HUB_LINE_FEED_CH < src->phone_feeds) {
        s = src->phone + (c - HUB_LINE_FEED_CH);
        stride = src->phone_feeds;
    }
    for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS) {
        const int32_t v = s != NULL ? s[(size_t)f * stride] : 0;
        w[HUB_LINE_SLOT_L] = v;
        w[HUB_LINE_SLOT_R] = v;
    }
    return false;
}

uint32_t hub_line_delay_frames(uint32_t t_ms, uint32_t latency_us, uint32_t rate_hz)
{
    const uint64_t t_us = (uint64_t)t_ms * 1000u;
    if (t_ms == 0 || latency_us >= t_us) {
        return 0;
    }
    return (uint32_t)(((t_us - latency_us) * rate_hz + 500000u) / 1000000u);
}

void hub_line_take_pair(const int32_t *tdm, uint32_t stride, uint32_t o0, uint32_t o1, int32_t *dst, uint32_t n)
{
    for (uint32_t f = 0; f < n; f++, tdm += stride, dst += 2) {
        dst[0] = tdm[o0];
        dst[1] = tdm[o1];
    }
}

bool hub_line_pick_equal(const hub_line_pick_t *a, const hub_line_pick_t *b)
{
    return hub_line_pick_pack(a) == hub_line_pick_pack(b);
}

bool hub_line_pick_valid(const hub_line_pick_t *p)
{
    switch (p->source) {
    case HUB_LINE_SRC_STREAM:
        return p->stream <= HUB_LINE_STREAMS;
    case HUB_LINE_SRC_USB:
        return p->usb_l >= 0 && p->usb_l < HUB_LINE_USB_MAX && p->usb_r >= -1 && p->usb_r < HUB_LINE_USB_MAX;
    case HUB_LINE_SRC_OFF:
        return true;
    default:
        return false;
    }
}

size_t hub_line_pick_text(const hub_line_pick_t *p, char *buf, size_t len)
{
    const hub_line_pick_t q = hub_line_pick_unpack(hub_line_pick_pack(p));
    int n;
    if (q.source == HUB_LINE_SRC_STREAM && q.stream >= 1 && q.stream <= HUB_LINE_STREAMS) {
        n = snprintf(buf, len, "stream %u", (unsigned)q.stream);
    } else if (q.source == HUB_LINE_SRC_USB && q.usb_r < 0) {
        n = snprintf(buf, len, "USB %d on both sides", q.usb_l + 1);
    } else if (q.source == HUB_LINE_SRC_USB) {
        n = snprintf(buf, len, "USB %d+%d%s", q.usb_l + 1, q.usb_r + 1, q.mono ? " as mono" : "");
    } else {
        n = snprintf(buf, len, "nothing (off)");
    }
    return n < 0 ? 0 : (size_t)n;
}

/* bits 0-7 source, 8-15 stream, 16-23 usb_l + 1, 24-30 usb_r + 1, 31 mono; the fields a source does not use read 0 */
uint32_t hub_line_pick_pack(const hub_line_pick_t *p)
{
    if (p->source == HUB_LINE_SRC_STREAM) {
        return (uint32_t)HUB_LINE_SRC_STREAM | (uint32_t)p->stream << 8;
    }
    if (p->source != HUB_LINE_SRC_USB) {
        return HUB_LINE_SRC_OFF;
    }
    const int r = p->usb_r < 0 || p->usb_r == p->usb_l ? -1 : p->usb_r; /* the same channel twice = one channel */
    return (uint32_t)HUB_LINE_SRC_USB | (uint32_t)(uint8_t)(p->usb_l + 1) << 16 | (uint32_t)((r + 1) & 0x7F) << 24 |
           (r >= 0 && p->mono ? 1u << 31 : 0u);
}

hub_line_pick_t hub_line_pick_unpack(uint32_t w)
{
    hub_line_pick_t p = {.source = (uint8_t)(w & 0xFFu), .usb_l = -1, .usb_r = -1};
    if (p.source == HUB_LINE_SRC_STREAM) {
        p.stream = (uint8_t)(w >> 8);
    } else if (p.source == HUB_LINE_SRC_USB) {
        p.usb_l = (int8_t)((int)((w >> 16) & 0xFFu) - 1);
        p.usb_r = (int8_t)((int)((w >> 24) & 0x7Fu) - 1);
        p.mono = (w >> 31) != 0;
    } else {
        p.source = HUB_LINE_SRC_OFF;
    }
    return p;
}

bool hub_line_fill_usb(const int32_t *in, uint32_t in_ch, int l, int r, bool mono, int32_t *bus1, uint32_t n)
{
    int32_t *w = bus1;
    if (in == NULL || l < 0 || (uint32_t)l >= in_ch || (r >= 0 && (uint32_t)r >= in_ch)) {
        for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS) {
            w[HUB_LINE_SLOT_L] = 0;
            w[HUB_LINE_SLOT_R] = 0;
        }
        return false;
    }
    const int32_t *s = in;
    if (r < 0 || r == l) {
        for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS, s += in_ch) {
            w[HUB_LINE_SLOT_L] = s[l];
            w[HUB_LINE_SLOT_R] = s[l];
        }
        return false;
    }
    if (mono) {
        for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS, s += in_ch) {
            const int32_t m = router_mono_s32(s[l], s[r]);
            w[HUB_LINE_SLOT_L] = m;
            w[HUB_LINE_SLOT_R] = m;
        }
        return false;
    }
    for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS, s += in_ch) {
        w[HUB_LINE_SLOT_L] = s[l];
        w[HUB_LINE_SLOT_R] = s[r];
    }
    return true;
}

void hub_line_sel_init(hub_line_sel_t *s, const hub_line_pick_t *first)
{
    s->word = hub_line_pick_pack(first);
    s->cur = hub_line_pick_unpack(s->word);
    s->phase = 0;
    s->pos = 0;
}

void hub_line_sel_begin(hub_line_sel_t *s, const hub_line_pick_t *want)
{
    const bool differs = !hub_line_pick_equal(&s->cur, want);
    switch (s->phase) {
    case 0:
        if (differs) {
            s->phase = 1;
            s->pos = 0;
        }
        break;
    case 1:
        if (!differs) {
            s->phase = 2; /* back to where it was: up again from the same gain */
            s->pos = HUB_LINE_DIP_FRAMES - s->pos;
        } else if (s->pos >= HUB_LINE_DIP_FRAMES) {
            s->word = hub_line_pick_pack(want);
            s->cur = hub_line_pick_unpack(s->word); /* at the bottom: silence, the new source */
            s->phase = 2;
            s->pos = 0;
        }
        break;
    default:
        if (differs) {
            s->phase = 1; /* down again from the same gain */
            s->pos = HUB_LINE_DIP_FRAMES - s->pos;
        }
        break;
    }
}

void hub_line_sel_end(hub_line_sel_t *s, int32_t *bus1, uint32_t n)
{
    if (s->phase == 0) {
        return;
    }
    int32_t *w = bus1;
    for (uint32_t f = 0; f < n; f++, w += HUB_TDM_SLOTS) {
        const uint32_t p = s->pos < HUB_LINE_DIP_FRAMES ? s->pos : HUB_LINE_DIP_FRAMES;
        const uint32_t up = s->phase == 2 ? p : HUB_LINE_DIP_FRAMES - p;
        const int64_t g = (int64_t)(((uint64_t)up << 15) / HUB_LINE_DIP_FRAMES); /* Q15, 0..32768 */
        w[HUB_LINE_SLOT_L] = (int32_t)(((int64_t)w[HUB_LINE_SLOT_L] * g) / 32768);
        w[HUB_LINE_SLOT_R] = (int32_t)(((int64_t)w[HUB_LINE_SLOT_R] * g) / 32768);
        if (s->pos < HUB_LINE_DIP_FRAMES) {
            s->pos++;
        }
    }
    if (s->phase == 2 && s->pos >= HUB_LINE_DIP_FRAMES) {
        s->phase = 0;
        s->pos = 0;
    }
}

uint8_t pcm5122_volume_reg(int level_db)
{
    if (level_db > 0) {
        level_db = 0;
    }
    if (level_db < HUB_LINE_LEVEL_MIN_DB) {
        level_db = HUB_LINE_LEVEL_MIN_DB;
    }
    return (uint8_t)(0x30 + 2 * -level_db);
}

size_t pcm5122_init_seq(const pcm5122_cfg_t *cfg, pcm5122_wr_t *out, size_t max)
{
    const uint8_t vol = pcm5122_volume_reg(cfg->level_db);
    const pcm5122_wr_t seq[] = {
        {PCM5122_REG_PAGE, 0x00, 0},
        {PCM5122_REG_POWER, 0x10, 0},         /* standby: registers may be reset only here */
        {PCM5122_REG_RESET, 0x11, 2},         /* reset modules and registers (auto-cleared) */
        {PCM5122_REG_POWER, 0x10, 0},         /* standby while it is set up */
        {PCM5122_REG_ERRDET, PCM5122_ERRDET_BCKPLL, 0},
        {PCM5122_REG_BCK_LRCK, (uint8_t)(cfg->bckp ? 0x20 : 0x00), 0}, /* clock slave: BCK and LRCK are inputs */
        {PCM5122_REG_PLL_REF, 0x10, 0},       /* PLL reference = BCK */
        {PCM5122_REG_PLL, 0x01, 0},           /* PLL on */
        {PCM5122_REG_PLL_P, 0x00, 0},         /* P = 1 */
        {PCM5122_REG_PLL_J, 16, 0},           /* J = 16 */
        {PCM5122_REG_PLL_D_HI, 0x00, 0},      /* D = 0 */
        {PCM5122_REG_PLL_D_LO, 0x00, 0},
        {PCM5122_REG_PLL_R, 0x00, 0},         /* R = 1: 6.144 MHz x 16 = 98.304 MHz */
        {PCM5122_REG_DDSP, 2 - 1, 0},         /* DSP 49.152 MHz */
        {PCM5122_REG_DDAC, 16 - 1, 0},        /* DAC 6.144 MHz = 128 fS */
        {PCM5122_REG_DNCP, 4 - 1, 0},         /* charge pump 1.536 MHz */
        {PCM5122_REG_DOSR, 8 - 1, 0},         /* OSR 768 kHz = 16 fS */
        {PCM5122_REG_FS_SPEED, 0x00, 0},      /* single speed (48 kHz), 8x interpolation */
        {PCM5122_REG_IDAC_HI, 0x04, 0},       /* 1024 DSP cycles a sample */
        {PCM5122_REG_IDAC_LO, 0x00, 0},
        {PCM5122_REG_FORMAT, PCM5122_FORMAT_TDM32, 0},
        {PCM5122_REG_AOFS, cfg->aofs, 0},
        {PCM5122_REG_DATAPATH, 0x11, 0},      /* left = left, right = right */
        {PCM5122_REG_AUTOMUTE, 0x00, 0},      /* no auto mute: silence measures the real floor */
        {PCM5122_REG_VOL_CTL, 0x01, 0},       /* the right volume follows the left */
        {PCM5122_REG_VOL_L, vol, 0},
        {PCM5122_REG_VOL_R, vol, 0},
        {PCM5122_REG_MUTE, (uint8_t)(cfg->muted ? 0x11 : 0x00), 0},
        {PCM5122_REG_POWER, 0x00, 0},         /* wake: charge pump, calibration, ramp up, run */
    };
    const size_t count = sizeof seq / sizeof seq[0];
    if (out == NULL || max < count) {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        out[i] = seq[i];
    }
    return count;
}

const char *pcm5122_power_name(uint8_t state)
{
    switch (state & 0x0F) {
    case 0:
        return "powerdown";
    case 1:
        return "charge pump";
    case 2:
    case 3:
        return "calibration";
    case 4:
        return "ramp up";
    case 5:
        return "run";
    case 6:
        return "line output short";
    case 7:
        return "ramp down";
    case 8:
        return "standby";
    default:
        return "?";
    }
}

size_t pcm5122_status_text(const pcm5122_regs_t *r, char *buf, size_t len)
{
    /* Register 94: b4 = LRCK and BCK both missing, b1 = BCK invalid, b0 = fS invalid; Register 95: b2 = clocks
     * missing, b0 = clock error (the SCK bits b6, b3, b2 of Register 94 are expected without an SCK: not named) */
    char why[96];
    int w = 0;
    why[0] = '\0';
    const struct {
        bool on;
        const char *name;
    } flags[] = {
        {(r->clkdet & 0x10) != 0, "no BCK/LRCK"},
        {(r->clkdet & 0x02) != 0, "BCK invalid"},
        {(r->clkdet & 0x01) != 0, "fS invalid"},
        {(r->clkerr & 0x04) != 0, "clocks missing"},
        {(r->clkerr & 0x01) != 0, "clock error"},
    };
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++) {
        if (flags[i].on && w >= 0 && (size_t)w < sizeof why) {
            w += snprintf(why + w, sizeof why - (size_t)w, "%s%s", w ? ", " : " (", flags[i].name);
        }
    }
    if (w > 0 && (size_t)w < sizeof why - 1) {
        why[w] = ')';
        why[w + 1] = '\0';
    }
    const bool unmuted = (r->amute & 0x03) == 0x03;
    const int n = snprintf(buf, len, "%s, PLL %slocked, clock flags 0x%02x/0x%02x%s, %s", pcm5122_power_name(r->state),
                           pcm5122_pll_locked(r) ? "" : "NOT ", r->clkdet, r->clkerr, why,
                           unmuted ? "unmuted" : (r->amute & 0x03) == 0 ? "analog mute" : "one side muted");
    return n < 0 ? 0 : (size_t)n;
}
