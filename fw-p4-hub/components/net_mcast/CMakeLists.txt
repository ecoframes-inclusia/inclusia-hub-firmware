# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# The pure parts (src/mcast_title.c, docs/multicast.md "Film title"; src/mcast_load.c, "Encoder complexity";
# src/mcast_live.c, "Live profile changes"; src/mcast_bench.c, "Encoder budget for sixteen streams"; src/mcast_laptop.c,
# "Laptop-encoded streams"; src/mcast_quality.c, "Film audio plan"; src/mcast_captions.c, "The hub's side: captions";
# src/mcast_sound.c and src/mcast_governor.c, "Encode only what sounds"; src/mcast_cost.c, "Sixteen channels: what an
# encode costs, where it runs, when a stream comes back"; src/mcast_reports.c, "Reports from the phones: the hub's side";
# src/mcast_encsrc.c, "Encoder-card streams"; src/mcast_tap.c, "Encoder-card streams: the tap's work"; src/mcast_dhcp.c,
# "The DHCP guard"; src/mcast_addr.c, "The hub's address"; src/mcast_stereo.c, "Stereo streams: the hub's side") are
# also built for the host tests (tests/host: test/test_mcast_title.c, test/test_mcast_load.c,
# test/test_mcast_live.c, test/test_mcast_bench.c, test/test_mcast_laptop.c, test/test_mcast_quality.c,
# test/test_mcast_captions.c, test/test_mcast_sound.c, test/test_mcast_cost.c, test/test_mcast_reports.c,
# test/test_mcast_encsrc.c, test/test_mcast_tap.c, test/test_mcast_dhcp.c, test/test_mcast_addr.c,
# test/test_mcast_stereo.c); the rest needs ESP-IDF.
if(NOT ESP_PLATFORM)
    add_library(net_mcast STATIC src/mcast_title.c src/mcast_load.c src/mcast_live.c src/mcast_bench.c
                src/mcast_laptop.c src/mcast_quality.c src/mcast_captions.c src/mcast_sound.c
                src/mcast_governor.c src/mcast_cost.c src/mcast_reports.c src/mcast_encsrc.c
                src/mcast_tap.c src/mcast_dhcp.c src/mcast_addr.c src/mcast_stereo.c)
    # hub_ctl/host/esp_err.h: the part of ESP-IDF's esp_err.h that net_mcast.h needs (test_mcast_stereo.c checks its shape).
    target_include_directories(net_mcast PUBLIC src include ${CMAKE_CURRENT_LIST_DIR}/../hub_ctl/host)
    target_link_libraries(net_mcast PUBLIC net_proto show_profile hub_api)
    return()
endif()

idf_component_register(SRCS "net_mcast.c" "src/mcast_title.c" "src/mcast_load.c" "src/mcast_live.c"
                            "src/mcast_bench.c" "src/mcast_laptop.c" "src/mcast_quality.c" "src/mcast_captions.c"
                            "src/mcast_sound.c" "src/mcast_governor.c" "src/mcast_cost.c" "src/mcast_reports.c"
                            "src/mcast_encsrc.c" "src/mcast_tap.c" "src/mcast_dhcp.c" "src/mcast_addr.c"
                            "src/mcast_stereo.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES show_profile hub_api
                       PRIV_REQUIRES audio_hub audio_ring net_proto esp_ringbuf hub_net
                                     esp_eth esp_netif esp_event lwip esp_hw_support esp_rom esp_timer freertos log)
# espressif/esp_audio_codec (Opus) and espressif/ip101 come from idf_component.yml.
include(${CMAKE_CURRENT_LIST_DIR}/../../../common/cmake/strict_warnings.cmake)
auracast_strict_warnings(${COMPONENT_LIB})

# Direct copies to each phone (ADR-0014) send unicast to every phone that asks: lwIP needs an ARP entry per
# phone, and its fixed table holds 10 (lwip/opt.h ARP_TABLE_SIZE, not a Kconfig option in ESP-IDF). With more
# phones than entries every copy would first send an ARP broadcast to the Wi-Fi. Build-wide, because lwIP's
# struct netif depends on it: the cap plus 32 for the router, the laptop and admin phones (3 KB at the default
# cap). net_mcast.c checks it (_Static_assert) and never allows more copies than ARP entries.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND DEFINED CONFIG_HUB_MCAST_DIRECT_MAX_COPIES)
    math(EXPR hub_arp_table "${CONFIG_HUB_MCAST_DIRECT_MAX_COPIES} + 32")
    idf_build_set_property(COMPILE_DEFINITIONS "ARP_TABLE_SIZE=${hub_arp_table}" APPEND)
endif()
