/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api_role - each version's role and the film's original language (control-api.md "Each version's role and the
 * film's original language"; added 2026-10-29, contract/p4-ctl-captions-ad): the names of media's audio_roles and
 * today's values. Pure C, host-tested (test/test_role.c).
 */
#include "hub_api.h"

#include <string.h>

static const char *const ROLE_NAMES[HUB_API_ROLES] = {
    "unknown", "original", "dub", "ad", "hoh", "kids", "easy", "commentary", "spoken", /* np_role_t's numbers */
};

const char *hub_api_role_name(int role)
{
    return role >= 0 && role < HUB_API_ROLES ? ROLE_NAMES[role] : "?";
}

int hub_api_role_parse(const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return HUB_API_ROLE_UNKNOWN;
    }
    for (int i = 0; i < HUB_API_ROLES; i++) {
        if (strcmp(s, ROLE_NAMES[i]) == 0) {
            return i;
        }
    }
    return -1;
}

bool hub_api_orig_lang_ok(const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return true;
    }
    if (strlen(s) != 3) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (s[i] < 'a' || s[i] > 'z') {
            return false;
        }
    }
    return true;
}

void hub_api_roles_unknown(hub_api_roles_t *out)
{
    memset(out, 0, sizeof *out); /* HUB_API_ROLE_UNKNOWN is 0 */
}
