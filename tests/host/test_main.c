/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host test entry point shared by every component test executable.
 * CMake defines TEST_SUITE_FN as run_<component>_tests for each executable.
 */
#include "unity.h"

#ifndef TEST_SUITE_FN
#error "TEST_SUITE_FN must name the component's test runner"
#endif

void TEST_SUITE_FN(void);

void setUp(void)
{
}

void tearDown(void)
{
}

int main(void)
{
    UNITY_BEGIN();
    TEST_SUITE_FN();
    return UNITY_END();
}
