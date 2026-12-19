#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
# Rebuild common/components/net_proto/vectors/vectors.json from the C net_proto implementation.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
np="$(cd "$here/.." && pwd)"
exe="$(mktemp)"
cc -std=c17 -Wall -Wextra -Werror -I"$np/include" -I"$np/src" -I"$np/test" "$here/gen_vectors.c" \
    "$np/test/np_vectors.c" "$np/src/np_rtp.c" "$np/src/np_sdp_sap.c" "$np/src/np_sdp_parse.c" "$np/src/np_mcast.c" "$np/src/np_direct.c" "$np/src/np_laptop.c" "$np/src/np_quality.c" "$np/src/np_caption.c" -o "$exe"
"$exe" "$here/vectors.json"
rm -f "$exe"
echo "vectors.json regenerated"
