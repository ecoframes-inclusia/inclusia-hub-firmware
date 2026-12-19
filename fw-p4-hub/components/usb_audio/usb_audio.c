/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_audio — UAC2 speaker for fw-p4-hub.
 * Request handling adapted from usb_device_uac 1.3.1 (SPDX-FileCopyrightText: 2023-2026 Espressif
 * Systems (Shanghai) CO LTD, SPDX-License-Identifier: Apache-2.0); see usb_audio.h for the changes.
 */
#include "usb_audio.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_private/usb_phy.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/interrupts.h"
#include "soc/usb_dwc_struct.h"
#include "tusb.h"
#include "device/dcd.h" /* dcd_edpt_xfer_fifo(): re-arming the 1 ms OUT endpoint */
#include "usb_audio_desc.h"
#include "usb_conceal.h"
#include "usb_pattern.h"
#include "usb_ring.h"
#include "usb_rx_stats.h"
#include "usb_slots.h"

#include "esp_heap_caps.h" /* the ring, the hole patch's scratch and the report task's stack: PSRAM */
#if CONFIG_HUB_USB_RING_DMA
#include "esp_async_memcpy.h"
#include "esp_cache.h"
#endif

/* The fill is timed by the feedback packets, one per microframe (research section 7.4.3: with
 * bInterval 4 bench round 4 left 10,356 of 15,094 empty slots unfilled and the FIFO ran dry). */
#if CONFIG_HUB_USB_GAP_FILL && CONFIG_HUB_USB_HS_FB_INTERVAL != 1
#error "HUB_USB_GAP_FILL needs HUB_USB_HS_FB_INTERVAL=1 (variant usbfb4 turns the fill off)"
#endif

static const char *TAG = "usb_audio";

enum {
    VOLUME_CTRL_0_DB = 0,
    VOLUME_CTRL_50_DB = 12800,
};

/* The card: ua_card() (usb_descriptors.c), one per build. */
static struct {
    usb_phy_handle_t phy;
    int8_t mute[UA_CHANNELS + 1];      /* +1: master channel 0; the build's largest card */
    int16_t volume[UA_CHANNELS + 1];
    atomic_bool mounted;
    atomic_bool streaming;
    atomic_uint stream_starts;
    atomic_uint fb_millihz;
#if CONFIG_HUB_USB_PATTERN_CHECK
#if UA_CARD16
    usb_pattern24_t pat;       /* audio task only (usb_audio_read): the raw 24-bit USB data */
    atomic_uint pat_trunc16, pat_padded, pat_bad_ch[USB_PATTERN24_MAX_CH];
#else
    usb_pattern_t pat;         /* audio task only (usb_audio_read) */
#endif
    unsigned pat_starts;       /* stream_starts seen by the check */
    atomic_bool pat_restart;   /* set by usb_audio_flush() */
    atomic_uint pat_ok, pat_bad, pat_near, pat_jumps, pat_silent, pat_mask; /* for the report task */
    TaskHandle_t main_task;    /* the caller of usb_audio_start(): hub_app's start sequence, task "main" */
    UBaseType_t main_free;     /* its lowest free stack logged so far, bytes (the report task after the start) */
#endif
#if UA_CARD16
    atomic_uint fifo_full;     /* audio task: TinyUSB's FIFO (10.7 ms) or the ring found within one packet of full */
#endif
} s;

#if UA_CARD16
/* usb_audio_read() of the 16-channel card: raw frames from TinyUSB's FIFO or the ring (audio task only), 1 ms at
 * a time. */
#define WIRE_CHUNK_FRAMES (UA_SAMPLE_RATE / 1000)
/* core16: in PSRAM with AUDIO_HUB_HOT_IRAM. The 16-channel headless image reads 32 bit; the 16-bit read is only the
 * hub's fallback without the wide path's PSRAM blocks, and these 3 KB of internal RAM pay for the USB interrupt's
 * code there (linker.lf). */
#if CONFIG_AUDIO_HUB_HOT_IRAM
EXT_RAM_BSS_ATTR
#endif
static int32_t s_wire[WIRE_CHUNK_FRAMES * UA_CHANNELS];
#endif

/* The USB arrival counters (usb_rx_stats.h): written in the USB interrupt, taken by rx_report_task. */
static portMUX_TYPE s_rx_lock = portMUX_INITIALIZER_UNLOCKED;
static usb_rx_stats_t s_rx;
static usb_iso_lock_t s_lock; /* packets every 1 ms or 250 us: the OUT endpoint's parity (usb_rx_stats.h) */
#if CONFIG_HUB_USB_GAP_FILL
static usb_gap_fill_t s_gap;           /* the slots the laptop leaves empty (usb_rx_stats.h) */
static uint8_t s_fill[UA_EP_SZ_OUT];   /* the last slot received (1 ms; 250 us), copied into each empty slot */
static uint32_t gap_fill(uint32_t n);
#endif
#if CONFIG_HUB_USB_GAP_FILL && CONFIG_HUB_USB_CONCEAL_BRIDGE
static bool fifo_view(usb_conceal_fifo_t *f);
#endif
/* The packet slots counted at each handler without its jitter (common/components/usb_fb/usb_slots.h, p4-audio
 * 2026-10-09): a handler 250 us or more late re-arms the endpoint after the next packet came, the controller drops
 * that packet, and neither the tick nor usb_gap_packet() sees the slot (the 16-channel kit lost about 3 packets a
 * second, the film ran 0.08 % early). usb_slots_packet() finds them at the next packets; with the gap fill they are
 * concealed there (s_slots.filled), else only counted (usb_audio_rx_totals()). The tick keeps the laptop's own empty
 * slots (it fills them while they last); usb_slots_packet() counts the tick's fills and asks only for the rest. */
static usb_slots_t s_slots;
/* Each packet's receive (micro)frame (usb_rx_stats.h usb_rx_fn_t): the exact slots without a packet before it, and
 * whose they are (the laptop's or our late handler's). s_rx_fn_peek: GRXSTSR.FN of the OUT packet on top of the
 * RxFIFO, read by usb_isr() before TinyUSB pops it, taken by the packet's handler (-1: none). */
static usb_rx_fn_t s_fn;
static volatile int32_t s_rx_fn_peek = -1;
#if CONFIG_HUB_USB_GAP_FILL && CONFIG_HUB_USB_CONCEAL_BRIDGE
/* The packets' places in TinyUSB's FIFO, to open a lost slot where it was lost (usb_conceal.h). */
static usb_conceal_t s_conceal;
#endif
#if CONFIG_HUB_USB_GAP_FILL
#define UA_GAP_FILL 1
#else
#define UA_GAP_FILL 0
#endif
#if CONFIG_HUB_USB_GAP_FILL && CONFIG_HUB_USB_CONCEAL_BRIDGE
#define UA_BRIDGE 1 /* a lost slot bridged where it was lost (usb_conceal.h) */
#else
#define UA_BRIDGE 0
#endif
#if UA_BRIDGE && CONFIG_HUB_USB_CONCEAL_LPC
#define UA_PATCH 1 /* the reader replaces each bridge with a waveform-matched patch (usb_conceal.h) */
static usb_conceal_work_t *s_cw; /* its scratch, about 41 KB of PSRAM (usb_audio_start) */
static void conceal_patch(void);
#else
#define UA_PATCH 0
#endif
#if UA_BRIDGE && UA_RING
/* The reader leaves the newest packets in TinyUSB's FIFO (USB_CONCEAL_HIST of them, 2 ms of the 16-channel card),
 * so a loss usb_slots confirms a few packets late can still be opened where it was (bench 10-27: 127 holes in
 * 11 minutes stayed in the old order because the read had moved the packet after the hole into the ring). */
#define UA_HOLD_FRAMES (USB_CONCEAL_HIST * (UA_SAMPLE_RATE / 1000u) * UA_HS_DATA_PERIOD / 8u)
#endif
/* Stream opens, counted in the same critical section that zeroes the counters above: a reader that takes them
 * together never pairs a new stream's counts with the old stream (s.stream_starts moves a little later). */
static uint32_t s_rx_opens;

/* The High-Speed card with one packet per UA_HS_DATA_PERIOD microframes: 1 ms (research section 7.4) or
 * 250 us (the 16-channel card, section 7.6). TinyUSB arms "the next microframe"; the lock below arms the
 * parity the host sends in. */
static bool hs_slotted(void)
{
    return UA_HS_DATA_INTERVAL > 1 && tud_speed_get() == TUSB_SPEED_HIGH;
}

#define DWC_OUT_EP (UA_EP_OUT - 1) /* out_eps[] starts at endpoint 1 */

static unsigned out_ep_parity(usb_dwc_dev_t *dwc)
{
    usb_dwc_doepctl_reg_t c;
    c.val = dwc->out_eps[DWC_OUT_EP].doepctl_reg.val;
    return c.dpid; /* iso: EO_FrNum, the (micro)frame parity the endpoint is armed for */
}

/* Re-target the armed OUT endpoint (as TinyUSB's handle_incomplete_iso_in() does for IN): only the
 * parity bit is set; EPENA is written back as read, the other set/clear bits as 0. */
static void out_ep_set_parity(usb_dwc_dev_t *dwc, unsigned parity)
{
    usb_dwc_doepctl_reg_t c;
    c.val = dwc->out_eps[DWC_OUT_EP].doepctl_reg.val;
    if (!c.epena) {
        return;
    }
    c.cnak = 0;
    c.snak = 0;
    c.epdis = 0;
    c.setd0pid = parity ? 0 : 1; /* SetEvenFr */
    c.setd1pid = parity ? 1 : 0; /* SetOddFr */
    dwc->out_eps[DWC_OUT_EP].doepctl_reg.val = c.val;
}

#define DWC_DOEPINT_XFERCOMPL   (1u << 0)
#define DWC_DOEPINT_OUTTKNEPDIS (1u << 4)  /* an OUT token came while the endpoint was off */
#define DWC_DOEPINT_PKTDRPSTS   (1u << 11) /* an iso OUT packet was dropped (no interrupt of its own) */
#define DWC_GINTSTS_RXFLVL      (1u << 4)

/* The OUT endpoint as usb_iso_lock_tick() sees it (USB_ISO_EP_*). The two sticky DOEPINT flags are
 * cleared once read (TinyUSB clears all DOEPINT bits at the next completion anyway and uses neither);
 * while a packet is being delivered nothing is read or cleared. */
static uint32_t out_ep_state(usb_dwc_dev_t *dwc)
{
    const uint32_t intr = dwc->out_eps[DWC_OUT_EP].doepint_reg.val;
    if ((intr & DWC_DOEPINT_XFERCOMPL) || (dwc->gintsts_reg.val & DWC_GINTSTS_RXFLVL)) {
        return USB_ISO_EP_BUSY;
    }
    usb_dwc_doepctl_reg_t c;
    c.val = dwc->out_eps[DWC_OUT_EP].doepctl_reg.val;
    const uint32_t sticky = intr & (DWC_DOEPINT_OUTTKNEPDIS | DWC_DOEPINT_PKTDRPSTS);
    if (sticky) {
        dwc->out_eps[DWC_OUT_EP].doepint_reg.val = sticky; /* write 1 to clear */
    }
    return (c.epena ? USB_ISO_EP_ENABLED : 0u) | ((intr & DWC_DOEPINT_PKTDRPSTS) ? USB_ISO_EP_DROPPED : 0u) |
           ((intr & DWC_DOEPINT_OUTTKNEPDIS) ? USB_ISO_EP_TOKEN : 0u);
}

/* ------------------------------------------------------------------------- */
/* Device state callbacks                                                     */
/* ------------------------------------------------------------------------- */

void tud_mount_cb(void)
{
    atomic_store(&s.mounted, true);
    atomic_store(&s.streaming, false);
    ESP_LOGI(TAG, "mounted (%s speed)", tud_speed_get() == TUSB_SPEED_HIGH ? "high" : "full");
}

void tud_umount_cb(void)
{
    atomic_store(&s.mounted, false);
    atomic_store(&s.streaming, false);
    ESP_LOGI(TAG, "unmounted");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    atomic_store(&s.streaming, false);
    ESP_LOGI(TAG, "suspended (laptop asleep?) - I2S keeps running with silence");
}

void tud_resume_cb(void)
{
    ESP_LOGI(TAG, "resumed");
}

/* ------------------------------------------------------------------------- */
/* Clock source requests                                                      */
/* ------------------------------------------------------------------------- */

static bool clock_get_request(uint8_t rhport, audio_control_request_t const *req)
{
    if (req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ) {
        if (req->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_4_t cur = {(int32_t)tu_htole32(UA_SAMPLE_RATE)};
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &cur,
                                                              sizeof cur);
        }
        if (req->bRequest == AUDIO_CS_REQ_RANGE) {
            audio_control_range_4_n_t(1) range = {.wNumSubRanges = tu_htole16(1)};
            range.subrange[0].bMin = (int32_t)UA_SAMPLE_RATE;
            range.subrange[0].bMax = (int32_t)UA_SAMPLE_RATE;
            range.subrange[0].bRes = 0;
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &range,
                                                              sizeof range);
        }
    } else if (req->bControlSelector == AUDIO_CS_CTRL_CLK_VALID && req->bRequest == AUDIO_CS_REQ_CUR) {
        audio_control_cur_1_t valid = {.bCur = 1};
        return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &valid,
                                                          sizeof valid);
    }
    return false;
}

static bool clock_set_request(audio_control_request_t const *req, uint8_t const *buf)
{
    TU_VERIFY(req->bRequest == AUDIO_CS_REQ_CUR);
    if (req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ) {
        TU_VERIFY(req->wLength == sizeof(audio_control_cur_4_t));
        /* Only 48 kHz: the whole chain (I2S, LC3 presets) is built around it. */
        return (uint32_t)((audio_control_cur_4_t const *)buf)->bCur == UA_SAMPLE_RATE;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Feature unit requests (mute/volume are informational: the P4 never mutes)  */
/* ------------------------------------------------------------------------- */

static bool fu_get_request(uint8_t rhport, audio_control_request_t const *req)
{
    TU_VERIFY(req->bChannelNumber <= ua_card()->channels); /* esp-iot-solution #781 */
    if (req->bControlSelector == AUDIO_FU_CTRL_MUTE && req->bRequest == AUDIO_CS_REQ_CUR) {
        audio_control_cur_1_t m = {.bCur = s.mute[req->bChannelNumber]};
        return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &m, sizeof m);
    }
    if (req->bControlSelector == AUDIO_FU_CTRL_VOLUME) {
        if (req->bRequest == AUDIO_CS_REQ_RANGE) {
            audio_control_range_2_n_t(1) r = {.wNumSubRanges = tu_htole16(1)};
            r.subrange[0].bMin = (int16_t)tu_htole16(-VOLUME_CTRL_50_DB);
            r.subrange[0].bMax = (int16_t)tu_htole16(VOLUME_CTRL_0_DB);
            r.subrange[0].bRes = (int16_t)tu_htole16(256);
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &r,
                                                              sizeof r);
        }
        if (req->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_2_t v = {.bCur = (int16_t)tu_htole16(s.volume[req->bChannelNumber])};
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const *)req, &v,
                                                              sizeof v);
        }
    }
    return false;
}

static bool fu_set_request(audio_control_request_t const *req, uint8_t const *buf)
{
    TU_VERIFY(req->bRequest == AUDIO_CS_REQ_CUR);
    TU_VERIFY(req->bChannelNumber <= ua_card()->channels); /* esp-iot-solution #781 */
    if (req->bControlSelector == AUDIO_FU_CTRL_MUTE) {
        TU_VERIFY(req->wLength == sizeof(audio_control_cur_1_t));
        s.mute[req->bChannelNumber] = (int8_t)((audio_control_cur_1_t const *)buf)->bCur;
        return true;
    }
    if (req->bControlSelector == AUDIO_FU_CTRL_VOLUME) {
        TU_VERIFY(req->wLength == sizeof(audio_control_cur_2_t));
        s.volume[req->bChannelNumber] = ((audio_control_cur_2_t const *)buf)->bCur;
        return true;
    }
    return false;
}

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    audio_control_request_t const *req = (audio_control_request_t const *)p_request;
    if (req->bEntityID == UAC2_ENTITY_CLOCK) {
        return clock_get_request(rhport, req);
    }
    if (req->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT) {
        return fu_get_request(rhport, req);
    }
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *buf)
{
    (void)rhport;
    audio_control_request_t const *req = (audio_control_request_t const *)p_request;
    if (req->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT) {
        return fu_set_request(req, buf);
    }
    if (req->bEntityID == UAC2_ENTITY_CLOCK) {
        return clock_set_request(req, buf);
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Streaming interface                                                        */
/* ------------------------------------------------------------------------- */

static uint32_t hz_to_fb(double hz)
{
    /* 16.16 samples per data packet interval: per microframe on HS (8000/s), per 1 ms frame on FS, per
     * 1 ms on HS with one packet per 1 ms (Windows' range check, research section 7.4), per 250 us
     * (12.0) for the 16-channel card unless its bench switch asks for per microframe (section 7.6). */
    double per = 1000.0;
    if (tud_speed_get() == TUSB_SPEED_HIGH) {
        per = hs_slotted() ? 8000.0 / UA_HS_DATA_PERIOD : 8000.0;
#if CONFIG_HUB_USB_HS_FB_PER_MICROFRAME
        per = 8000.0;
#endif
    }
    return (uint32_t)llround(hz / per * 65536.0);
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    uint8_t itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    uint8_t alt = tu_u16_low(tu_le16toh(p_request->wValue));
    if (itf == ITF_NUM_AUDIO_STREAMING_SPK && alt != 0) {
        const ua_card_t *c = ua_card();
        portENTER_CRITICAL(&s_rx_lock);
        usb_rx_stats_init(&s_rx, (uint32_t)c->channels * UA_BYTES_PER_SAMPLE, tud_speed_get() == TUSB_SPEED_HIGH,
                          hs_slotted() ? UA_HS_DATA_PERIOD : 1u);
        s_lock.on = false;
        if (hs_slotted()) { /* TinyUSB has armed the OUT endpoint already (audiod_set_interface) */
            usb_iso_lock_start(&s_lock, USB_DWC_HS.dsts_reg.soffn, UA_HS_DATA_PERIOD, 16384u, out_ep_parity(&USB_DWC_HS));
        }
#if CONFIG_HUB_USB_GAP_FILL
        s_gap.on = false;
        if (hs_slotted()) {
            usb_gap_start(&s_gap, USB_DWC_HS.dsts_reg.soffn, UA_HS_DATA_PERIOD, 16384u);
        }
#endif
        memset(&s_slots, 0, sizeof s_slots);
        if (hs_slotted()) { /* 8 ms at most at once, as the tick (usb_gap_start()) */
            usb_slots_start(&s_slots, UA_HS_DATA_PERIOD, 16384u, 64u / UA_HS_DATA_PERIOD);
        }
        usb_rx_fn_start(&s_fn);
        s_rx_fn_peek = -1;
#if UA_BRIDGE
        usb_conceal_reset(&s_conceal);
#endif
        s_rx_opens++;
        portEXIT_CRITICAL(&s_rx_lock);
        tud_audio_n_fb_set(0, hz_to_fb(UA_SAMPLE_RATE));
        atomic_store(&s.fb_millihz, (unsigned)UA_SAMPLE_RATE * 1000u);
#if UA_CARD16
        atomic_store(&s.fifo_full, 0);
#endif
        atomic_store(&s.streaming, true);
        atomic_fetch_add(&s.stream_starts, 1);
        ESP_LOGI(TAG, "stream open (%u ch %s, %d Hz, %d bit)", (unsigned)c->channels, c->layout, UA_SAMPLE_RATE,
                 UA_RESOLUTION);
    }
    return true;
}

bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    uint8_t itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    uint8_t alt = tu_u16_low(tu_le16toh(p_request->wValue));
    if (itf == ITF_NUM_AUDIO_STREAMING_SPK && alt == 0) {
        atomic_store(&s.streaming, false);
        portENTER_CRITICAL(&s_rx_lock);
        s_lock.on = false;
#if CONFIG_HUB_USB_GAP_FILL
        s_gap.on = false;
#endif
        s_slots.on = false;
        portEXIT_CRITICAL(&s_rx_lock);
        ESP_LOGI(TAG, "stream closed - I2S continues with silence");
    }
    return true;
}

void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf, audio_feedback_params_t *feedback_param)
{
    (void)func_id;
    (void)alt_itf;
    /* Manual feedback (TinyUSB "option 3"): fw-p4-hub's audio task computes it from the FIFO level
     * seen by the I2S/APLL clock and calls usb_audio_set_feedback_hz(). */
    feedback_param->method = AUDIO_FEEDBACK_METHOD_DISABLED;
    feedback_param->sample_freq = UA_SAMPLE_RATE;
}

/* ------------------------------------------------------------------------- */
/* USB arrival counters (docs/research/usb_device_uac.md section 7.4)          */
/* ------------------------------------------------------------------------- */

#define DWC_GINTSTS_ISOOUTDROP (1u << 14) /* an iso OUT packet did not fit the RxFIFO */
#define DWC_GINTSTS_INCOMPIP   (1u << 21) /* device mode: an armed iso OUT endpoint got no packet */

/* TinyUSB's USB interrupt, right after it put an OUT packet into the FIFO and armed the endpoint
 * again. The (micro)frame number tells packets missing on the way from those the interrupt handled
 * late; the two GINTSTS flags are set by the controller whether or not they are enabled, and TinyUSB
 * 0.19 uses neither, so they are read and cleared here. */
bool tud_audio_rx_done_isr(uint8_t rhport, uint16_t n_bytes_received, uint8_t func_id, uint8_t ep_out,
                           uint8_t cur_alt_setting)
{
    (void)func_id;
    (void)ep_out;
    (void)cur_alt_setting;
    usb_dwc_dev_t *const dwc = rhport ? &USB_DWC_HS : &USB_DWC_FS;
    const uint32_t sof_read = dwc->dsts_reg.soffn;
    const uint32_t seen = dwc->gintsts_reg.val & (DWC_GINTSTS_ISOOUTDROP | DWC_GINTSTS_INCOMPIP);
    if (seen) {
        dwc->gintsts_reg.val = seen; /* write 1 to clear */
    }
    const uint32_t flags = ((seen & DWC_GINTSTS_ISOOUTDROP) ? USB_RX_FLAG_RXFIFO_DROP : 0u) |
                           ((seen & DWC_GINTSTS_INCOMPIP) ? USB_RX_FLAG_INCOMPLETE : 0u);
    const int64_t t = esp_timer_get_time();
    portENTER_CRITICAL_SAFE(&s_rx_lock);
    /* a number read before the last packet's is replaced by the hub clock's (usb_rx_stats.h): no 2.048 s step */
    const uint32_t sof = usb_rx_stats_packet(&s_rx, n_bytes_received, sof_read, t, flags);
    if (s_lock.on) {
        /* TinyUSB has just armed the next microframe's parity; the host's packets (every 1 ms or 250 us)
         * keep this one's. */
        out_ep_set_parity(dwc, usb_iso_lock_packet(&s_lock, sof));
    }
    /* this packet's receive (micro)frame: the exact slots without a packet before it (usb_rx_stats.h) */
    const int32_t fn = s_rx_fn_peek;
    s_rx_fn_peek = -1;
    const uint32_t owed = usb_rx_fn_packet(&s_fn, sof, fn, s_rx.sofs_per_packet, s_rx.sof_mod,
                                           64u / s_rx.sofs_per_packet);
#if CONFIG_HUB_USB_GAP_FILL
    if (s_gap.on) {
        usb_gap_packet(&s_gap, sof);
    }
    /* after usb_gap_packet(): the tick's fills up to now are in s_gap.fills, so nothing is filled twice */
    const uint32_t conceal = usb_slots_packet(&s_slots, sof, s_gap.fills);
#else
    (void)usb_slots_packet(&s_slots, sof, 0); /* counted only */
#endif
#if UA_BRIDGE
    usb_conceal_fifo_t f;
    if (fifo_view(&f)) {
        usb_conceal_packet(&s_conceal, &f, n_bytes_received, owed);
    }
#else
    (void)owed;
#endif
    portEXIT_CRITICAL_SAFE(&s_rx_lock);
#if CONFIG_HUB_USB_GAP_FILL
    if (conceal) {
        /* copies of this packet after it, the lost slots' length (the count stays sample-true); then, by default,
         * the packets since the hole moved up behind them and the hole bridged (usb_conceal.h) */
        const uint32_t appended = gap_fill(conceal);
#if UA_BRIDGE
        if (appended > 0) {
            const usb_conceal_fmt_t fmt = {.channels = ua_card()->channels,
                                           .sample_bytes = UA_BYTES_PER_SAMPLE,
                                           .slot_frames = s_rx.nominal_frames};
            portENTER_CRITICAL_SAFE(&s_rx_lock);
            if (fifo_view(&f)) {
                (void)usb_conceal_place(&s_conceal, &f, &fmt, appended);
            }
            portEXIT_CRITICAL_SAFE(&s_rx_lock);
        }
#else
        (void)appended;
#endif
    }
#endif
    return true;
}

#if CONFIG_HUB_USB_GAP_FILL
/* In the USB interrupt, with no packet pending: n copies of the last slot received (the nominal packet:
 * 48 frames, 12 for the 16-channel card) appended to TinyUSB's OUT FIFO, where the missing packets would
 * have gone. The FIFO
 * is a byte ring written only in this interrupt (the controller's packets go in at its write index
 * too, so a packet that comes later lands after the fill); the audio task reads at the other end. */
static uint32_t gap_fill(uint32_t n)
{
    tu_fifo_t *ff = tud_audio_n_get_ep_out_ff(0);
    const uint32_t bytes = s_rx.nominal_frames * s_rx.frame_bytes;
    if (ff == NULL || bytes > sizeof s_fill) {
        return 0;
    }
    uint32_t wr = ff->wr_idx;
    while (wr >= ff->depth) { /* tusb_fifo.c idx2ptr(): indices run over [0, 2 x depth) */
        wr -= ff->depth;
    }
    usb_ring_tail(ff->buffer, ff->depth, wr, s_fill, bytes);
    uint32_t i = 0;
    for (; i < n && tu_fifo_remaining(ff) >= bytes; i++) {
        tu_fifo_write_n(ff, s_fill, (uint16_t)bytes);
    }
    return i; /* slots appended */
}
#endif

#if UA_BRIDGE
/* TinyUSB's FIFO as usb_conceal.h sees it (the USB interrupt: the only writer). */
static bool fifo_view(usb_conceal_fifo_t *f)
{
    tu_fifo_t *ff = tud_audio_n_get_ep_out_ff(0);
    if (ff == NULL || ff->depth == 0) {
        return false;
    }
    uint32_t wr = ff->wr_idx;
    while (wr >= ff->depth) {
        wr -= ff->depth;
    }
    f->buf = ff->buffer;
    f->depth = ff->depth;
    f->wr_off = wr;
    f->count = tu_fifo_count(ff);
    return true;
}
#endif

#if UA_PATCH
/* The reader (the audio task, on core 0 like the USB interrupt), before it moves or reads TinyUSB's frames: the
 * holes the interrupt bridged get their waveform patch (usb_conceal.h). The patch is computed outside the lock
 * (floating point, 16 channels: about 0.1 ms for a 250 us hole, estimated; in flash, it runs only for a hole); the
 * job and the commit hold s_rx_lock for a few microseconds. Two holes a call at most; the next call takes the
 * rest (three a block). */
static void conceal_patch(void)
{
    if (s_cw == NULL || *(volatile uint32_t *)&s_conceal.n_pend == 0) {
        return; /* (only the interrupt adds holes: one it adds now waits for the next call) */
    }
    for (int i = 0; i < 2; i++) {
        usb_conceal_fifo_t f;
        usb_conceal_job_t job;
        portENTER_CRITICAL(&s_rx_lock);
        const bool ok = fifo_view(&f) && usb_conceal_job(&s_conceal, &f, &job);
        portEXIT_CRITICAL(&s_rx_lock);
        if (!ok) {
            return;
        }
        usb_conceal_synth(f.buf, f.depth, &job, s_cw);
        portENTER_CRITICAL(&s_rx_lock);
        if (fifo_view(&f)) {
            (void)usb_conceal_commit(&s_conceal, &f, &job, s_cw); /* refused: something moved, taken again */
        }
        portEXIT_CRITICAL(&s_rx_lock);
    }
}
#endif

/* The USB interrupt, allocated here instead of by TinyUSB (dwc2_esp32.h: ESP_INTR_FLAG_LOWMED = level 1): at
 * CONFIG_HUB_USB_INTR_LEVEL, and with each OUT packet's receive (micro)frame read first. The linker wraps usbd.c's
 * calls (CMakeLists.txt: --wrap=dcd_int_enable, --wrap=dcd_int_disable); the High-Speed port only (rhport 1 on the
 * P4), anything else goes to TinyUSB's own. */
#define DWC_GRXSTS_PKTSTS_OUT_DATA 2u /* GRXSTSR.PktSts: an OUT data packet (its FN: the receive (micro)frame) */
#if CONFIG_HUB_USB_INTR_LEVEL == 3
#define USB_INTR_FLAGS ESP_INTR_FLAG_LEVEL3
#elif CONFIG_HUB_USB_INTR_LEVEL == 2
#define USB_INTR_FLAGS ESP_INTR_FLAG_LEVEL2
#else
#define USB_INTR_FLAGS ESP_INTR_FLAG_LEVEL1
#endif
static intr_handle_t s_usb_ih;

/* TinyUSB's handler, after a look at the RxFIFO's top status entry (GRXSTSR, which does not pop it): an OUT data
 * packet of the audio endpoint leaves its FN for the packet's own handler (tud_audio_rx_done_isr(), at the transfer
 * complete that follows once TinyUSB has popped it; one packet at a time, TinyUSB arms one). */
static void usb_isr(void *arg)
{
    usb_dwc_dev_t *const dwc = &USB_DWC_HS;
    if (dwc->gintsts_reg.val & DWC_GINTSTS_RXFLVL) {
        usb_dwc_grxstsr_reg_t st;
        st.val = dwc->grxstsr_reg.val;
        if (st.chnum == UA_EP_OUT && st.pktsts == DWC_GRXSTS_PKTSTS_OUT_DATA) {
            s_rx_fn_peek = (int32_t)st.fn;
        }
    }
    dcd_int_handler((uint8_t)(uintptr_t)arg);
}

void __real_dcd_int_enable(uint8_t rhport);
void __real_dcd_int_disable(uint8_t rhport);
void __wrap_dcd_int_enable(uint8_t rhport);
void __wrap_dcd_int_disable(uint8_t rhport);

void __wrap_dcd_int_enable(uint8_t rhport)
{
    if (rhport == 1 && s_usb_ih == NULL) {
        /* on the calling core: TinyUSB's task, on CONFIG_HUB_USB_CORE (usb_task_start()) */
        const esp_err_t err = esp_intr_alloc(ETS_USB_OTG_INTR_SOURCE, USB_INTR_FLAGS, usb_isr,
                                             (void *)(uintptr_t)rhport, &s_usb_ih);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "USB interrupt: level %d on core %d (receive frames read)", CONFIG_HUB_USB_INTR_LEVEL,
                     (int)xPortGetCoreID());
            return;
        }
        s_usb_ih = NULL;
        ESP_LOGW(TAG, "USB interrupt at level %d: %s; TinyUSB's own instead (level 1, no receive frames)",
                 CONFIG_HUB_USB_INTR_LEVEL, esp_err_to_name(err));
    }
    __real_dcd_int_enable(rhport);
}

void __wrap_dcd_int_disable(uint8_t rhport)
{
    if (rhport == 1 && s_usb_ih != NULL) {
        esp_intr_free(s_usb_ih);
        s_usb_ih = NULL;
        return;
    }
    __real_dcd_int_disable(rhport);
}

/* TinyUSB 0.19 has no callback when a feedback packet is done, so the linker wraps the audio class's
 * transfer handler (CMakeLists.txt: --wrap=audiod_xfer_isr). SUCCESS = the host read the value; FAILED
 * = TinyUSB's retries for an unread one ran out (dcd_dwc2.c handle_incomplete_iso_in). Either way the
 * class arms the next packet with the latest tud_audio_n_fb_set() value. */
bool __real_audiod_xfer_isr(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes);
bool __wrap_audiod_xfer_isr(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes);
bool __wrap_audiod_xfer_isr(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes)
{
    if (ep_addr == UA_EP_FB) {
        portENTER_CRITICAL_SAFE(&s_rx_lock);
        usb_rx_stats_feedback(&s_rx, result == XFER_RESULT_SUCCESS);
        usb_iso_action_t act = USB_ISO_NONE;
        unsigned parity = 0;
        uint32_t fill = 0;
        if (s_lock.on) {
            const uint32_t sof = USB_DWC_HS.dsts_reg.soffn;
            const uint32_t ep = out_ep_state(&USB_DWC_HS);
            act = usb_iso_lock_tick(&s_lock, sof, ep);
            parity = s_lock.parity;
#if CONFIG_HUB_USB_GAP_FILL
            fill = usb_gap_tick(&s_gap, sof, (ep & USB_ISO_EP_BUSY) != 0);
#endif
        }
        portEXIT_CRITICAL_SAFE(&s_rx_lock);
#if CONFIG_HUB_USB_GAP_FILL
        if (fill) {
            gap_fill(fill);
        }
#else
        (void)fill;
#endif
        if (act == USB_ISO_FLIP) {
            out_ep_set_parity(&USB_DWC_HS, parity); /* the host's packet was dropped: the other parity */
        } else if (act == USB_ISO_REARM) {
            /* The endpoint is off with nothing pending: a new transfer, as audiod_rx_xfer_isr() starts
             * one (same FIFO and size), then the parity the host uses. */
            tu_fifo_t *ff = tud_audio_n_get_ep_out_ff(0);
            if (ff != NULL && dcd_edpt_xfer_fifo(rhport, UA_EP_OUT, ff,
                                                 (uint16_t)UA_EP_SZ_N(ua_card()->channels))) {
                out_ep_set_parity(&USB_DWC_HS, parity);
            }
        }
    }
    return __real_audiod_xfer_isr(rhport, ep_addr, result, xferred_bytes);
}

/* One line 1 s after a stream opens (the FIFO fell within 0.3 s on the kit), then every 5 s while it
 * runs, and one for the rest of the stream after it closes. Core 1, like the pattern report. */
static void rx_report_task(void *arg)
{
    (void)arg;
    unsigned seen_starts = atomic_load(&s.stream_starts);
    unsigned secs = 0;
    bool was_on = false;
    char line[1280]; /* 832 until 2026-10-27; + about 330: the hole bridge, its patch and the receive-frame tails */
    usb_iso_lock_t lock_prev = {0};
#if CONFIG_HUB_USB_GAP_FILL
    usb_gap_fill_t gap_prev = {0};
#endif
    usb_slots_t slots_prev = {0};
    usb_rx_fn_t fn_prev = {0};
#if UA_BRIDGE
    usb_conceal_t conceal_prev = {0};
#endif
    uint32_t opens_seen = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const bool on = atomic_load(&s.streaming);
        const unsigned starts = atomic_load(&s.stream_starts);
        if (starts != seen_starts) {
            seen_starts = starts;
            secs = 0; /* the counters' own reset: s_rx_opens below */
        }
        if (!on && !was_on) {
            continue;
        }
        was_on = on;
        secs++;
        if (on && secs != 1 && secs % 5 != 1) {
            continue;
        }
        usb_rx_stats_t w;
        usb_iso_lock_t lock_now;
#if CONFIG_HUB_USB_GAP_FILL
        usb_gap_fill_t gap_now;
#endif
        usb_slots_t slots_now;
        usb_rx_fn_t fn_now;
#if UA_BRIDGE
        usb_conceal_t conceal_now;
#endif
        uint32_t opens_now;
        portENTER_CRITICAL(&s_rx_lock);
        usb_rx_stats_take(&s_rx, &w);
        lock_now = s_lock;
#if CONFIG_HUB_USB_GAP_FILL
        gap_now = s_gap;
#endif
        slots_now = s_slots;
        fn_now = s_fn;
#if UA_BRIDGE
        conceal_now = s_conceal;
#endif
        opens_now = s_rx_opens;
        portEXIT_CRITICAL(&s_rx_lock);
        if (opens_now != opens_seen) {
            /* a stream opened since the last line (also between the check of stream_starts above and this
             * snapshot): its counters started from 0 */
            opens_seen = opens_now;
            memset(&lock_prev, 0, sizeof lock_prev);
#if CONFIG_HUB_USB_GAP_FILL
            memset(&gap_prev, 0, sizeof gap_prev);
#endif
            memset(&slots_prev, 0, sizeof slots_prev);
            memset(&fn_prev, 0, sizeof fn_prev);
#if UA_BRIDGE
            memset(&conceal_prev, 0, sizeof conceal_prev);
#endif
        }
        if (w.packets == 0 && w.fb_read == 0 && w.fb_unread == 0) {
            continue;
        }
        int len = usb_rx_stats_format(&w, atomic_load(&s.fb_millihz) / 1000.0, line, sizeof line);
        if (w.sofs_per_packet > 1u && len > 0 && (size_t)len < sizeof line) {
            len += usb_iso_lock_format(&lock_now, &lock_prev, line + len, sizeof line - (size_t)len);
        }
        lock_prev = lock_now;
#if CONFIG_HUB_USB_GAP_FILL
        if (w.sofs_per_packet > 1u && len > 0 && (size_t)len < sizeof line) {
            len += usb_gap_format(&gap_now, &gap_prev, line + len, sizeof line - (size_t)len);
        }
        gap_prev = gap_now;
#endif
        if (w.sofs_per_packet > 1u && len > 0 && (size_t)len < sizeof line) {
            len += usb_slots_format(&slots_now, &slots_prev, UA_GAP_FILL != 0, line + len,
                                    sizeof line - (size_t)len);
        }
        slots_prev = slots_now;
#if UA_BRIDGE
        if (len > 0 && (size_t)len < sizeof line) {
            len += usb_conceal_format(&conceal_now, &conceal_prev, line + len, sizeof line - (size_t)len);
        }
        conceal_prev = conceal_now;
#endif
        if (len > 0 && (size_t)len < sizeof line) {
            len += usb_rx_fn_format(&fn_now, &fn_prev, line + len, sizeof line - (size_t)len);
        }
        fn_prev = fn_now;
#if UA_CARD16
        /* The audio task found TinyUSB's 10.7 ms FIFO (or the usb16 ring) within one packet of full (since the
         * stream opened): a late read; at full the oldest audio is overwritten (the pattern check counts a jump). */
        if (len > 0 && (size_t)len < sizeof line) {
            snprintf(line + len, sizeof line - (size_t)len, "; FIFO near full %u (of %.1f ms%s)",
                     atomic_load(&s.fifo_full), (double)UA_SW_FIFO_FRAMES * 1000.0 / UA_SAMPLE_RATE,
                     UA_RING ? " + ring" : "");
        }
#endif
        ESP_LOGI(TAG, "%s%s", line, on ? "" : " (stream closed)");
    }
}

/* ------------------------------------------------------------------------- */
/* H4 pattern check (CONFIG_HUB_USB_PATTERN_CHECK, bench only)                */
/* ------------------------------------------------------------------------- */

#if CONFIG_HUB_USB_PATTERN_CHECK
/* Runs in the caller of usb_audio_read() (the audio task): no logging here. buf holds the USB data as it
 * came (the 16-channel card: 4-byte subslots, before usb_audio_read() narrows them for the hub). */
static void pattern_check(const void *buf, size_t bytes)
{
    unsigned starts = atomic_load(&s.stream_starts);
#if UA_CARD16
#define PAT_RESTART usb_pattern24_restart
#else
#define PAT_RESTART usb_pattern_restart
#endif
    if (atomic_exchange(&s.pat_restart, false) || starts != s.pat_starts) {
        s.pat_starts = starts;
        PAT_RESTART(&s.pat); /* a new stream or a flush: no continuity with the last frame */
    }
    const size_t frame = (size_t)ua_card()->channels * UA_BYTES_PER_SAMPLE;
#if UA_CARD16
    usb_pattern24_feed(&s.pat, (const int32_t *)buf, bytes / frame);
#else
    usb_pattern_feed(&s.pat, (const int16_t *)buf, bytes / frame);
#endif
    if (bytes % frame) {
        PAT_RESTART(&s.pat); /* callers read whole frames; if not, alignment is lost */
    }
#undef PAT_RESTART
    atomic_store_explicit(&s.pat_ok, s.pat.ok_frames, memory_order_relaxed);
    atomic_store_explicit(&s.pat_bad, s.pat.bad_frames, memory_order_relaxed);
    atomic_store_explicit(&s.pat_near, s.pat.near_frames, memory_order_relaxed);
    atomic_store_explicit(&s.pat_jumps, s.pat.jumps, memory_order_relaxed);
    atomic_store_explicit(&s.pat_silent, s.pat.silent_frames, memory_order_relaxed);
    atomic_store_explicit(&s.pat_mask, s.pat.bad_mask, memory_order_relaxed);
#if UA_CARD16
    atomic_store_explicit(&s.pat_trunc16, s.pat.trunc16_frames, memory_order_relaxed);
    atomic_store_explicit(&s.pat_padded, s.pat.padded_frames, memory_order_relaxed);
    for (unsigned c = 0; c < USB_PATTERN24_MAX_CH; c++) {
        atomic_store_explicit(&s.pat_bad_ch[c], s.pat.bad_ch[c], memory_order_relaxed);
    }
#endif
}

/* The main task's stack in bench builds (bench 2026-10-05: the 3584-byte main stack overran by 28 bytes in
 * hub_storage's start-up scan of the microSD; sdkconfig.d/p4-usb.defaults raised it): the bytes never used
 * since boot, from FreeRTOS's high-water mark (the stack's 0xa5 fill), so the margin reads the same on any
 * board. Logged when the start sequence reaches usb_audio_start() (after the microSD mount and its scan),
 * then whenever it shrinks (the front ends start after usb_audio). */
static void main_stack_log(const char *when)
{
    ESP_LOGI(TAG, "main task stack: %u of %d bytes never used %s (bench check)", (unsigned)s.main_free,
             CONFIG_ESP_MAIN_TASK_STACK_SIZE, when);
}

/* One line every 10 s on core 1 (docs/runbooks/p4-usb-h4.md reads it). */
static void pattern_report_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        const UBaseType_t main_free = uxTaskGetStackHighWaterMark(s.main_task);
        if (main_free < s.main_free) {
            s.main_free = main_free;
            main_stack_log("since boot");
        }
        unsigned ok = atomic_load_explicit(&s.pat_ok, memory_order_relaxed);
        unsigned bad = atomic_load_explicit(&s.pat_bad, memory_order_relaxed);
        unsigned jumps = atomic_load_explicit(&s.pat_jumps, memory_order_relaxed);
#if UA_CARD16
        /* Runbook section 17: 16 channels x 24 bits on the raw USB data. 16-bit = bad frames that look cut
         * to 16 bits; low byte = frames with padding bits set (expected 0); per channel when bad > 0. */
        char per_ch[16 * 11 + 40] = "";
        if (bad) {
            int len = snprintf(per_ch, sizeof per_ch, "; bad per USB channel 1-16:");
            for (unsigned c = 0; c < USB_PATTERN24_MAX_CH && len > 0 && (size_t)len < sizeof per_ch; c++) {
                len += snprintf(per_ch + len, sizeof per_ch - (size_t)len, " %u",
                                atomic_load_explicit(&s.pat_bad_ch[c], memory_order_relaxed));
            }
        }
        ESP_LOGI(TAG, "pattern24 %s: ok %u bad %u (near %u, 16-bit %u, channel mask 0x%04x) jumps %u silent %u "
                      "low byte %u%s",
                 bad || jumps ? "FAIL" : ok ? "pass" : "waiting", ok, bad,
                 atomic_load_explicit(&s.pat_near, memory_order_relaxed),
                 atomic_load_explicit(&s.pat_trunc16, memory_order_relaxed),
                 atomic_load_explicit(&s.pat_mask, memory_order_relaxed), jumps,
                 atomic_load_explicit(&s.pat_silent, memory_order_relaxed),
                 atomic_load_explicit(&s.pat_padded, memory_order_relaxed), per_ch);
#else
        /* mask bit c = USB channel c + 1; near = bad frames off by at most 2 LSB (scaling, dither) */
        ESP_LOGI(TAG, "pattern %s: ok %u bad %u (near %u, channel mask 0x%02x) jumps %u silent %u",
                 bad || jumps ? "FAIL" : ok ? "pass" : "waiting", ok, bad,
                 atomic_load_explicit(&s.pat_near, memory_order_relaxed),
                 atomic_load_explicit(&s.pat_mask, memory_order_relaxed), jumps,
                 atomic_load_explicit(&s.pat_silent, memory_order_relaxed));
#endif
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* Bring-up: one High-Speed card per build (H2 was dropped: ADR-0021)        */
/* ------------------------------------------------------------------------- */

static esp_err_t card_start(const ua_card_t *c);

typedef struct {
    SemaphoreHandle_t done;
    esp_err_t err;
} usb_task_start_t;

/* Starts the card on CONFIG_HUB_USB_CORE (the USB interrupt is allocated on the core that starts the
 * controller), then runs TinyUSB there. */
static void usb_task(void *arg)
{
    usb_task_start_t *start = arg;
    const esp_err_t err = card_start(ua_card());
    start->err = err;
    xSemaphoreGive(start->done); /* start is gone after this */
    if (err != ESP_OK) {
        vTaskDelete(NULL);
    }
    for (;;) {
        tud_task();
    }
}

static esp_err_t usb_task_start(void)
{
    StaticSemaphore_t done_buf;
    usb_task_start_t start = {.done = xSemaphoreCreateBinaryStatic(&done_buf), .err = ESP_FAIL};
    if (xTaskCreatePinnedToCore(usb_task, "tinyusb", 4096, &start, CONFIG_HUB_USB_TASK_PRIORITY, NULL,
                                CONFIG_HUB_USB_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(start.done, portMAX_DELAY);
    return start.err;
}

/* PHY and TinyUSB for card c on OTG 2.0 (USB-A port 1); the D+ pull-up appears at the end (dcd_init
 * connects). OTG 2.0 has only the UTMI PHY: asking for it directly avoids IDF's "Using UTMI PHY instead of
 * requested internal PHY" warning (p4-core, bench L1 entry 17). */
static esp_err_t card_start(const ua_card_t *c)
{
    const usb_phy_config_t phy = {
        .controller = USB_PHY_CTRL_OTG,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .target = USB_PHY_TARGET_UTMI,
        .otg_speed = USB_PHY_SPEED_HIGH,
    };
    esp_err_t err = usb_new_phy(&phy, &s.phy);
    if (err != ESP_OK) {
        s.phy = NULL;
        ESP_LOGE(TAG, "USB PHY init failed: %s", esp_err_to_name(err));
        return err;
    }
    const tusb_rhport_init_t dev = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_HIGH,
    };
    if (!tusb_rhport_init(c->rhport, &dev)) {
        ESP_LOGE(TAG, "TinyUSB init failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* The wire: TinyUSB's FIFO, and the 16-channel card's ring behind it         */
/* ------------------------------------------------------------------------- */

#if UA_RING
/* usb_ring.h: the show card's cushion (CONFIG_HUB_USB_CARD16_RING). Audio task only, like every reader below. */
static usb_ring_t s_ring;
static unsigned s_ring_starts; /* stream_starts the ring's content belongs to */

static uint32_t tusb_src(void *ctx, void *dst, uint32_t bytes)
{
    (void)ctx;
    return tud_audio_n_read(0, dst, (uint16_t)bytes);
}

#if CONFIG_HUB_USB_RING_DMA
/* CONFIG_HUB_USB_RING_DMA (core16, research usb_device_uac.md 7.9): the ring's moves as GDMA copies, which reach
 * PSRAM past the L2 cache both cores share. esp_async_memcpy writes back each copy's source, invalidates its
 * destination's cache lines and copies the destination's unaligned ends on the CPU. A move is planned
 * (usb_ring.h), its copies done and waited for, and only then committed: TinyUSB's FIFO is advanced, or the
 * frames handed over, after the bytes are there. */
#define RING_DMA_MIN   512u              /* smaller copies on the CPU (the driver needs two cache lines) */
#define RING_DMA_ALIGN 128u              /* the ring on the P4's largest cache line (L2, 128 B) */
#define RING_DMA_WAIT  pdMS_TO_TICKS(20)
static async_memcpy_handle_t s_dma;      /* NULL: the CPU copies */
static StaticSemaphore_t s_dma_sem_buf;
static SemaphoreHandle_t s_dma_sem;      /* one give per finished copy */

static bool dma_done(async_memcpy_handle_t mcp, async_memcpy_event_t *event, void *arg)
{
    (void)mcp;
    (void)event;
    (void)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_sem, &woken);
    return woken == pdTRUE;
}

/* The copies of one planned move, all done when this returns. */
static void ring_copies(const usb_ring_copy_t *c, int n)
{
    int queued = 0;
    for (int i = 0; i < n; i++) {
        if (s_dma != NULL && c[i].bytes >= RING_DMA_MIN &&
            esp_async_memcpy(s_dma, c[i].dst, (void *)c[i].src, c[i].bytes, dma_done, NULL) == ESP_OK) {
            queued++;
        } else {
            memcpy(c[i].dst, c[i].src, c[i].bytes);
        }
    }
    for (; queued > 0; queued--) {
        if (xSemaphoreTake(s_dma_sem, RING_DMA_WAIT) != pdTRUE) {
            /* Never expected: the CPU from now on, and this move again (the same bytes, so a late copy is harmless). */
            s_dma = NULL;
            for (int i = 0; i < n; i++) {
                memcpy(c[i].dst, c[i].src, c[i].bytes);
            }
            ESP_LOGE(TAG, "USB ring: a GDMA copy did not finish within 20 ms: CPU copies from now on");
            break;
        }
    }
}

/* At the start, with the ring allocated: the GDMA copies, or the CPU's if no channel is free. */
static void ring_dma_start(void *ring, size_t bytes)
{
    /* The zeroes calloc wrote sit in the cache as dirty lines: written back and dropped before any copy. */
    esp_err_t err = esp_cache_msync(ring, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    const size_t free0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (err == ESP_OK) {
        s_dma_sem = xSemaphoreCreateCountingStatic(USB_RING_COPIES_MAX, 0, &s_dma_sem_buf);
        async_memcpy_config_t cfg = ASYNC_MEMCPY_DEFAULT_CONFIG();
        cfg.backlog = USB_RING_COPIES_MAX;
        cfg.dma_burst_size = 64;
        err = esp_async_memcpy_install_gdma_axi(&cfg, &s_dma);
    }
    if (err != ESP_OK) {
        s_dma = NULL;
        ESP_LOGW(TAG, "USB ring: no GDMA copies (%s): the CPU moves it, through the L2 cache", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "USB ring: GDMA copies past the L2 cache (AXI, 64 B bursts); DMA-capable internal RAM %d bytes",
             (int)free0 - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
}

/* Up to max_frames of TinyUSB's frames into the ring (usb_ring_fill() with the GDMA). */
static void ring_fill(uint32_t max_frames)
{
    if (s_dma == NULL) {
        usb_ring_fill(&s_ring, max_frames, tusb_src, NULL);
        return;
    }
    tu_fifo_t *ff = tud_audio_n_get_ep_out_ff(0);
    if (ff == NULL) {
        return;
    }
    tu_fifo_buffer_info_t fi;
    tu_fifo_get_read_info(ff, &fi);
    usb_ring_copy_t c[USB_RING_COPIES_MAX];
    int n;
    const uint32_t frames =
        usb_ring_plan_fill(&s_ring, max_frames, fi.ptr_lin, fi.len_lin, fi.ptr_wrap, fi.len_wrap, c, &n);
    if (frames > 0) {
        ring_copies(c, n);
        tu_fifo_advance_read_pointer(ff, (uint16_t)(frames * UA_FRAME_BYTES));
        usb_ring_commit_fill(&s_ring, frames);
    }
}

/* Up to n frames out of the ring into dst (usb_ring_take() with the GDMA). */
static uint32_t ring_take(void *dst, uint32_t n)
{
    if (s_dma == NULL) {
        return usb_ring_take(&s_ring, dst, n);
    }
    usb_ring_copy_t c[USB_RING_COPIES_MAX];
    int k;
    const uint32_t frames = usb_ring_plan_take(&s_ring, dst, n, c, &k);
    ring_copies(c, k);
    usb_ring_commit_take(&s_ring, frames);
    return frames;
}
#else
static inline void ring_fill(uint32_t max_frames)
{
    usb_ring_fill(&s_ring, max_frames, tusb_src, NULL);
}

static inline uint32_t ring_take(void *dst, uint32_t n)
{
    return usb_ring_take(&s_ring, dst, n);
}
#endif
#endif

#if UA_CARD16
/* Whole wire frames waiting for the reader (TinyUSB's FIFO plus the ring); with the ring, TinyUSB's frames
 * are moved into it first, all but the newest UA_HOLD_FRAMES unless `all`. Counts "FIFO near full": TinyUSB's
 * FIFO within one packet of its 10.7 ms (a late reader: at full TinyUSB overwrites its oldest audio), or the ring
 * within one packet of full. */
static size_t wire_frames(bool all)
{
#if UA_PATCH
    conceal_patch(); /* before any of those frames move */
#endif
    const size_t raw = tud_audio_n_available(0);
    if (raw + UA_EP_SZ_OUT > UA_SW_FIFO_BYTES) {
        atomic_fetch_add(&s.fifo_full, 1);
    }
#if UA_RING
    if (s_ring.buf != NULL) {
        const unsigned starts = atomic_load(&s.stream_starts);
        if (starts != s_ring_starts) {
            /* A new stream: what the ring holds is the last stream's tail (TinyUSB cleared its own FIFO when
             * the host opened the stream; frames moved in between, under 1 ms, go too). */
            s_ring_starts = starts;
            usb_ring_clear(&s_ring);
        }
        uint32_t frames = (uint32_t)(raw / UA_FRAME_BYTES);
#if UA_BRIDGE
        if (!all) { /* the level the feedback sees (ring + FIFO) is the same either way */
            frames = frames > UA_HOLD_FRAMES ? frames - UA_HOLD_FRAMES : 0;
        }
#else
        (void)all;
#endif
        ring_fill(frames);
        if (usb_ring_space(&s_ring) < UA_EP_FRAMES_MAX) {
            atomic_fetch_add(&s.fifo_full, 1);
        }
        return usb_ring_frames(&s_ring) + tud_audio_n_available(0) / UA_FRAME_BYTES;
    }
#endif
    (void)all;
    return raw / UA_FRAME_BYTES;
}

/* Up to n raw wire frames (4-byte subslots as they came) into dst, oldest first; the pattern check sees
 * them here. Returns the frames read. */
static size_t wire_read(int32_t *dst, size_t n)
{
    size_t got = 0;
#if UA_RING
    if (s_ring.buf != NULL) {
        (void)wire_frames(false); /* TinyUSB's frames into the ring */
        got = ring_take(dst, (uint32_t)n);
        if (got < n) {
            (void)wire_frames(true); /* the ring was full while TinyUSB held more, or short by the newest 2 ms */
            got += ring_take(dst + got * UA_CHANNELS, (uint32_t)(n - got));
        }
    } else
#endif
    {
#if UA_PATCH
        conceal_patch();
#endif
        while (got < n) {
            const size_t k = n - got < UA_SW_FIFO_FRAMES ? n - got : UA_SW_FIFO_FRAMES;
            const size_t frames = tud_audio_n_read(0, dst + got * UA_CHANNELS, (uint16_t)(k * UA_FRAME_BYTES)) /
                                  UA_FRAME_BYTES;
            got += frames;
            if (frames < k) {
                break;
            }
        }
    }
#if CONFIG_HUB_USB_PATTERN_CHECK
    pattern_check(dst, got * UA_FRAME_BYTES);
#endif
    return got;
}
#endif

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

esp_err_t usb_audio_start(void)
{
    const ua_card_t *c = ua_card();
#if UA_RING
    /* 48 ms of 16 x 4 bytes in PSRAM (147 KB), taken once: the show card's cushion lives here. */
    if (s_ring.buf == NULL) {
#if CONFIG_HUB_USB_RING_DMA
        void *buf = heap_caps_aligned_calloc(RING_DMA_ALIGN, UA_RING_FRAMES, UA_FRAME_BYTES,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        void *buf = heap_caps_calloc(UA_RING_FRAMES, UA_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
        if (buf == NULL) {
            ESP_LOGE(TAG, "no PSRAM for the 16-channel card's %d ms ring (%u bytes): no USB sound card", UA_RING_MS,
                     (unsigned)(UA_RING_FRAMES * UA_FRAME_BYTES));
            return ESP_ERR_NO_MEM;
        }
        usb_ring_init(&s_ring, buf, UA_RING_FRAMES, UA_FRAME_BYTES);
#if CONFIG_HUB_USB_RING_DMA
        ring_dma_start(buf, (size_t)UA_RING_FRAMES * UA_FRAME_BYTES);
#endif
    }
#endif
#if UA_PATCH
    /* Before the interrupt can queue a hole. PSRAM only: without it the bridges stay (internal RAM is the
     * DMA-capable RAM the image is short of). */
    if (s_cw == NULL) {
        s_cw = heap_caps_malloc(sizeof *s_cw, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_cw != NULL) {
            ESP_LOGI(TAG, "lost USB slots: bridged by the USB interrupt, then a waveform patch by the reader "
                          "(%u bytes of PSRAM)", (unsigned)sizeof *s_cw);
        } else {
            ESP_LOGW(TAG, "lost USB slots: no PSRAM for the waveform patch (%u bytes): the bridge only",
                     (unsigned)sizeof *s_cw);
        }
    }
#endif
    esp_err_t err = usb_task_start(); /* card_start() in TinyUSB's task, on its core */
    if (err != ESP_OK) {
        return err;
    }
    /* The report task only formats and logs (no flash writes): its stack in PSRAM where the image allows it, 1 KB
     * more than in internal RAM (the 5 s line and the counters' snapshots grew with round 2). */
    BaseType_t made = pdFAIL;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    made = xTaskCreatePinnedToCoreWithCaps(rx_report_task, "usb_rx", 5120, NULL, 2, NULL, 1,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (made != pdPASS && xTaskCreatePinnedToCore(rx_report_task, "usb_rx", 4096, NULL, 2, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_HUB_USB_PATTERN_CHECK
#if UA_CARD16
    usb_pattern24_init(&s.pat, c->channels); /* before any stream can reach usb_audio_read() */
#else
    usb_pattern_init(&s.pat, c->channels); /* before any stream can reach usb_audio_read() */
#endif
    s.main_task = xTaskGetCurrentTaskHandle(); /* before the report task reads it */
    s.main_free = uxTaskGetStackHighWaterMark(s.main_task);
    main_stack_log("after the microSD start-up");
    if (xTaskCreatePinnedToCore(pattern_report_task, "usb_pattern", 3072, NULL, 2, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGW(TAG, "H4 pattern check on: bench build, not for a show");
#endif
    ESP_LOGI(TAG, "UAC2 speaker \"%s\" on %s: %u ch %s x %d bit @ %d Hz, VID:PID %04x:%04x rev %x.%02x", c->product,
             c->port, (unsigned)c->channels, c->layout, UA_RESOLUTION, UA_SAMPLE_RATE, CONFIG_HUB_USB_VID, c->pid,
             (unsigned)UA_BCD_DEVICE >> 8, (unsigned)UA_BCD_DEVICE & 0xFFu);
#if UA_CARD16
#if CONFIG_HUB_USB_HS_FB_PER_MICROFRAME
#define FB_UNIT "microframe (bench switch usb16fbuf)"
#else
#define FB_UNIT "packet"
#endif
#if UA_RING
#define CARD16_KIND "show-grade card (usb16; bench until it passes)"
#else
#define CARD16_KIND "ADR-0020 experiment card"
#endif
#if CONFIG_HUB_USB_GAP_FILL
#define CARD16_FILL "on (8 ms at most)"
#else
#define CARD16_FILL "off"
#endif
    char fifo[48];
    int n = snprintf(fifo, sizeof fifo, "FIFO %.1f ms", (double)UA_SW_FIFO_FRAMES * 1000.0 / UA_SAMPLE_RATE);
#if UA_RING
    snprintf(fifo + n, sizeof fifo - (size_t)n, " + ring %d ms (PSRAM)", UA_RING_MS);
#else
    (void)n;
#endif
    ESP_LOGW(TAG, CARD16_KIND ": packets every %u us (%u B at most), feedback in samples per " FB_UNIT "; the 32-bit "
                  "read hands over all %u channels x 24 bit, the 16-bit read USB 1-%u (the top 16 bits); %s, target "
                  "%d ms; concealment " CARD16_FILL,
             (unsigned)(UA_HS_DATA_PERIOD * 125u), (unsigned)UA_EP_SZ_OUT, (unsigned)UA_CHANNELS,
             (unsigned)UA_HUB_CHANNELS, fifo, CONFIG_HUB_USB_TARGET_MS);
#endif
    return ESP_OK;
}

uint8_t usb_audio_channels(void)
{
    return UA_HUB_CHANNELS; /* the 16-bit read's width; the 16-channel card carries 16 (usb_audio.h) */
}

uint8_t usb_audio_wire_channels(void)
{
    return ua_card()->channels;
}

uint8_t usb_audio_sample_bits(void)
{
    return UA_RESOLUTION;
}

const char *usb_audio_product(void)
{
    return ua_card()->product;
}

const char *usb_audio_port(void)
{
    return ua_card()->port;
}

bool usb_audio_card_decided(void)
{
    return true; /* one card per build since ADR-0021 (usb_audio.h) */
}

uint32_t usb_audio_sample_rate(void)
{
    return UA_SAMPLE_RATE;
}

size_t usb_audio_available(void)
{
#if UA_CARD16
    /* In the 16-bit read's frames (UA_HUB_CHANNELS x 16 bit), as usb_audio_read() hands them over. */
    return wire_frames(false) * (UA_HUB_CHANNELS * sizeof(int16_t));
#else
    return tud_audio_n_available(0);
#endif
}

size_t usb_audio_read(void *dst, size_t len)
{
#if UA_CARD16
    /* Raw frames 1 ms at a time: the pattern check sees all 16 channels x 24 bits, the hub gets USB 1-8 as
     * 16 bit. Whole frames only: TinyUSB's FIFO holds whole packets. */
    const size_t hub_frame = UA_HUB_CHANNELS * sizeof(int16_t);
    const size_t want = len / hub_frame;
    size_t done = 0;
    while (done < want) {
        const size_t k = want - done < WIRE_CHUNK_FRAMES ? want - done : WIRE_CHUNK_FRAMES;
        const size_t frames = wire_read(s_wire, k);
        usb_pcm_top16(s_wire, frames, UA_CHANNELS, (int16_t *)dst + done * UA_HUB_CHANNELS, UA_HUB_CHANNELS);
        done += frames;
        if (frames < k) {
            break;
        }
    }
    return done * hub_frame;
#else
    if (len > UINT16_MAX) {
        len = UINT16_MAX;
    }
#if UA_PATCH
    conceal_patch(); /* the read takes from the oldest frames, the holes are near the newest */
#endif
    size_t got = tud_audio_n_read(0, dst, (uint16_t)len);
#if CONFIG_HUB_USB_PATTERN_CHECK
    pattern_check(dst, got);
#endif
    return got;
#endif
}

size_t usb_audio_available_s32(void)
{
#if UA_CARD16
    return wire_frames(false) * UA_FRAME_BYTES;
#else
    return tud_audio_n_available(0) / UA_FRAME_BYTES * ((size_t)UA_CHANNELS * sizeof(int32_t));
#endif
}

size_t usb_audio_read_s32(void *dst, size_t len)
{
#if UA_CARD16
    const size_t frames = wire_read((int32_t *)dst, len / UA_FRAME_BYTES);
    usb_pcm_keep24((int32_t *)dst, frames * UA_CHANNELS); /* the declared 24 bits; padding cleared */
    return frames * UA_FRAME_BYTES;
#else
    /* The 16-bit card read into the front of dst, then widened in place (s16 << 16). */
    size_t frames = len / ((size_t)UA_CHANNELS * sizeof(int32_t));
    if (frames * UA_FRAME_BYTES > UINT16_MAX) {
        frames = UINT16_MAX / UA_FRAME_BYTES;
    }
    const size_t got = usb_audio_read(dst, frames * UA_FRAME_BYTES) / sizeof(int16_t);
    usb_pcm_widen16(dst, got);
    return got * sizeof(int32_t);
#endif
}

void usb_audio_flush(void)
{
    tud_audio_n_clear_ep_out_ff(0);
#if UA_BRIDGE
    /* after the clear (TinyUSB takes its own lock there): the packets' places and the queued holes are gone */
    portENTER_CRITICAL(&s_rx_lock);
    usb_conceal_flush(&s_conceal);
    portEXIT_CRITICAL(&s_rx_lock);
#endif
#if UA_RING
    usb_ring_clear(&s_ring);
#endif
#if CONFIG_HUB_USB_PATTERN_CHECK
    atomic_store(&s.pat_restart, true);
#endif
}

bool usb_audio_streaming(void)
{
    return atomic_load(&s.streaming);
}

void usb_audio_set_feedback_hz(double hz)
{
    if (!atomic_load(&s.streaming)) {
        return;
    }
    tud_audio_n_fb_set(0, hz_to_fb(hz));
    atomic_store(&s.fb_millihz, (unsigned)llround(hz * 1000.0));
}

void usb_audio_rx_totals(usb_audio_rx_totals_t *out)
{
    memset(out, 0, sizeof *out);
    out->slot_frames = (uint32_t)(UA_SAMPLE_RATE / 1000u);
    if (tud_speed_get() == TUSB_SPEED_HIGH) {
        out->slot_frames = (uint32_t)(UA_SAMPLE_RATE / 8000u) * (hs_slotted() ? UA_HS_DATA_PERIOD : 1u);
    }
    portENTER_CRITICAL(&s_rx_lock);
    out->stream_starts = s_rx_opens; /* = s.stream_starts, but moved with the counters' reset */
    out->missing = s_slots.missing;
    out->paused = s_slots.paused;
#if CONFIG_HUB_USB_GAP_FILL
    out->concealed = s_gap.fills + s_slots.filled; /* the tick's fills + the ones after the next packets */
#endif
    portEXIT_CRITICAL(&s_rx_lock);
}

void usb_audio_get_status(usb_audio_status_t *st)
{
    st->mounted = atomic_load(&s.mounted);
    st->streaming = atomic_load(&s.streaming);
    st->stream_starts = atomic_load(&s.stream_starts);
    st->fb_millihz = atomic_load(&s.fb_millihz);
    st->muted = s.mute[0] != 0;
    st->volume_db256 = s.volume[0];
}
