# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "board.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio log)
