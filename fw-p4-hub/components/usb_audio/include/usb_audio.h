/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * usb_audio — the P4 as a USB Audio Class 2.0 sound card (speaker only, High-Speed on OTG 2.0 = the kit's
 * USB-A port 1, 48 kHz; 4 channels x 16 bit by default, 8 in the usb8 and usbauto builds:
 * CONFIG_HUB_USB_CHANNELS, usb_audio_channels()). One card per build: the H2 Full-Speed card (usbh2fs) and
 * usbauto's choice between it and the 8-channel card ended with ADR-0021 (usbauto is now the 8-channel card).
 * The usb16x24 and usb16 builds (CONFIG_HUB_USB_CARD16, ADR-0020, research section 7.6) offer one 16-channel
 * 24-bit card ("Inclusia Hub 16ch"). Its 32-bit read (usb_audio_read_s32()) hands over all 16 channels x 24
 * bits, the wide hub path's input (audio_hub, CONFIG_AUDIO_HUB_WIDE16); the 16-bit calls stay 8 channels
 * (usb_audio_channels() is 8 there, usb_audio_read() gives USB 1-8, the top 16 bits). usb16 is the
 * show-grade card: concealment and the 16 ms cushion, which lives in a ring behind TinyUSB's FIFO
 * (CONFIG_HUB_USB_CARD16_RING, usb_ring.h).
 *
 * Derived from Espressif's usb_device_uac 1.3.1 (Apache-2.0, esp-iot-solution 6a11ddd5) with the
 * changes recommended in docs/research/usb_device_uac.md:
 *   - named channel layouts instead of "non-predefined": quad (FL, FR, BL, BR = INT, EL, AD, KIDS),
 *     or 7.1 (FL FR FC LFE BL BR SL SR = the stereo pairs 1+2 .. 7+8; docs/research/p4-usb-8ch.md);
 *   - asynchronous feedback computed by us from the FIFO level *at the I2S (APLL) consumption
 *     point*, so the laptop follows the P4 audio clock (study p.6, "the board is the master clock");
 *   - no work in ISR context, no shared buffer: the audio task reads TinyUSB's FIFO directly;
 *   - bounds check on the host-supplied channel number (esp-iot-solution issue #781).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool mounted;
    bool streaming;          /* host selected the streaming alternate setting */
    uint32_t stream_starts;
    uint32_t fb_millihz;     /* feedback currently reported to the host, in mHz */
    bool muted;              /* host master mute (informational; audio is never muted by us) */
    int16_t volume_db256;    /* host master volume (informational) */
} usb_audio_status_t;

/** Bring up the USB PHY (High-Speed) and TinyUSB, create the USB task (usb16: and take the ring's PSRAM). */
esp_err_t usb_audio_start(void);

/** Channels of the 16-bit read (usb_audio_read()) and the sample rate: build-time values. The 16-channel
 *  card's 16-bit read is 8 channels (USB 1-8); its full width is usb_audio_wire_channels(). */
uint8_t usb_audio_channels(void);
uint32_t usb_audio_sample_rate(void);

/** The card's USB product name (what the laptop shows, e.g. "Inclusia Hub 8ch") and connector ("USB-A port
 *  1"; "H2" until ADR-0021). Static strings. */
const char *usb_audio_product(void);
const char *usb_audio_port(void);

/** Whether the card is fixed: always true since ADR-0021 (the usbauto build used to answer false until a
 *  host had talked to one of its two cards). Kept for its callers. */
bool usb_audio_card_decided(void);

/** Bytes of 16-bit PCM (frames of usb_audio_channels() x int16) waiting. */
size_t usb_audio_available(void);

/** Read up to len bytes (callers use whole frames). Returns bytes read. */
size_t usb_audio_read(void *dst, size_t len);

/* The 32-bit read (ADR-0020 point 2, p4-usb/show16; audio_hub's wide path compiles against it when this is
 * defined). Frames of usb_audio_wire_channels() x int32, each sample MSB-justified as the card's 4-byte
 * subslots carry it: a 24-bit sample in bits 31..8 with the padding byte cleared (the 16-channel card), a
 * 16-bit one in bits 31..16 (the other cards). The pattern check (usbcheck) sees the data as with
 * usb_audio_read(). Use one read or the other in a build, from one task (audio_hub's audio task): they share
 * the FIFO, and with the usb16 ring all of these calls and usb_audio_flush() run in that task only. */
#define USB_AUDIO_READ_S32 1

/** Channels on the wire: 16 for the 16-channel card, else usb_audio_channels(). */
uint8_t usb_audio_wire_channels(void);

/** Valid bits per sample on the wire: 24 for the 16-channel card, else 16. */
uint8_t usb_audio_sample_bits(void);

/** Bytes of whole 32-bit frames (usb_audio_wire_channels() x int32) waiting. */
size_t usb_audio_available_s32(void);

/** Read up to len bytes of whole 32-bit frames into dst. Returns the bytes read. */
size_t usb_audio_read_s32(void *dst, size_t len);

/** Drop everything buffered (e.g. to restart prefill). */
void usb_audio_flush(void);

bool usb_audio_streaming(void);

/** Report the device's consumption rate to the host (asynchronous feedback), in Hz. */
void usb_audio_set_feedback_hz(double hz);

void usb_audio_get_status(usb_audio_status_t *st);

/* The laptop's packet slots since the stream opened (2026-10-09, p4-audio/sample-true; audio_hub's 5 s "USB input"
 * line compiles against them when this is defined). A slot without a packet (the laptop left it empty, or the
 * endpoint missed the packet behind a late USB interrupt) takes its audio out of the film; a concealed one puts a
 * copy of the last slot in its place, so the film's timeline stays exact. Any task. */
#define USB_AUDIO_RX_TOTALS 1

typedef struct {
    uint32_t stream_starts; /* the stream the counts belong to (usb_audio_status_t.stream_starts) */
    uint32_t missing;       /* slots without a packet, confirmed (usb_slots.h): 0 without High-Speed slots */
    uint32_t concealed;     /* slots filled with a copy of the last one (the gap fill's tick + after the next packets);
                               0 without CONFIG_HUB_USB_GAP_FILL */
    uint32_t paused;        /* missing slots left to the FIFO: more than 8 ms at once */
    uint32_t slot_frames;   /* frames per slot at 48 kHz: 12 (250 us), 48 (1 ms) */
} usb_audio_rx_totals_t;

void usb_audio_rx_totals(usb_audio_rx_totals_t *out);

#ifdef __cplusplus
}
#endif
