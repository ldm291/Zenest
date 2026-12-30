#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
: "${ROM_DIR:?H717ROM1 folder}"
s=components/h717_cpu_c
tmp=$(mktemp -d "${TMPDIR:-/tmp}/zenest-states.XXXXXXXX")
cc=("${CC:-clang}" -O3 -I"$s" -Icomponents/paradise_headers -DH717_CONTROL_CHAIN=1
    -DH717_FAST_CMP=1 -DH717_GLACIER_CFG=1 -DH717_CFG_PALETTE=1)
"${cc[@]}" -c "$s/h717_cpu.c" -o "$tmp/cpu.o"
for mode in A B C D; do
    boot=1 color=1 address=1
    nb=1 rgb=1 dispatch=1 link=0 unpack=0
    case $mode in
        B) link=1 ;;
        C) unpack=1 ;;
        D) link=1 unpack=1 ;;
    esac
    "${cc[@]}" -DH717_BLOCK_LINK=$link -DH717_CFG_UNPACK=$unpack -DH717_CFG_BOOT="$boot" -DH717_CFG_COLOR="$color" -DH717_NEXT_BOOT=$nb -DH717_NEXT_RGB=$rgb -DH717_NEXT_DISPATCH=$dispatch -DH717_CFG_ADDRESS="$address" \
        "$s/h717_machine.c" "$tmp/cpu.o" tools/test_speed_states.c -o "$tmp/$mode"
done
for rom in "$ROM_DIR"/Para_*.h717rom1.bin; do
    "$tmp/A" "$rom" >"$tmp/reference"
    for mode in B C D; do
        "$tmp/$mode" "$rom" | cmp "$tmp/reference" -
    done
    echo "${rom##*/} A=B=C=D 20 snapshots"
done
# Only the last baseline remains on disk. Clear it after successful comparison.
: >"$tmp/reference"
