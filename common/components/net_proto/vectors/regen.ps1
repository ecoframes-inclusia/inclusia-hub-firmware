# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
  Rebuild common/components/net_proto/vectors/vectors.json from the C net_proto implementation
  (GCC on PATH, or in the folder W64DEVKIT names). Run it after an intended, additive wire-format change (docs/multicast.md).
#>
$ErrorActionPreference = 'Stop'
$np = Resolve-Path (Join-Path $PSScriptRoot '..')
if ($env:W64DEVKIT) { $env:Path = "$env:W64DEVKIT\bin;$env:Path" }
$exe = Join-Path $env:TEMP 'net_proto_gen_vectors.exe'
gcc -std=c17 -Wall -Wextra -Werror "-I$np\include" "-I$np\src" "-I$np\test" (Join-Path $PSScriptRoot 'gen_vectors.c') `
    "$np\test\np_vectors.c" "$np\src\np_rtp.c" "$np\src\np_sdp_sap.c" "$np\src\np_sdp_parse.c" "$np\src\np_mcast.c" "$np\src\np_direct.c" "$np\src\np_laptop.c" "$np\src\np_quality.c" "$np\src\np_caption.c" -o $exe
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $exe (Join-Path $PSScriptRoot 'vectors.json')
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Remove-Item $exe
Write-Host "vectors.json regenerated"
