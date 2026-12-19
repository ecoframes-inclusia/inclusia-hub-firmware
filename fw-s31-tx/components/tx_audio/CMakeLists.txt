# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# liblc3 (vendored, unmodified: liblc3/README.auracast.md): the LC3 encoders of the TDM show input on core 0
# (esp_audio_codec's LC3 uses the PIE, which the S31 has on core 1 only). Built as upstream builds it (-ffast-math);
# -Wno-shadow / -Wno-undef because upstream's bits.c shadows a parameter and its ARM/NEON headers test undefined ARM
# macros, so these files compile without warnings under the project's strict flags. lc3_names.h (force-included)
# renames liblc3's global symbols to txlc3_*: esp_audio_codec's LC3 is built from liblc3 and defines some of the same.
set(liblc3_srcs liblc3/src/attdet.c liblc3/src/bits.c liblc3/src/bwdet.c liblc3/src/energy.c liblc3/src/lc3.c
                liblc3/src/ltpf.c liblc3/src/mdct.c liblc3/src/plc.c liblc3/src/sns.c liblc3/src/spec.c
                liblc3/src/tables.c liblc3/src/tns.c)
set(liblc3_flags -ffast-math -Wno-shadow -Wno-undef -include ${CMAKE_CURRENT_LIST_DIR}/lc3_names.h)

if(ESP_PLATFORM)
    # tx_bench.c, tx_tdm_check.c and tx_bench_util.c are the bench image (CONFIG_AURACAST_TX_BENCH, off by
    # default; docs/runbooks/s31-audio-tdm24-bench.md); tx_tdmin.c, tx_tdmin_util.c and liblc3 the TDM show input
    # (CONFIG_AURACAST_TX_TDM_IN, off by default; docs/runbooks/s31-audio-tdmin.md). They compile in every build so
    # the code cannot rot, and are linked only into the builds that use them.
    idf_component_register(SRCS "tx_audio.c" "tx_bench.c" "tx_tdm_check.c" "tx_bench_util.c" "tx_clip.c"
                                "tx_tdmin.c" "tx_tdmin_util.c" ${liblc3_srcs}
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "liblc3/include"
                           LDFRAGMENTS "linker.lf"
                           PRIV_REQUIRES esp_driver_i2s esp_driver_uart esp_timer freertos log
                                         esp_partition audio_ring drift dsp_util broadcast link_proto)
    # esp_audio_codec and esp_asrc come from idf_component.yml (added automatically).
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
    set_source_files_properties(${liblc3_srcs} PROPERTIES COMPILE_OPTIONS "${liblc3_flags}")
    # Clip source (CONFIG_AURACAST_TX_BENCH_CLIP, bench only): the clip made by clip/make_clip.py is copied
    # into the build folder, so a hand-off folder carries it, and flashed to the "clip" partition
    # (clip/partitions_clip.csv) with the app: flash.ps1 -FromDir writes it from flasher_args.json.
    # Deferred to the end of the project's configure step, when the flash target and the partition table
    # exist whatever the component order (not in the early requirements pass, which runs in script mode).
    if(CONFIG_AURACAST_TX_BENCH_CLIP AND NOT CMAKE_BUILD_EARLY_EXPANSION)
        set(clip_src "${CONFIG_AURACAST_TX_BENCH_CLIP_FILE}")
        if(NOT EXISTS "${clip_src}")
            message(FATAL_ERROR "CONFIG_AURACAST_TX_BENCH_CLIP_FILE '${clip_src}' not found "
                                "(make it with fw-s31-tx/components/tx_audio/clip/make_clip.py)")
        endif()
        idf_build_get_property(build_dir BUILD_DIR)
        configure_file("${clip_src}" "${build_dir}/clip/clip.bin" COPYONLY)
        function(tx_audio_flash_clip bin)
            esptool_py_flash_to_partition(flash "clip" "${bin}")
        endfunction()
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL tx_audio_flash_clip "${build_dir}/clip/clip.bin")
    endif()
else()
    # Host build (tests/host): the pure parts of the bench image and of the TDM show input, test/*.c. The P4's own
    # TDM pattern generator (fw-p4-hub audio_hub, owned by p4-audio) is compiled in for the tests only, so both
    # ends of the bus are checked against each other; liblc3 (the same copy as the firmware) encodes and decodes
    # in the TDM input's tests.
    add_library(tx_audio_p4_pattern STATIC
                ${CMAKE_CURRENT_SOURCE_DIR}/../../../fw-p4-hub/components/audio_hub/tdm_pattern.c)
    target_include_directories(tx_audio_p4_pattern PUBLIC
                               ${CMAKE_CURRENT_SOURCE_DIR}/../../../fw-p4-hub/components/audio_hub)
    add_library(tx_audio_liblc3 STATIC ${liblc3_srcs})
    target_include_directories(tx_audio_liblc3 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/liblc3/include)
    target_compile_options(tx_audio_liblc3 PRIVATE ${liblc3_flags})
    add_library(tx_audio STATIC tx_tdm_check.c tx_bench_util.c tx_clip.c tx_tdmin_util.c)
    target_include_directories(tx_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    # dsp_util, drift and audio_ring (common/components, added before the firmware components): the half-band
    # decimator, the meters, drift.c's controller and stretcher (the TDM stretcher is checked against it), the ring.
    target_link_libraries(tx_audio PUBLIC tx_audio_p4_pattern tx_audio_liblc3 dsp_util drift audio_ring m)
endif()
