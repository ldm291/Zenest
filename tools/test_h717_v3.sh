#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
: "${ROM_DIR:?Set ROM_DIR to the H717ROM1 directory}"
t=$(mktemp -d "${TMPDIR:-/tmp}/zenest-v3.XXXXXXXX")
s=components/h717_cpu_c
cc=("${CC:-clang}" -std=gnu11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all
    -I"$s" -Icomponents/paradise_headers -DH717_CONTROL_CHAIN=1 -DH717_FAST_CMP=1
    -DH717_V2_EXEC=1 -DH717_V2_INNER=1 -DH717_GLACIER_CFG=1 -DH717_CFG_PALETTE=1
    -DH717_CFG_UNPACK=1 -DH717_CFG_ADDRESS=1 -DH717_CFG_BOOT=1 -DH717_CFG_COLOR=1
    -DH717_NEXT_BOOT=1 -DH717_NEXT_RGB=1 -DH717_NEXT_DISPATCH=1 -DH717_NR=1
    -DH717_JQ_CHAIN=1 -DH717_JQ_NEON=1 -DH717_V3=1 -DH717_V3_PLAYER=1)
"${cc[@]}" "$s/h717_cpu.c" tools/test_h717_v3.c -o "$t/test"
"$t/test" "$ROM_DIR/Para_Glacier.h717rom1.bin"
