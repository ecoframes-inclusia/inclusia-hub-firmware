# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# The pure part (what to answer: PIN, lockout, headers, bundle, events) is also built for the host
# tests (tests/host) and the PC stand-in server (host/, tools for contract_test.py).
set(pure_srcs "src/web_core.c")

if(ESP_PLATFORM)
    set(srcs "hub_web.c" ${pure_srcs})
    set(embed "")
    if(CONFIG_HUB_WEB_ENABLE AND NOT CMAKE_BUILD_EARLY_EXPANSION)
        # The operator app's bundle: exactly the files www/files.txt lists (contract
        # "operator-web-bundle", docs/operator-app.md), each one gzip-compressed (<name>.gz).
        set(list_file "${CMAKE_CURRENT_LIST_DIR}/www/files.txt")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${list_file}")
        file(STRINGS "${list_file}" lines)
        set(decls "")
        set(entries "")
        set(count 0)
        foreach(line IN LISTS lines)
            string(STRIP "${line}" line)
            if(line STREQUAL "" OR line MATCHES "^#")
                continue()
            endif()
            if(NOT line MATCHES "^[A-Za-z0-9_./-]+\\.gz$" OR line MATCHES "\\.\\.")
                message(FATAL_ERROR "hub_web: www/files.txt: '${line}' is not a <name>.gz file name")
            endif()
            if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/www/${line}")
                message(FATAL_ERROR "hub_web: www/files.txt lists ${line}, which is not in www/")
            endif()
            list(APPEND embed "www/${line}")
            # ESP-IDF names the symbols after the file's own name (tools/cmake/scripts/data_file_embed_asm.cmake).
            get_filename_component(base "${line}" NAME)
            string(MAKE_C_IDENTIFIER "_binary_${base}_start" sym_start)
            string(MAKE_C_IDENTIFIER "_binary_${base}_end" sym_end)
            string(APPEND decls "extern const uint8_t ${sym_start}[] asm(\"${sym_start}\");\n"
                                "extern const uint8_t ${sym_end}[] asm(\"${sym_end}\");\n")
            string(APPEND entries "    {\"${line}\", ${sym_start}, ${sym_end}},\n")
            math(EXPR count "${count} + 1")
        endforeach()
        if(count EQUAL 0)
            message(FATAL_ERROR "hub_web: www/files.txt lists no file")
        endif()
        set(bundle_c "/* Written by hub_web/CMakeLists.txt from www/files.txt: do not edit. */
#include <stdint.h>
#include \"web_bundle.h\"

${decls}
static const struct {
    const char *name;
    const uint8_t *start;
    const uint8_t *end;
} FILES[] = {
${entries}};

size_t web_bundle(web_file_t *out, size_t max)
{
    size_t n = 0;
    for (; n < sizeof FILES / sizeof FILES[0] && n < max; n++) {
        out[n] = (web_file_t){FILES[n].name, FILES[n].start, (size_t)(FILES[n].end - FILES[n].start)};
    }
    return n;
}
")
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/web_bundle.c" CONTENT "@bundle_c@" @ONLY)
        list(APPEND srcs "${CMAKE_CURRENT_BINARY_DIR}/web_bundle.c")
    endif()

    # console_api (hubctl's hub_console, include/) answers the requests for the LAN client, as it does
    # for the laptop cable; hub_ctl checks the PIN (hub_ctl_check_pin()) and carries out every action.
    idf_component_register(SRCS ${srcs}
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "src"
                           EMBED_FILES ${embed}
                           PRIV_REQUIRES hub_console hub_ctl hub_api show_profile router link_proto net_mcast
                                         esp_http_server esp_netif lwip esp_timer freertos log)
    include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
    auracast_strict_warnings(${COMPONENT_LIB})
else()
    # Host build (tests/host): test/test_hub_web.c, with hub_console's console_api as the backend.
    add_library(hub_web STATIC ${pure_srcs})
    target_include_directories(hub_web PUBLIC src)
    target_link_libraries(hub_web PUBLIC hub_api hub_console)
endif()
