/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's stereo, hub id and line out (docs/control-api.md "Stereo, the hub's id and the line out",
 * ADR-0036, 2026-10-28): the capacity's line, today's values, a version's right channel, the hub's id, the line
 * out's names, defaults and lines. tools/api_sim/sim_stereo.py (--stereo) writes the same texts (contract_test's
 * check_stereo_sim): keep both in step.
 */
#include <string.h>

#include "hub_api.h"
#include "unity.h"

static void test_stereo_text(void)
{
    char buf[96];
    static const struct {
        uint8_t p, b;
        const char *want;
    } cases[] = {
        {0, 0, "This firmware sends every version in mono."},
        {4, 0, "Stereo: up to 4 phone streams; Auracast in mono."},
        {1, 0, "Stereo: up to 1 phone stream; Auracast in mono."},
        {4, 1, "Stereo: up to 4 phone streams and 1 Auracast broadcast (with its mono copy)."},
        {0, 2, "Stereo: up to 2 Auracast broadcasts (each with its mono copy); phone streams in mono."},
        {16, 4, "Stereo: up to 16 phone streams and 4 Auracast broadcasts (each with its mono copy)."},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        hub_api_stereo_cap_t c = {.phone_streams = cases[i].p, .broadcasts = cases[i].b};
        TEST_ASSERT_EQUAL_STRING(cases[i].want, hub_api_stereo_text(&c, buf, sizeof buf));
        TEST_ASSERT_TRUE(strlen(buf) < sizeof buf - 1);
    }
    TEST_ASSERT_EQUAL_STRING("This firmware sends every version in mono.", hub_api_stereo_text(NULL, buf, sizeof buf));
    char small[8];
    hub_api_stereo_text(&(hub_api_stereo_cap_t){4, 1}, small, sizeof small);
    TEST_ASSERT_EQUAL_STRING("Stereo:", small);
}

static void test_stereo_mono(void)
{
    hub_api_stereo_t s;
    memset(&s, 0xa5, sizeof s);
    hub_api_stereo_mono(&s);
    TEST_ASSERT_EQUAL_UINT8(0, s.cap.phone_streams);
    TEST_ASSERT_EQUAL_UINT8(0, s.cap.broadcasts);
    TEST_ASSERT_EQUAL_INT(16, HUB_API_STREAMS_ALL);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL_UINT8(1, s.channels[i]);
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_FALSE(s.air_stereo[i]);
    }
    hub_api_stereo_mono(NULL);
}

static void test_version_right(void)
{
    TEST_ASSERT_EQUAL_INT(1, hub_api_version_right(true, 0, true, 1));     /* USB 1+2 */
    TEST_ASSERT_EQUAL_INT(3, hub_api_version_right(true, 2, true, 3));     /* USB 3+4 */
    TEST_ASSERT_EQUAL_INT(15, hub_api_version_right(true, 14, true, 15));  /* USB 15+16 */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(false, 2, true, 3));   /* the mono mix of a pair */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, 2, false, 3));   /* no pair named */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, 1, true, 2));    /* starts on an even USB channel */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, 2, true, 5));    /* not adjacent */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, 3, true, 2));    /* the wrong way round */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, 16, true, 17));  /* beyond USB 16 */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_version_right(true, -1, true, 0));   /* silence */
}

static void test_hub_id(void)
{
    char buf[HUB_API_HUB_ID_MAX];
    const uint8_t mac[6] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
    TEST_ASSERT_EQUAL_STRING("inclusia-a1b2c3d4e5f6", hub_api_hub_id_text(mac, buf, sizeof buf));
    TEST_ASSERT_EQUAL_size_t(HUB_API_HUB_ID_MAX - 1, strlen(buf));
    const uint8_t sim[6] = {0x02, 0x00, 0x5e, 0x10, 0x00, 0x01};
    TEST_ASSERT_EQUAL_STRING("inclusia-02005e100001", hub_api_hub_id_text(sim, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("inclusia-000000000000", hub_api_hub_id_text(NULL, buf, sizeof buf));
    char small[10];
    TEST_ASSERT_EQUAL_STRING("inclusia-", hub_api_hub_id_text(mac, small, sizeof small));
}

static void test_line_names(void)
{
    TEST_ASSERT_EQUAL_STRING("none", hub_api_line_kind_name(HUB_API_LINE_KIND_NONE));
    TEST_ASSERT_EQUAL_STRING("line_stereo", hub_api_line_kind_name(HUB_API_LINE_KIND_STEREO));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_line_kind_name(HUB_API_LINE_KINDS));
    TEST_ASSERT_EQUAL_STRING("absent", hub_api_line_state_name(HUB_API_LINE_ABSENT));
    TEST_ASSERT_EQUAL_STRING("off", hub_api_line_state_name(HUB_API_LINE_OFF));
    TEST_ASSERT_EQUAL_STRING("on", hub_api_line_state_name(HUB_API_LINE_ON));
    TEST_ASSERT_EQUAL_STRING("error", hub_api_line_state_name(HUB_API_LINE_ERROR));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_line_state_name((hub_api_line_state_t)9));
    TEST_ASSERT_EQUAL_STRING("none", hub_api_line_source_name(HUB_API_LINE_SRC_NONE));
    TEST_ASSERT_EQUAL_STRING("stream", hub_api_line_source_name(HUB_API_LINE_SRC_STREAM));
    TEST_ASSERT_EQUAL_STRING("usb", hub_api_line_source_name(HUB_API_LINE_SRC_USB));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_line_source_name(HUB_API_LINE_SOURCES));
}

static void test_line_out_texts(void)
{
    hub_api_line_out_info_t info;
    hub_api_line_out_t now;
    memset(&info, 0xa5, sizeof info);
    memset(&now, 0xa5, sizeof now);
    hub_api_line_out_none(&info, &now);
    TEST_ASSERT_FALSE(info.present);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_KIND_NONE, info.kind);
    TEST_ASSERT_EQUAL_UINT8(0, info.outputs);
    TEST_ASSERT_EQUAL_STRING("", info.chip);
    TEST_ASSERT_FALSE(info.level);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_ABSENT, now.state);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_LINE_SRC_NONE, now.source);
    TEST_ASSERT_EQUAL_UINT8(0, now.stream);
    TEST_ASSERT_EQUAL_STRING("", now.name);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel);
    TEST_ASSERT_EQUAL_INT8(-1, now.usb_channel_r);
    TEST_ASSERT_FALSE(now.mono);
    TEST_ASSERT_EQUAL_INT8(0, now.level_db);
    TEST_ASSERT_FALSE(now.muted);
    hub_api_line_out_none(NULL, NULL);

    char buf[128];
    TEST_ASSERT_EQUAL_STRING("No line out.", hub_api_line_out_info_text(&info, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("No line out.", hub_api_line_out_text(&info, &now, buf, sizeof buf));

    /* the PCM5122 HAT (api_sim --line-out) */
    info = (hub_api_line_out_info_t){.present = true, .kind = HUB_API_LINE_KIND_STEREO, .outputs = 2, .chip = "PCM5122",
                                     .level = true};
    TEST_ASSERT_EQUAL_STRING("Line out, stereo (PCM5122).", hub_api_line_out_info_text(&info, buf, sizeof buf));
    now.state = HUB_API_LINE_ABSENT;
    TEST_ASSERT_EQUAL_STRING("No line out.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.state = HUB_API_LINE_OFF;
    TEST_ASSERT_EQUAL_STRING("Line out: off.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.state = HUB_API_LINE_ERROR;
    TEST_ASSERT_EQUAL_STRING("Line out: the board does not answer.", hub_api_line_out_text(&info, &now, buf, sizeof buf));

    now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_STREAM, .stream = 2,
                               .name = "Cinema EL", .usb_channel = 2, .usb_channel_r = 3, .level_db = -6};
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema EL in stereo, -6 dB.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.mono = true;
    now.muted = true;
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema EL (mono), muted.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_STREAM, .stream = 1,
                               .name = "Cinema INT", .usb_channel = 0, .usb_channel_r = -1, .mono = true, .level_db = -6};
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema INT (mono), -6 dB.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.level_db = 0;
    TEST_ASSERT_EQUAL_STRING("Line out: Cinema INT (mono).", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.name[0] = '\0';
    TEST_ASSERT_EQUAL_STRING("Line out: stream 1 (mono).", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_USB, .usb_channel = 2,
                               .usb_channel_r = 3};
    TEST_ASSERT_EQUAL_STRING("Line out: USB 3+4 in stereo.", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    now.usb_channel_r = -1;
    TEST_ASSERT_EQUAL_STRING("Line out: USB 3 (mono).", hub_api_line_out_text(&info, &now, buf, sizeof buf));

    /* no level control: the level is not shown */
    info.level = false;
    now.level_db = -6;
    TEST_ASSERT_EQUAL_STRING("Line out: USB 3 (mono).", hub_api_line_out_text(&info, &now, buf, sizeof buf));
    info.chip[0] = '\0';
    TEST_ASSERT_EQUAL_STRING("Line out, stereo.", hub_api_line_out_info_text(&info, buf, sizeof buf));
    /* a longest name fits */
    now = (hub_api_line_out_t){.state = HUB_API_LINE_ON, .source = HUB_API_LINE_SRC_STREAM, .stream = 16,
                               .name = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345", .usb_channel = 14, .usb_channel_r = 15,
                               .muted = true};
    hub_api_line_out_text(&info, &now, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("Line out: ABCDEFGHIJKLMNOPQRSTUVWXYZ012345 in stereo, muted.", buf);
}

void run_stereo_tests(void)
{
    RUN_TEST(test_stereo_text);
    RUN_TEST(test_stereo_mono);
    RUN_TEST(test_version_right);
    RUN_TEST(test_hub_id);
    RUN_TEST(test_line_names);
    RUN_TEST(test_line_out_texts);
}
