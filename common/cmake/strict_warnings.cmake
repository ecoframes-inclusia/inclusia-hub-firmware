# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# Project warning policy for our own components (study p.31: "compiler warnings count as errors").
# Third-party and managed components are not affected.
# (-Wundef is used for the host tests only: ESP-IDF's own headers test undefined macros.)
function(auracast_strict_warnings target)
    target_compile_options(${target} PRIVATE -Werror -Wall -Wextra -Wshadow -Wpointer-arith
                                             -Wno-unused-parameter -Wno-missing-field-initializers)
endfunction()
