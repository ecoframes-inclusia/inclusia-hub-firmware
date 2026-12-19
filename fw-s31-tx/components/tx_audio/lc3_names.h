/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * lc3_names - liblc3's global symbols under a prefix (tx_audio/liblc3, vendored unmodified; README.auracast.md).
 *
 * esp_audio_codec's LC3 is built from liblc3 too and defines some of the same global tables (lc3_mdct_win,
 * lc3_fft_twiddles_bf2, ...), so the two cannot be linked into one image under the same names. CMakeLists.txt
 * force-includes this file into every liblc3 source, and the files that call liblc3 include it before lc3.h, so the
 * whole library and its callers see the txlc3_ names. The list is every global symbol liblc3 1.1.3 defines (nm on
 * the host build); after an update of liblc3, regenerate it the same way (a new symbol left out links under its own
 * name and may clash again: the firmware link then fails, it cannot go unnoticed).
 */
#pragma once

#define lc3_ac_read_renorm txlc3_lc3_ac_read_renorm
#define lc3_ac_write_renorm txlc3_lc3_ac_write_renorm
#define lc3_attdet_run txlc3_lc3_attdet_run
#define lc3_band_lim txlc3_lc3_band_lim
#define lc3_bwdet_get_bw txlc3_lc3_bwdet_get_bw
#define lc3_bwdet_get_nbits txlc3_lc3_bwdet_get_nbits
#define lc3_bwdet_put_bw txlc3_lc3_bwdet_put_bw
#define lc3_bwdet_run txlc3_lc3_bwdet_run
#define lc3_check_bits txlc3_lc3_check_bits
#define lc3_decode txlc3_lc3_decode
#define lc3_decoder_size txlc3_lc3_decoder_size
#define lc3_delay_samples txlc3_lc3_delay_samples
#define lc3_encode txlc3_lc3_encode
#define lc3_encoder_disable_ltpf txlc3_lc3_encoder_disable_ltpf
#define lc3_encoder_size txlc3_lc3_encoder_size
#define lc3_energy_compute txlc3_lc3_energy_compute
#define lc3_fft_twiddles_bf2 txlc3_lc3_fft_twiddles_bf2
#define lc3_fft_twiddles_bf3 txlc3_lc3_fft_twiddles_bf3
#define lc3_flush_bits txlc3_lc3_flush_bits
#define lc3_frame_block_bytes txlc3_lc3_frame_block_bytes
#define lc3_frame_bytes txlc3_lc3_frame_bytes
#define lc3_frame_bytes_hr_lim txlc3_lc3_frame_bytes_hr_lim
#define lc3_frame_samples txlc3_lc3_frame_samples
#define lc3_get_bits_generic txlc3_lc3_get_bits_generic
#define lc3_get_bits_left txlc3_lc3_get_bits_left
#define lc3_hr_decoder_size txlc3_lc3_hr_decoder_size
#define lc3_hr_delay_samples txlc3_lc3_hr_delay_samples
#define lc3_hr_encoder_size txlc3_lc3_hr_encoder_size
#define lc3_hr_frame_block_bytes txlc3_lc3_hr_frame_block_bytes
#define lc3_hr_frame_bytes txlc3_lc3_hr_frame_bytes
#define lc3_hr_frame_samples txlc3_lc3_hr_frame_samples
#define lc3_hr_resolve_bitrate txlc3_lc3_hr_resolve_bitrate
#define lc3_hr_setup_decoder txlc3_lc3_hr_setup_decoder
#define lc3_hr_setup_encoder txlc3_lc3_hr_setup_encoder
#define lc3_ltpf_analyse txlc3_lc3_ltpf_analyse
#define lc3_ltpf_cden txlc3_lc3_ltpf_cden
#define lc3_ltpf_cnum txlc3_lc3_ltpf_cnum
#define lc3_ltpf_disable txlc3_lc3_ltpf_disable
#define lc3_ltpf_get_data txlc3_lc3_ltpf_get_data
#define lc3_ltpf_get_nbits txlc3_lc3_ltpf_get_nbits
#define lc3_ltpf_put_data txlc3_lc3_ltpf_put_data
#define lc3_ltpf_synthesize txlc3_lc3_ltpf_synthesize
#define lc3_mdct_forward txlc3_lc3_mdct_forward
#define lc3_mdct_inverse txlc3_lc3_mdct_inverse
#define lc3_mdct_rot txlc3_lc3_mdct_rot
#define lc3_mdct_win txlc3_lc3_mdct_win
#define lc3_ne_2m5 txlc3_lc3_ne_2m5
#define lc3_ns_2m5 txlc3_lc3_ns_2m5
#define lc3_ns_4m txlc3_lc3_ns_4m
#define lc3_num_bands txlc3_lc3_num_bands
#define lc3_plc_reset txlc3_lc3_plc_reset
#define lc3_plc_suspend txlc3_lc3_plc_suspend
#define lc3_plc_synthesize txlc3_lc3_plc_synthesize
#define lc3_put_bits_generic txlc3_lc3_put_bits_generic
#define lc3_resolve_bitrate txlc3_lc3_resolve_bitrate
#define lc3_setup_bits txlc3_lc3_setup_bits
#define lc3_setup_decoder txlc3_lc3_setup_decoder
#define lc3_setup_encoder txlc3_lc3_setup_encoder
#define lc3_sns_analyze txlc3_lc3_sns_analyze
#define lc3_sns_get_data txlc3_lc3_sns_get_data
#define lc3_sns_get_nbits txlc3_lc3_sns_get_nbits
#define lc3_sns_hfcb txlc3_lc3_sns_hfcb
#define lc3_sns_lfcb txlc3_lc3_sns_lfcb
#define lc3_sns_mpvq_offsets txlc3_lc3_sns_mpvq_offsets
#define lc3_sns_put_data txlc3_lc3_sns_put_data
#define lc3_sns_synthesize txlc3_lc3_sns_synthesize
#define lc3_sns_vq_gains txlc3_lc3_sns_vq_gains
#define lc3_spec_analyze txlc3_lc3_spec_analyze
#define lc3_spec_decode txlc3_lc3_spec_decode
#define lc3_spec_encode txlc3_lc3_spec_encode
#define lc3_spec_get_side txlc3_lc3_spec_get_side
#define lc3_spec_put_side txlc3_lc3_spec_put_side
#define lc3_spectrum_bits txlc3_lc3_spectrum_bits
#define lc3_spectrum_lookup txlc3_lc3_spectrum_lookup
#define lc3_spectrum_models txlc3_lc3_spectrum_models
#define lc3_tns_analyze txlc3_lc3_tns_analyze
#define lc3_tns_coeffs_bits txlc3_lc3_tns_coeffs_bits
#define lc3_tns_coeffs_models txlc3_lc3_tns_coeffs_models
#define lc3_tns_get_data txlc3_lc3_tns_get_data
#define lc3_tns_get_nbits txlc3_lc3_tns_get_nbits
#define lc3_tns_order_bits txlc3_lc3_tns_order_bits
#define lc3_tns_order_models txlc3_lc3_tns_order_models
#define lc3_tns_put_data txlc3_lc3_tns_put_data
#define lc3_tns_synthesize txlc3_lc3_tns_synthesize
