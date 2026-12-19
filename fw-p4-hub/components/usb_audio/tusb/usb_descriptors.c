/*
 * SPDX-FileCopyrightText: 2019 Ha Thach (tinyusb.org)
 * SPDX-FileCopyrightText: 2020 Jerzy Kasenbreg
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0 AND MIT
 */
/*
 * USB descriptors for fw-p4-hub. Adapted from usb_device_uac 1.3.1 tusb/usb_descriptors.c
 * (MIT, Copyright (c) 2019 Ha Thach (tinyusb.org), Copyright (c) 2020 Jerzy Kasenbreg).
 */
#include <string.h>

#include "sdkconfig.h"
#include "tusb.h"
#include "usb_audio_desc.h"

#define EPNUM_AUDIO_OUT UA_EP_OUT
#define EPNUM_AUDIO_FB  UA_EP_FB

/* Sizes TinyUSB does not check until enumeration or tud_init (docs/research/p4-usb-8ch.md). */
_Static_assert(UA_EP_SZ_OUT <= 1023, "audio OUT packet above the Full-Speed isochronous limit");
_Static_assert(UA_EP_SZ_OUT % UA_FRAME_BYTES == 0, "Windows refused a size that is not whole frames (Code 10, usb_device_uac 1.2.3)");
_Static_assert(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ <= 0x8000, "tu_fifo_config() refuses a depth above 32768");
/* audio_hub holds the input at the target after each 5 ms block's read, so before a read it holds the target
 * plus a block; 1 ms more for a late read. The 16-channel card's FIFO is 10.7 ms: a target of 4 ms at most
 * (a full FIFO overwrites its oldest audio: the pattern check counts the jump), unless the ring behind it
 * holds the input (usb16: 48 ms, room for the target, a block and audio_hub's catch-up trim two blocks
 * above the target). */
#if UA_RING
#if !UA_CARD16
#error "HUB_USB_CARD16_RING is the 16-channel card's"
#endif
_Static_assert((CONFIG_HUB_USB_TARGET_MS + 5 + 10 + 1) * (UA_SAMPLE_RATE / 1000) <= UA_RING_FRAMES,
               "CONFIG_HUB_USB_TARGET_MS too high for the 16-channel card's ring");
#else
_Static_assert((CONFIG_HUB_USB_TARGET_MS + 5 + 1) * (UA_SAMPLE_RATE / 1000) <= UA_SW_FIFO_FRAMES,
               "CONFIG_HUB_USB_TARGET_MS too high for TinyUSB's FIFO (16-channel card: 4 ms at most, or the ring)");
#endif
/* The DWC2 FIFO (usb_audio_desc.h): a card that does not fit would enumerate and then drop every packet. */
_Static_assert(UA_HS_USED_WORDS_N(UA_CHANNELS) <= UA_HS_FIFO_WORDS, "the OUT packet does not fit the OTG 2.0 FIFO");

/* One PID per channel layout (Kconfig HUB_USB_PID): Windows keeps a card's settings per VID:PID, so a
 * stale sdkconfig must not give the 8-channel card the 4-channel card's identity, or the reverse. */
#if UA_CARD16
#define UA_LAYOUT_PID 0x8206
#elif defined(CONFIG_HUB_USB_LAYOUT_WIDE)
#define UA_LAYOUT_PID 0x8204
#elif UA_CHANNELS == 8
#define UA_LAYOUT_PID 0x8202
#elif UA_CHANNELS == 2
#define UA_LAYOUT_PID 0x8203
#else
#define UA_LAYOUT_PID 0x8201
#endif
#if CONFIG_HUB_USB_PID >= 0x8201 && CONFIG_HUB_USB_PID <= 0x8206 && CONFIG_HUB_USB_PID != UA_LAYOUT_PID
#error "CONFIG_HUB_USB_PID is another channel layout's PID (stale sdkconfig?): see Kconfig HUB_USB_PID"
#endif

/* ------------------------------------------------------------------------- */
/* The cards                                                                  */
/* ------------------------------------------------------------------------- */

#define CONFIG_TOTAL_LEN_N(_n) (TUD_CONFIG_DESC_LEN + UA_DESC_LEN_N(_n))

static const uint8_t s_desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN_N(UA_CHANNELS), 0x00, 100),
    UA_SPEAKER_DESCRIPTOR(ITF_NUM_AUDIO_CONTROL, 4, EPNUM_AUDIO_OUT, EPNUM_AUDIO_FB),
};
#if UA_CARD16
#if UA_RING
#define UA_LAYOUT_NAME "16 positions (FL FR FC LFE BL BR FLC FRC BC SL SR TC TFL TFC TFR TBL)"
#else
#define UA_LAYOUT_NAME "16 positions (FL FR FC LFE BL BR FLC FRC BC SL SR TC TFL TFC TFR TBL), ADR-0020 experiment"
#endif
#elif UA_CHANNELS == 8 && defined(CONFIG_HUB_USB_LAYOUT_WIDE)
#define UA_LAYOUT_NAME "7.1 wide (FL FR FC LFE BL BR FLC FRC), H4 experiment"
#elif UA_CHANNELS == 8
#define UA_LAYOUT_NAME "7.1 (FL FR FC LFE BL BR SL SR)"
#elif UA_CHANNELS == 4
#define UA_LAYOUT_NAME "quad (FL FR BL BR)"
#else
#define UA_LAYOUT_NAME "stereo"
#endif
static const ua_card_t s_card0 = {
    .channels = UA_CHANNELS,
    .rhport = 1,
    .pid = CONFIG_HUB_USB_PID,
    .func_desc_len = UA_DESC_LEN,
    .product = CONFIG_HUB_USB_CARD_NAME,
    .layout = UA_LAYOUT_NAME,
    .port = "USB-A port 1",
    .config_desc = s_desc_configuration,
};
static const ua_card_t *const s_card = &s_card0;

const ua_card_t *ua_card(void)
{
    return s_card;
}

/* ------------------------------------------------------------------------- */
/* TinyUSB descriptor callbacks                                               */
/* ------------------------------------------------------------------------- */


static const tusb_desc_device_t s_desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = CONFIG_HUB_USB_VID,
    .idProduct = CONFIG_HUB_USB_PID,
    .bcdDevice = UA_BCD_DEVICE,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&s_desc_device;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return s_card->config_desc;
}

/* Windows 10 names the playback device "Speakers (<audio function's string>)": the function's device
 * (MI_00) takes the IAD's / control interface's string, and usbaudio2.sys names the endpoint after the
 * output terminal's type, not its iTerminal. So every string of the audio function is the card's
 * product name ("Speakers (Inclusia Hub 8ch)"; the show runner finds the card by its USB ID first),
 * not a fixed "Auracast hub" (L1b, bench 2026-09-29; docs/research/usb_device_uac.md section 7.3). */
#define STR_CARD_NAME NULL
static const char *const s_strings[] = {
    (const char[]){0x09, 0x04}, /* 0: English (0x0409) */
    CONFIG_HUB_USB_VENDOR_NAME,  /* 1 */
    STR_CARD_NAME,               /* 2: product */
    CONFIG_HUB_USB_SERIAL,       /* 3 */
    STR_CARD_NAME,               /* 4: audio function (IAD), control interface, both terminals */
    STR_CARD_NAME,               /* 5: streaming interface */
};

static uint16_t s_desc_str[33];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    uint8_t n;
    if (index == 0) {
        memcpy(&s_desc_str[1], s_strings[0], 2);
        n = 1;
    } else {
        if (index >= sizeof(s_strings) / sizeof(s_strings[0])) {
            return NULL;
        }
        const char *str = s_strings[index] == STR_CARD_NAME ? s_card->product : s_strings[index];
        size_t len = strlen(str);
        n = (uint8_t)(len > 32 ? 32 : len);
        for (uint8_t i = 0; i < n; i++) {
            s_desc_str[1 + i] = (uint8_t)str[i];
        }
    }
    s_desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return s_desc_str;
}
