/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * dsp_util — small, allocation-free audio DSP building blocks shared by the P4 hub and the S31
 * transmitters. Single-precision float only (no double at runtime: the ESP32-S31/P4 FPUs are
 * single precision).
 *
 *   dsp_format.h    s16 / float / I2S 32-bit slot conversions, (de)interleave
 *   dsp_halfband.h  48 kHz -> 24 kHz half-band decimator (software reference for esp_asrc)
 *   dsp_meter.h     peak/RMS/peak-hold/clip meter and silence detector (P4 UI, study p.22)
 *   dsp_tone.h      sine, sync beep (latency measurement) and per-stream ID tones
 *   dsp_delay.h     multichannel delay line with click-free delay changes
 */
#pragma once

#include "dsp_format.h"
#include "dsp_halfband.h"
#include "dsp_meter.h"
#include "dsp_tone.h"
#include "dsp_delay.h"
