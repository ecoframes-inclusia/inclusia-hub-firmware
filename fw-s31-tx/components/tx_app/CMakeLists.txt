# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
if(ESP_PLATFORM)
    idf_component_register(SRCS "tx_app.c" "tx_rules.c"
                           INCLUDE_DIRS "include"
                           PRIV_REQUIRES broadcast tx_audio board bt link_uart link_proto auracast_meta
                                         nvs_flash esp_app_format app_update esp_timer freertos log)
    # A failed Bluetooth controller check is noted in RTC memory before the controller aborts, and
    # reported to the P4 after the reboot (tx_rules.h "Bluetooth controller asserts", tx_app.c).
    foreach(fn wr_btdm_compressed_assert_x0 wr_btdm_compressed_assert_x1 wr_btdm_compressed_assert_x2 wr_btdm_assert)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${fn}")
    endforeach()
    # ESP-IDF master of 2026-11 (0e6b480f) dropped the condition argument: the controller calls
    # wr_btdm_compressed_assert_x0/x1/x2(id, ...) only when a check fails. Both ESP-IDF versions say
    # 6.2.0, so read the signature from btdm_log.c.
    idf_build_get_property(idf_path IDF_PATH)
    set(btdm_log "${idf_path}/components/bt/porting_btdm/controller/btdm_common/src/btdm_log.c")
    if(EXISTS "${btdm_log}")
        file(STRINGS "${btdm_log}" no_cond REGEX "^wr_btdm_compressed_assert_x0\\(uint32_t id\\)")
        if(no_cond)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE TX_BT_ASSERT_NO_COND=1)
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${btdm_log}")
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): only the pure part, tx_rules.c (test/test_tx_rules.c): which
    # SET_BROADCAST is taken in normal and show mode. bcast.h is read for bcast_slot_cfg_t only;
    # host/esp_err.h stands in for ESP-IDF's.
    add_library(tx_app STATIC tx_rules.c)
    target_include_directories(tx_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/host
                                             ${CMAKE_CURRENT_SOURCE_DIR}/../broadcast/include)
    target_link_libraries(tx_app PUBLIC link_proto)
endif()
