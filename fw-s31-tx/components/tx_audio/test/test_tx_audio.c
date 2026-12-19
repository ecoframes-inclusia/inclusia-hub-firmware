/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host test runner of tx_audio: the pure parts of the S31 bench image (tx_tdm_check, tx_bench_util, tx_clip) and
 * of the TDM show input (tx_tdmin_util, liblc3). The audio paths themselves (tx_audio.c, tx_bench.c, tx_tdmin.c)
 * need ESP-IDF and are not compiled on the host.
 */
#include "unity.h"

void run_tdm_check_tests(void);
void run_bench_util_tests(void);
void run_clip_tests(void);
void run_tdmin_tests(void);

void run_tx_audio_tests(void);
void run_tx_audio_tests(void)
{
    run_tdm_check_tests();
    run_bench_util_tests();
    run_clip_tests();
    run_tdmin_tests();
}
