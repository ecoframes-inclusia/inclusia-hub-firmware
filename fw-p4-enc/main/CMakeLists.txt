# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "main.c" "encoder.c" "enccap.c" "enccap_signal.c"
                       LDFRAGMENTS "linker.lf"
                       PRIV_REQUIRES enc_link enc_frame console esp_driver_gpio esp_driver_spi esp_hw_support esp_psram esp_rom
                                     esp_timer heap freertos log)
# espressif/esp_audio_codec (Opus) comes from idf_component.yml.
