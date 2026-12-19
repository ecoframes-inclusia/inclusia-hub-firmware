/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api's version roles and the film's original language (docs/control-api.md "Each version's role
 * and the film's original language", 2026-10-29): the names in the contract's order (media's tracks_rules.json
 * audio_roles), the parser, the language check, today's values. tools/api_sim/sim_roles.py writes the same names
 * (its selftest runs these cases): keep both in step.
 */
#include <string.h>

#include "hub_api.h"
#include "unity.h"

static void test_role_names(void)
{
    /* the numbers of net_proto's np_role_t: 0 unknown, then media's audio_roles order */
    static const char *const want[] = {"unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary",
                                       "spoken"};
    TEST_ASSERT_EQUAL_INT(9, HUB_API_ROLES);
    for (int i = 0; i < HUB_API_ROLES; i++) {
        TEST_ASSERT_EQUAL_STRING(want[i], hub_api_role_name(i));
        TEST_ASSERT_EQUAL_INT(i, hub_api_role_parse(want[i]));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_role_name(-1));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_role_name(HUB_API_ROLES));
    TEST_ASSERT_EQUAL_INT(3, hub_api_role_parse("ad"));
    TEST_ASSERT_EQUAL_INT(0, HUB_API_ROLE_UNKNOWN);
    TEST_ASSERT_EQUAL_INT(8, HUB_API_ROLE_SPOKEN);
    TEST_ASSERT_EQUAL_INT(HUB_API_ROLE_UNKNOWN, hub_api_role_parse(NULL));
    TEST_ASSERT_EQUAL_INT(HUB_API_ROLE_UNKNOWN, hub_api_role_parse(""));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_role_parse("AD"));       /* case matters */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_role_parse("sdh"));      /* a subtitle kind, not an audio role */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_role_parse("original ")); /* no trimming */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_role_parse("dubbed"));
    TEST_ASSERT_EQUAL_STRING("original, dub, ad, hoh, kids, easy, commentary, spoken or unknown", HUB_API_ROLE_RULE);
}

static void test_orig_lang(void)
{
    TEST_ASSERT_TRUE(hub_api_orig_lang_ok(NULL));
    TEST_ASSERT_TRUE(hub_api_orig_lang_ok(""));
    TEST_ASSERT_TRUE(hub_api_orig_lang_ok("ell"));
    TEST_ASSERT_TRUE(hub_api_orig_lang_ok("por"));
    TEST_ASSERT_FALSE(hub_api_orig_lang_ok("el"));
    TEST_ASSERT_FALSE(hub_api_orig_lang_ok("ELL"));
    TEST_ASSERT_FALSE(hub_api_orig_lang_ok("pt-BR"));
    TEST_ASSERT_FALSE(hub_api_orig_lang_ok("e1l"));
    TEST_ASSERT_FALSE(hub_api_orig_lang_ok("ellx"));
}

static void test_roles_unknown(void)
{
    hub_api_roles_t r;
    memset(&r, 0x55, sizeof r);
    hub_api_roles_unknown(&r);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        TEST_ASSERT_EQUAL_UINT(HUB_API_ROLE_UNKNOWN, r.role[i]);
    }
    TEST_ASSERT_EQUAL_STRING("", r.original_lang);
}

void run_role_tests(void)
{
    RUN_TEST(test_role_names);
    RUN_TEST(test_orig_lang);
    RUN_TEST(test_roles_unknown);
}
