# liblc3 (vendored, unmodified)

Google's LC3 codec library, used by tx_audio's TDM show input (`CONFIG_AURACAST_TX_TDM_IN`) for the LC3 encoders
that run on **core 0** of the ESP32-S31 (`CONFIG_AURACAST_TX_TDM_CORE0_ENCODERS`) and, as a bench option, on core 1
(`CONFIG_AURACAST_TX_TDM_LIBLC3_ALL`).

Why a second LC3 encoder: esp_audio_codec's LC3 uses PIE instructions in both of its S31 libraries, and ESP-IDF moves
any task that executes a PIE instruction on core 0 to core 1 (the S31 has the PIE on core 1 only; ESP-IDF
`portasm.S` `rtos_pie_used_cpu0`, `test_pie_in_task.c`). liblc3 is plain C with float arithmetic (core 0 has an
FPU), so its encoders stay on core 0 (docs/research/s31-audio-tdmin.md).

| | |
|---|---|
| Upstream | https://github.com/google/liblc3 |
| Version | 1.1.3, commit `8e1e722cda8dbdcc4b3cb9ba559d11c236c33d07` (2026-09-09, "Merge pull request #88") |
| Taken from | a read-only reference clone of the upstream repository, exported from its git objects (`git archive`), 2026-10-24 |
| Licence | Apache-2.0 (`LICENSE`), the firmware's own licence (ADR-0033) |
| Files | `src/*.c`, `src/*.h`, `include/lc3.h`, `include/lc3_private.h`, `LICENSE`; nothing else (no tools, tests, Python, C++ header) |
| Changes | none. tx_audio/CMakeLists.txt compiles these files with `-ffast-math` (as upstream's makefile and meson do), with `-Wno-shadow -Wno-undef` (upstream's `bits.c` shadows a parameter; its ARM/NEON headers test undefined ARM macros), so they build without warnings under the project's strict flags, and with `-include ../lc3_names.h`, which renames every global symbol to `txlc3_*`: esp_audio_codec's LC3 is built from liblc3 and defines some of the same tables (first firmware link: `lc3_mdct_win` and three more defined twice) |

To update: export the new commit the same way (`git -C <clone> -c safe.directory=* archive --format=tar <commit>`),
replace the files listed above, regenerate `../lc3_names.h` from `nm` of the host library (every defined `lc3_*` symbol), update this table, and run the host tests (`test/test_tx_tdmin.c` encodes and decodes
with this copy).
