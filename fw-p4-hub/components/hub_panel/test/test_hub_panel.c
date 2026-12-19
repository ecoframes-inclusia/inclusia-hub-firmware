/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* The hub_panel suite's entry point: the wire test's tests and the hub task's rules. */
void run_panel_wire_tests(void);
void run_hub_panel_core_tests(void);
void run_hub_panel_tests(void);

void run_hub_panel_tests(void)
{
    run_panel_wire_tests();
    run_hub_panel_core_tests();
}
