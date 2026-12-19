/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * net_proto byte vectors: the JSON text of common/components/net_proto/vectors/vectors.json, made by
 * calling the C implementation itself (docs/multicast.md "Byte vectors"). Used by the host test, which
 * compares it with the committed file, and by vectors/gen_vectors.c, which rewrites the file.
 */
#pragma once

#include <stddef.h>

/** The vectors as a malloc'd, NUL-terminated JSON text (LF line ends). *len gets its length.
 *  Returns NULL when out of memory or when a net_proto call the vectors need fails. */
char *np_vectors_json(size_t *len);
