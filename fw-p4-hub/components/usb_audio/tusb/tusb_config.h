/*
 * SPDX-FileCopyrightText: 2020 Jerzy Kasenbreg
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0 AND MIT
 */
/*
 * TinyUSB configuration for fw-p4-hub (UAC2 speaker, High-Speed on the P4's OTG 2.0 port; 16 channels x
 * 24 bit in the usb16x24 and usb16 builds). The H2 Full-Speed card ended with ADR-0021.
 * Adapted from usb_device_uac 1.3.1 tusb/tusb_config.h (MIT, (c) 2020 Jerzy Kasenbreg).
 */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#include "sdkconfig.h"
#include "usb_audio_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* P4: RHPORT1 = OTG 2.0 High-Speed controller with the UTMI PHY (dwc2_esp32.h). */
#define CFG_TUSB_RHPORT1_MODE (OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED)

#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif
#define CFG_TUSB_OS          OPT_OS_FREERTOS
#define CFG_TUSB_OS_INC_PATH freertos/
#define CFG_TUSB_DEBUG       0
#define CFG_TUD_ENABLED      1
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN   __attribute__((aligned(4)))
#define CFG_TUD_ENDPOINT0_SIZE 64

/* ---- Audio class: one function, speaker only ---- */
#define CFG_TUD_AUDIO                      1
#define CFG_TUD_AUDIO_FUNC_1_DESC_LEN      UA_DESC_LEN
#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT      1
#define CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ   64
#define CFG_TUD_AUDIO_FUNC_1_N_FORMATS     1
#define CFG_TUD_AUDIO_FUNC_1_MAX_SAMPLE_RATE UA_SAMPLE_RATE
#define CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX UA_CHANNELS
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_1_N_BYTES_PER_SAMPLE_RX UA_BYTES_PER_SAMPLE
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_1_RESOLUTION_RX UA_RESOLUTION

#define CFG_TUD_AUDIO_ENABLE_EP_OUT            1
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX     UA_EP_SZ_OUT
/* Receive FIFO = the P4's USB audio buffer (the usb16 build has its ring behind it): 32 ms. The audio task
 * drains it at the I2S (APLL) rate and steers the host with the feedback value to keep it at CONFIG_HUB_USB_TARGET_MS.
 * 4 ch: 12 288 B, 8 ch: 24 576 B of internal RAM (tu_fifo allows at most 32 768; checked in
 * usb_descriptors.c). The depth in ms does not change with the channel count. The 16-channel 24-bit card
 * (64 B per frame) gets the 32 768 B maximum = 10.7 ms (UA_SW_FIFO_BYTES), hence its target of at most 4 ms
 * (usb_descriptors.c), unless the ring behind it holds the input (usb16, usb_ring.h). */
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ  UA_SW_FIFO_BYTES

/* Asynchronous feedback endpoint; the value is set manually (tud_audio_n_fb_set) in 16.16 format,
 * which Windows' UAC2 driver requires for all USB 2.0 devices (audio_device.h). */
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP 1

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_CONFIG_H_ */
