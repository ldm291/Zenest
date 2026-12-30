#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# All ROMs, input checkpoints and optional Rust reference files are read only.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${ROM_DIR:?absolute path containing Para_*.h717rom1.bin}"
: "${FIXTURES:?absolute parent of countdown-replay, h717-scene-long and h717-readonly-fixture}"
temp=$(mktemp -d "${TMPDIR:-/tmp}/zenest-thumb.XXXXXXXX")
echo "Local test files (includes private machine state): $temp"
src=components/h717_cpu_c
rom="$ROM_DIR/Para_Glacier.h717rom1.bin"
for mode in 0 1 2 3; do
    flags=(-std=gnu11 -O2 -DH717_CONTROL_CHAIN=1 -I"$src" -Imain -Icomponents/paradise_headers
           -DH717_THUMB_MODE=$((mode%3)) -DH717_FAST_CMP=$((mode/3)))
    if [[ ${SANITIZE:-1} == 1 ]]; then
        flags+=(-fsanitize=address,undefined -fno-sanitize-recover=all)
    fi
    cc=("${CC:-clang}" "${flags[@]}")
    "${cc[@]}" -c "$src/h717_cpu.c" -o "$temp/cpu.o"
    "${cc[@]}" -c "$src/h717_machine.c" -o "$temp/machine.o"
    for name in test_thumb_window test_thumb_edges test_glacier_blocks; do
        "${cc[@]}" "tools/$name.c" "$temp/cpu.o" -o "$temp/$name"
    done
    "$temp/test_thumb_window" | shasum -a 256 >"$temp/$mode.digest"
    cmp "$temp/0.digest" "$temp/$mode.digest"
    "$temp/test_thumb_edges"
    "$temp/test_glacier_blocks" "$rom"
    for name in test_paradise thumb_replay; do
        "${cc[@]}" "tools/$name.c" "$temp/cpu.o" "$temp/machine.o" -o "$temp/$name"
    done
    for n in countdown-replay h717-scene-long h717-readonly-fixture; do
        file="$temp/$n.$mode"
        "$temp/thumb_replay" "$rom" "$FIXTURES/$n/GLACIER.CHK" "$FIXTURES/$n/GLACIER.CSV" "$file.chk" >"$file.csv"
        cmp "$file.csv" "$temp/$n.0.csv"
        cmp "$file.chk" "$temp/$n.0.chk"
        if [[ -n ${ORACLE_DIR:-} ]]; then cmp "$file.chk" "$ORACLE_DIR/$n.rust.chk"; fi
    done
    "$temp/test_paradise" "$ROM_DIR"/Para_*.h717rom1.bin
    echo "mode $mode passed"
done
