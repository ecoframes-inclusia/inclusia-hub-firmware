/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Writes common/components/net_proto/vectors/vectors.json (argument: the output path) from the C
 * implementation. Built and run by regen.ps1 / regen.sh; the host test test_vectors.c checks that the
 * committed file still matches.
 */
#include <stdio.h>
#include <stdlib.h>

#include "np_vectors.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: gen_vectors <vectors.json>\n");
        return 2;
    }
    size_t len = 0;
    char *json = np_vectors_json(&len);
    if (json == NULL) {
        fprintf(stderr, "gen_vectors: np_vectors_json failed\n");
        return 1;
    }
    FILE *fp = fopen(argv[1], "wb"); /* binary: LF line ends on Windows too */
    if (fp == NULL || fwrite(json, 1, len, fp) != len || fclose(fp) != 0) {
        fprintf(stderr, "gen_vectors: cannot write %s\n", argv[1]);
        free(json);
        return 1;
    }
    free(json);
    return 0;
}
