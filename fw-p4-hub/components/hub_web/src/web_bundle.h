/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * web_bundle - the operator app's bundle embedded in the firmware: exactly the files www/files.txt
 * lists (contract "operator-web-bundle", docs/operator-app.md). web_bundle.c is written by
 * CMakeLists.txt from files.txt at configure time.
 */
#pragma once

#include <stddef.h>

#include "web_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEB_BUNDLE_MAX_FILES 16

/** Fill out with the embedded files (name as in files.txt, e.g. "index.html.gz"); returns how many. */
size_t web_bundle(web_file_t *out, size_t max);

#ifdef __cplusplus
}
#endif
