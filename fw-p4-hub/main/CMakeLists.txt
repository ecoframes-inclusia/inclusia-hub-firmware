# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES nvs_flash hub_app hub_logtap)
