/*
 * SPDX-FileCopyrightText: 2020 Jerzy Kasenbreg
 * SPDX-FileCopyrightText: 2023-2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0 AND MIT
 */
/*
 * UAC2 speaker-only descriptor for fw-p4-hub.
 * Adapted from usb_device_uac 1.3.1 tusb_uac/uac_descriptors.h + uac_config.h
 * (MIT, Copyright (c) 2020 Jerzy Kasenbreg; Apache-2.0 parts (c) Espressif Systems).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#define UA_CHANNELS        CONFIG_HUB_USB_CHANNELS
#define UA_SAMPLE_RATE     48000
/* The 16-channel card of ADR-0020 (CONFIG_HUB_USB_CARD16): 24-bit samples in 4-byte subslots, MSB first
 * in the slot (the low byte is padding), a packet every 250 us. 3-byte subslots would be 624 B per packet;
 * docs/research/usb_device_uac.md section 7.6 says why the 4-byte ones are built. */
#if CONFIG_HUB_USB_CARD16
#define UA_CARD16           1
#define UA_BYTES_PER_SAMPLE 4
#define UA_RESOLUTION       24
#if UA_CHANNELS != 16
#error "HUB_USB_CARD16 needs CONFIG_HUB_USB_CHANNELS=16 (variant usb16x24)"
#endif
#else
#define UA_CARD16           0
#define UA_BYTES_PER_SAMPLE 2
#define UA_RESOLUTION       16
#endif
#define UA_FRAME_BYTES     (UA_CHANNELS * UA_BYTES_PER_SAMPLE)
/* The 16-bit read's width (usb_audio_channels(), usb_audio_read()): every channel of the card, except the
 * 16-channel card's, whose 16-bit read hands over USB 1-8 (the top 16 bits of each sample). All 16 channels
 * x 24 bits go through the 32-bit read (usb_audio_read_s32(), audio_hub's wide path, ADR-0020 point 2). */
#if UA_CARD16
#define UA_HUB_CHANNELS 8
#else
#define UA_HUB_CHANNELS UA_CHANNELS
#endif

/* Interfaces */
enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING_SPK,
    ITF_NUM_TOTAL
};

/* Endpoints: the audio OUT data endpoint and its explicit feedback IN endpoint */
#define UA_EP_OUT 0x01
#define UA_EP_FB  0x81

/* Entities (arbitrary IDs) */
#define UAC2_ENTITY_CLOCK               0x04
#define UAC2_ENTITY_SPK_INPUT_TERMINAL  0x01
#define UAC2_ENTITY_SPK_FEATURE_UNIT    0x02
#define UAC2_ENTITY_SPK_OUTPUT_TERMINAL 0x03

/* Channel layout advertised to the host. The stream carries the channels in bit order; UAC2 bits 0-17
 * equal the Windows SPEAKER_* / WAVEFORMATEXTENSIBLE dwChannelMask bits, so these are Windows' own
 * KSAUDIO_SPEAKER_QUAD (0x33) and KSAUDIO_SPEAKER_7POINT1_SURROUND (0x63F), and ffmpeg's "quad" and
 * "7.1". Why names and not 0 ("non-predefined"): docs/research/p4-usb-8ch.md. */
#define UA_CHCFG_2 (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT)
/* Quad (study p.5): USB 1..4 = FL FR BL BR = the mono versions INT, EL, AD, KIDS. */
#define UA_CHCFG_4 (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT | \
                    AUDIO_CHANNEL_CONFIG_BACK_LEFT | AUDIO_CHANNEL_CONFIG_BACK_RIGHT)
/* 7.1 (ADR-0009): USB 1..8 = FL FR FC LFE BL BR SL SR = the stereo pairs 1+2, 3+4, 5+6, 7+8. USB 3+4
 * are named centre and LFE, so nothing on the laptop may process them as such (exclusive mode). */
#define UA_CHCFG_8 (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT | \
                    AUDIO_CHANNEL_CONFIG_FRONT_CENTER | AUDIO_CHANNEL_CONFIG_LOW_FRQ_EFFECTS | \
                    AUDIO_CHANNEL_CONFIG_BACK_LEFT | AUDIO_CHANNEL_CONFIG_BACK_RIGHT | \
                    AUDIO_CHANNEL_CONFIG_SIDE_LEFT | AUDIO_CHANNEL_CONFIG_SIDE_RIGHT)
/* 7.1 wide, H4 macOS experiment only: FL FR FC LFE BL BR FLC FRC (0xFF, KSAUDIO_SPEAKER_7POINT1). */
#define UA_CHCFG_8W (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT | \
                     AUDIO_CHANNEL_CONFIG_FRONT_CENTER | AUDIO_CHANNEL_CONFIG_LOW_FRQ_EFFECTS | \
                     AUDIO_CHANNEL_CONFIG_BACK_LEFT | AUDIO_CHANNEL_CONFIG_BACK_RIGHT | \
                     AUDIO_CHANNEL_CONFIG_FRONT_LEFT_OF_CENTER | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT_OF_CENTER)
/* 16 channels, ADR-0020: the first 16 positions, FL FR FC LFE BL BR FLC FRC BC SL SR TC TFL TFC TFR TBL
 * (Windows' SPEAKER_* bits 0-15; mpv names them fl-fr-fc-lfe-bl-br-flc-frc-bc-sl-sr-tc-tfl-tfc-tfr-tbl).
 * Not 0 ("non-predefined"): usbaudio2.sys "corrects" such a mask and mpv falls back to stereo
 * (docs/research/integ-16ch.md section 1.4). No iChannelNames strings: UAC2 uses them for channels
 * outside the mask only, and there are none. */
#define UA_CHCFG_16 0x0000FFFFu

#define UA_CAT_(a, b) a##b
#define UA_CAT(a, b)  UA_CAT_(a, b)

#if UA_CHANNELS == 8 && defined(CONFIG_HUB_USB_LAYOUT_WIDE)
#define UA_CHANNEL_CONFIG UA_CHCFG_8W
#elif UA_CHANNELS == 2 || UA_CHANNELS == 4 || UA_CHANNELS == 8 || UA_CHANNELS == 16
#define UA_CHANNEL_CONFIG UA_CAT(UA_CHCFG_, UA_CHANNELS)
#endif

/* Feature unit: mute + volume on master and every channel. _n (2, 4, 8 or 16) must be a literal or a
 * macro that expands to one: it picks UA_FU_CTRLS_<n>. */
#define UA_FU_CTRL U32_TO_U8S_LE(AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | \
                                 AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS)
#define UA_FU_CTRLS_2 UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL
#define UA_FU_CTRLS_4 UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL
#define UA_FU_CTRLS_8 UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, \
                      UA_FU_CTRL, UA_FU_CTRL
#define UA_FU_CTRLS_16 UA_FU_CTRLS_8, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, UA_FU_CTRL, \
                       UA_FU_CTRL, UA_FU_CTRL
#if UA_CHANNELS != 2 && UA_CHANNELS != 4 && UA_CHANNELS != 8 && UA_CHANNELS != 16
#error "CONFIG_HUB_USB_CHANNELS must be 2, 4 or 8 (16 with HUB_USB_CARD16)"
#endif
#if UA_CHANNELS == 16 && !UA_CARD16
#error "16 channels only as the 24-bit card of HUB_USB_CARD16 (variant usb16x24)"
#endif
#define UA_FU_LEN_N(_n) (6 + ((_n) + 1) * 4)
#define UA_DESC_FEATURE_UNIT_N(_n, _unitid, _srcid, _stridx) \
    UA_FU_LEN_N(_n), TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_FEATURE_UNIT, _unitid, _srcid, \
    UA_CAT(UA_FU_CTRLS_, _n), _stridx

/* Endpoint size: 1 ms + 1 frame, so one descriptor serves Full-Speed (a packet per 1 ms frame) and
 * High-Speed (a packet per 125 us microframe: 6 frames nominal, 7 at most, oversized but legal).
 * 4 ch: 392 B, 8 ch: 784 B (<= 1023, the FS isochronous limit; checked in usb_descriptors.c).
 * On HS the host reserves this much bus time per microframe: 784 B is 13 % of the periodic budget.
 * The 16-channel card: 250 us + 1 frame = 13 frames x 64 B = 832 B (High Speed only, under 1024 B: no
 * high-bandwidth endpoint, which TinyUSB 0.19 lacks). */
#if UA_CARD16
#define UA_EP_FRAMES_MAX 13
#else
#define UA_EP_FRAMES_MAX (UA_SAMPLE_RATE / 1000 + 1)
#endif
#define UA_EP_SZ_N(_n) (UA_EP_FRAMES_MAX * (_n) * UA_BYTES_PER_SAMPLE)
#define UA_EP_SZ_OUT   UA_EP_SZ_N(UA_CHANNELS) /* the largest card of the build */

/* Feedback endpoint bInterval (High Speed): CONFIG_HUB_USB_HS_FB_INTERVAL (2^(n-1) microframes; 1 by
 * default). Data endpoint bInterval: 1 (a packet per 125 us microframe); 4 with CONFIG_HUB_USB_HS_PACKET_1MS
 * (a packet per 1 ms, research section 7.4); 2 for the 16-channel card (a packet per 250 us, section 7.6).
 * UA_HS_DATA_PERIOD = microframes per packet, 2^(bInterval-1). The Full-Speed H2 card (bInterval 1 for
 * both) ended with ADR-0021. */
#if UA_CARD16
#define UA_HS_DATA_INTERVAL 2
#elif defined(CONFIG_HUB_USB_HS_PACKET_1MS) && CONFIG_HUB_USB_HS_PACKET_1MS
#define UA_HS_DATA_INTERVAL 4
#else
#define UA_HS_DATA_INTERVAL 1
#endif
#define UA_HS_DATA_PERIOD (1u << (UA_HS_DATA_INTERVAL - 1))

/* TinyUSB's receive FIFO (tusb_config.h): 32 ms, but tu_fifo takes at most 32768 bytes, which is 10.7 ms
 * of the 16-channel card (512 frames). UA_SW_FIFO_FRAMES is its depth in frames. */
#if UA_FRAME_BYTES * (UA_SAMPLE_RATE / 1000) * 32 > 0x8000
#define UA_SW_FIFO_BYTES ((0x8000 / UA_FRAME_BYTES) * UA_FRAME_BYTES)
#else
#define UA_SW_FIFO_BYTES (UA_FRAME_BYTES * (UA_SAMPLE_RATE / 1000) * 32)
#endif
#define UA_SW_FIFO_FRAMES (UA_SW_FIFO_BYTES / UA_FRAME_BYTES)
/* The show-grade 16-channel card (CONFIG_HUB_USB_CARD16_RING, variant usb16): a ring of 48 ms in PSRAM
 * behind TinyUSB's FIFO holds the input cushion (usb_ring.h). */
#if CONFIG_HUB_USB_CARD16_RING
#define UA_RING        1
#define UA_RING_MS     48
#define UA_RING_FRAMES (UA_RING_MS * (UA_SAMPLE_RATE / 1000))
#else
#define UA_RING 0
#endif
#ifdef CONFIG_HUB_USB_HS_FB_INTERVAL
#define UA_HS_FB_INTERVAL CONFIG_HUB_USB_HS_FB_INTERVAL
#else
#define UA_HS_FB_INTERVAL 1 /* a build folder configured before the option existed */
#endif

/* DWC2 FIFO budget in 32-bit words, TinyUSB 0.19 dcd_dwc2.c dfifo_alloc() in slave mode: RX =
 * calc_device_grxfsiz() for the largest OUT packet on all endpoints, then EP0 IN and the feedback IN
 * from the top. When it does not fit, TinyUSB's audio class ignores the failure (issue 3983) and
 * every packet is dropped silently, so usb_descriptors.c refuses such a build (one check per card). */
#define UA_RX_WORDS_N(_n, _eps) (13 + 1 + 2 * ((UA_EP_SZ_N(_n) + 3) / 4 + 1) + 2 * (_eps))
#define UA_TX_WORDS             ((CFG_TUD_ENDPOINT0_SIZE + 3) / 4 + (4 + 3) / 4)
/* OTG 2.0, dwc2_esp32.h rhport 1: ep_fifo_size 4096 B, ep_count 16. 8 ch: 440 + 17 = 457 of 1024.
 * 16 ch x 24 bit (832 B): 13 + 1 + 2 x 209 + 32 = 464, + 17 = 481 of 1024: two whole packets fit in the
 * RxFIFO, so one can wait while the interrupt reads the other. */
#define UA_HS_FIFO_WORDS 1024
#define UA_HS_EP_COUNT   16
#define UA_HS_USED_WORDS_N(_n) (UA_RX_WORDS_N(_n, UA_HS_EP_COUNT) + UA_TX_WORDS)

/* The device release (bcdDevice) of every card. 2.00 since the cards' names changed from "Auracast Hub
 * ..." to "Inclusia Hub ..." (2026-10-04): Windows keeps a function's name from when it installed it,
 * and a new release changes the device's hardware IDs (USB\VID_303A&PID_8202&REV_0200), so Windows
 * installs the card again under the same instance (USB\VID_303A&PID_8202\0001: its settings and the
 * playback endpoint stay) and takes the new name (docs/research/usb_device_uac.md section 7.5). Raise
 * the major digit again with any later rename. */
#define UA_BCD_DEVICE 0x0200

/* The card this build offers (usb_descriptors.c): one per build, High Speed on OTG 2.0 = the kit's USB-A
 * port 1. The H2 Full-Speed card and the auto build's choice between the two ended with ADR-0021. */
typedef struct {
    uint8_t channels;
    uint8_t rhport;         /* TinyUSB root port: 1 = OTG 2.0 High Speed */
    uint16_t pid;
    uint16_t func_desc_len; /* the audio function's descriptor length (TinyUSB's FUNC_1_DESC_LEN) */
    const char *product;
    const char *layout;     /* for the log */
    const char *port;       /* the connector, for the log and the screen */
    const uint8_t *config_desc;
} ua_card_t;

const ua_card_t *ua_card(void);

#define UA_CS_AC_TOTAL_LEN_N(_n) \
    (TUD_AUDIO_DESC_CLK_SRC_LEN + UA_FU_LEN_N(_n) + TUD_AUDIO_DESC_INPUT_TERM_LEN + TUD_AUDIO_DESC_OUTPUT_TERM_LEN)

#define UA_DESC_LEN_N(_n) \
    (TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN + UA_CS_AC_TOTAL_LEN_N(_n) + \
     TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN + \
     TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN + \
     TUD_AUDIO_DESC_STD_AS_ISO_FB_EP_LEN)
#define UA_DESC_LEN UA_DESC_LEN_N(UA_CHANNELS) /* the largest card of the build */

/* The speaker for _n channels (2, 4, 8 or 16, see UA_FU_CTRLS_<n>) in the layout _chcfg (UA_CHCFG_*).
 * _stridx names the function: the IAD (iFunction), the control interface (iInterface) and both
 * terminals (iTerminal); _stridx + 1 names the streaming interface. usb_descriptors.c answers both with
 * the card's product string, because Windows names the playback device after the function, not after
 * iProduct: "Speakers (<name>)", "Speakers" from the output terminal's type (L1b, bench 2026-09-29;
 * docs/research/usb_device_uac.md section 7.3). _fbint = the feedback endpoint's bInterval
 * (UA_HS_FB_INTERVAL), _dataint the data endpoint's (UA_HS_DATA_INTERVAL). */
#define UA_SPEAKER_DESCRIPTOR_N(_itfnum, _stridx, _epout, _epfb, _n, _chcfg, _fbint, _dataint) \
    TUD_AUDIO_DESC_IAD(_itfnum, ITF_NUM_TOTAL, _stridx), \
    TUD_AUDIO_DESC_STD_AC(_itfnum, 0x00, _stridx), \
    TUD_AUDIO_DESC_CS_AC(0x0200, AUDIO_FUNC_DESKTOP_SPEAKER, UA_CS_AC_TOTAL_LEN_N(_n), AUDIO_CS_AS_INTERFACE_CTRL_LATENCY_POS), \
    TUD_AUDIO_DESC_CLK_SRC(UAC2_ENTITY_CLOCK, 3, 7, 0x00, 0x00), \
    TUD_AUDIO_DESC_INPUT_TERM(UAC2_ENTITY_SPK_INPUT_TERMINAL, AUDIO_TERM_TYPE_USB_STREAMING, 0x00, UAC2_ENTITY_CLOCK, \
                              _n, _chcfg, 0x00, (AUDIO_CTRL_R << AUDIO_IN_TERM_CTRL_CONNECTOR_POS), _stridx), \
    UA_DESC_FEATURE_UNIT_N(_n, UAC2_ENTITY_SPK_FEATURE_UNIT, UAC2_ENTITY_SPK_INPUT_TERMINAL, 0x00), \
    TUD_AUDIO_DESC_OUTPUT_TERM(UAC2_ENTITY_SPK_OUTPUT_TERMINAL, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER, 0x00, \
                               UAC2_ENTITY_SPK_FEATURE_UNIT, UAC2_ENTITY_CLOCK, 0x0000, _stridx), \
    TUD_AUDIO_DESC_STD_AS_INT((uint8_t)((_itfnum) + 1), 0x00, 0x00, (uint8_t)((_stridx) + 1)), \
    TUD_AUDIO_DESC_STD_AS_INT((uint8_t)((_itfnum) + 1), 0x01, 0x02, (uint8_t)((_stridx) + 1)), \
    TUD_AUDIO_DESC_CS_AS_INT(UAC2_ENTITY_SPK_INPUT_TERMINAL, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I, \
                             AUDIO_DATA_FORMAT_TYPE_I_PCM, _n, _chcfg, 0x00), \
    TUD_AUDIO_DESC_TYPE_I_FORMAT(UA_BYTES_PER_SAMPLE, UA_RESOLUTION), \
    TUD_AUDIO_DESC_STD_AS_ISO_EP(_epout, (TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS | TUSB_ISO_EP_ATT_DATA), \
                                 UA_EP_SZ_N(_n), _dataint), \
    TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE, \
                                AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 0x0001), \
    TUD_AUDIO_DESC_STD_AS_ISO_FB_EP(_epfb, 4, _fbint)

/* The build's one card, at High Speed */
#define UA_SPEAKER_DESCRIPTOR(_itfnum, _stridx, _epout, _epfb) \
    UA_SPEAKER_DESCRIPTOR_N(_itfnum, _stridx, _epout, _epfb, UA_CHANNELS, UA_CHANNEL_CONFIG, UA_HS_FB_INTERVAL, \
                            UA_HS_DATA_INTERVAL)
