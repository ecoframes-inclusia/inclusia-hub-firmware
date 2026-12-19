/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of the film audio plan's texts (ui_plan.c; ADR-0025, ADR-0023, docs/ui.md "The film audio
 * plan"): the English plan line is hub_api_plan_text()'s exactly in every combination, every pack's line
 * fits its buffer, the levels, the warning, the profile's keys and each stream's source and health.
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "ui_lang.h"
#include "ui_plan.h"
#include "unity.h"

static hub_api_plan_t plan_of(unsigned hub, unsigned laptop, unsigned quiet, unsigned kbps, unsigned reason)
{
    hub_api_plan_t p = {0};
    p.hub_encoded = (uint8_t)hub;
    p.laptop_encoded = (uint8_t)laptop;
    p.quiet = (uint8_t)quiet;
    p.streams = (uint8_t)(hub + laptop + quiet);
    p.planned = p.streams;
    p.bitrate_kbps = (uint16_t)kbps;
    p.reason = (uint8_t)reason;
    return p;
}

static void test_english_line_is_the_hubs(void)
{
    static const unsigned kbps[] = {64, 96, 128};
    char ours[UI_PLAN_TEXT_LEN], hubs[UI_PLAN_TEXT_LEN];
    ui_lang_set(0);
    for (unsigned hub = 0; hub <= 8; hub++) {
        for (unsigned laptop = 0; laptop <= 8; laptop += 4) {
            for (unsigned quiet = 0; quiet <= 4; quiet += 1) {
                for (unsigned reason = HUB_API_PLAN_BUILD; reason <= HUB_API_PLAN_FORCED; reason++) {
                    hub_api_plan_t p = plan_of(hub, laptop, quiet, kbps[(hub + reason) % 3], reason);
                    TEST_ASSERT_EQUAL_STRING(hub_api_plan_text(&p, hubs, sizeof hubs),
                                             ui_plan_text(&p, ours, sizeof ours));
                }
            }
        }
    }
    hub_api_plan_t p = plan_of(4, 2, 0, 96, HUB_API_PLAN_CPU);
    TEST_ASSERT_EQUAL_STRING("6 phone streams - 96 kbit/s (by stream count); 4 by the hub, 2 by the laptop.",
                             ui_plan_text(&p, ours, sizeof ours));
    p = plan_of(1, 0, 0, 128, HUB_API_PLAN_CPU);
    TEST_ASSERT_EQUAL_STRING("1 phone stream - 128 kbit/s (by stream count).", ui_plan_text(&p, ours, sizeof ours));
    p = plan_of(0, 0, 0, 64, HUB_API_PLAN_BUILD);
    TEST_ASSERT_EQUAL_STRING("No phone streams.", ui_plan_text(&p, ours, sizeof ours));
}

/* The longest line of every pack fits the model's field (ui_model.h plan.text, 224 bytes). */
static void test_every_pack_fits(void)
{
    char line[UI_PLAN_TEXT_LEN + 64];
    for (int l = 0; l < ui_lang_count(); l++) {
        ui_lang_set(l);
        hub_api_plan_t p = plan_of(8, 8, 8, 128, HUB_API_PLAN_BUILD); /* every part, the longest reason */
        p.streams = 16;
        ui_plan_text(&p, line, sizeof line);
        TEST_ASSERT_TRUE_MESSAGE(strlen(line) < UI_PLAN_TEXT_LEN, ui_lang_code(l));
        TEST_ASSERT_EQUAL_CHAR('.', line[strlen(line) - 1]);
    }
    ui_lang_set(0);
}

static void test_levels_and_note(void)
{
    ui_lang_set(0);
    hub_api_laptop_t lap = {0};
    char note[256];
    hub_api_plan_t p = plan_of(4, 2, 0, 96, HUB_API_PLAN_CPU);
    p.laptop = HUB_API_LAPTOP_OK;
    TEST_ASSERT_EQUAL(UI_PLAN_OK, ui_plan_level(&p, &lap));
    TEST_ASSERT_EQUAL_STRING("", ui_plan_note(&p, &lap, "", note, sizeof note));
    p = plan_of(4, 0, 2, 128, HUB_API_PLAN_CPU);
    p.laptop = HUB_API_LAPTOP_WAITING;
    TEST_ASSERT_EQUAL(UI_PLAN_WARN, ui_plan_level(&p, &lap));
    TEST_ASSERT_EQUAL_STRING("Quiet, no laptop frames: Cinema FR, Cinema DE. The laptop's encoder is not heard.",
                             ui_plan_note(&p, &lap, "Cinema FR, Cinema DE", note, sizeof note));
    TEST_ASSERT_EQUAL_STRING("Quiet phone streams (no laptop frames): 2. The laptop's encoder is not heard.",
                             ui_plan_note(&p, &lap, NULL, note, sizeof note));
    p.laptop = HUB_API_LAPTOP_UNMAPPED;
    TEST_ASSERT_EQUAL_STRING("The laptop is heard, but its streams cannot be placed on the USB sound yet. "
                             "Quiet, no laptop frames: Cinema FR.",
                             ui_plan_note(&p, &lap, "Cinema FR", note, sizeof note));
    lap.hub_overload = true;
    TEST_ASSERT_EQUAL(UI_PLAN_ERROR, ui_plan_level(&p, &lap));
    TEST_ASSERT_EQUAL_STRING("The hub cannot encode its phone streams in time and could hand none to the laptop: "
                             "fewer phone copies, or a lower hub_encode_max in the profile.",
                             ui_plan_note(&p, &lap, "Cinema FR", note, sizeof note));
    p = plan_of(0, 0, 0, 64, HUB_API_PLAN_BUILD);
    lap.hub_overload = false;
    TEST_ASSERT_EQUAL(UI_PLAN_NEUTRAL, ui_plan_level(&p, &lap));
}

static void test_setting(void)
{
    ui_lang_set(0);
    char s[128];
    TEST_ASSERT_EQUAL_STRING("Phone streams: hub encodes up to 8 \xC2\xB7 quality auto (by stream count)",
                             ui_plan_setting(8, 0, s, sizeof s));
    TEST_ASSERT_EQUAL_STRING("Phone streams: hub encodes up to the build's number \xC2\xB7 quality 96 kbit/s",
                             ui_plan_setting(0, 96, s, sizeof s));
    for (int l = 0; l < ui_lang_count(); l++) { /* every pack's longest fits the model's field (192 bytes) */
        char big[256];
        ui_lang_set(l);
        TEST_ASSERT_TRUE_MESSAGE(strlen(ui_plan_setting(0, 0, big, sizeof big)) < 192, ui_lang_code(l));
    }
    ui_lang_set(0);
}

static void test_sources(void)
{
    ui_lang_set(0);
    char s[UI_PLAN_SRC_LEN];
    hub_api_stream_src_t src = {HUB_API_SOURCE_OFF, HUB_API_HEALTH_OK};
    TEST_ASSERT_EQUAL_STRING("", ui_plan_source_text(&src, s, sizeof s));
    TEST_ASSERT_EQUAL(UI_PLAN_NEUTRAL, ui_plan_source_level(&src));
    src = (hub_api_stream_src_t){HUB_API_SOURCE_HUB, HUB_API_HEALTH_OK};
    TEST_ASSERT_EQUAL_STRING("hub", ui_plan_source_text(&src, s, sizeof s));
    TEST_ASSERT_EQUAL(UI_PLAN_OK, ui_plan_source_level(&src));
    src = (hub_api_stream_src_t){HUB_API_SOURCE_LAPTOP, HUB_API_HEALTH_LATE};
    TEST_ASSERT_EQUAL_STRING("laptop: late", ui_plan_source_text(&src, s, sizeof s));
    TEST_ASSERT_EQUAL(UI_PLAN_WARN, ui_plan_source_level(&src));
    src = (hub_api_stream_src_t){HUB_API_SOURCE_NONE, HUB_API_HEALTH_MISSING};
    TEST_ASSERT_EQUAL_STRING("quiet: missing", ui_plan_source_text(&src, s, sizeof s));
    TEST_ASSERT_EQUAL(UI_PLAN_WARN, ui_plan_source_level(&src));
    src = (hub_api_stream_src_t){HUB_API_SOURCE_HUB, HUB_API_HEALTH_OVERLOAD};
    TEST_ASSERT_EQUAL_STRING("hub: overload", ui_plan_source_text(&src, s, sizeof s));
    TEST_ASSERT_EQUAL(UI_PLAN_ERROR, ui_plan_source_level(&src));
    /* every pack's longest source and health fits its buffer */
    for (int l = 0; l < ui_lang_count(); l++) {
        ui_lang_set(l);
        for (uint8_t so = HUB_API_SOURCE_HUB; so <= HUB_API_SOURCE_NONE; so++) {
            for (uint8_t h = HUB_API_HEALTH_OK; h <= HUB_API_HEALTH_OVERLOAD; h++) {
                char big[UI_PLAN_SRC_LEN * 2];
                src = (hub_api_stream_src_t){so, h};
                ui_plan_source_text(&src, big, sizeof big);
                TEST_ASSERT_TRUE_MESSAGE(strlen(big) < UI_PLAN_SRC_LEN, ui_lang_code(l));
            }
        }
    }
    ui_lang_set(0);
}

void run_ui_plan_tests(void)
{
    RUN_TEST(test_english_line_is_the_hubs);
    RUN_TEST(test_every_pack_fits);
    RUN_TEST(test_levels_and_note);
    RUN_TEST(test_setting);
    RUN_TEST(test_sources);
}
